// ---------------------------------------------------------------------------
// Interpreter
// ---------------------------------------------------------------------------
#include <atomic>
#include <system_error>

// A thread with the same 256 MB stack the main interpreter runs on
// (src/main.hpp). Flow and task bodies execute Vela on their own
// threads; on a default 8 MB stack, recursion near the call-depth
// limit segfaulted before the depth guard could throw — the guard,
// not the OS, must decide. Virtual reservation only: untouched
// pages cost nothing, so many parked flows/tasks stay cheap.
struct BigStackThread {
    bool started = false;
    bool joinedFlag = false;
#if defined(__unix__) || defined(__APPLE__)
    pthread_t th{};
#else
    std::thread th;
#endif
    BigStackThread() = default;
    BigStackThread(const BigStackThread&) = delete;
    BigStackThread& operator=(const BigStackThread&) = delete;
    bool joinable() const { return started && !joinedFlag; }
    void join() {
        if (!joinable()) return;
#if defined(__unix__) || defined(__APPLE__)
        pthread_join(th, nullptr);
#else
        th.join();
#endif
        joinedFlag = true;
    }
    template <typename F>
    void start(F&& fn) {
#if defined(__unix__) || defined(__APPLE__)
        auto box = std::make_unique<std::function<void()>>(
            std::forward<F>(fn));
        pthread_attr_t attr;
        bool attrOk = pthread_attr_init(&attr) == 0 &&
                      pthread_attr_setstacksize(&attr, 256u << 20) == 0;
        auto run = [](void* p) -> void* {
            std::unique_ptr<std::function<void()>> f(
                static_cast<std::function<void()>*>(p));
            (*f)();
            return nullptr;
        };
        int rc = pthread_create(&th, attrOk ? &attr : nullptr, run,
                                box.get());
        if (attrOk) pthread_attr_destroy(&attr);
        if (rc != 0) throw std::system_error(rc, std::generic_category(),
                                             "thread creation failed");
        box.release();
#else
        th = std::thread(std::forward<F>(fn));
#endif
        started = true;
    }
};
struct Interpreter {
    // Builtins live in their own env. The main program's globals and each
    // imported module's env are children of `builtins` — never of each
    // other — so a module function's `<-` locals can never collide with
    // (or overwrite) the caller's globals, and vice versa.
    EnvPtr builtins;
    EnvPtr global;
    // Live-interpreter count for the GC's final collect (ast.hpp):
    // the member initializer runs for every construction, the
    // destructor decrements. Copy-assigning a fresh Interpreter
    // over a live one (REPL .clear) constructs then destroys the
    // temporary, so the count stays exact there too.
    int gcLiveToken = ++gcLiveInterpreters;
    inline static thread_local int depth = 0;
    int maxDepth = 2000;
    inline static thread_local int tryDepth = 0;   // tries active on this thread
    // tryDepth at entry to each user-function frame. A tail call is
    // only unsafe when it would unwind past a try in its OWN frame
    // (tryDepth > base): a try in an outer frame stays on the stack
    // under the trampoline and still catches, so deeper tail
    // recursion keeps constant stack even under an outer try.
    inline static thread_local int tryBaseCurrent = 0;
    struct TryBaseGuard {
        int prev;
        TryBaseGuard() : prev(tryBaseCurrent) {
            tryBaseCurrent = tryDepth;
        }
        ~TryBaseGuard() { tryBaseCurrent = prev; }
    };
    static int tryBase() { return tryBaseCurrent; }
    inline static thread_local int noMustDepth = 0; // >0 in contract clauses / declaration defaults: must has no function to return from there
    inline static thread_local int funcDepth = 0;  // >0 inside a user function body
    std::mt19937_64 rng;
    std::unordered_map<std::string, std::string> recordTokenNames; // token -> record name (all versions)
    std::unordered_map<std::string, std::shared_ptr<RecordType>> recordByToken;
    long long nextRecordId = 1;
    long long nextTraitId = 1;
    // Tokens of every enum declaration ever made, so type()/`is` can
    // tell a real enum payload from a forged %{__tag: ...} map. Name
    // resolution itself is scoped per-Env (EnumDeclInfo), never global:
    // an inner/module enum must not clobber an outer one (LANG-03).
    std::unordered_set<std::string> enumTokenSet;
    // trait declaration id -> record tokens with a checked `impl`
    std::unordered_map<long long, std::unordered_set<std::string>> traitImpls;
    // Record tokens with a checked `impl Plus for Record`: the ONLY
    // operator overload in Vela, and only same-record `a + b`.
    std::unordered_set<std::string> plusImpls;
    std::unordered_map<std::string, EnvPtr> moduleCache;
    std::vector<std::string> dirStack;
    struct DeferEntry { EnvPtr env; StmtPtr body; int kind = 0; };
    std::vector<DeferEntry> defers;
    size_t deferScope = 0;
    // check "name" { } blocks: collected while running with checks on,
    // executed after the program finishes (see run()).
    bool runChecks = false;
    int checksPassed = 0;
    int checksFailed = 0;
    int checkDepth = 0;
    struct PendingCheck {
        std::string name;
        std::shared_ptr<BlockStmt> body;
        EnvPtr env;
        int line = 1;
    };
    std::vector<PendingCheck> pendingChecks;
    // Record maps whose `always` is being checked right now, so an
    // invariant that (through a method) assigns to the same record
    // fails cleanly instead of recursing forever.
    std::vector<void*> invariantChecking;
    // Run defers above mark, LIFO. failed=false runs plain + when-done
    // defers; failed=true runs plain + when-failed defers. Every
    // matching defer runs even if one throws; returns the first error.
    std::exception_ptr runDefers(size_t mark, bool failed);
    void checkRecordAlways(const std::shared_ptr<RecordType>& rt,
                           const Value& obj, int line);
    void runPendingChecks(size_t mark);
    struct FrameInfo {
        const std::string* name = nullptr; // points into Function (alive during call)
        std::string owned; // materialized copy for errorStack snapshots
        int line = 0;
        std::string format() const {
            const std::string& n = owned.empty() && name ? *name : owned;
            return n + " (line " + std::to_string(line) + ")";
        }
    };
    inline static thread_local std::vector<FrameInfo> callStack;
    inline static thread_local std::vector<FrameInfo> errorStack; // snapshot for error reporting after unwind
    inline static thread_local bool errorStackLive = false; // snapshot belongs to the error now unwinding
    std::string formatErrorStack() const {
        std::string out;
        for (const auto& f : errorStack) {
            if (!out.empty()) out += "\n";
            out += "    in " + f.format();
        }
        return out;
    }
    std::unordered_set<std::string> loadingModules;
    inline static thread_local bool tailArmed = false; // return position: next call reuses the frame
    // A tail call is a flag, not a C++ exception: throwing TailCallSignal
    // per tail call cost ~19us a hop (100k tail calls took ~1.9s, almost
    // all of it exception unwinding). CallExpr/PipeExpr in tail position
    // stash callee+args here and answer nil; the returning flag unwinds
    // blocks/loops/defers exactly as a plain return does, and
    // Interpreter::call's trampoline consumes the stash and loops.
    // tailReturnTypes/tailPromises collect each tail-calling frame's
    // return annotation and promises, which still bind the final answer.
    inline static thread_local bool tailPending = false;
    inline static thread_local Value tailCallee;
    inline static thread_local std::vector<Value> tailArgs;
    inline static thread_local int tailLine = 0;
    inline static thread_local std::vector<std::pair<std::string, EnvPtr>> tailReturnTypes;
    inline static thread_local std::vector<PendingPromise> tailPromises;
    // Return is a flag, not a C++ exception: throwing per return was a
    // major cost in recursive code. ReturnSignal remains only for
    // returns inside defers, where it must replace the outer return.
    inline static thread_local bool returning = false;
    inline static thread_local Value returnValue;
    int deferDepth = 0;
    bool profiling = false;
    std::map<std::string, std::pair<long long, double>> profile; // name -> calls, seconds
    std::unordered_map<const Env*, std::string> modulePaths;
    // Cooperative tasks: one Vela task executes at a time (turn token),
    // so shared interpreter state needs no locks around evaluation.
    struct TaskState {
        Value fn; std::vector<Value> args; Value result;
        std::string error; bool done = false; bool blocked = false;
        BigStackThread th;
    };
    std::vector<std::shared_ptr<TaskState>> tasks;
    std::shared_ptr<std::mutex> taskMutex = std::make_shared<std::mutex>();
    std::shared_ptr<std::condition_variable> taskCv = std::make_shared<std::condition_variable>();
    int taskTurn = -1; // -1 = main thread
    bool taskAbort = false; // set at shutdown: wake parked tasks so they end
    // Wake every parked task and wait for them to finish. Without this,
    // a deadlocked (or never-run) task stayed parked on the condition
    // variable while the interpreter was destroyed — the process hung
    // forever after printing its error.
    void shutdownTasks() {
        if (tasks.empty()) return;
        {
            std::lock_guard<std::mutex> lk(*taskMutex);
            bool anyLeft = false;
            for (auto& t : tasks) if (!t->done) anyLeft = true;
            if (anyLeft) taskAbort = true;
        }
        taskCv->notify_all();
        // Join, never detach-and-hope: a task that marked itself done
        // may still be unwinding through interpreter state.
        for (auto& t : tasks) if (t->th.joinable()) t->th.join();
    }
    ~Interpreter() {
        shutdownFlows(); shutdownTasks(); closeNetStates();
        // Release every root this interpreter holds, then collect.
        // Without this the global/module env <-> function cycles
        // (and the builtins env under them) outlived the process
        // and LeakSanitizer reported them as exit leaks; see
        // gcShutdownCollect in ast.hpp. Members would release
        // these anyway, but only after this body runs — too late
        // for a collect that must see them already dropped.
        guiCallbacks.clear();
        timers.clear();
        pendingChecks.clear();
        defers.clear();
        tasks.clear();
        channels.clear();
        flows.clear();
        traitImpls.clear();
        plusImpls.clear();
        bool last = --gcLiveInterpreters <= 0;
        if (last) gcLiveInterpreters = 0;
        if (last) {
            // Every RecordType ever declared is reachable here,
            // wherever it was declared. Its declEnv edge back to
            // the declaring env is the one cycle edge the GC
            // registry may not contain (an uncaptured env is never
            // registered), so break it directly.
            for (auto& kv : recordByToken) {
                kv.second->declEnv.reset();
                kv.second->methods.clear();
                kv.second->defaults.clear();
                kv.second->always.clear();
            }
        }
        recordByToken.clear();
        // An env nobody captured is not in the GC registry, so the
        // shutdown collect cannot break a cycle that lives only in
        // it — a top-level record with no function anywhere:
        // global env -> recordDecls -> RecordType -> declEnv ->
        // global env, with the builtins env as its parent. Clear
        // the contents of the envs this interpreter owns before
        // dropping them. Only when last, or sole owner: a
        // copy-assigned temporary (REPL .clear) shares these envs
        // with the live interpreter and must not clear them.
        auto clearOwnedEnv = [&](EnvPtr& e) {
            if (!e || (!last && e.use_count() > 1)) return;
            e->vars.entries.clear();
            e->vars.index.clear();
            e->aliases.clear();
            e->recordDecls.clear();
            e->traitDecls.clear();
            e->enumDecls.clear();
            e->parent.reset();
        };
        for (auto& kv : moduleCache) clearOwnedEnv(kv.second);
        moduleCache.clear();
        clearOwnedEnv(global);
        clearOwnedEnv(builtins);
        global.reset();
        builtins.reset();
        if (last) {
            // Last interpreter: also drop this thread's value
            // stashes, which would otherwise root one last graph
            // past the final collect.
            returnValue = Value::Nil();
            tailCallee = Value::Nil();
            tailArgs.clear();
            tailReturnTypes.clear();
            tailPromises.clear();
            callStack.clear();
            errorStack.clear();
            gcShutdownCollect();
        } else {
            // Another interpreter is still alive and shares the
            // process-wide registry: only ordinary trial deletion
            // may run, and it keeps that interpreter's graph.
            gcCollect();
        }
    }
    struct ChannelState { std::deque<Value> q; size_t cap = 0; };
    std::unordered_map<long long, std::shared_ptr<ChannelState>> channels;
    long long nextChannelId = 1;
    std::unordered_map<long long, void*> sqliteDbs;
    long long nextSqliteId = 1;
    // Sockets behind std/net.vel: handle maps carry only an id, the
    // real fd (and TLS session for wss://) lives here so a forged
    // map cannot invent a socket. Closed on interpreter shutdown.
    struct NetState {
        int fd = -1;
        int kind = 0; // 0 tcp connection, 1 tcp listener, 2 udp, 3 websocket
        void* ssl = nullptr; void* sslCtx = nullptr;
        int (*sslShutdownFn)(void*) = nullptr;
        void (*sslFreeFn)(void*) = nullptr;
        void (*ctxFreeFn)(void*) = nullptr;
        std::string buffer; // websocket bytes read past a frame boundary
        std::string host; int port = 0; // bound / peer address, for display
        bool closed = false;
    };
    std::unordered_map<long long, std::shared_ptr<NetState>> netStates;
    long long nextNetId = 1;
    void closeNetStates();
    // Declared-effects frames now running on this thread. A native
    // capability call must be allowed by EVERY declared frame around
    // it, so an undeclared helper cannot smuggle files/net access
    // into a `touches nothing` caller. Thread-local like callStack:
    // tasks and flows each carry their own.
    struct TouchesFrame { std::string name; int mask = 0; int line = 1; };
    inline static thread_local std::vector<TouchesFrame> touchesStack;
    inline static thread_local std::vector<TouchesFrame> tailTouches;
    // Static half of the touches check, run when a declared function
    // is defined (see definition near checkPromises).
    void checkTouchesDeclaration(const std::shared_ptr<Function>& fn,
                                 const std::string& selfName);
    std::vector<std::string> fileStack; // module files being loaded
    std::string mainFile = "<input>"; // display name for peek() in the main program
    // GUI (Tk via dlopen): one window per process, Vela callbacks by name.
    void* guiInterp = nullptr;
    std::unordered_map<std::string, Value> guiCallbacks;
    long long guiCallbackSeq = 0;

    // Debugger (vela debug): breakpoints/step/next/locals/stack.
    bool vmOn = true; // bytecode VM dispatch (VELA_VM=0 / --no-vm turns it off)
    long long vmFnCompiled = 0, vmFnTree = 0, vmFnFallback = 0;
    long long vmTopCompiled = 0, vmTopFallback = 0;
    bool debugOn = false;
    std::unordered_set<int> debugBreaks;
    int debugStep = 0; // 0 run, 1 step into, 2 step over
    int debugStepDepth = 0;
    std::vector<std::string> debugLines;
    std::vector<const std::string*> funcFiles;
    void debugHook(int line, const EnvPtr& env);
    // Event loop timers (after/every/run_loop).
    struct Timer { long long id; std::chrono::steady_clock::time_point due;
                   long long repeatMs; Value fn; bool cancelled = false; };
    std::vector<Timer> timers;
    long long nextTimerId = 1;
    bool loopStopped = false;

    // ---- Flows (lazy generators: `flow name(...) { give x; }`) ----
    // A flow body runs on its own thread, parked at each `give`, but
    // the handshake guarantees exactly one thread executes Vela at a
    // time: the consumer parks while the flow runs and vice versa.
    // Interpreter state that belongs to one execution (defers, module
    // loading stacks, check collection, record-invariant guard) is
    // swapped in/out at every hand-off, so a suspended flow's defers
    // can never be run or popped by its consumer. Thread-local state
    // (call stack, returning, tail-call stash, depth) is already
    // per-thread by construction.
    struct FlowContext {
        std::vector<DeferEntry> defers;
        int deferDepth = 0;
        std::vector<void*> invariantChecking;
        std::vector<PendingCheck> pendingChecks;
        int checkDepth = 0;
        std::vector<std::string> dirStack;
        std::vector<std::string> fileStack;
        std::vector<const std::string*> funcFiles;
    };
    FlowContext captureFlowContext();
    void installFlowContext(FlowContext&& ctx);
    std::vector<std::weak_ptr<FlowState>> flows; // for shutdown cleanup
    long long liveFlows = 0; // started, not yet finished (thread cap)
    Value makeFlow(const std::shared_ptr<Function>& fn,
                   std::vector<Value>& args, int line);
    // Pull one value: true + out, or false when the flow is finished.
    // Throws the body's error (with its stack), or a reuse error when
    // the flow already finished/was closed/failed on an earlier pull.
    bool flowPull(const std::shared_ptr<FlowState>& st, int line, Value& out);
    // Close early: unwind the body so its defers run. Idempotent on a
    // finished flow; a defer failure during close propagates.
    void flowClose(const std::shared_ptr<FlowState>& st, int line);
    std::exception_ptr flowCloseQuiet(const std::shared_ptr<FlowState>& st, int line);
    void shutdownFlows();
    // Shared pull/close handshake. Caller has checked the state.
    void flowDrive(const std::shared_ptr<FlowState>& st, int line, bool close,
                   bool& hasValue, Value& out);
    void checkCallableShape(const std::shared_ptr<Function>& fn,
                            const std::vector<Value>& args, int line);

    Interpreter();
    void run(const std::vector<StmtPtr>& program);
    Value call(const Value& callee, std::vector<Value>& args, int line);
    // runFlowBody: only the flow runner passes true, to run a flow
    // function's body instead of answering a fresh lazy flow value.
    Value callOnce(const Value& callee, std::vector<Value>& args, int line,
                   bool runFlowBody = false);
    EnvPtr loadModule(const std::string& path, int line);
};

// Bytecode VM entry points (defined after Interpreter::run).
bool vmCompileFunction(Interpreter& I, const std::shared_ptr<Function>& fn);
Value vmCallFast(Interpreter& I, const std::shared_ptr<Function>& fn,
                        std::vector<Value>& args, int line);
Value vmRunBody(Interpreter& I, const std::shared_ptr<Function>& fn,
                       const std::vector<Value>& paramValues);
bool vmRunTopLevel(Interpreter& I, const std::vector<StmtPtr>& program);

// One live flow instance. The body thread and the pulling thread hand
// control back and forth through `resume`; `state` is only touched
// under `m`, except read-only printing of a suspended/finished flow.
struct FlowState {
    enum class State { Fresh, Suspended, Running, Done, Closed, Failed };
    std::mutex m;
    std::condition_variable cv;
    // Whose turn it is to execute Vela: 1 = flow body, 0 = consumer.
    // The mutex/cv state below stays authoritative; this atomic is
    // only a spin-then-park fast path for the hand-off (see
    // flowSpinWait), so a pull/give pair that finds the other side
    // already waiting never pays two futex wake-ups per value.
    std::atomic<int> turn{0};
    State state = State::Fresh;
    bool resume = false;        // consumer -> body: run to next give/end
    bool closeRequested = false;
    bool closing = false;       // close unwind in flight: give is an error
    bool yielded = false;       // body -> consumer: yieldedValue is ready
    Value yieldedValue;
    std::exception_ptr error;   // body failure, rethrown to the puller
    std::vector<std::pair<std::string, int>> errorFrames; // body call stack
    std::shared_ptr<Function> fn;
    std::vector<Value> args;
    int callLine = 1;
    int nestDepth = 0;          // flows pulling flows (thread-chain cap)
    int giveFuncDepth = -1;     // funcDepth of the body frame itself
    BigStackThread th;
    bool joined = false;
    Interpreter::FlowContext ctx; // this flow's swapped-out interp state
    bool ctxValid = false;
    std::string displayName() const {
        return (fn && !fn->name.empty()) ? fn->name : std::string("<flow>");
    }
};
// Spin briefly for the other side of a flow hand-off, then let the
// caller park on the condition variable. The work between two
// hand-offs is usually a few VM instructions, so on a multi-core
// host the partner flips `turn` while this side spins and neither
// pays a futex wake-up (parking immediately cost ~20-120us per
// value; spinning brings a trivial flow to ~3us per value). The
// spin is bounded and yield-free — yielding per value caused a
// scheduling storm — after which the caller parks exactly as
// before, so a flow body doing slow work, or a consumer doing
// heavy work per value, wastes at most this bounded spin.
inline void flowSpinWait(const std::atomic<int>& turn, int want) {
    for (int i = 0; i < 256; i++) {
        if (turn.load(std::memory_order_acquire) == want) return;
#if defined(__x86_64__) || defined(__i386__)
        __builtin_ia32_pause();
#endif
    }
}
// The flow whose body is running on this thread, if any. `give` is
// only legal directly in that body: same funcDepth, not in a defer.
inline thread_local FlowState* g_currentFlow = nullptr;
inline thread_local int g_flowNest = 0;

inline thread_local Interpreter* g_activeInterp = nullptr;
inline std::vector<std::string> g_programArgs;
inline std::string g_scriptDir = ".";  // folder of the main program
inline bool g_profile = false;
inline bool g_runChecks = false; // vela test / check --checks / --checks
inline bool g_debug = false;
inline int g_vmMode = -1; // -1 unset (env/default), 0 off, 1 on
inline bool g_vmStats = false;
inline std::unordered_set<int> g_debugBreaks;
struct DebugQuit {};


// ---------------------------------------------------------------------------
// Value helpers
// ---------------------------------------------------------------------------
inline std::string numToString(double v) {
    if (std::isnan(v)) return "nan";
    if (std::isinf(v)) return v > 0 ? "inf" : "-inf";
    char buf[64];
    if (v == std::floor(v) && std::abs(v) < 1e15) {
        auto r = std::to_chars(buf, buf + sizeof(buf),
                               static_cast<long long>(v));
        return std::string(buf, r.ptr);
    }
    // Shortest of 15/16/17 significant digits that parses back to the
    // exact same double, so printed numbers round-trip (LANG-06).
    // to_chars, not ostringstream: str(i) in a loop was ~12% stream
    // construction in the round-3 profile.
    for (int prec : {15, 16, 17}) {
        auto r = std::to_chars(buf, buf + sizeof(buf), v,
                               std::chars_format::general, prec);
        if (r.ec == std::errc() &&
            std::strtod(std::string(buf, r.ptr).c_str(), nullptr) == v)
            return std::string(buf, r.ptr);
    }
    auto r = std::to_chars(buf, buf + sizeof(buf), v,
                           std::chars_format::general, 17);
    return std::string(buf, r.ptr);
}

inline bool toDecimal(const Value& v, DecVal& out) {
    if (v.kind == Value::Kind::Dec) { out = decOf(v); return true; }
    if (v.kind == Value::Kind::Big) { out = DecVal{*v.big, 0}; return true; }
    if (v.kind == Value::Kind::Num && std::isfinite(v.n)) {
        bool ok = false;
        out = decParse(numToString(v.n), ok);
        return ok;
    }
    return false;
}

// Exact numbers are real numbers: every place a plain num works as a
// number (math builtins, indexes, slices, ranges, repeat counts), a
// bigint or decimal works too — exactness is preserved where the
// operation is exact (abs/floor/min/...), and only genuinely
// approximate operations (sin/log/sqrt/...) convert to double.
inline bool isNumeric(const Value& v) {
    return v.kind == Value::Kind::Num || v.kind == Value::Kind::Big ||
           v.kind == Value::Kind::Dec;
}
inline double numericToDouble(const Value& v) {
    if (v.kind == Value::Kind::Num) return v.n;
    if (v.kind == Value::Kind::Big) return bigToDouble(*v.big);
    return std::strtod(decToString(decOf(v)).c_str(), nullptr);
}
// Exact comparison across num/bigint/decimal. Caller handles nan
// (toDecimal rejects non-finite nums, so inf compares by double).
inline int numericCmp(const Value& a, const Value& b) {
    DecVal x, y;
    if (toDecimal(a, x) && toDecimal(b, y)) return decCmp(x, y);
    double dx = numericToDouble(a), dy = numericToDouble(b);
    return dx < dy ? -1 : dx > dy ? 1 : 0;
}
// Whole-number value clamped to +-4e18 (so bounds checks, not casts,
// decide). Returns false when the value has a fractional part or is
// non-finite; exact kinds are checked exactly, never via double.
inline bool numericWholeClamped(const Value& v, long long& out) {
    const long long LIM = 4000000000000000000LL;
    if (v.kind == Value::Kind::Num) {
        if (!std::isfinite(v.n) || v.n != std::floor(v.n)) return false;
        out = v.n > (double)LIM ? LIM : v.n < -(double)LIM ? -LIM
                                                           : (long long)v.n;
        return true;
    }
    BigInt whole;
    if (v.kind == Value::Kind::Big) {
        whole = *v.big;
    } else if (v.kind == Value::Kind::Dec) {
        DecVal d = decOf(v);
        if (d.scale == 0) {
            whole = d.coeff;
        } else {
            BigInt q, r;
            BigInt mag = d.coeff; int sg = mag.sign; mag.sign = mag.sign ? 1 : 0;
            bigDivModMag(mag, bigPow10(d.scale), q, r);
            if (r.sign != 0) return false;
            q.sign = q.mag.empty() ? 0 : sg;
            whole = q;
        }
    } else {
        return false;
    }
    std::string text = bigToString(whole);
    bool neg = !text.empty() && text[0] == '-';
    std::string digits = neg ? text.substr(1) : text;
    if (digits.size() > 19) { out = neg ? -LIM : LIM; return true; }
    unsigned long long mag = 0;
    for (char c : digits) mag = mag * 10 + (unsigned long long)(c - '0');
    if (mag > (unsigned long long)LIM) { out = neg ? -LIM : LIM; return true; }
    out = neg ? -(long long)mag : (long long)mag;
    return true;
}
// floor/ceil/round (half away from zero, like round() on nums) for a
// decimal, staying decimal at scale 0 — money never detours via double.
inline DecVal decToWhole(const DecVal& d, const std::string& mode) {
    if (d.scale == 0) return d;
    BigInt mag = d.coeff; int sg = mag.sign; mag.sign = mag.sign ? 1 : 0;
    BigInt q, r;
    BigInt divisor = bigPow10(d.scale);
    bigDivModMag(mag, divisor, q, r);
    bool up = false;
    if (r.sign != 0) {
        if (mode == "floor") up = sg < 0;
        else if (mode == "ceil") up = sg > 0;
        else up = bigCmpMag(bigAdd(r, r), divisor) >= 0; // round
    }
    if (up) { BigInt one; one.sign = 1; one.mag = {1}; q = bigAdd(q, one); }
    q.sign = q.mag.empty() ? 0 : sg;
    return DecVal{q, 0};
}
inline std::string quoteString(const std::string& s) {
    std::string r = "\"";
    for (char c : s) {
        switch (c) {
            case '"':  r += "\\\""; break;
            case '\\': r += "\\\\"; break;
            case '\n': r += "\\n";  break;
            case '\t': r += "\\t";  break;
            case '\r': r += "\\r";  break;
            default:   r += c;      break;
        }
    }
    r += "\"";
    return r;
}

// bytes printing: bytes"hi\x00\xff" — printable ASCII as itself,
// the usual escapes, everything else as \xNN, so printing bytes can
// never emit invalid UTF-8 or hide a NUL.
inline std::string quoteBytes(const std::string& s) {
    std::string r = "bytes\"";
    static const char* H = "0123456789abcdef";
    for (unsigned char c : s) {
        switch (c) {
            case '"':  r += "\\\""; break;
            case '\\': r += "\\\\"; break;
            case '\n': r += "\\n"; break;
            case '\t': r += "\\t"; break;
            case '\r': r += "\\r"; break;
            case 0:    r += "\\0"; break;
            default:
                if (c >= 0x20 && c < 0x7f) r += static_cast<char>(c);
                else { r += "\\x"; r += H[c >> 4]; r += H[c & 0xF]; }
        }
    }
    return r + "\"";
}
// Strict UTF-8 check for to_text: overlong forms, surrogates, and
// code points past U+10FFFF are rejected, with the bad byte named.
inline bool validUtf8(const std::string& s, size_t& badAt) {
    size_t i = 0;
    while (i < s.size()) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        if (c < 0x80) { i++; continue; }
        size_t len; uint32_t cp, minCp;
        if ((c & 0xE0) == 0xC0)      { len = 2; cp = c & 0x1F; minCp = 0x80; }
        else if ((c & 0xF0) == 0xE0) { len = 3; cp = c & 0x0F; minCp = 0x800; }
        else if ((c & 0xF8) == 0xF0) { len = 4; cp = c & 0x07; minCp = 0x10000; }
        else { badAt = i; return false; }
        if (i + len > s.size()) { badAt = i; return false; }
        for (size_t k = 1; k < len; k++) {
            unsigned char d = static_cast<unsigned char>(s[i + k]);
            if ((d & 0xC0) != 0x80) { badAt = i; return false; }
            cp = (cp << 6) | (d & 0x3F);
        }
        if (cp < minCp || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
            badAt = i; return false;
        }
        i += len;
    }
    return true;
}
inline std::string bytesToHex(const std::string& in) {
    static const char* H = "0123456789abcdef";
    std::string out;
    out.reserve(in.size() * 2);
    for (unsigned char c : in) { out += H[c >> 4]; out += H[c & 0xF]; }
    return out;
}
inline std::string bytesToBase64(const std::string& in) {
    static const char* T = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    unsigned val = 0; int valb = -6;
    for (unsigned char c : in) {
        val = (val << 8) + c; valb += 8;
        while (valb >= 0) { out.push_back(T[(val >> valb) & 0x3F]); valb -= 6; }
    }
    if (valb > -6) out.push_back(T[((val << 8) >> (valb + 8)) & 0x3F]);
    while (out.size() % 4) out.push_back('=');
    return out;
}
// Shared decoders for the bytes builtins. `what` names the caller in
// errors ("bytes_from_hex"). Throw RuntimeError with plain wording.
inline std::string hexToBytesRaw(const std::string& in, const char* what) {
    std::string digits;
    for (size_t i = 0; i < in.size(); i++) {
        char c = in[i];
        if (c == ' ' || c == '\n' || c == '\r' || c == '\t') continue;
        digits += c;
    }
    if (digits.size() % 2)
        throw RuntimeError(0, std::string(what) + ": hex text must have an even number of digits, got " +
                                  std::to_string(digits.size()) + " — each byte is two digits, e.g. \"4869\"");
    auto val = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    std::string out;
    for (size_t i = 0; i < digits.size(); i += 2) {
        int hi = val(digits[i]), lo = val(digits[i + 1]);
        if (hi < 0 || lo < 0) {
            size_t at = hi < 0 ? i : i + 1;
            throw RuntimeError(0, std::string(what) + ": \"" + digits[at] +
                                      "\" at position " + std::to_string(at) +
                                      " is not a hex digit (0-9, a-f)");
        }
        out += static_cast<char>(hi * 16 + lo);
    }
    return out;
}
inline std::string base64ToBytesRaw(const std::string& in, const char* what) {
    auto val = [](char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+') return 62;
        if (c == '/') return 63;
        return -1;
    };
    std::string clean;
    for (size_t i = 0; i < in.size(); i++) {
        char c = in[i];
        if (c == ' ' || c == '\n' || c == '\r' || c == '\t') continue;
        if (c == '=') {
            for (size_t j = i; j < in.size(); j++)
                if (in[j] != '=' && in[j] != ' ' && in[j] != '\n' && in[j] != '\r' && in[j] != '\t')
                    throw RuntimeError(0, std::string(what) + ": data after = padding at position " + std::to_string(j));
            break;
        }
        if (val(c) < 0)
            throw RuntimeError(0, std::string(what) + ": invalid character '" + c +
                                      "' at position " + std::to_string(i));
        clean += c;
    }
    if (clean.size() % 4 == 1)
        throw RuntimeError(0, std::string(what) + ": length cannot be 1 mod 4 — the text is truncated");
    std::string out;
    unsigned acc = 0; int accBits = 0;
    for (char c : clean) {
        acc = ((acc << 6) | (unsigned)val(c)) & 0xFFFFFFu; accBits += 6;
        if (accBits >= 8) { accBits -= 8; out += static_cast<char>((acc >> accBits) & 0xFF); }
    }
    return out;
}

// UTF-8 code-point helpers: Vela strings are UTF-8 text (SPEC section 1),
// so len/index/slice/chars count characters, not bytes. Invalid bytes are
// treated as single characters so malformed input never crashes or splits.
// This is the one definition of "character" for the whole interpreter:
// a well-formed lead byte plus its continuation bytes, or any other
// single byte (stray continuation, truncated sequence, 0xF8-0xFF).
inline size_t utf8CharLenAt(const std::string& s, size_t i) {
    unsigned char c = static_cast<unsigned char>(s[i]);
    size_t len = 1;
    if ((c & 0xE0) == 0xC0) len = 2;
    else if ((c & 0xF0) == 0xE0) len = 3;
    else if ((c & 0xF8) == 0xF0) len = 4;
    if (len > 1) {
        if (i + len > s.size()) return 1;
        for (size_t k = 1; k < len; k++)
            if ((static_cast<unsigned char>(s[i + k]) & 0xC0) != 0x80)
                return 1;
    }
    return len;
}
// Short alias used by the string builtins' offset walks.
inline size_t utf8Step(const std::string& s, size_t i) {
    return utf8CharLenAt(s, i);
}
inline std::vector<std::string> utf8Chars(const std::string& s) {
    std::vector<std::string> out;
    for (size_t i = 0; i < s.size();) {
        size_t len = utf8CharLenAt(s, i);
        out.push_back(s.substr(i, len));
        i += len;
    }
    return out;
}
// Character count by scanning, with no per-character allocation
// (utf8Chars(s).size() built a vector of strings just to count them).
inline size_t utf8Len(const std::string& s) {
    size_t n = 0;
    for (size_t i = 0; i < s.size(); i += utf8CharLenAt(s, i)) n++;
    return n;
}

// --- Lazy offset cache access (see StrIndexCache in values.hpp) -----
// Builds v's cache on first use. Returns false when v has no cache
// (small string) or the text is too large for 32-bit offsets; callers
// then scan, which is bounded or vanishingly rare respectively.
// The caller must hold cache->mu while reading offsets; building under
// the same lock keeps concurrent indexing of one shared string safe.
inline bool utf8CacheBuildLocked(const Value& v) {
    if (!v.strCache || v.s.size() > 0xFFFFFFFFu) return false;
    StrIndexCache& cache = *v.strCache;
    if (!cache.built) {
        cache.offsets.clear();
        cache.offsets.reserve(v.s.size() + 1);
        for (size_t i = 0; i < v.s.size(); i += utf8CharLenAt(v.s, i))
            cache.offsets.push_back(static_cast<uint32_t>(i));
        cache.offsets.push_back(static_cast<uint32_t>(v.s.size()));
        cache.built = true;
    }
    return true;
}
// Character count of a string Value. With buildCache, a large string
// pays one O(n) scan and every later count/index/substr is O(1);
// without it (len), an already-built cache is used but a one-off len
// never allocates an offset table it may not need again.
inline size_t utf8CharCount(const Value& v, bool buildCache) {
    if (v.strCache && v.s.size() <= 0xFFFFFFFFu) {
        std::lock_guard<std::mutex> lock(v.strCache->mu);
        if (v.strCache->built || (buildCache && utf8CacheBuildLocked(v)))
            return v.strCache->offsets.size() - 1;
    }
    return utf8Len(v.s);
}
// The i-th character (i must be in range). O(1) once the cache is
// built; the scan fallback only runs for small strings.
inline std::string utf8CharAt(const Value& v, size_t i) {
    if (v.strCache) {
        std::lock_guard<std::mutex> lock(v.strCache->mu);
        if (utf8CacheBuildLocked(v)) {
            size_t begin = v.strCache->offsets[i];
            size_t end = v.strCache->offsets[i + 1];
            return v.s.substr(begin, end - begin);
        }
    }
    size_t pos = 0;
    for (size_t k = 0; k < i; k++) pos += utf8CharLenAt(v.s, pos);
    return v.s.substr(pos, utf8CharLenAt(v.s, pos));
}
// Characters [start, start+len), already clamped by the caller.
inline std::string utf8SubstrChars(const Value& v, size_t start,
                                   size_t len) {
    if (len == 0) return std::string();
    if (v.strCache) {
        std::lock_guard<std::mutex> lock(v.strCache->mu);
        if (utf8CacheBuildLocked(v)) {
            size_t begin = v.strCache->offsets[start];
            size_t end = v.strCache->offsets[start + len];
            return v.s.substr(begin, end - begin);
        }
    }
    size_t pos = 0;
    for (size_t k = 0; k < start; k++) pos += utf8CharLenAt(v.s, pos);
    size_t begin = pos;
    for (size_t k = 0; k < len; k++) pos += utf8CharLenAt(v.s, pos);
    return v.s.substr(begin, pos - begin);
}
// A copy of the offset table (charCount+1 entries), for slice steps
// that visit characters out of order. Copying is O(n), the same order
// as the slice result itself.
inline std::vector<size_t> utf8Offsets(const Value& v) {
    if (v.strCache) {
        std::lock_guard<std::mutex> lock(v.strCache->mu);
        if (utf8CacheBuildLocked(v))
            return std::vector<size_t>(v.strCache->offsets.begin(),
                                       v.strCache->offsets.end());
    }
    std::vector<size_t> out;
    for (size_t i = 0; i < v.s.size(); i += utf8CharLenAt(v.s, i))
        out.push_back(i);
    out.push_back(v.s.size());
    return out;
}

// Simple (one-character) Unicode case mapping for upper/lower: ASCII,
// Latin-1, Greek and Cyrillic. std::toupper only handled ASCII bytes, so
// upper("héllo") kept the é small and Cyrillic/Greek never changed.
// SPEC section 7.3: a character whose case change is not one-to-one
// (ß, İ, ligatures) is left UNCHANGED, so upper/lower never change a
// string's character count, and invalid UTF-8 bytes pass through
// byte-for-byte instead of being reinterpreted as code points.
inline uint32_t utf8Decode(const std::string& ch) {
    const unsigned char* u = reinterpret_cast<const unsigned char*>(ch.data());
    if (ch.size() == 1) return u[0];
    if (ch.size() == 2) return ((u[0] & 0x1F) << 6) | (u[1] & 0x3F);
    if (ch.size() == 3) return ((u[0] & 0x0F) << 12) | ((u[1] & 0x3F) << 6) | (u[2] & 0x3F);
    if (ch.size() == 4) return ((u[0] & 0x07) << 18) | ((u[1] & 0x3F) << 12) | ((u[2] & 0x3F) << 6) | (u[3] & 0x3F);
    return 0xFFFFFFFFu;
}
inline std::string utf8Encode(uint32_t cp) {
    std::string r;
    if (cp < 0x80) r += static_cast<char>(cp);
    else if (cp < 0x800) {
        r += static_cast<char>(0xC0 | (cp >> 6));
        r += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        r += static_cast<char>(0xE0 | (cp >> 12));
        r += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        r += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        r += static_cast<char>(0xF0 | (cp >> 18));
        r += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        r += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        r += static_cast<char>(0x80 | (cp & 0x3F));
    }
    return r;
}
inline uint32_t caseMapCodePoint(uint32_t cp, bool toUpper) {
    if (toUpper) {
        if (cp >= 'a' && cp <= 'z') return cp - 32;
        if ((cp >= 0xE0 && cp <= 0xF6) || (cp >= 0xF8 && cp <= 0xFE)) return cp - 32; // à-ö, ø-þ
        if (cp == 0xFF) return 0x178;                    // ÿ -> Ÿ
        if (cp >= 0x3B1 && cp <= 0x3C1) return cp - 32;  // α-ρ
        if (cp == 0x3C2) return 0x3A3;                   // ς -> Σ
        if (cp >= 0x3C3 && cp <= 0x3CB) return cp - 32;  // σ-ϋ
        if (cp >= 0x430 && cp <= 0x44F) return cp - 32;  // а-я
        if (cp == 0x451) return 0x401;                   // ё -> Ё
        if (cp == 0x454) return 0x404;                   // є -> Є
        if (cp == 0x456) return 0x406;                   // і -> І
        if (cp == 0x457) return 0x407;                   // ї -> Ї
        if (cp == 0x491) return 0x490;                   // ґ -> Ґ
        switch (cp) { // Greek with tonos
            case 0x3AC: return 0x386; case 0x3AD: return 0x388;
            case 0x3AE: return 0x389; case 0x3AF: return 0x38A;
            case 0x3CC: return 0x38C; case 0x3CD: return 0x38E;
            case 0x3CE: return 0x38F;
            default: return cp;
        }
    }
    if (cp >= 'A' && cp <= 'Z') return cp + 32;
    if ((cp >= 0xC0 && cp <= 0xD6) || (cp >= 0xD8 && cp <= 0xDE)) return cp + 32; // À-Ö, Ø-Þ
    if (cp == 0x178) return 0xFF;                        // Ÿ -> ÿ
    if (cp == 0x1E9E) return 0xDF;                       // ẞ -> ß
    if (cp >= 0x391 && cp <= 0x3A1) return cp + 32;      // Α-Ρ
    if (cp >= 0x3A3 && cp <= 0x3AB) return cp + 32;      // Σ-Ϋ (Σ -> σ)
    if (cp >= 0x410 && cp <= 0x42F) return cp + 32;      // А-Я
    if (cp == 0x401) return 0x451;
    if (cp == 0x404) return 0x454;
    if (cp == 0x406) return 0x456;
    if (cp == 0x407) return 0x457;
    if (cp == 0x490) return 0x491;
    switch (cp) {
        case 0x386: return 0x3AC; case 0x388: return 0x3AD;
        case 0x389: return 0x3AE; case 0x38A: return 0x3AF;
        case 0x38C: return 0x3CC; case 0x38E: return 0x3CD;
        case 0x38F: return 0x3CE;
        default: return cp;
    }
}
// Strictly decode the character starting at byte i: true only for a
// well-formed UTF-8 encoding of a real code point (no overlong forms,
// no surrogates, nothing past U+10FFFF, no truncation). On false the
// character is one invalid byte (SPEC section 2.3) and cp is that byte.
inline bool utf8DecodeStrictAt(const std::string& s, size_t i,
                               uint32_t& cp, size_t& len) {
    size_t badAt = 0;
    len = utf8CharLenAt(s, i);
    std::string ch = s.substr(i, len);
    if (!validUtf8(ch, badAt)) {
        cp = static_cast<unsigned char>(s[i]);
        len = 1;
        return false;
    }
    cp = utf8Decode(ch);
    return true;
}
inline std::string caseMapString(const std::string& s, bool toUpper) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        uint32_t cp = 0;
        size_t len = 1;
        bool valid = utf8DecodeStrictAt(s, i, cp, len);
        if (!valid) {
            // Invalid byte: preserve it exactly. Decoding it as a code
            // point (0xFF -> U+00FF -> Ÿ) used to corrupt the bytes.
            out += s[i];
            i += 1;
            continue;
        }
        // One-to-one mappings only (caseMapCodePoint): ß, İ and the
        // ligatures have no entry there, so they stay unchanged and
        // the character count never changes.
        uint32_t mapped = caseMapCodePoint(cp, toUpper);
        if (mapped == cp) out.append(s, i, len);
        else out += utf8Encode(mapped);
        i += len;
    }
    return out;
}

// Unicode whitespace: the White_Space property, the same 25 code
// points regex \s matches (SPEC section 13.4). trim() strips these,
// not just ASCII space/tab/newline — a no-break space or ideographic
// space at the edge of pasted text is whitespace too. Zero-width
// space (U+200B) is NOT White_Space and is kept.
inline bool isUnicodeWhitespace(uint32_t cp) {
    return (cp >= 0x09 && cp <= 0x0D) || cp == 0x20 || cp == 0x85 ||
           cp == 0xA0 || cp == 0x1680 ||
           (cp >= 0x2000 && cp <= 0x200A) || cp == 0x2028 ||
           cp == 0x2029 || cp == 0x202F || cp == 0x205F || cp == 0x3000;
}
inline std::string trimUnicodeWhitespace(const std::string& s) {
    size_t begin = s.size(), end = 0;
    for (size_t i = 0; i < s.size();) {
        uint32_t cp = 0;
        size_t len = 1;
        bool valid = utf8DecodeStrictAt(s, i, cp, len);
        if (!valid || !isUnicodeWhitespace(cp)) {
            if (begin == s.size()) begin = i;
            end = i + len;
        }
        i += len;
    }
    if (begin == s.size()) return std::string();
    return s.substr(begin, end - begin);
}


// Printing walks values with an explicit stack, not C++ recursion:
// a value nested 100000 deep (a <- [a] in a loop) used to segfault the
// interpreter when printed. Cycle markers ([...] / %{...}) are unchanged.
inline std::string valueToString(const Value& root, bool nested) {
    struct Item {
        bool isLit;
        std::string lit;
        Value val;
        static Item Lit(std::string t) { Item i; i.isLit = true; i.lit = std::move(t); return i; }
        static Item Val(const Value& v) { Item i; i.isLit = false; i.val = v; return i; }
    };
    struct Frame {
        std::vector<Item> items;
        size_t next = 0;
        const void* selfPtr = nullptr;
    };
    auto scalarText = [](const Value& v, bool nestedFlag, std::string& out) -> bool {
        switch (v.kind) {
            case Value::Kind::Nil:  out = "nil"; return true;
            case Value::Kind::Num:  out = numToString(v.n); return true;
            case Value::Kind::Bool: out = v.b ? "true" : "false"; return true;
            case Value::Kind::Str:  out = nestedFlag ? quoteString(v.s) : v.s; return true;
            case Value::Kind::Bytes: out = quoteBytes(v.s); return true;
            case Value::Kind::Range: {
                // Print the real bounds and step: (0 to 10 by 2) used to
                // print "<range 0 to 10>", hiding the step, and fractional
                // bounds were truncated to whole numbers.
                out = "<range " + numToString(v.rangeStart) +
                      (v.rangeIncl ? " through " : " to ") +
                      numToString(v.rangeEnd);
                double step = v.rangeStep == 0 ? 1.0 : v.rangeStep;
                if (step != 1.0) out += " by " + numToString(step);
                out += ">";
                return true;
            }
            case Value::Kind::Func:
                out = (v.func && !v.func->name.empty() && v.func->name != "<lambda>")
                          ? ("<fn " + v.func->name + ">") : "<fn>";
                return true;
            case Value::Kind::Native: out = "<native fn>"; return true;
            case Value::Kind::Flow: {
                out = "<flow " + v.flow->displayName();
                switch (v.flow->state) {
                    case FlowState::State::Done:   out += " done"; break;
                    case FlowState::State::Closed: out += " closed"; break;
                    case FlowState::State::Failed: out += " failed"; break;
                    default: break;
                }
                out += ">";
                return true;
            }
            case Value::Kind::Tensor: out = tensorToString(*v.tensor); return true;
            case Value::Kind::Big: out = bigToString(*v.big); return true;
            case Value::Kind::Dec: out = decToString(decOf(v)); return true;
            default: return false; // Arr / Map expand into frames
        }
    };
    std::string result;
    std::string rootScalar;
    if (scalarText(root, nested, rootScalar)) return rootScalar;

    std::unordered_set<const void*> seen;
    std::vector<Frame> stack;
    auto pushFrame = [&](const Value& v) {
        // Caller checked: v is Arr/Map and not already on the path.
        Frame f;
        f.selfPtr = (v.kind == Value::Kind::Arr)
                        ? static_cast<const void*>(v.arr.get())
                        : static_cast<const void*>(v.map.get());
        seen.insert(f.selfPtr);
        if (v.kind == Value::Kind::Arr) {
            f.items.push_back(Item::Lit("["));
            for (size_t i = 0; i < v.arr->size(); i++) {
                if (i) f.items.push_back(Item::Lit(", "));
                f.items.push_back(Item::Val((*v.arr)[i]));
            }
            f.items.push_back(Item::Lit("]"));
        } else {
            auto tit = v.map->find("__tag");
            auto eit = v.map->find("__enum");
            auto rit = v.map->find("__record");
            if (tit != v.map->end() && tit->second.kind == Value::Kind::Str &&
                v.map->count("__enum_token")) {
                f.items.push_back(Item::Lit(tit->second.s + "("));
                bool first = true;
                for (size_t i = 0;; i++) {
                    auto ait = v.map->find(std::to_string(i));
                    if (ait == v.map->end()) break;
                    if (!first) f.items.push_back(Item::Lit(", "));
                    first = false;
                    f.items.push_back(Item::Val(ait->second));
                }
                f.items.push_back(Item::Lit(")"));
            } else if (eit != v.map->end() && eit->second.kind == Value::Kind::Str) {
                f.items.push_back(Item::Lit("<enum " + eit->second.s + ">"));
            } else if (rit != v.map->end() && rit->second.kind == Value::Kind::Str &&
                       v.map->count("__record_token")) {
                f.items.push_back(Item::Lit(rit->second.s + "{"));
                bool first = true;
                for (const auto& kv : *v.map) {
                    if (kv.first == "__record" || kv.first == "__record_id" || kv.first == "__record_token") continue;
                    if (kv.second.kind == Value::Kind::Func || kv.second.kind == Value::Kind::Native) continue;
                    if (!first) f.items.push_back(Item::Lit(", "));
                    first = false;
                    f.items.push_back(Item::Lit(kv.first + ": "));
                    f.items.push_back(Item::Val(kv.second));
                }
                f.items.push_back(Item::Lit("}"));
            } else if (isSetMap(v)) {
                f.items.push_back(Item::Lit("#{"));
                bool first = true;
                for (const auto& kv : *v.map) {
                    if (kv.first == "__set") continue;
                    if (!first) f.items.push_back(Item::Lit(", "));
                    first = false;
                    f.items.push_back(Item::Val(kv.second));
                }
                f.items.push_back(Item::Lit("}"));
            } else if (v.map->count("__channel")) {
                f.items.push_back(Item::Lit("<channel>"));
            } else if (v.map->count("__sqlite")) {
                f.items.push_back(Item::Lit("<sqlite db>"));
            } else {
                f.items.push_back(Item::Lit("%{"));
                bool first = true;
                for (const auto& kv : *v.map) {
                    if (kv.first == "__module") continue;
                    if (!first) f.items.push_back(Item::Lit(", "));
                    first = false;
                    f.items.push_back(Item::Lit(quoteString(kv.first) + ": "));
                    f.items.push_back(Item::Val(kv.second));
                }
                f.items.push_back(Item::Lit("}"));
            }
        }
        stack.push_back(std::move(f));
    };

    pushFrame(root);
    while (!stack.empty()) {
        Frame& f = stack.back();
        if (f.next >= f.items.size()) {
            seen.erase(f.selfPtr);
            stack.pop_back();
            continue;
        }
        Item item = f.items[f.next++];
        if (item.isLit) { result += item.lit; continue; }
        std::string text;
        if (scalarText(item.val, true, text)) { result += text; continue; }
        const void* ptr = (item.val.kind == Value::Kind::Arr)
                              ? static_cast<const void*>(item.val.arr.get())
                              : static_cast<const void*>(item.val.map.get());
        if (seen.count(ptr)) {
            result += (item.val.kind == Value::Kind::Arr) ? "[...]" : "%{...}";
            continue;
        }
        pushFrame(item.val); // may reallocate stack; f not used after this
    }
    return result;
}
inline std::string Value::toString(bool nested) const {
    // Scalar fast path: string "+" calls toString on both sides, and
    // routing every call through the container walker below made
    // s <- s + "x" in a loop 2.5x slower.
    switch (kind) {
        case Kind::Nil:  return "nil";
        case Kind::Num:  return numToString(n);
        case Kind::Big:  return bigToString(*big);
        case Kind::Dec:  return decToString(decOf(*this));
        case Kind::Bool: return b ? "true" : "false";
        case Kind::Str:  return nested ? quoteString(s) : s;
        case Kind::Bytes: return quoteBytes(s);
        default:         return valueToString(*this, nested);
    }
}

// Equality walks with an explicit stack and remembers container pairs
// already being compared, so deeply nested values compare correctly
// (the old depth-200 guard silently answered false past 200 levels)
// and two separately built cyclic values with the same shape are equal.
inline bool valuesEqual(const Value& a0, const Value& b0) {
    std::vector<std::pair<Value, Value>> work;
    work.emplace_back(a0, b0);
    std::unordered_set<const void*> seenPairs; // hashed pair of container ptrs
    auto pairKey = [](const void* x, const void* y) {
        return reinterpret_cast<const void*>(
            reinterpret_cast<uintptr_t>(x) * 1000003u ^ reinterpret_cast<uintptr_t>(y));
    };
    while (!work.empty()) {
        auto [a, b] = work.back();
        work.pop_back();
        if (a.kind != b.kind) {
            DecVal da, db;
            if ((a.kind == Value::Kind::Dec || b.kind == Value::Kind::Dec) &&
                toDecimal(a, da) && toDecimal(b, db)) {
                if (decCmp(da, db) != 0) return false;
                continue;
            }
            // 5 == 5n: a whole number equals the same bigint exactly.
            if ((a.kind == Value::Kind::Big && b.kind == Value::Kind::Num) ||
                (a.kind == Value::Kind::Num && b.kind == Value::Kind::Big)) {
                const Value& bigV = a.kind == Value::Kind::Big ? a : b;
                const Value& numV = a.kind == Value::Kind::Num ? a : b;
                bool ok = false;
                BigInt nb = bigFromDouble(numV.n, ok);
                if (!ok || bigCmp(*bigV.big, nb) != 0) return false;
                continue;
            }
            return false;
        }
        switch (a.kind) {
            case Value::Kind::Nil:  break;
            case Value::Kind::Num:  if (a.n != b.n) return false; break;
            case Value::Kind::Str:  if (a.s != b.s) return false; break;
            case Value::Kind::Bytes: if (a.s != b.s) return false; break;
            case Value::Kind::Bool: if (a.b != b.b) return false; break;
            case Value::Kind::Arr: {
                if (a.arr == b.arr) break;
                if (a.arr->size() != b.arr->size()) return false;
                if (!seenPairs.insert(pairKey(a.arr.get(), b.arr.get())).second) break;
                for (size_t i = 0; i < a.arr->size(); i++)
                    work.emplace_back((*a.arr)[i], (*b.arr)[i]);
                break;
            }
            case Value::Kind::Map: {
                if (a.map == b.map) break;
                // Methods are fresh Function objects per record instance;
                // structural equality compares data, not method identity
                // (set membership already dedupes twins this way).
                auto dataCount = [](const Value& m) {
                    size_t n = 0;
                    for (const auto& kv : *m.map)
                        if (kv.second.kind != Value::Kind::Func &&
                            kv.second.kind != Value::Kind::Native) n++;
                    return n;
                };
                if (dataCount(a) != dataCount(b)) return false;
                // Sets compare by member identity keys. (No member
                // can contain nan — checkSetMember rejects it — so
                // key equality and == cannot disagree.)
                if (isSetMap(a) && isSetMap(b)) {
                    for (const auto& kv : *a.map)
                        if (!b.map->count(kv.first)) return false;
                    break;
                }
                if (!seenPairs.insert(pairKey(a.map.get(), b.map.get())).second) break;
                for (const auto& kv : *a.map) {
                    if (kv.second.kind == Value::Kind::Func ||
                        kv.second.kind == Value::Kind::Native) continue;
                    auto it = b.map->find(kv.first);
                    if (it == b.map->end()) return false;
                    if (it->second.kind == Value::Kind::Func ||
                        it->second.kind == Value::Kind::Native) return false;
                    work.emplace_back(kv.second, it->second);
                }
                break;
            }
            case Value::Kind::Range:
                if (!(a.rangeStart == b.rangeStart && a.rangeEnd == b.rangeEnd &&
                      a.rangeIncl == b.rangeIncl && a.rangeStep == b.rangeStep))
                    return false;
                break;
            case Value::Kind::Func:   if (a.func != b.func) return false; break;
            case Value::Kind::Flow:   if (a.flow != b.flow) return false; break;
            case Value::Kind::Native: if (a.native != b.native) return false; break;
            case Value::Kind::Big:
                if (bigCmp(*a.big, *b.big) != 0) return false;
                break;
            case Value::Kind::Dec:
                if (decCmp(decOf(a), decOf(b)) != 0) return false;
                break;
            case Value::Kind::Tensor:
                if (a.tensor->shape != b.tensor->shape) return false;
                if (a.tensor->data.size() != b.tensor->data.size()) return false;
                for (size_t i = 0; i < a.tensor->data.size(); i++)
                    if (a.tensor->data[i] != b.tensor->data[i]) return false;
                break;
        }
    }
    return true;
}

inline bool truthy(const Value& v) {
    switch (v.kind) {
        case Value::Kind::Nil:  return false;
        case Value::Kind::Bool: return v.b;
        case Value::Kind::Num:  return v.n != 0.0;
        case Value::Kind::Str:  return !v.s.empty();
        case Value::Kind::Bytes: return !v.s.empty();
        case Value::Kind::Arr:  return !v.arr->empty();
        case Value::Kind::Map:
            // A set's map always holds its __set marker, so an empty
            // set looked non-empty (truthy) while [], %{}, "" and 0
            // are falsy. Count members, not internal keys.
            if (isSetMap(v)) return v.map->size() > 1;
            return !v.map->empty();
        case Value::Kind::Tensor: return !v.tensor->data.empty();
        case Value::Kind::Big: return v.big->sign != 0;
        case Value::Kind::Dec: return v.big->sign != 0;
        default: return true;
    }
}

inline std::string typeName(const Value& v) {
    switch (v.kind) {
        case Value::Kind::Nil:  return "nil";
        case Value::Kind::Num:  return "num";
        case Value::Kind::Str:  return "str";
        case Value::Kind::Bytes: return "bytes";
        case Value::Kind::Bool: return "bool";
        case Value::Kind::Arr:  return "arr";
        case Value::Kind::Map:
            if (isSetMap(v)) return "set";
            if (v.map->count("__record")) {
                auto it = v.map->find("__record");
                if (it != v.map->end() && it->second.kind == Value::Kind::Str)
                    return it->second.s;
            }
            if (v.map->count("__tag")) {
                auto it = v.map->find("__tag");
                if (it != v.map->end() && it->second.kind == Value::Kind::Str)
                    return it->second.s;
            }
            return "map";
        case Value::Kind::Range: return "range";
        case Value::Kind::Func: return "fn";
        case Value::Kind::Native: return "fn";
        case Value::Kind::Tensor: return "tensor";
        case Value::Kind::Flow: return "flow";
        case Value::Kind::Big: return "bigint";
        case Value::Kind::Dec: return "decimal";
    }
    return "?";
}

// Does this value contain nan anywhere inside it? nan != nan, so a
// value containing nan is not equal to itself — and set membership
// is defined by equality (§7.4), so such a value can never honestly
// be a set member: #{nan} used to claim len 1 and set_has true
// while nan == nan was false. Sets reject it (like group_by and
// std/bag reject nan keys); testing membership of nan in an
// existing set simply answers false, like array membership.
// Iterative and cycle-aware, like == itself.
inline bool containsNan(const Value& root) {
    std::vector<Value> work{root};
    std::unordered_set<const void*> seen;
    while (!work.empty()) {
        Value v = work.back();
        work.pop_back();
        switch (v.kind) {
            case Value::Kind::Num:
                if (std::isnan(v.n)) return true;
                break;
            case Value::Kind::Range:
                if (std::isnan(v.rangeStart) || std::isnan(v.rangeEnd) ||
                    std::isnan(v.rangeStep)) return true;
                break;
            case Value::Kind::Tensor:
                for (double d : v.tensor->data)
                    if (std::isnan(d)) return true;
                break;
            case Value::Kind::Arr:
                if (!seen.insert(v.arr.get()).second) break;
                for (const auto& e : *v.arr) work.push_back(e);
                break;
            case Value::Kind::Map:
                if (!seen.insert(v.map.get()).second) break;
                for (const auto& kv : *v.map) work.push_back(kv.second);
                break;
            default: break;
        }
    }
    return false;
}
inline void checkSetMember(const Value& v, int line) {
    if (containsNan(v))
        throw RuntimeError(line,
            "nan cannot be a set member — nan is not equal to itself "
            "(nan != nan), so membership could never agree with ==. "
            "How to fix: keep nan in a list, or replace it with a "
            "marker value (nil, \"nan\") before building the set");
}

// Identity key for set membership / unique(): type-tagged so values that
// print the same but are different types stay different members
// (1 vs "1", nil vs "nil", true vs "true"). Nested strings are quoted.
inline std::string setKey(const Value& v, int depth = 0) {
    // Exact encoding: numbers by their bit pattern, not by their
    // 15-significant-digit printed form — 1.000000000000010 and
    // 1.000000000000011 print alike but are different numbers, and a
    // set must agree with == about whether they are the same member.
    if (depth > 100) return typeName(v) + "\x1f" + v.toString(true);
    switch (v.kind) {
        case Value::Kind::Nil: return "nil";
        case Value::Kind::Bool: return v.b ? "bool\x1f" "1" : "bool\x1f" "0";
        case Value::Kind::Num: {
            if (v.n == 0) return "num\x1f" "0"; // -0 == 0
            if (std::isnan(v.n)) return "num\x1fnan";
            uint64_t bits;
            std::memcpy(&bits, &v.n, sizeof(bits));
            // Order-preserving transform, so set iteration/printing
            // stays in numeric order like it did with printed keys.
            bits = (bits & 0x8000000000000000ULL) ? ~bits
                                                  : bits | 0x8000000000000000ULL;
            char buf[32];
            std::snprintf(buf, sizeof(buf), "num\x1f%016llx",
                          static_cast<unsigned long long>(bits));
            return buf;
        }
        case Value::Kind::Str: {
            // Alphabetical order (like the old printed keys), with the
            // separator bytes escaped so nested encodings stay exact.
            std::string out = "str\x1f";
            for (char c : v.s) {
                out += c;
                if (c == '\x1e' || c == '\x1f') out += c;
            }
            return out + "\x1e";
        }
        case Value::Kind::Bytes: {
            std::string out = "bytes\x1f";
            for (char c : v.s) {
                out += c;
                if (c == '\x1e' || c == '\x1f') out += c;
            }
            return out + "\x1e";
        }
        case Value::Kind::Big: {
            // 1n == 1, so they must be the same set member: a bigint
            // a double holds exactly uses the number key.
            double d = bigToDouble(*v.big);
            bool ok = false;
            if (std::isfinite(d) && bigCmp(*v.big, bigFromDouble(d, ok)) == 0 && ok) {
                Value asNum = Value::Num(d);
                return setKey(asNum, depth);
            }
            return "bigint\x1f" + bigToString(*v.big);
        }
        case Value::Kind::Dec: {
            // 2.5d == 2.5 and 0.1d == 0.1 (plain numbers convert by
            // their printed form), so a decimal that a plain number
            // equals exactly must use that number's key — otherwise
            // #{2.5, 2.5d} held two members that print and compare
            // the same, and 2.5 in #{2.5d} was false.
            {
                double dv = std::strtod(decToString(decOf(v)).c_str(), nullptr);
                DecVal asDec;
                if (std::isfinite(dv) && toDecimal(Value::Num(dv), asDec) &&
                    decCmp(asDec, decOf(v)) == 0)
                    return setKey(Value::Num(dv), depth);
            }
            DecVal d = decOf(v);
            if (d.coeff.sign == 0) return setKey(Value::Num(0), depth);
            while (d.scale > 0 && d.coeff.sign != 0) {
                BigInt q, r; BigInt ten; ten.sign = 1; ten.mag = {10};
                BigInt m = d.coeff; int sg = m.sign; m.sign = 1;
                bigDivModMag(m, ten, q, r);
                if (r.sign != 0) break;
                q.sign = q.mag.empty() ? 0 : sg;
                d.coeff = q; d.scale--;
            }
            if (d.scale == 0) return setKey(Value::Big(d.coeff), depth);
            return "decimal\x1f" + decToString(d);
        }
        case Value::Kind::Arr: {
            std::string out = "arr\x1f[";
            for (const auto& e : *v.arr) { out += setKey(e, depth + 1); out += "\x1e"; }
            return out + "]";
        }
        case Value::Kind::Map: {
            std::string out = typeName(v) + "\x1f{";
            for (const auto& kv : *v.map) {
                out += kv.first;
                out += "\x1f";
                out += setKey(kv.second, depth + 1);
                out += "\x1e";
            }
            return out + "}";
        }
        case Value::Kind::Range:
            return "range\x1f" + setKey(Value::Num(v.rangeStart), depth + 1) +
                   setKey(Value::Num(v.rangeEnd), depth + 1) +
                   setKey(Value::Num(v.rangeStep), depth + 1) +
                   (v.rangeIncl ? "i" : "x");
        case Value::Kind::Func:
        case Value::Kind::Native:
            return typeName(v) + "\x1f" + v.toString(true);
        case Value::Kind::Flow: {
            char buf[40];
            std::snprintf(buf, sizeof(buf), "flow\x1f%p",
                          static_cast<const void*>(v.flow.get()));
            return buf;
        }
        case Value::Kind::Tensor: {
            std::string out = "tensor\x1f" + tensorShapeText(v.tensor->shape) + "\x1f";
            for (double d : v.tensor->data) {
                if (d == 0) { out += "0\x1e"; continue; }
                uint64_t bits; std::memcpy(&bits, &d, sizeof(bits));
                char buf[24];
                std::snprintf(buf, sizeof(buf), "%016llx\x1e",
                              static_cast<unsigned long long>(bits));
                out += buf;
            }
            return out;
        }
    }
    return typeName(v);
}

// A set holds a snapshot of each member, taken when the member goes
// in, and hands out a fresh copy when a member comes out (repeat,
// comprehension, keys/values, spread). Membership is by contents, so
// the stored value must never change behind its key: before this,
// xs <- [1, 2]; s := #{xs}; push(xs, 3); printed #{[1, 2, 3]} while
// [1, 2, 3] in s was false and [1, 2] in s was true. Defined after
// makeTensor below; iterative and cycle-aware like printing/==.
Value snapshotValue(const Value& v);

// How many values a range yields. Iteration is count-based
// (start + k*step) everywhere, so spread / repeat / len always agree
// and a step smaller than the float spacing at huge magnitudes
// (1e18 through 1e18) terminates instead of looping forever.
inline double rangeCount(double s, double e, double st, bool incl) {
    if (st == 0) st = 1.0;
    double span = st > 0 ? (e - s) / st : (s - e) / (-st);
    if (!(span > 0)) return (incl && s == e) ? 1 : 0;
    // Relative epsilon: an absolute 1e-12 vanishes below the float
    // spacing at large magnitudes (repeat 100000 times ran 100001).
    if (incl) return std::floor(span + 1e-9) + 1;
    return std::ceil(span - 1e-9);
}

inline bool matchesSimpleType(const Value& v, const std::string& type,
                              const EnvPtr& env, Interpreter& I) {
    if (type.empty() || type == "any") return true;
    bool ok = false;
    if      (type == "num")  ok = v.kind == Value::Kind::Num;
    else if (type == "str")  ok = v.kind == Value::Kind::Str;
    else if (type == "bytes") ok = v.kind == Value::Kind::Bytes;
    else if (type == "bool") ok = v.kind == Value::Kind::Bool;
    else if (type == "arr" || type == "array")  ok = v.kind == Value::Kind::Arr;
    else if (type == "map")  ok = v.kind == Value::Kind::Map && !isSetMap(v);
    else if (type == "set")  ok = v.kind == Value::Kind::Map && isSetMap(v);
    else if (type == "range") ok = v.kind == Value::Kind::Range;
    else if (type == "fn" || type == "function")   ok = v.kind == Value::Kind::Func || v.kind == Value::Kind::Native;
    else if (type == "nil")  ok = v.kind == Value::Kind::Nil;
    else if (type == "bigint") ok = v.kind == Value::Kind::Big;
    else if (type == "decimal") ok = v.kind == Value::Kind::Dec;
    else if (type == "tensor") ok = v.kind == Value::Kind::Tensor;
    else if (type == "flow") ok = v.kind == Value::Kind::Flow;
    else {
        // Record / trait / enum annotations accept exactly what `is`
        // accepts: scoped declaration identity, trait impls, payload
        // and unit variants.
        ok = (typeName(v) == type);
        if (!ok && env) {
            if (auto td = env->findTrait(type)) {
                if (v.kind == Value::Kind::Map) {
                    auto tok = v.map->find("__record_token");
                    auto implIt = I.traitImpls.find(td->id);
                    ok = tok != v.map->end() && tok->second.kind == Value::Kind::Str &&
                         I.recordByToken.count(tok->second.s) &&
                         implIt != I.traitImpls.end() && implIt->second.count(tok->second.s);
                    if (ok) for (const auto& sig : td->methods) {
                        auto mit = v.map->find(sig.name);
                        if (mit == v.map->end() ||
                            (mit->second.kind != Value::Kind::Func &&
                             mit->second.kind != Value::Kind::Native)) { ok = false; break; }
                    }
                }
            } else if (auto rt = env->findRecord(type)) {
                if (v.kind == Value::Kind::Map) {
                    auto tok = v.map->find("__record_token");
                    ok = tok != v.map->end() && tok->second.kind == Value::Kind::Str &&
                         tok->second.s == rt->token;
                }
            } else {
                std::string base = type.substr(0, type.find('.'));
                if (v.kind == Value::Kind::Map) {
                    auto tit = v.map->find("__tag");
                    if (tit != v.map->end() && tit->second.kind == Value::Kind::Str) {
                        const std::string& tag = tit->second.s;
                        ok = tag == type ||
                             (tag.size() > type.size() && tag.compare(0, type.size(), type) == 0 &&
                              tag[type.size()] == '.');
                        auto ed = env->findEnum(base);
                        if (ok && ed) {
                            auto tok = v.map->find("__enum_token");
                            ok = tok != v.map->end() && tok->second.kind == Value::Kind::Str &&
                                 tok->second.s == ed->token;
                        }
                    }
                } else if (v.kind == Value::Kind::Str) {
                    Value* enumVal = env->lookup(base);
                    if (enumVal && enumVal->kind == Value::Kind::Map &&
                        enumVal->map->count("__enum")) {
                        if (v.s == type && type.find('.') != std::string::npos)
                            ok = enumVal->map->count(type.substr(base.size() + 1)) > 0;
                        else if (v.s.size() > type.size() &&
                                 v.s.compare(0, type.size(), type) == 0 && v.s[type.size()] == '.')
                            ok = enumVal->map->count(v.s.substr(type.size() + 1)) > 0;
                    }
                }
            }
        }
    }

    return ok;
}

// Richer annotations: arr<num>, map<str, num>, set<str>, num? (num or
// nil), num | str (either), and any nesting of those —
// map<str, arr<num?>>, arr<num | str>, arr<arr<num>>. The parser stores
// every annotation as one canonical string (see Parser::parseTypeName);
// this is the matching half. Annotations are checked at binding, call,
// return, and record construction/assignment — the same moments plain
// annotations always were — and the check is deep: every element, map
// value, and set member must fit, or the error names the exact spot.
struct TypeNode {
    enum class Kind { Name, Optional, Union, Generic } kind = Kind::Name;
    std::string name;                 // Name / Generic base ("arr", "Point")
    std::vector<TypeNode> args;       // Optional: 1, Union: 2+, Generic: 1-2
    std::string text;                 // canonical spelling, for errors
};

struct TypeTextParser {
    std::string s;
    size_t pos = 0;
    int line = 1;
    int depth = 0;
    [[noreturn]] void bad(const std::string& why) {
        throw RuntimeError(line, "bad type annotation '" + s + "': " + why +
            " — examples: arr<num>, map<str, num>, num?, num | str");
    }
    void skip() { while (pos < s.size() && s[pos] == ' ') pos++; }
    bool eat(char c) { skip(); if (pos < s.size() && s[pos] == c) { pos++; return true; } return false; }
    std::string ident() {
        skip();
        size_t begin = pos;
        while (pos < s.size() && (std::isalnum((unsigned char)s[pos]) || s[pos] == '_')) pos++;
        if (pos == begin) bad("expected a type name");
        return s.substr(begin, pos - begin);
    }
    TypeNode parseUnion() {
        TypeNode first = parsePostfix();
        skip();
        if (pos >= s.size() || s[pos] != '|') return first;
        TypeNode u;
        u.kind = TypeNode::Kind::Union;
        u.args.push_back(std::move(first));
        while (eat('|')) u.args.push_back(parsePostfix());
        for (size_t i = 0; i < u.args.size(); i++) {
            if (i) u.text += " | ";
            u.text += u.args[i].text;
        }
        return u;
    }
    TypeNode parsePostfix() {
        TypeNode n = parsePrimary();
        if (eat('?')) {
            TypeNode o;
            o.kind = TypeNode::Kind::Optional;
            o.text = n.text + "?";
            o.args.push_back(std::move(n));
            return o;
        }
        return n;
    }
    TypeNode parsePrimary() {
        if (++depth > 64) bad("nested too deeply");
        TypeNode n;
        n.name = ident();
        n.text = n.name;
        if (eat('.')) { // qualified enum variant: Shape.Circle
            std::string member = ident();
            n.name += "." + member;
            n.text = n.name;
        }
        if (eat('<')) {
            if (n.name != "arr" && n.name != "array" && n.name != "map" && n.name != "set")
                bad("only arr, map and set take <...> after the name, not '" + n.name + "'");
            n.kind = TypeNode::Kind::Generic;
            n.args.push_back(parseUnion());
            while (eat(',')) n.args.push_back(parseUnion());
            if (!eat('>')) bad("expected '>' to close the <...> part");
            size_t want = n.name == "map" ? 2 : 1;
            if (n.args.size() != want)
                bad(n.name == "map"
                    ? "map takes two types, key and value — write map<str, num>"
                    : "'" + n.name + "' takes one type inside <...> — write " + n.name + "<num>");
            if (n.name == "map" &&
                !(n.args[0].kind == TypeNode::Kind::Name &&
                  (n.args[0].name == "str" || n.args[0].name == "any")))
                bad("map keys are always str in Vela — write map<str, " + n.args[1].text + ">");
            n.text = n.name + "<";
            for (size_t i = 0; i < n.args.size(); i++) {
                if (i) n.text += ", ";
                n.text += n.args[i].text;
            }
            n.text += ">";
        }
        depth--;
        return n;
    }
    TypeNode parse() {
        TypeNode n = parseUnion();
        skip();
        if (pos != s.size()) bad("unexpected '" + s.substr(pos) + "' after the type");
        return n;
    }
};

// On a mismatch, `detail` says where: "element 1: expected num, got
// str", "key \"age\": expected num, got str", or a plain expected/got.
inline bool matchesTypeNode(const Value& v, const TypeNode& n,
                            const EnvPtr& env, Interpreter& I,
                            std::string& detail) {
    switch (n.kind) {
        case TypeNode::Kind::Name:
            if (matchesSimpleType(v, n.name, env, I)) return true;
            detail = "expected " + n.text + ", got " + typeName(v);
            return false;
        case TypeNode::Kind::Optional: {
            if (v.kind == Value::Kind::Nil) return true;
            if (matchesTypeNode(v, n.args[0], env, I, detail)) return true;
            // Keep the deep spot for arr<num>?; for num? the plain
            // expected/got already says everything.
            if (n.args[0].kind == TypeNode::Kind::Name)
                detail = "expected " + n.text + ", got " + typeName(v);
            return false;
        }
        case TypeNode::Kind::Union: {
            for (const auto& a : n.args) {
                std::string inner;
                if (matchesTypeNode(v, a, env, I, inner)) return true;
            }
            detail = "expected " + n.text + ", got " + typeName(v);
            return false;
        }
        case TypeNode::Kind::Generic: {
            auto locate = [&](const std::string& where, const std::string& inner) {
                detail = where + (inner.rfind("expected ", 0) == 0 ? ": " : ", ") + inner;
            };
            if (n.name == "arr" || n.name == "array") {
                if (v.kind != Value::Kind::Arr) {
                    detail = "expected " + n.text + ", got " + typeName(v);
                    return false;
                }
                for (size_t i = 0; i < v.arr->size(); i++) {
                    std::string inner;
                    if (!matchesTypeNode((*v.arr)[i], n.args[0], env, I, inner)) {
                        locate("element " + std::to_string(i), inner);
                        return false;
                    }
                }
                return true;
            }
            if (n.name == "set") {
                if (!isSetMap(v)) {
                    detail = "expected " + n.text + ", got " + typeName(v);
                    return false;
                }
                for (const auto& kv : *v.map) {
                    if (kv.first == "__set") continue;
                    std::string inner;
                    if (!matchesTypeNode(kv.second, n.args[0], env, I, inner)) {
                        locate("member " + kv.second.toString(true), inner);
                        return false;
                    }
                }
                return true;
            }
            // map<str, V>: a plain map only — a record, enum payload,
            // set, or module namespace is not a map of values, however
            // its insides are stored.
            bool plainMap = v.kind == Value::Kind::Map && !isSetMap(v) &&
                !v.map->count("__record") && !v.map->count("__tag") &&
                !v.map->count("__enum") && !v.map->count("__module");
            if (!plainMap) {
                detail = "expected " + n.text + ", got " + typeName(v);
                return false;
            }
            for (const auto& kv : *v.map) {
                std::string inner;
                if (!matchesTypeNode(kv.second, n.args[1], env, I, inner)) {
                    locate("key " + quoteString(kv.first), inner);
                    return false;
                }
            }
            return true;
        }
    }
    return false;
}

// Annotation guards (S9): `xs: arr<num> := [1]; push(xs, "s")` used
// to violate the annotation silently, because the check only ran at
// binding. The guard now travels with the collection itself: when a
// rich annotation is checked at binding/parameter/return/field, the
// element/value/member type is remembered against that exact array/
// map/set (weakly — a dead collection's guard expires with it, and
// a reused address is recognised by the weak pointer), and the
// mutating operations (push, index/field assignment, slice
// assignment, set_add) refuse a value that would break it, through
// any alias. Rebinding the name to a new collection is a new
// binding and is checked there if it carries an annotation.
struct AnnotationGuard {
    std::weak_ptr<void> weak;
    std::string containerType;
    std::string elemType;
    std::weak_ptr<Env> env;
};
inline std::unordered_map<const void*, std::vector<AnnotationGuard>>&
annotationGuards() {
    static std::unordered_map<const void*, std::vector<AnnotationGuard>> g;
    return g;
}
inline std::mutex& annotationGuardMutex() {
    static std::mutex m;
    return m;
}
inline void registerAnnotationGuard(const Value& v, const TypeNode& n,
                                    const EnvPtr& env, Interpreter& I) {
    switch (n.kind) {
        case TypeNode::Kind::Optional:
            if (!v.isNil()) registerAnnotationGuard(v, n.args[0], env, I);
            return;
        case TypeNode::Kind::Union: {
            // Only guard when exactly one branch fits; an empty
            // arr<num> | arr<str> must not be pinned to one side.
            const TypeNode* only = nullptr;
            int fits = 0;
            for (const auto& a : n.args) {
                std::string d;
                if (matchesTypeNode(v, a, env, I, d)) { fits++; only = &a; }
            }
            if (fits == 1 && only) registerAnnotationGuard(v, *only, env, I);
            return;
        }
        case TypeNode::Kind::Generic: {
            const void* ptr = nullptr;
            std::weak_ptr<void> weak;
            const TypeNode* elem = nullptr;
            if ((n.name == "arr" || n.name == "array") &&
                v.kind == Value::Kind::Arr) {
                ptr = v.arr.get(); weak = v.arr; elem = &n.args[0];
                for (const auto& e : *v.arr)
                    registerAnnotationGuard(e, *elem, env, I);
            } else if (n.name == "map" && v.kind == Value::Kind::Map) {
                ptr = v.map.get(); weak = v.map; elem = &n.args[1];
                for (const auto& kv : *v.map)
                    registerAnnotationGuard(kv.second, *elem, env, I);
            } else if (n.name == "set" && isSetMap(v)) {
                ptr = v.map.get(); weak = v.map; elem = &n.args[0];
                for (const auto& kv : *v.map)
                    if (kv.first != "__set")
                        registerAnnotationGuard(kv.second, *elem, env, I);
            }
            if (!ptr || !elem || elem->text == "any") return;
            std::lock_guard<std::mutex> lk(annotationGuardMutex());
            auto& vec = annotationGuards()[ptr];
            vec.erase(std::remove_if(vec.begin(), vec.end(),
                        [](const AnnotationGuard& g) { return g.weak.expired(); }),
                      vec.end());
            for (const auto& g : vec)
                if (g.containerType == n.text && g.elemType == elem->text)
                    return; // already guarded (annotated parameter, say)
            vec.push_back(AnnotationGuard{weak, n.text, elem->text,
                                          std::weak_ptr<Env>(env)});
            return;
        }
        case TypeNode::Kind::Name:
            return;
    }
}
// Refuse a mutation that would break a remembered annotation.
inline void checkAnnotationMutation(const Value& container,
                                    const Value& elem, int line,
                                    const char* what) {
    const void* ptr = container.kind == Value::Kind::Arr
        ? (const void*)container.arr.get()
        : container.kind == Value::Kind::Map
            ? (const void*)container.map.get() : nullptr;
    if (!ptr || !g_activeInterp) return;
    std::vector<AnnotationGuard> guards;
    {
        std::lock_guard<std::mutex> lk(annotationGuardMutex());
        auto it = annotationGuards().find(ptr);
        if (it == annotationGuards().end()) return;
        for (const auto& g : it->second)
            if (!g.weak.expired() && g.weak.lock().get() == ptr)
                guards.push_back(g);
    }
    for (const auto& g : guards) {
        TypeTextParser parser{g.elemType, 0, line, 0};
        TypeNode node = parser.parse();
        std::string detail;
        EnvPtr env = g.env.lock();
        if (!matchesTypeNode(elem, node, env, *g_activeInterp, detail))
            throw RuntimeError(line, std::string(what) +
                " would break this collection's annotation " +
                g.containerType + ": expected " + g.elemType +
                ", got " + typeName(elem) +
                " — the annotation is a promise about every element, "
                "not only the ones present when it was written");
    }
}

inline void checkType(const Value& v, const std::string& type, int line,
                      const EnvPtr& env, Interpreter& I, bool isReturn = false) {
    if (type.empty() || type == "any") return;
    bool rich = type.find_first_of("<>?|") != std::string::npos;
    if (!rich) {
        if (matchesSimpleType(v, type, env, I)) return;
        throw RuntimeError(line, std::string(isReturn ? "return" : "binding") +
                                    " type mismatch: expected " + type +
                                    ", got " + typeName(v));
    }
    TypeTextParser parser{type, 0, line, 0};
    TypeNode node = parser.parse();
    std::string detail;
    if (matchesTypeNode(v, node, env, I, detail)) {
        registerAnnotationGuard(v, node, env, I);
        return;
    }
    std::string msg = std::string(isReturn ? "return" : "binding") +
                      " type mismatch: expected " + node.text +
                      ", got " + typeName(v);
    if (!detail.empty() && detail != "expected " + node.text + ", got " + typeName(v))
        msg += " (" + detail + ")";
    throw RuntimeError(line, msg);
}

// Truncating whole value (slice bounds/steps truncate fractions for
// nums today; exact kinds follow the same rule, checked exactly).
inline bool numericTruncClamped(const Value& v, long long& out) {
    if (v.kind == Value::Kind::Dec) {
        DecVal d = decOf(v);
        if (d.scale == 0) return numericWholeClamped(v, out);
        BigInt q, r;
        BigInt mag = d.coeff; int sg = mag.sign; mag.sign = mag.sign ? 1 : 0;
        bigDivModMag(mag, bigPow10(d.scale), q, r);
        q.sign = q.mag.empty() ? 0 : sg;
        return numericWholeClamped(Value::Big(q), out);
    }
    if (v.kind == Value::Kind::Num) {
        if (!std::isfinite(v.n)) return false;
        const long long LIM = 4000000000000000000LL;
        out = v.n > (double)LIM ? LIM : v.n < -(double)LIM ? -LIM
                                                           : (long long)v.n;
        return true;
    }
    return numericWholeClamped(v, out);
}

// Index from any numeric kind: xs[1n] and xs[1.0d] mean xs[1]; a
// fractional decimal/bigint index errors exactly like a fractional num.
inline long long indexValue(const Value& idx, int line, const std::string& what) {
    if (!isNumeric(idx))
        throw RuntimeError(line, what + " index must be a number");
    long long i = 0;
    if (!numericWholeClamped(idx, i)) {
        if (idx.kind == Value::Kind::Num && !std::isfinite(idx.n))
            throw RuntimeError(line, "index must be a finite number");
        throw RuntimeError(line, "index must be a whole number");
    }
    return i;
}

// Bitwise operands must be whole numbers in 64-bit range. Casting a
// fraction (5.5 & 3) or a huge/infinite double straight to long long
// silently truncated or was undefined behaviour.
inline long long toBitwiseInt(double d, int line, const std::string& op) {
    if (!std::isfinite(d) || d != std::floor(d))
        throw TypeMismatchError(line, "operator '" + op + "' needs whole numbers (got " +
                                     numToString(d) + ") — round it first with floor(...), ceil(...) or round(...)");
    if (d < -9223372036854775808.0 || d >= 9223372036854775808.0)
        throw TypeMismatchError(line, "operator '" + op + "' operand is too large for 64-bit bitwise math");
    return static_cast<long long>(d);
}

