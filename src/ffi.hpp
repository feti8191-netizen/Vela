// ---------------------------------------------------------------------------
// FFI: borrow "m" as M { sqrt(x: num): num; }
//
// The signature is the whole contract. Vela has no pointer value, so
// nothing here can name, store, or do arithmetic on an address:
//   num   -> C double
//   int   -> C signed 64-bit integer (int64_t / long / size_t on
//            64-bit platforms; NOT C int, which is 32-bit)
//   str   -> const char* in (NUL-terminated copy), char* out copied
//            up to its NUL; the C side keeps ownership, Vela never frees
//   bytes -> const unsigned char* in (buffer plus a trailing NUL, so
//            C string functions also work; pass len(data) as an int
//            parameter when the C function needs the length),
//            unsigned char* out copied up to its NUL
//   void  -> return only, answers nil
//   int32 -> C int (32-bit), for signatures like div/qsort compare
//   arr<int|int32|num> -> C array copied in and back out (qsort)
//   shape { quot: int32, rem: int32 } -> C struct by value (<=16
//            bytes), as a Vela map; div/ldiv are the proof cases
//   fn(*int, *int): int32 -> callback: C calls your Vela function
//            during the borrowed call (*int = address in C, value
//            in Vela); stored/later callbacks are not supported
// At most 8 parameters (8 register slots). No variadic functions
// or out-parameters beyond arr<...> copy-back.
//
// Calling uses an exact-prototype cast generated per argument shape
// (double vs 64-bit word per position), so the platform C calling
// convention is honoured by the C++ compiler itself — no libffi
// dependency. A wrong signature is still the caller's fault, exactly
// as in C: borrow is explicit trust in a native library, so only
// borrow libraries and signatures you have checked.
// ---------------------------------------------------------------------------
namespace vela_ffi {
struct Arg {
    bool isDouble = false;
    double d = 0;
    uint64_t u = 0;
};
template <int Depth, typename R, typename... A>
R callRec(void* fn, const std::vector<Arg>& args, size_t i, A... acc) {
    if constexpr (Depth == 0) {
        auto f = reinterpret_cast<R (*)(A...)>(fn);
        if constexpr (std::is_void<R>::value) { f(acc...); return; }
        else return f(acc...);
    } else {
        if (i >= args.size()) {
            auto f = reinterpret_cast<R (*)(A...)>(fn);
            if constexpr (std::is_void<R>::value) { f(acc...); return; }
            else return f(acc...);
        }
        if (args[i].isDouble)
            return callRec<Depth - 1, R, A..., double>(fn, args, i + 1, acc..., args[i].d);
        return callRec<Depth - 1, R, A..., uint64_t>(fn, args, i + 1, acc..., args[i].u);
    }
}
inline std::vector<std::string> libraryCandidates(const std::string& name) {
    std::vector<std::string> out;
    auto add = [&](const std::string& c) {
        if (std::find(out.begin(), out.end(), c) == out.end()) out.push_back(c);
    };
    bool looksLikePath = name.find('/') != std::string::npos ||
                         name.find(".so") != std::string::npos ||
                         name.find(".dylib") != std::string::npos ||
                         name.find(".dll") != std::string::npos;
    if (looksLikePath) { add(name); return out; }
    // "m" -> libm.so / libm.so.6 / libm.dylib; a name already carrying
    // the lib prefix ("libm") is tried as written too.
    std::string base = name.rfind("lib", 0) == 0 ? name : "lib" + name;
#if defined(__APPLE__)
    add(base + ".dylib");
    add("/usr/lib/" + base + ".dylib");
    add(base + ".so");
#else
    add(base + ".so");
    add(base + ".so.6");
    add(base + ".so.1");
    add(base + ".so.0");
    add(name + ".so");
#endif
    add(name);
    return out;
}

// ---- shapes (C structs by value) and callbacks ---------------------
// A shape is a small C struct: fields num/int/int32 only, at most
// 16 bytes, handed over as a Vela map. It travels in one or two
// register slots exactly as the platform C ABI classifies it
// (integer eightbytes in general registers, a lone double eightbyte
// in a vector register). Mixed integer/double shapes rely on the
// x86-64 classification; elsewhere they are refused by name rather
// than passed wrong.
// A callback is a Vela function the C side calls DURING the
// borrowed call, on the same thread. fn(*int, *int): int32 is
// qsort's compare: C passes addresses, your function receives the
// int values. The trampoline context is cleared when the borrowed
// call returns, so a callback C stored for later (atexit-style)
// becomes a harmless no-op answering 0 instead of a dangling call
// into freed state — stored callbacks are not supported. An error
// thrown inside a callback cannot unwind through C: it is latched,
// further callback invocations answer 0 without running Vela code,
// and the error is rethrown in Vela when the borrowed call returns.
struct ShapeField { std::string name, type; int offset = 0, size = 0; };
struct Shape {
    std::vector<ShapeField> fields;
    int size = 0;
    int slots = 1;
    bool slotDouble[2] = {false, false};
};
struct CallbackSig {
    std::vector<std::string> params; // "*int", "int", "str", ...
    std::string ret = "void";
};
struct Type {
    std::string kind; // num int int32 str bytes void arr shape fn
    std::string elem; // arr element type
    Shape shape;
    CallbackSig cb;
    std::string text; // encoded form from the parser
};
inline int scalarSize(const std::string& t) { return t == "int32" ? 4 : 8; }
inline Shape layoutShape(std::vector<ShapeField> fields, int line,
                         const std::string& text) {
    Shape sh;
    int offset = 0, align = 1;
    for (auto& f : fields) {
        f.size = scalarSize(f.type);
        int a = f.size;
        align = std::max(align, a);
        offset = (offset + a - 1) / a * a;
        f.offset = offset;
        offset += f.size;
    }
    sh.size = (offset + align - 1) / align * align;
    if (sh.size > 16)
        throw RuntimeError(line, "borrow shape " + text + " is " +
            std::to_string(sh.size) + " bytes — Vela borrow supports "
            "shapes up to 16 bytes by value (two register slots); "
            "pass the fields as separate parameters, or wrap the C "
            "function in a smaller helper library function");
    sh.fields = std::move(fields);
    sh.slots = sh.size > 8 ? 2 : 1;
    for (int slot = 0; slot < sh.slots; slot++) {
        // A slot is a double slot only when it holds exactly one
        // num field and nothing else.
        int inSlot = 0;
        bool loneNum = false;
        for (const auto& f : sh.fields)
            if (f.offset / 8 == slot) {
                inSlot++;
                loneNum = f.type == "num" && f.offset == slot * 8;
            }
        sh.slotDouble[slot] = inSlot == 1 && loneNum;
    }
#if !defined(__x86_64__)
    if (sh.slots == 2 && sh.slotDouble[0] != sh.slotDouble[1])
        throw RuntimeError(line, "borrow shape " + text +
            " mixes integer and num slots — on this platform that "
            "struct layout is not supported by borrow yet (x86-64 "
            "only); use all-integer or all-num fields, or separate "
            "parameters");
#endif
    return sh;
}
inline Type parseType(const std::string& text, int line) {
    Type t;
    t.text = text;
    if (text.rfind("arr<", 0) == 0) {
        t.kind = "arr";
        t.elem = text.substr(4, text.size() - 5);
        return t;
    }
    if (text.rfind("shape{", 0) == 0) {
        t.kind = "shape";
        std::vector<ShapeField> fields;
        std::string body = text.substr(6, text.size() - 7);
        size_t at = 0;
        while (at < body.size()) {
            size_t comma = body.find(',', at);
            std::string part = body.substr(at, comma == std::string::npos
                                               ? std::string::npos : comma - at);
            size_t colon = part.find(':');
            ShapeField f;
            f.name = part.substr(0, colon);
            f.type = part.substr(colon + 1);
            fields.push_back(f);
            if (comma == std::string::npos) break;
            at = comma + 1;
        }
        t.shape = layoutShape(std::move(fields), line, text);
        return t;
    }
    if (text.rfind("fn(", 0) == 0) {
        t.kind = "fn";
        size_t close = text.find("):");
        std::string params = text.substr(3, close - 3);
        t.cb.ret = text.substr(close + 2);
        size_t at = 0;
        while (!params.empty() && at < params.size()) {
            size_t comma = params.find(',', at);
            t.cb.params.push_back(params.substr(at,
                comma == std::string::npos ? std::string::npos : comma - at));
            if (comma == std::string::npos) break;
            at = comma + 1;
        }
        return t;
    }
    t.kind = text;
    return t;
}
inline std::string prettyType(const std::string& text) {
    Type t;
    try { t = parseType(text, 0); } catch (...) { return text; }
    if (t.kind == "shape") {
        std::string out = "shape { ";
        for (size_t i = 0; i < t.shape.fields.size(); i++) {
            if (i) out += ", ";
            out += t.shape.fields[i].name + ": " + t.shape.fields[i].type;
        }
        return out + " }";
    }
    if (t.kind == "fn") {
        std::string out = "fn(";
        for (size_t i = 0; i < t.cb.params.size(); i++) {
            if (i) out += ", ";
            out += t.cb.params[i];
        }
        return out + "): " + t.cb.ret;
    }
    return text;
}
inline int slotCount(const Type& t) {
    return t.kind == "shape" ? t.shape.slots : 1;
}
// Whole-number conversion with an exact range check, shared by
// int/int32 parameters, arr elements and shape fields. `what`
// names the spot for the error message.
inline int64_t wholeValue(const Value& v, const std::string& type,
                          const std::string& what, int line) {
    int64_t lo = type == "int32" ? -2147483648LL
                                 : (-9223372036854775807LL - 1);
    int64_t hi = type == "int32" ? 2147483647LL : 9223372036854775807LL;
    std::string cName = type == "int32" ? "C int" : "C 64-bit integer";
    if (v.kind == Value::Kind::Big) {
        const BigInt& big = *v.big;
        uint64_t mag = 0;
        bool fits = big.mag.size() <= 2;
        if (fits) {
            mag = big.mag.empty() ? 0 : big.mag[0];
            if (big.mag.size() == 2) mag |= (uint64_t)big.mag[1] << 32;
            uint64_t lim = type == "int32"
                ? (big.sign < 0 ? 2147483648ULL : 2147483647ULL)
                : (big.sign < 0 ? 9223372036854775808ULL
                                : 9223372036854775807ULL);
            fits = mag <= lim;
        }
        if (!fits)
            throw RuntimeError(line, what + " is " + type + " (" + cName +
                ") but " + v.toString(false) + " is outside its range " +
                std::to_string(lo) + ".." + std::to_string(hi));
        if (big.sign < 0)
            return mag == (uint64_t)9223372036854775808ULL
                       ? lo : -(int64_t)mag;
        return (int64_t)mag;
    }
    long long iv = 0;
    if (!isNumeric(v) || !numericWholeClamped(v, iv) ||
        (v.kind == Value::Kind::Num && std::fabs(v.n) > 9223372036854775807.0))
        throw RuntimeError(line, what + " is " + type + " (" + cName +
            "), got " + v.toString(false) + " — pass a whole number");
    if (iv < lo || iv > hi)
        throw RuntimeError(line, what + " is " + type + " (" + cName +
            ") but " + v.toString(false) + " is outside its range " +
            std::to_string(lo) + ".." + std::to_string(hi));
    return iv;
}
inline Value int64Value(int64_t iv) {
    if (iv > 9007199254740992LL || iv < -9007199254740992LL) {
        bool ok = false;
        BigInt big = bigFromString(std::to_string(iv), ok);
        if (ok) return Value::Big(big);
    }
    return Value::Num((double)iv);
}
// Pack a Vela map into shape slots; `what` names the parameter.
inline void packShape(const Value& v, const Shape& sh,
                      const std::string& what, int line,
                      uint64_t slots[2]) {
    slots[0] = slots[1] = 0;
    if (v.kind != Value::Kind::Map || isSetMap(v) ||
        v.map->count("__record") || v.map->count("__module"))
        throw RuntimeError(line, what + " is a shape — pass a map like %{" +
            (sh.fields.empty() ? std::string()
                               : sh.fields[0].name + ": ...") +
            "}, got " + typeName(v));
    for (const auto& kv : *v.map) {
        bool known = false;
        for (const auto& f : sh.fields) if (f.name == kv.first) known = true;
        if (!known)
            throw RuntimeError(line, what + " shape has no field '" +
                kv.first + "' — its fields are " +
                [&] { std::string o;
                      for (size_t i = 0; i < sh.fields.size(); i++) {
                          if (i) o += ", ";
                          o += sh.fields[i].name;
                      } return o; }());
    }
    for (const auto& f : sh.fields) {
        auto it = v.map->find(f.name);
        if (it == v.map->end())
            throw RuntimeError(line, what + " shape is missing field '" +
                f.name + "' — pass every field, example %{" + f.name +
                ": 0, ...}");
        uint64_t bits = 0;
        if (f.type == "num") {
            if (!isNumeric(it->second))
                throw RuntimeError(line, what + " shape field '" + f.name +
                    "' is num (C double), got " + typeName(it->second));
            double d = numericToDouble(it->second);
            std::memcpy(&bits, &d, 8);
        } else {
            int64_t iv = wholeValue(it->second, f.type,
                what + " shape field '" + f.name + "'", line);
            bits = (uint64_t)iv;
            if (f.size == 4) bits &= 0xFFFFFFFFULL;
        }
        int slot = f.offset / 8, shift = (f.offset % 8) * 8;
        slots[slot] |= bits << shift;
    }
}
inline Value unpackShape(const uint64_t slots[2], const Shape& sh) {
    auto m = gcMake<std::map<std::string, Value>>(GcKind::Map);
    for (const auto& f : sh.fields) {
        int slot = f.offset / 8, shift = (f.offset % 8) * 8;
        uint64_t bits = slots[slot] >> shift;
        if (f.type == "num") {
            double d;
            std::memcpy(&d, &bits, 8);
            (*m)[f.name] = Value::Num(d);
        } else if (f.type == "int32") {
            (*m)[f.name] = Value::Num((double)(int32_t)(bits & 0xFFFFFFFFULL));
        } else {
            (*m)[f.name] = int64Value((int64_t)bits);
        }
    }
    return Value::Map(m);
}
struct RetII { uint64_t a, b; };
struct RetID { uint64_t a; double b; };
struct RetDI { double a; uint64_t b; };
struct RetDD { double a, b; };

struct CallbackCtx {
    Value fn;
    CallbackSig sig;
    Interpreter* interp = nullptr;
    std::string paramName;
    int line = 0;
    bool failed = false;
    std::string error;
};
inline thread_local CallbackCtx* callbackSlots[8] = {};
// One generic trampoline per slot and return class, not one per
// signature: on the SysV/AArch64 ABIs integer/pointer arguments
// arrive in the general-register sequence and double arguments in
// the vector-register sequence, each in order, so a trampoline
// taking (u64 x4, double x4) receives every callback shape this
// subset allows and interprets the registers by the declared
// signature. (Windows x64 assigns registers by position instead;
// borrow is unavailable there.)
inline Value callbackArgFromGp(uint64_t raw, const std::string& kind,
                               CallbackCtx* ctx) {
    if (kind == "*int") {
        const int64_t* p = reinterpret_cast<const int64_t*>(raw);
        if (!p) throw RuntimeError(ctx->line, "callback received a null *int");
        return int64Value(*p);
    }
    if (kind == "*int32") {
        const int32_t* p = reinterpret_cast<const int32_t*>(raw);
        if (!p) throw RuntimeError(ctx->line, "callback received a null *int32");
        return Value::Num((double)*p);
    }
    if (kind == "*num") {
        const double* p = reinterpret_cast<const double*>(raw);
        if (!p) throw RuntimeError(ctx->line, "callback received a null *num");
        return Value::Num(*p);
    }
    if (kind == "str") {
        const char* p = reinterpret_cast<const char*>(raw);
        if (!p) throw RuntimeError(ctx->line, "callback received a null str");
        return Value::Str(std::string(p));
    }
    if (kind == "bytes") {
        const unsigned char* p = reinterpret_cast<const unsigned char*>(raw);
        if (!p) throw RuntimeError(ctx->line, "callback received a null bytes");
        return Value::Bytes(std::string((const char*)p));
    }
    if (kind == "int32")
        return Value::Num((double)(int32_t)(raw & 0xFFFFFFFFULL));
    return int64Value((int64_t)raw); // int
}
inline bool callbackInvoke(CallbackCtx* ctx, const uint64_t gp[4],
                           const double fp[4], Value& result) {
    if (!ctx || ctx->failed) return false;
    try {
        std::vector<Value> vals;
        int gi = 0, fi = 0;
        for (const auto& kind : ctx->sig.params) {
            if (kind == "num") vals.push_back(Value::Num(fp[fi++]));
            else vals.push_back(callbackArgFromGp(gp[gi++], kind, ctx));
        }
        Interpreter* I = g_activeInterp ? g_activeInterp : ctx->interp;
        if (!I) throw RuntimeError(ctx->line, "callback has no interpreter");
        result = I->call(ctx->fn, vals, ctx->line);
        // Validate the return here so a wrong type latches like any
        // other callback error instead of converting garbage.
        if (ctx->sig.ret == "num") {
            if (!isNumeric(result))
                throw RuntimeError(ctx->line,
                    "callback must return num, got " + typeName(result));
        } else if (ctx->sig.ret == "int" || ctx->sig.ret == "int32") {
            wholeValue(result, ctx->sig.ret, "callback return", ctx->line);
        }
        return true;
    } catch (const ErrorSignal& e) {
        ctx->failed = true;
        ctx->error = e.value.kind == Value::Kind::Str ? e.value.s
                                                      : e.value.toString(false);
        return false;
    } catch (const std::exception& e) {
        ctx->failed = true;
        ctx->error = e.what();
        return false;
    } catch (...) {
        ctx->failed = true;
        ctx->error = "unknown callback error";
        return false;
    }
}
template <int Slot>
static int64_t trampolineInt(uint64_t a, uint64_t b, uint64_t c, uint64_t d,
                             double w, double x, double y, double z) {
    uint64_t gp[4] = {a, b, c, d};
    double fp[4] = {w, x, y, z};
    CallbackCtx* ctx = callbackSlots[Slot];
    Value result;
    if (!callbackInvoke(ctx, gp, fp, result)) return 0;
    return wholeValue(result, ctx->sig.ret, "callback return", ctx->line);
}
template <int Slot>
static double trampolineNum(uint64_t a, uint64_t b, uint64_t c, uint64_t d,
                            double w, double x, double y, double z) {
    uint64_t gp[4] = {a, b, c, d};
    double fp[4] = {w, x, y, z};
    Value result;
    if (!callbackInvoke(callbackSlots[Slot], gp, fp, result)) return 0;
    return numericToDouble(result);
}
template <int Slot>
static void trampolineVoid(uint64_t a, uint64_t b, uint64_t c, uint64_t d,
                           double w, double x, double y, double z) {
    uint64_t gp[4] = {a, b, c, d};
    double fp[4] = {w, x, y, z};
    Value result;
    callbackInvoke(callbackSlots[Slot], gp, fp, result);
}
template <int Slot>
void* callbackPtr(const CallbackSig& sig) {
    if (sig.ret == "void")
        return reinterpret_cast<void*>(&trampolineVoid<Slot>);
    if (sig.ret == "num")
        return reinterpret_cast<void*>(&trampolineNum<Slot>);
    return reinterpret_cast<void*>(&trampolineInt<Slot>);
}
inline void* callbackPtrForSlot(int slot, const CallbackSig& sig) {
    switch (slot) {
        case 0: return callbackPtr<0>(sig);
        case 1: return callbackPtr<1>(sig);
        case 2: return callbackPtr<2>(sig);
        case 3: return callbackPtr<3>(sig);
        case 4: return callbackPtr<4>(sig);
        case 5: return callbackPtr<5>(sig);
        case 6: return callbackPtr<6>(sig);
        default: return callbackPtr<7>(sig);
    }
}
} // namespace vela_ffi

Value BorrowStmt::exec(const EnvPtr& env, Interpreter& I) {
#if defined(_WIN32)
    (void)I;
    throw RuntimeError(line,
        "borrow is not available in this Windows build yet — native "
        "library calls need dlopen, which this build does not have");
#else
    void* lib = nullptr;
    std::string tried;
    std::string lastError;
    for (const std::string& cand : vela_ffi::libraryCandidates(library)) {
        if (!tried.empty()) tried += ", ";
        tried += cand;
        dlerror(); // clear
        lib = dlopen(cand.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (lib) break;
        const char* e = dlerror();
        if (e) lastError = e;
    }
    if (!lib)
        throw RuntimeError(line,
            "borrow: could not load library \"" + library + "\" (tried " + tried + ")" +
            (lastError.empty() ? "" : " — " + lastError) +
            ". Check the name, or give a full path: borrow \"/path/to/libfoo.so\" as Foo { ... }");
    // The library stays loaded for the life of the process: borrowed
    // functions may be called at any later point, and unloading under
    // a live signature would be a crash, not a cleanup.
    auto ns = gcMake<std::map<std::string, Value>>(GcKind::Map);
    for (const FfiSig& sig : sigs) {
        dlerror();
        void* sym = dlsym(lib, sig.name.c_str());
        const char* symErr = dlerror();
        if (!sym)
            throw RuntimeError(sig.line,
                "borrow: library \"" + library + "\" has no function '" + sig.name + "'" +
                (symErr ? std::string(" — ") + symErr : "") +
                ". Check the spelling against the library's header");
        // Parse and validate the signature once, here: shape layout
        // (<=16 bytes), callback shape, and the 8-slot register
        // budget are borrow-time errors, not call-time surprises.
        std::vector<vela_ffi::Type> paramTypes;
        int slots = 0;
        for (const auto& prm : sig.params) {
            paramTypes.push_back(vela_ffi::parseType(prm.second, sig.line));
            slots += vela_ffi::slotCount(paramTypes.back());
        }
        vela_ffi::Type returnType = vela_ffi::parseType(sig.returnType, sig.line);
        if (slots > 8)
            throw RuntimeError(sig.line, "borrow signature '" + sig.name +
                "' needs " + std::to_string(slots) + " register slots — "
                "Vela borrow supports at most 8 (a shape over 8 bytes "
                "counts as 2); wrap the C function in a smaller helper "
                "library function");
        auto native = std::make_shared<NativeFunction>();
        native->displayName = sig.name;
        native->nativeName = "borrow"; // touches: native code can touch files+net
        std::vector<std::string> paramNames;
        for (const auto& prm : sig.params) paramNames.push_back(prm.first);
        native->paramNames = paramNames;
        std::string libName = library;
        FfiSig sigCopy = sig;
        Interpreter* interpPtr = &I;
        native->fn = [sym, sigCopy, libName, paramTypes, returnType, interpPtr]
                     (std::vector<Value>& args) -> Value {
            auto plain = [&](const std::string& why) -> RuntimeError {
                std::string shape = sigCopy.name + "(";
                for (size_t i = 0; i < sigCopy.params.size(); i++) {
                    if (i) shape += ", ";
                    shape += sigCopy.params[i].first + ": " +
                             vela_ffi::prettyType(sigCopy.params[i].second);
                }
                shape += "): " + vela_ffi::prettyType(sigCopy.returnType);
                return RuntimeError(sigCopy.line,
                    "borrowed " + shape + " from \"" + libName + "\": " + why);
            };
            if (args.size() != sigCopy.params.size())
                throw plain("expects " + std::to_string(sigCopy.params.size()) +
                            " argument(s), got " + std::to_string(args.size()));
            // Buffers live until the call returns; a trailing NUL is
            // appended so C string readers stop at the end.
            std::vector<std::string> buffers;
            buffers.reserve(args.size());
            struct ArrBuffer {
                Value arr;
                std::string elem;
                std::vector<char> buf;
            };
            std::vector<ArrBuffer> arrBuffers;
            std::vector<std::unique_ptr<vela_ffi::CallbackCtx>> contexts;
            std::vector<std::pair<int, vela_ffi::CallbackCtx*>> savedSlots;
            std::vector<vela_ffi::Arg> callArgs;
            auto restoreSlots = [&]() {
                for (auto& sv : savedSlots)
                    vela_ffi::callbackSlots[sv.first] = sv.second;
                savedSlots.clear();
            };
            try {
            for (size_t i = 0; i < args.size(); i++) {
                const vela_ffi::Type& type = paramTypes[i];
                const std::string& pname = sigCopy.params[i].first;
                const Value& v = args[i];
                vela_ffi::Arg a;
                if (type.kind == "num") {
                    if (!isNumeric(v))
                        throw plain("parameter '" + pname + "' is num (C double), got " + typeName(v));
                    a.isDouble = true;
                    a.d = numericToDouble(v);
                    callArgs.push_back(a);
                } else if (type.kind == "int" || type.kind == "int32") {
                    int64_t iv = vela_ffi::wholeValue(v, type.kind,
                        "parameter '" + pname + "'", sigCopy.line);
                    a.u = static_cast<uint64_t>(iv);
                    callArgs.push_back(a);
                } else if (type.kind == "str") {
                    if (v.kind != Value::Kind::Str)
                        throw plain("parameter '" + pname + "' is str (C char*), got " + typeName(v) +
                                    (v.kind == Value::Kind::Bytes
                                         ? " — declare it bytes, or convert with to_text(...)"
                                         : ""));
                    if (v.s.find('\0') != std::string::npos)
                        throw plain("parameter '" + pname + "' contains a NUL byte, which a C string cannot hold — declare it bytes instead");
                    buffers.push_back(v.s);
                    a.u = reinterpret_cast<uint64_t>(buffers.back().c_str());
                    callArgs.push_back(a);
                } else if (type.kind == "bytes") {
                    if (v.kind != Value::Kind::Bytes)
                        throw plain("parameter '" + pname + "' is bytes (C unsigned char*), got " + typeName(v) +
                                    (v.kind == Value::Kind::Str
                                         ? " — declare it str, or convert with from_text(...)"
                                         : ""));
                    buffers.push_back(v.s);
                    buffers.back().push_back('\0');
                    a.u = reinterpret_cast<uint64_t>(buffers.back().data());
                    callArgs.push_back(a);
                } else if (type.kind == "arr") {
                    if (v.kind != Value::Kind::Arr)
                        throw plain("parameter '" + pname + "' is arr<" +
                                    type.elem + ">, got " + typeName(v) +
                                    " — pass a list of numbers; it is copied "
                                    "in and back out, so C-side changes "
                                    "(qsort) land in your list");
                    ArrBuffer ab;
                    ab.arr = v;
                    ab.elem = type.elem;
                    int esz = vela_ffi::scalarSize(type.elem);
                    ab.buf.assign(std::max<size_t>(v.arr->size() * esz, 8), 0);
                    for (size_t k = 0; k < v.arr->size(); k++) {
                        const Value& e = (*v.arr)[k];
                        if (type.elem == "num") {
                            if (!isNumeric(e))
                                throw plain("parameter '" + pname +
                                    "' element " + std::to_string(k) +
                                    " is num, got " + typeName(e));
                            double d = numericToDouble(e);
                            std::memcpy(ab.buf.data() + k * esz, &d, 8);
                        } else {
                            int64_t iv = vela_ffi::wholeValue(e, type.elem,
                                "parameter '" + pname + "' element " +
                                std::to_string(k), sigCopy.line);
                            if (esz == 4) {
                                int32_t v32 = (int32_t)iv;
                                std::memcpy(ab.buf.data() + k * esz, &v32, 4);
                            } else {
                                std::memcpy(ab.buf.data() + k * esz, &iv, 8);
                            }
                        }
                    }
                    arrBuffers.push_back(std::move(ab));
                    a.u = reinterpret_cast<uint64_t>(arrBuffers.back().buf.data());
                    callArgs.push_back(a);
                } else if (type.kind == "shape") {
                    uint64_t shapeSlots[2];
                    vela_ffi::packShape(v, type.shape,
                        "parameter '" + pname + "'", sigCopy.line, shapeSlots);
                    for (int sl = 0; sl < type.shape.slots; sl++) {
                        vela_ffi::Arg sa;
                        if (type.shape.slotDouble[sl]) {
                            sa.isDouble = true;
                            std::memcpy(&sa.d, &shapeSlots[sl], 8);
                        } else sa.u = shapeSlots[sl];
                        callArgs.push_back(sa);
                    }
                } else if (type.kind == "fn") {
                    if (v.kind != Value::Kind::Func &&
                        v.kind != Value::Kind::Native)
                        throw plain("parameter '" + pname + "' is a callback " +
                                    vela_ffi::prettyType(type.text) +
                                    ", got " + typeName(v) +
                                    " — pass a Vela function; C calls it "
                                    "during this borrowed call");
                    auto ctx = std::make_unique<vela_ffi::CallbackCtx>();
                    ctx->fn = v;
                    ctx->sig = type.cb;
                    ctx->interp = interpPtr;
                    ctx->paramName = pname;
                    ctx->line = sigCopy.line;
                    int slot = (int)i;
                    savedSlots.push_back({slot, vela_ffi::callbackSlots[slot]});
                    vela_ffi::callbackSlots[slot] = ctx.get();
                    contexts.push_back(std::move(ctx));
                    a.u = reinterpret_cast<uint64_t>(
                        vela_ffi::callbackPtrForSlot(slot, type.cb));
                    callArgs.push_back(a);
                }
            }
            } catch (...) {
                restoreSlots();
                throw;
            }
            const std::string& rt = returnType.kind;
            uint64_t rU = 0;
            double rD = 0;
            uint64_t shapeSlots[2] = {0, 0};
            if (rt == "void") {
                vela_ffi::callRec<8, void>(sym, callArgs, 0);
            } else if (rt == "num") {
                rD = vela_ffi::callRec<8, double>(sym, callArgs, 0);
            } else if (rt == "shape") {
                const vela_ffi::Shape& sh = returnType.shape;
                if (sh.slots == 1) {
                    if (sh.slotDouble[0]) {
                        double d = vela_ffi::callRec<8, double>(sym, callArgs, 0);
                        std::memcpy(&shapeSlots[0], &d, 8);
                    } else {
                        shapeSlots[0] = vela_ffi::callRec<8, uint64_t>(sym, callArgs, 0);
                    }
                } else if (!sh.slotDouble[0] && !sh.slotDouble[1]) {
                    auto r = vela_ffi::callRec<8, vela_ffi::RetII>(sym, callArgs, 0);
                    shapeSlots[0] = r.a; shapeSlots[1] = r.b;
                } else if (!sh.slotDouble[0] && sh.slotDouble[1]) {
                    auto r = vela_ffi::callRec<8, vela_ffi::RetID>(sym, callArgs, 0);
                    shapeSlots[0] = r.a;
                    std::memcpy(&shapeSlots[1], &r.b, 8);
                } else if (sh.slotDouble[0] && !sh.slotDouble[1]) {
                    auto r = vela_ffi::callRec<8, vela_ffi::RetDI>(sym, callArgs, 0);
                    std::memcpy(&shapeSlots[0], &r.a, 8);
                    shapeSlots[1] = r.b;
                } else {
                    auto r = vela_ffi::callRec<8, vela_ffi::RetDD>(sym, callArgs, 0);
                    std::memcpy(&shapeSlots[0], &r.a, 8);
                    std::memcpy(&shapeSlots[1], &r.b, 8);
                }
            } else {
                rU = vela_ffi::callRec<8, uint64_t>(sym, callArgs, 0);
            }
            // Lifetime ends here: callbacks C stored become no-ops,
            // arr<...> contents copy back into the caller's list
            // (even when a callback failed — qsort may have partly
            // sorted, and hiding that would be a lie), then a
            // latched callback error is rethrown in Vela.
            restoreSlots();
            for (auto& ab : arrBuffers) {
                int esz = vela_ffi::scalarSize(ab.elem);
                for (size_t k = 0; k < ab.arr.arr->size(); k++) {
                    if (ab.elem == "num") {
                        double d;
                        std::memcpy(&d, ab.buf.data() + k * esz, 8);
                        (*ab.arr.arr)[k] = Value::Num(d);
                    } else if (esz == 4) {
                        int32_t v32;
                        std::memcpy(&v32, ab.buf.data() + k * esz, 4);
                        (*ab.arr.arr)[k] = Value::Num((double)v32);
                    } else {
                        int64_t iv;
                        std::memcpy(&iv, ab.buf.data() + k * esz, 8);
                        (*ab.arr.arr)[k] = vela_ffi::int64Value(iv);
                    }
                }
            }
            for (auto& ctx : contexts)
                if (ctx->failed)
                    throw plain("callback '" + ctx->paramName + "' failed: " +
                                ctx->error);
            if (rt == "void") return Value::Nil();
            if (rt == "num") return Value::Num(rD);
            if (rt == "shape")
                return vela_ffi::unpackShape(shapeSlots, returnType.shape);
            if (rt == "int")
                return vela_ffi::int64Value(static_cast<int64_t>(rU));
            if (rt == "int32")
                return Value::Num((double)(int32_t)(rU & 0xFFFFFFFFULL));
            // str / bytes return: copy up to the NUL. The C side keeps
            // ownership; Vela never frees a borrowed pointer.
            const char* text = reinterpret_cast<const char*>(rU);
            if (!text)
                throw plain("returned a null pointer for " + rt +
                            " — the C function failed, or the signature's return type is wrong");
            std::string copied(text);
            return rt == "str" ? Value::Str(copied) : Value::Bytes(copied);
        };
        (*ns)[sig.name] = Value::Native(native);
    }
    env->define(asName, Value::Map(ns), true);
    return Value::Nil();
#endif
}

Value ImportStmt::exec(const EnvPtr& env, Interpreter& I) {
    EnvPtr mod = I.loadModule(path, line);
    if (!names.empty()) {
        // import { a, b } from "x.vel"
        for (const auto& n : names) {
            if (!n.empty() && n[0] == '_')
                throw RuntimeError(line, "module does not export '" + n +
                                   "' — names starting with _ are private to the module");
            Value* v = mod->lookup(n);
            if (!v)
                throw RuntimeError(line, "module does not export '" + n + "'");
            env->defineAlias(n, mod, n);
        }
    } else if (!asName.empty()) {
        auto m = gcMake<std::map<std::string, Value>>(GcKind::Map);
        for (const auto& kv : mod->vars) {
            if (!kv.first.empty() && kv.first[0] == '_') continue;
            (*m)[kv.first] = kv.second;
        }
        auto pit = I.modulePaths.find(mod.get());
        if (pit != I.modulePaths.end()) (*m)["__module"] = Value::Str(pit->second);
        env->define(asName, Value::Map(m), true);
    } else {
        for (const auto& kv : mod->vars) {
            if (!kv.first.empty() && kv.first[0] == '_') continue;
            env->defineAlias(kv.first, mod, kv.first);
        }
    }
    return Value::Nil();
}

Value RecordConstructExpr::eval(const EnvPtr& env, Interpreter& I) {
    std::shared_ptr<RecordType> rt;
    if (!qualifier.empty()) {
        Value* ns = env->lookup(qualifier);
        if (!ns || ns->kind != Value::Kind::Map || !ns->map->count(typeName))
            throw RuntimeError(line, "namespace '" + qualifier + "' has no record '" + typeName + "'");
        auto mit = ns->map->find("__module");
        if (mit != ns->map->end() && mit->second.kind == Value::Kind::Str) {
            auto cit = I.moduleCache.find(mit->second.s);
            if (cit != I.moduleCache.end()) rt = cit->second->findRecord(typeName);
        }
        if (!rt)
            throw RuntimeError(line, "namespace '" + qualifier + "' has no record '" + typeName + "'");
    } else {
        rt = env->findRecord(typeName);
        if (!rt) {
            throw RuntimeError(line, "unknown record type '" + typeName + "'");
        }
    }
    auto m = gcMake<std::map<std::string, Value>>(GcKind::Map);
    (*m)["__record"] = Value::Str(typeName);
    (*m)["__record_id"] = Value::Num(static_cast<double>(rt->id));
    (*m)["__record_token"] = Value::Str(rt->token);
    // Spread copies first: new User{...ada, role: "admin"} starts from
    // ada's fields; explicit fields after the spread override them.
    for (const auto& sp : spreads) {
        Value src = sp->eval(env, I);
        if (src.kind != Value::Kind::Map || isSetMap(src))
            throw RuntimeError(line, "record spread expects a record or map to copy fields from");
        auto tok = src.map->find("__record_token");
        if (tok != src.map->end() &&
            (tok->second.kind != Value::Kind::Str || tok->second.s != rt->token))
            throw RuntimeError(line, "cannot spread a different record into '" + typeName +
                "' — spread a " + typeName + " (or a plain map with its fields)");
        for (const auto& df : rt->fields) {
            auto fit = src.map->find(df.first);
            if (fit != src.map->end()) (*m)[df.first] = fit->second;
        }
        if (tok == src.map->end())
            for (const auto& kv : *src.map) {
                if (kv.first.size() >= 2 && kv.first[0] == '_' && kv.first[1] == '_') continue;
                bool declared = false;
                for (const auto& df : rt->fields) if (df.first == kv.first) declared = true;
                if (!declared)
                    throw RuntimeError(line, "record '" + typeName + "' has no field '" +
                        kv.first + "' (from the spread map)");
            }
    }
    std::vector<std::string> given;
    for (const auto& f : fields) {
        bool declared = false;
        for (const auto& df : rt->fields) if (df.first == f.first) declared = true;
        if (!declared)
            throw RuntimeError(line, "record '" + typeName + "' has no field '" + f.first + "'");
        for (const auto& g : given)
            if (g == f.first)
                throw RuntimeError(line, "record '" + typeName + "' field '" + f.first + "' was given more than once");
        given.push_back(f.first);
        (*m)[f.first] = f.second->eval(env, I);
    }
    for (const auto& df : rt->fields) {
        auto fit = m->find(df.first);
        if (fit == m->end()) {
            // Field default: evaluated fresh each construction, in the
            // scope where the record was declared.
            ExprPtr def;
            for (const auto& d : rt->defaults) if (d.first == df.first) def = d.second;
            if (!def)
                throw RuntimeError(line, "record '" + typeName + "' is missing field '" + df.first + "'");
            I.noMustDepth++;
            try { (*m)[df.first] = def->eval(rt->declEnv ? rt->declEnv : env, I); }
            catch (...) { I.noMustDepth--; throw; }
            I.noMustDepth--;
            fit = m->find(df.first);
        }
        checkType(fit->second, df.second, line, env, I);
    }
    // Attach methods (shared Function objects; call uses method-self sugar when first param is self)
    for (const auto& meth : rt->methods) {
        auto fv = gcMake<Function>(GcKind::Func, *meth.second);
        fv->closure = env;
        gcRegisterEnvChain(env);
        (*m)[meth.first] = Value::Func(fv);
    }
    Value record = Value::Map(m);
    I.checkRecordAlways(rt, record, line);
    return record;
}

