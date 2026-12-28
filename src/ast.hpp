// ---------------------------------------------------------------------------
// Control-flow signals
// ---------------------------------------------------------------------------
struct ReturnSignal   { Value value; };
// A tail-calling function's `promises` still bind the final answer:
// they travel with the tail call and are checked by Interpreter::call
// once the trampoline produces the result. env holds the snapshot of
// the parameters as passed; `answer` is bound there at check time.
struct PendingPromise {
    std::string fnName;
    std::vector<ContractClause> clauses;
    EnvPtr env;
    int callLine = 0;
};
struct TailCallSignal { Value callee; std::vector<Value> args; int line = 0; std::vector<std::pair<std::string, EnvPtr>> returnTypes; std::vector<PendingPromise> promises; };
struct BreakSignal    {};
struct ContinueSignal {};
struct ErrorSignal    { Value value; int line = 0; int col = 0; };
// Closing a suspended flow unwinds its body with this signal: blocks
// run their plain + when-done defers (a clean early end), and user
// try/catch cannot catch it, so cleanup cannot be skipped or a value
// given while closing.
struct FlowCloseSignal {};

// ---------------------------------------------------------------------------
// Expression AST
// ---------------------------------------------------------------------------
struct Expr {
    int line = 1;
    int col = 0; // 1-based byte column where this expression starts
                 // (for BinaryExpr: the operator); 0 = unknown
    virtual ~Expr() = default;
    // Non-virtual wrapper: publish this node's position as the error
    // context while it evaluates, so errors thrown by helpers and
    // builtins under it carry this column (see g_errLine/g_errCol).
    Value eval(const EnvPtr& env, Interpreter& I) {
        ErrPosGuard guard(line, col);
        return evalImpl(env, I);
    }
    virtual Value evalImpl(const EnvPtr& env, Interpreter& I) = 0;
};

struct LiteralExpr : Expr {
    Value value;
    LiteralExpr(Value v, int l) : value(std::move(v)) { line = l; }
    Value evalImpl(const EnvPtr& env, Interpreter& I) override;
};

// Binary operator codes: comparing op strings on every eval was a
// measurable slice of arithmetic-heavy code.
enum OpCode { OP_OTHER=0, OP_ADD, OP_SUB, OP_MUL, OP_DIV, OP_MOD, OP_POW,
              OP_LT, OP_LE, OP_GT, OP_GE, OP_EQ, OP_NE, OP_AND, OP_OR,
              OP_COALESCE, OP_AT, OP_IN };
inline int opCodeOf(const std::string& op) {
    if (op.size() == 1) {
        switch (op[0]) {
            case '+': return OP_ADD; case '-': return OP_SUB;
            case '*': return OP_MUL; case '/': return OP_DIV;
            case '%': return OP_MOD; case '<': return OP_LT;
            case '>': return OP_GT; case '@': return OP_AT;
            default: return OP_OTHER;
        }
    }
    if (op == "**") return OP_POW;
    if (op == "<=") return OP_LE;
    if (op == ">=") return OP_GE;
    if (op == "==") return OP_EQ;
    if (op == "!=") return OP_NE;
    if (op == "&&") return OP_AND;
    if (op == "||") return OP_OR;
    if (op == "??") return OP_COALESCE;
    if (op == "in") return OP_IN;
    return OP_OTHER;
}

struct VarExpr : Expr {
    std::string name;
    // Slot cache: last starting env + owner env + entry index.
    // Valid only while envDefineGen is unchanged (no define/alias
    // anywhere since), and the slot still holds this name.
    EnvPtr cacheEnv, cacheOwner;
    size_t cacheIdx = 0;
    long long cacheGen = -1;
    VarExpr(std::string n, int l) : name(std::move(n)) { line = l; }
    Value evalImpl(const EnvPtr& env, Interpreter& I) override;
};

struct AssignExpr : Expr {
    ExprPtr target;
    std::string op;
    std::string bop; // op without trailing '=', computed once
    int bopCode;
    int targetKind = -1; // 0 var, 1 index, 2 other (resolved once)
    EnvPtr cacheEnv, cacheOwner;
    size_t cacheIdx = 0;
    long long cacheGen = -1;
    ExprPtr value;
    AssignExpr(ExprPtr t, std::string o, ExprPtr v, int l)
        : target(std::move(t)), op(std::move(o)),
          bop(op.substr(0, op.size() - 1)), bopCode(opCodeOf(bop)),
          value(std::move(v)) { line = l; }
    Value evalImpl(const EnvPtr& env, Interpreter& I) override;
};

struct BinaryExpr : Expr {
    std::string op;
    int opCode;
    ExprPtr left, right;
    BinaryExpr(std::string o, ExprPtr l, ExprPtr r, int ln)
        : op(std::move(o)), opCode(opCodeOf(op)), left(std::move(l)), right(std::move(r)) { line = ln; }
    Value evalImpl(const EnvPtr& env, Interpreter& I) override;
};

struct UnaryExpr : Expr {
    std::string op;
    ExprPtr operand;
    UnaryExpr(std::string o, ExprPtr e, int l)
        : op(std::move(o)), operand(std::move(e)) { line = l; }
    Value evalImpl(const EnvPtr& env, Interpreter& I) override;
};

// must expr — Result propagation: unwrap an ok result, or return the
// err result from the enclosing function at once (see MustExpr::eval).
// `must` is a contextual word, never a reserved keyword: a variable or
// function actually named must keeps working (see Parser::unary).
struct MustExpr : Expr {
    ExprPtr operand;
    MustExpr(ExprPtr e, int l) : operand(std::move(e)) { line = l; }
    Value evalImpl(const EnvPtr& env, Interpreter& I) override;
};

struct CallArg {
    std::string name; // empty if positional
    ExprPtr expr;
    bool spread = false; // f(...xs) expands an array into arguments
};

struct CallExpr : Expr {
    ExprPtr callee;
    std::vector<CallArg> args;
    CallExpr(ExprPtr c, std::vector<CallArg> a, int l)
        : callee(std::move(c)), args(std::move(a)) { line = l; }
    // convenience for positional-only construction
    CallExpr(ExprPtr c, std::vector<ExprPtr> a, int l) : callee(std::move(c)) {
        line = l;
        for (auto& e : a) args.push_back({"", std::move(e), false});
    }
    Value evalImpl(const EnvPtr& env, Interpreter& I) override;
    bool simpleCall = false; // no named args, no spreads (set in eval once)
    bool simpleChecked = false;
    void prepare(const EnvPtr& env, Interpreter& I, Value& calleeOut, std::vector<Value>& argsOut,
                 const Value* pipeValue = nullptr);
};

struct IndexExpr : Expr {
    ExprPtr object, index;
    IndexExpr(ExprPtr o, ExprPtr i, int l)
        : object(std::move(o)), index(std::move(i)) { line = l; }
    Value evalImpl(const EnvPtr& env, Interpreter& I) override;
};

struct FieldExpr : Expr {
    ExprPtr object;
    std::string field;
    bool optional;
    FieldExpr(ExprPtr o, std::string f, bool opt, int l)
        : object(std::move(o)), field(std::move(f)), optional(opt) { line = l; }
    Value evalImpl(const EnvPtr& env, Interpreter& I) override;
};

struct SliceExpr : Expr {
    ExprPtr object, start, end, step;
    SliceExpr(ExprPtr o, ExprPtr s, ExprPtr e, ExprPtr st, int l)
        : object(std::move(o)), start(std::move(s)), end(std::move(e)), step(std::move(st)) { line = l; }
    Value evalImpl(const EnvPtr& env, Interpreter& I) override;
};

struct InterpPart {
    bool isLiteral;
    std::string text;
    ExprPtr expr;
    std::string spec; // format spec after ':' in ${expr:.2f}, empty if none
};

// Validates an interpolation format spec (defined with the formatter
// below); the parser uses it to split ${expr:spec} and to reject a
// bad spec at parse time with a helpful message.
bool validFormatSpec(const std::string& spec, std::string& err);

struct StringInterpExpr : Expr {
    std::vector<InterpPart> parts;
    StringInterpExpr(std::vector<InterpPart> p, int l) : parts(std::move(p)) { line = l; }
    Value evalImpl(const EnvPtr& env, Interpreter& I) override;
};

struct RangeExpr : Expr {
    ExprPtr start, end, step;
    bool inclusive;
    RangeExpr(ExprPtr s, ExprPtr e, bool inc, ExprPtr st, int l)
        : start(std::move(s)), end(std::move(e)), step(std::move(st)), inclusive(inc) { line = l; }
    Value evalImpl(const EnvPtr& env, Interpreter& I) override;
};

struct PipeExpr : Expr {
    ExprPtr left, right;
    PipeExpr(ExprPtr l, ExprPtr r, int ln) : left(std::move(l)), right(std::move(r)) { line = ln; }
    Value evalImpl(const EnvPtr& env, Interpreter& I) override;
};

// Pattern matching
struct Pattern {
    // Or: alternatives in elems (`Status.Ok | Status.Warn`).
    // Range: `0 through 89` (inclusive) or `0 to 90` (exclusive end).
    enum class PKind { Wildcard, Binding, Literal, Array, Map, EnumData, Or, Range };
    PKind kind = PKind::Wildcard;
    std::string bind;
    Value literal;
    std::vector<Pattern> elems;
    std::string rest; // for [x, ...rest]
    std::vector<std::pair<std::string, Pattern>> mapEntries;
    std::string enumTag; // "Shape.Circle": EnumData, or a unit-variant
                         // Literal (quoted "Shape.Circle" leaves it empty)
    double rangeLo = 0, rangeHi = 0;
    bool rangeInclusive = true;
    int line = 1;

    bool match(const Value& v, const EnvPtr& binds) const;
};

struct MatchArm {
    Pattern pat;
    ExprPtr guard;
    ExprPtr body;
    std::shared_ptr<BlockStmt> blockBody;
    int line = 1;
};

struct MatchExpr : Expr {
    ExprPtr subject;
    std::vector<MatchArm> arms;
    bool condStyle = false; // subjectless match { cond => ... }
    MatchExpr(ExprPtr s, std::vector<MatchArm> a, int l, bool cond = false)
        : subject(std::move(s)), arms(std::move(a)), condStyle(cond) { line = l; }
    Value evalImpl(const EnvPtr& env, Interpreter& I) override;
};

struct IsExpr : Expr {
    ExprPtr operand;
    std::string typeName;
    IsExpr(ExprPtr o, std::string t, int l)
        : operand(std::move(o)), typeName(std::move(t)) { line = l; }
    Value evalImpl(const EnvPtr& env, Interpreter& I) override;
};

struct ArrayExpr : Expr {
    struct Elem { ExprPtr expr; bool spread; };
    std::vector<Elem> elems;
    bool isTuple = false;
    ArrayExpr(std::vector<Elem> e, int l, bool tup = false)
        : elems(std::move(e)), isTuple(tup) { line = l; }
    Value evalImpl(const EnvPtr& env, Interpreter& I) override;
};

struct MapExpr : Expr {
    struct Entry {
        ExprPtr key;   // null when spread
        ExprPtr value; // the spread source when spread
        bool spread = false;
    };
    std::vector<Entry> entries;
    MapExpr(std::vector<Entry> e, int l) : entries(std::move(e)) { line = l; }
    Value evalImpl(const EnvPtr& env, Interpreter& I) override;
};

// One destructured slot with a default: [a, b := 0] := xs and
// %{name: n := "anon"} := user. The default fires only when the slot
// is ABSENT (index past the end / key not in the map); a present nil
// stays nil. The default expression is evaluated lazily, only then.
struct DestructureGetExpr : Expr {
    ExprPtr object;
    bool isMap;
    long long index = 0; // array/string/tensor position when !isMap
    std::string key;     // map key when isMap
    ExprPtr fallback;
    DestructureGetExpr(ExprPtr o, long long i, ExprPtr f, int l)
        : object(std::move(o)), isMap(false), index(i), fallback(std::move(f)) { line = l; }
    DestructureGetExpr(ExprPtr o, std::string k, ExprPtr f, int l)
        : object(std::move(o)), isMap(true), key(std::move(k)), fallback(std::move(f)) { line = l; }
    Value evalImpl(const EnvPtr& env, Interpreter& I) override;
};

// peek(expr) / peek(expr, "label") / expr |> peek / expr |> peek("label").
// A special form only while the name `peek` still resolves to the
// built-in: a user function/variable/import named peek shadows it and
// is called normally, so existing code with its own peek keeps working.
struct PeekExpr : Expr {
    std::vector<CallArg> args; // direct form: (value[, label])
    ExprPtr pipeValue;         // pipe form: value comes from the left
    std::string text;          // source text of the value expression
    PeekExpr(std::vector<CallArg> a, std::string t, int l)
        : args(std::move(a)), text(std::move(t)) { line = l; }
    Value evalImpl(const EnvPtr& env, Interpreter& I) override;
};

// #{1, 2} is its own node, not a call to the name `set` — a user
// variable named set must not break set literals (LANG-04).
struct SetLiteralExpr : Expr {
    std::vector<ExprPtr> elems;
    SetLiteralExpr(std::vector<ExprPtr> e, int l) : elems(std::move(e)) { line = l; }
    Value evalImpl(const EnvPtr& env, Interpreter& I) override;
};

// Comprehension in Vela words:
//   [x * x repeat x in 1 through 10 when x % 2 == 0]
//   %{u.id: u repeat u in users}
//   #{t repeat u in users repeat t in u.tags}
// kind: 0 list, 1 map (keyExpr set), 2 set.
struct CompClause {
    std::string var;
    ExprPtr source;
    ExprPtr guard; // optional when-guard for this clause
};
struct CompExpr : Expr {
    int kind;
    ExprPtr keyExpr; // map only
    ExprPtr valueExpr;
    std::vector<CompClause> clauses;
    CompExpr(int k, ExprPtr key, ExprPtr val, std::vector<CompClause> cl, int l)
        : kind(k), keyExpr(std::move(key)), valueExpr(std::move(val)),
          clauses(std::move(cl)) { line = l; }
    Value evalImpl(const EnvPtr& env, Interpreter& I) override;
};

struct LambdaExpr : Expr {
    std::vector<Param> params;
    std::shared_ptr<BlockStmt> body;
    std::string returnType;
    std::vector<ContractClause> needs;
    std::vector<ContractClause> promises;
    bool touchesDeclared = false;
    int touchesMask = 0; // 1 = files, 2 = net
    LambdaExpr(std::vector<Param> p,
               std::shared_ptr<BlockStmt> b, std::string rt, int l)
        : params(std::move(p)), body(std::move(b)), returnType(std::move(rt)) { line = l; }
    Value evalImpl(const EnvPtr& env, Interpreter& I) override;
};

struct TernaryExpr : Expr {
    ExprPtr cond, thenE, elseE;
    TernaryExpr(ExprPtr c, ExprPtr t, ExprPtr e, int l)
        : cond(std::move(c)), thenE(std::move(t)), elseE(std::move(e)) { line = l; }
    Value evalImpl(const EnvPtr& env, Interpreter& I) override;
};

// ---------------------------------------------------------------------------
// Statement AST
// ---------------------------------------------------------------------------
struct Stmt {
    int line = 1;
    int col = 0; // 1-based byte column where this statement starts
    virtual ~Stmt() = default;
    Value exec(const EnvPtr& env, Interpreter& I) {
        ErrPosGuard guard(line, col);
        return execImpl(env, I);
    }
    virtual Value execImpl(const EnvPtr& env, Interpreter& I) = 0;
};

struct BlockStmt : Stmt {
    std::vector<StmtPtr> stmts;
    CachedEnv envCache;
    BlockStmt(std::vector<StmtPtr> s, int l) : stmts(std::move(s)) { line = l; }
    Value execImpl(const EnvPtr& env, Interpreter& I) override;
};

struct ExprStmt : Stmt {
    ExprPtr expr;
    ExprStmt(ExprPtr e, int l) : expr(std::move(e)) { line = l; }
    Value execImpl(const EnvPtr& env, Interpreter& I) override;
};

struct BindStmt : Stmt {
    ExprPtr target;
    std::string type;
    std::string op;
    ExprPtr value;
    BindStmt(ExprPtr t, std::string ty, std::string o, ExprPtr v, int l)
        : target(std::move(t)), type(std::move(ty)), op(std::move(o)), value(std::move(v)) { line = l; }
    Value execImpl(const EnvPtr& env, Interpreter& I) override;
};

struct IfStmt : Stmt {
    ExprPtr cond;
    std::shared_ptr<BlockStmt> thenB;
    StmtPtr elseB;
    IfStmt(ExprPtr c, std::shared_ptr<BlockStmt> t, StmtPtr e, int l)
        : cond(std::move(c)), thenB(std::move(t)), elseB(std::move(e)) { line = l; }
    Value execImpl(const EnvPtr& env, Interpreter& I) override;
};

struct WhileStmt : Stmt {
    ExprPtr cond;
    std::shared_ptr<BlockStmt> body;
    WhileStmt(ExprPtr c, std::shared_ptr<BlockStmt> b, int l)
        : cond(std::move(c)), body(std::move(b)) { line = l; }
    Value execImpl(const EnvPtr& env, Interpreter& I) override;
};

struct DrawStmt : Stmt {
    ExprPtr width;
    ExprPtr height;
    std::shared_ptr<BlockStmt> body;
    DrawStmt(ExprPtr w, ExprPtr h, std::shared_ptr<BlockStmt> b, int l)
        : width(std::move(w)), height(std::move(h)), body(std::move(b)) { line = l; }
    Value execImpl(const EnvPtr& env, Interpreter& I) override;
};

struct ForRangeStmt : Stmt {
    std::string var;
    ExprPtr start, end, step;
    bool inclusive;
    std::shared_ptr<BlockStmt> body;
    ForRangeStmt(std::string v, ExprPtr s, ExprPtr e, bool inc,
                 std::shared_ptr<BlockStmt> b, int l, ExprPtr st = nullptr)
        : var(std::move(v)), start(std::move(s)), end(std::move(e)),
          step(std::move(st)), inclusive(inc), body(std::move(b)) { line = l; }
    Value execImpl(const EnvPtr& env, Interpreter& I) override;
};

struct ForEachStmt : Stmt {
    std::string var;
    std::vector<std::string> destructure; // if non-empty, bind elements of each item
    ExprPtr iterable;
    std::shared_ptr<BlockStmt> body;
    ForEachStmt(std::string v, ExprPtr it, std::shared_ptr<BlockStmt> b, int l)
        : var(std::move(v)), iterable(std::move(it)), body(std::move(b)) { line = l; }
    ForEachStmt(std::vector<std::string> d, ExprPtr it, std::shared_ptr<BlockStmt> b, int l)
        : destructure(std::move(d)), iterable(std::move(it)), body(std::move(b)) { line = l; }
    Value execImpl(const EnvPtr& env, Interpreter& I) override;
};

struct FuncDeclStmt : Stmt {
    bool isFlow = false; // `flow name(params) { give ...; }`
    std::string name;
    std::vector<Param> params;
    std::string returnType;
    std::vector<ContractClause> needs;
    std::vector<ContractClause> promises;
    bool touchesDeclared = false;
    int touchesMask = 0; // 1 = files, 2 = net
    std::shared_ptr<BlockStmt> body;
    FuncDeclStmt(std::string n, std::vector<Param> p,
                 std::string rt, std::shared_ptr<BlockStmt> b, int l)
        : name(std::move(n)), params(std::move(p)),
          returnType(std::move(rt)), body(std::move(b)) { line = l; }
    Value execImpl(const EnvPtr& env, Interpreter& I) override;
};

// give expr; — hand one value to whoever is pulling this flow and
// pause here until they ask for the next one. Only directly inside a
// flow body (see GiveStmt::exec for the honest errors elsewhere).
struct GiveStmt : Stmt {
    ExprPtr value;
    GiveStmt(ExprPtr v, int l) : value(std::move(v)) { line = l; }
    Value execImpl(const EnvPtr& env, Interpreter& I) override;
};

struct ReturnStmt : Stmt {
    ExprPtr value;
    ReturnStmt(ExprPtr v, int l) : value(std::move(v)) { line = l; }
    Value execImpl(const EnvPtr& env, Interpreter& I) override;
};

struct BreakStmt : Stmt {
    explicit BreakStmt(int l) { line = l; }
    Value execImpl(const EnvPtr&, Interpreter&) override;
};

struct ContinueStmt : Stmt {
    explicit ContinueStmt(int l) { line = l; }
    Value execImpl(const EnvPtr&, Interpreter&) override;
};

struct AssertStmt : Stmt {
    ExprPtr cond;
    ExprPtr message;
    AssertStmt(ExprPtr c, ExprPtr m, int l) : cond(std::move(c)), message(std::move(m)) { line = l; }
    Value execImpl(const EnvPtr& env, Interpreter& I) override;
};

struct DeferStmt : Stmt {
    StmtPtr body;
    int kind = 0; // 0 = always, 1 = when done, 2 = when failed
    DeferStmt(StmtPtr b, int l, int k = 0) : body(std::move(b)), kind(k) { line = l; }
    Value execImpl(const EnvPtr& env, Interpreter& I) override;
};

// check "name" { ... } — a test block living beside the code it
// checks. Skipped on a normal run; collected and run after the
// program by `vela test` / `vela check --checks` (Interpreter::run).
struct CheckStmt : Stmt {
    std::string name;
    std::shared_ptr<BlockStmt> body;
    CheckStmt(std::string n, std::shared_ptr<BlockStmt> b, int l)
        : name(std::move(n)), body(std::move(b)) { line = l; }
    Value execImpl(const EnvPtr& env, Interpreter& I) override;
};

struct ThrowStmt : Stmt {
    ExprPtr value;
    ThrowStmt(ExprPtr v, int l) : value(std::move(v)) { line = l; }
    Value execImpl(const EnvPtr& env, Interpreter& I) override;
};

struct TryCatchStmt : Stmt {
    std::shared_ptr<BlockStmt> tryBlock;
    std::string catchVar;
    std::shared_ptr<BlockStmt> catchBlock;
    TryCatchStmt(std::shared_ptr<BlockStmt> tb, std::string cv, std::shared_ptr<BlockStmt> cb, int l)
        : tryBlock(std::move(tb)), catchVar(std::move(cv)), catchBlock(std::move(cb)) { line = l; }
    Value execImpl(const EnvPtr& env, Interpreter& I) override;
};

struct RecordDeclStmt : Stmt {
    std::string name;
    std::vector<std::pair<std::string, std::string>> fields;
    std::vector<std::pair<std::string, ExprPtr>> defaults;
    std::vector<ContractClause> always;
    // methods: name + function (params include optional self)
    std::vector<std::shared_ptr<Function>> methods;
    RecordDeclStmt(std::string n, std::vector<std::pair<std::string, std::string>> f, int l)
        : name(std::move(n)), fields(std::move(f)) { line = l; }
    Value execImpl(const EnvPtr& env, Interpreter& I) override;
};

struct EnumVariantDecl {
    std::string name;
    std::vector<std::string> fields; // empty => unit variant
};

struct EnumDeclStmt : Stmt {
    std::string name;
    std::vector<EnumVariantDecl> variants;
    EnumDeclStmt(std::string n, std::vector<EnumVariantDecl> v, int l)
        : name(std::move(n)), variants(std::move(v)) { line = l; }
    Value execImpl(const EnvPtr& env, Interpreter& I) override;
};

struct TraitDeclStmt : Stmt {
    std::string name;
    std::vector<TraitMethodSig> methods;
    TraitDeclStmt(std::string n, std::vector<TraitMethodSig> m, int l)
        : name(std::move(n)), methods(std::move(m)) { line = l; }
    Value execImpl(const EnvPtr& env, Interpreter& I) override;
};

struct ImplStmt : Stmt {
    std::string traitName; // empty => inherent impl
    std::string typeName;
    std::vector<std::shared_ptr<Function>> methods;
    ImplStmt(std::string tr, std::string ty, std::vector<std::shared_ptr<Function>> m, int l)
        : traitName(std::move(tr)), typeName(std::move(ty)), methods(std::move(m)) { line = l; }
    Value execImpl(const EnvPtr& env, Interpreter& I) override;
};


struct ImportStmt : Stmt {
    std::string path;
    std::string asName;
    std::vector<std::string> names; // selective: import { a, b } from "path"
    ImportStmt(std::string p, std::string a, int l) : path(std::move(p)), asName(std::move(a)) { line = l; }
    ImportStmt(std::string p, std::vector<std::string> n, int l)
        : path(std::move(p)), names(std::move(n)) { line = l; }
    Value execImpl(const EnvPtr& env, Interpreter& I) override;
};

// borrow "m" as M { sqrt(x: num): num; } — FFI: call functions in a
// native shared library through explicit signatures only. Types are
// num (C double), int (C int64/long/size_t), str (NUL-terminated
// char*), bytes (unsigned char* buffer) and void (return only).
// There is no pointer type in Vela: no address can be named, stored,
// or done arithmetic on — a signature is the whole contract.
struct FfiSig {
    std::string name;
    std::vector<std::pair<std::string, std::string>> params; // name, type
    std::string returnType = "void";
    int line = 1;
};
struct BorrowStmt : Stmt {
    std::string library;
    std::string asName;
    std::vector<FfiSig> sigs;
    BorrowStmt(std::string lib, std::string as, std::vector<FfiSig> s, int l)
        : library(std::move(lib)), asName(std::move(as)), sigs(std::move(s)) { line = l; }
    Value execImpl(const EnvPtr& env, Interpreter& I) override;
};

struct RecordConstructExpr : Expr {
    std::string typeName;
    std::string qualifier; // namespace for new T.Point{...}, empty if plain
    std::vector<std::pair<std::string, ExprPtr>> fields;
    std::vector<ExprPtr> spreads; // new User{...ada, role: "admin"}
    RecordConstructExpr(std::string t, std::vector<std::pair<std::string, ExprPtr>> f, int l)
        : typeName(std::move(t)), fields(std::move(f)) { line = l; }
    Value evalImpl(const EnvPtr& env, Interpreter& I) override;
};

// ---------------------------------------------------------------------------
// Function object
// ---------------------------------------------------------------------------
// A captured variable cell for the bytecode VM: closures share the
// cell, so a write through one name is seen through the other,
// exactly like a shared Env entry in the tree-walker. `active` is
// false for a dynamic (<- with no local yet) binding that turned out
// to assign an outer/global name instead of creating a local.
struct VmCell {
    Value v;
    bool active = true;
};

struct Function {
    std::string name;
    std::string sourceFile; // module file it was declared in, if any
    std::vector<Param> params;
    std::string returnType = "any";
    std::shared_ptr<BlockStmt> body;
    EnvPtr closure;
    CachedEnv frameCache;
    bool checked = false; // param-shape validation done once, not per call
    // Contracts: `needs` blames the caller, `promises` blames this
    // function and may use `answer` for the value it returns.
    std::vector<ContractClause> needs;
    std::vector<ContractClause> promises;
    // Effects: `touches files, net` / `touches nothing` written
    // between the parameters and ==>. Undeclared = unchecked (old
    // code keeps working); declared = the body is checked
    // transitively where that is statically visible, and a runtime
    // backstop refuses a capability the declaration did not name.
    bool touchesDeclared = false;
    int touchesMask = 0; // 1 = files, 2 = net
    int touchesLine = 1;
    // A flow function: calling it answers a lazy flow value instead of
    // running the body; the body runs one `give` at a time as the
    // consumer pulls. returnType (when written) checks every given
    // value; promises are rejected at parse time (no single answer).
    bool isFlow = false;
    // Bytecode VM cache: 0 = not tried, 1 = compiled (vmChunk),
    // 2 = not compilable, always tree-walk. vmUpvalues are the
    // captured cells for a VM-created closure (empty otherwise).
    int vmState = 0;
    bool vmSimple = false; // fast-call eligible shape (see vmFnSimple)
    std::shared_ptr<void> vmChunk;
    std::vector<std::shared_ptr<VmCell>> vmUpvalues;
};

// ---------------------------------------------------------------------------
// Cycle collector (trial deletion)
// ---------------------------------------------------------------------------
// Values are shared_ptr-managed, which reclaims acyclic garbage the
// moment it is dropped — but cycles never reach zero: a closure stored
// in the very scope it captures (every named function!), a self-
// referencing array a[0] <- a, mutually recursive records. Left alone,
// a loop making counters leaked ~1 KB per iteration forever.
//
// Every heap object that can take part in a cycle (Env, Function,
// array, map) is registered here as a weak_ptr at birth via gcMake.
// Periodically the collector runs trial deletion, the same family of
// algorithm CPython's gc uses:
//   1. Count, for each registered object, how many of its references
//      come from other registered objects (internal edges).
//   2. An object whose use_count exceeds its internal edges is held
//      from outside the graph — a C++ local, the interpreter, a task
//      queue, a native capture — so it is a root and stays.
//   3. Everything reachable from a root stays. The rest is a cycle
//      nobody outside can reach: break its outgoing edges and let
//      shared_ptr finish the job.
// Because outside references are counted rather than enumerated, no
// root set has to be maintained by hand and temporaries mid-expression
// are always safe.
enum class GcKind { Env, Func, Arr, Map };
struct GcEntry {
    std::weak_ptr<void> weak;
    GcKind kind;
};
inline std::vector<GcEntry>& gcRegistry() {
    static std::vector<GcEntry> reg;
    return reg;
}
inline long long gcAllocTotal = 0;
inline long long gcNextCollectAt = 8192;
inline long long gcCollections = 0;
inline long long gcCollectedTotal = 0;
inline bool gcRunning = false;
// Interpreters alive right now (incremented by a member initializer
// in interp.hpp, decremented in ~Interpreter). The last one's
// destructor runs gcShutdownCollect(); while another interpreter is
// still alive only the ordinary trial-deletion collect is safe,
// because the registry is process-wide and shared between them.
inline int gcLiveInterpreters = 0;

inline long long gcCollect(); // defined below, after gcMake

// Iteratively dismantle deep containers: shared_ptr destruction of a
// 150k-deep nested list recursed and segfaulted on drop. Children are
// moved to a worklist and released one level at a time; shared/cyclic
// children (use_count > 1) are left for the cycle collector.
inline void dismantleValue(Value v, std::vector<Value>& work) {
    if (v.kind == Value::Kind::Arr && v.arr && v.arr.use_count() == 1) {
        for (auto& e : *v.arr) work.push_back(std::move(e));
        v.arr->clear();
    } else if (v.kind == Value::Kind::Map && v.map && v.map.use_count() == 1) {
        for (auto& kv : *v.map) work.push_back(std::move(kv.second));
        v.map->clear();
    }
}
template <typename T>
inline void gcDeleter(T* raw) {
    std::vector<Value> work;
    if constexpr (std::is_same<T, std::vector<Value>>::value) {
        for (auto& e : *raw) work.push_back(std::move(e));
        raw->clear();
    } else if constexpr (std::is_same<T, std::map<std::string, Value>>::value) {
        for (auto& kv : *raw) work.push_back(std::move(kv.second));
        raw->clear();
    }
    delete raw;
    while (!work.empty()) {
        Value v = std::move(work.back());
        work.pop_back();
        dismantleValue(std::move(v), work);
    }
}
template <typename T, typename... Args>
inline std::shared_ptr<T> gcMake(GcKind kind, Args&&... args) {
    // Env/Function need no dismantling deleter (only containers do),
    // so make_shared gives one allocation instead of two.
    std::shared_ptr<T> p;
    if constexpr (std::is_same<T, Env>::value || std::is_same<T, Function>::value) {
        p = std::make_shared<T>(std::forward<Args>(args)...);
    } else {
        p = std::shared_ptr<T>(new T(std::forward<Args>(args)...),
                               &gcDeleter<T>);
    }
    gcRegistry().push_back({std::weak_ptr<void>(p), kind});
    if (++gcAllocTotal >= gcNextCollectAt && !gcRunning) gcCollect();
    return p;
}

// A closure capturing an env chain is what can create a reference
// cycle (env -> function -> env). Register the chain at capture time;
// envs nobody captures stay out of the registry entirely.
inline void gcRegisterEnvChain(const EnvPtr& env) {
    for (EnvPtr e = env; e && !e->gcRegistered; e = e->parent) {
        e->gcRegistered = true;
        gcRegistry().push_back({std::weak_ptr<void>(e), GcKind::Env});
        if (++gcAllocTotal >= gcNextCollectAt && !gcRunning) gcCollect();
    }
}

// Shared intermediate holders (a VmCell shared by several closures,
// a RecordType shared by several envs) hold ONE reference to their
// value no matter how many registered objects point at the holder.
// Counting an edge per holder-pointer would overcount internal
// references and mask a real external root — the collector then
// cleared a live data-loader map whose batch/reset closures shared
// one cell. seenHolders dedupes those edges across the whole scan.
inline void gcEdgesOf(const GcEntry& e, void* self,
                      std::vector<void*>& out, std::vector<void*>& counted,
                      std::unordered_set<void*>& seenHolders) {
    auto pushValue = [&](const Value& v) {
        if (v.kind == Value::Kind::Arr && v.arr) { out.push_back(v.arr.get()); counted.push_back(v.arr.get()); }
        else if (v.kind == Value::Kind::Map && v.map) { out.push_back(v.map.get()); counted.push_back(v.map.get()); }
        else if (v.kind == Value::Kind::Func && v.func) { out.push_back(v.func.get()); counted.push_back(v.func.get()); }
    };
    // Reachability edge without a counted reference (shared holder).
    auto reachValue = [&](const Value& v) {
        if (v.kind == Value::Kind::Arr && v.arr) out.push_back(v.arr.get());
        else if (v.kind == Value::Kind::Map && v.map) out.push_back(v.map.get());
        else if (v.kind == Value::Kind::Func && v.func) out.push_back(v.func.get());
    };
    switch (e.kind) {
        case GcKind::Env: {
            Env* env = static_cast<Env*>(self);
            if (env->parent) { out.push_back(env->parent.get()); counted.push_back(env->parent.get()); }
            for (auto& kv : env->vars.entries) pushValue(kv.second);
            for (auto& al : env->aliases)
                if (al.second.first) { out.push_back(al.second.first.get()); counted.push_back(al.second.first.get()); }
            for (auto& d : env->recordDecls) {
                bool first = seenHolders.insert(d.second.get()).second;
                // The RecordType also holds its declaring env (the
                // scope defaults/invariants evaluate in). That edge
                // was not counted, so a record's env always looked
                // externally rooted and its cycle never collected.
                if (d.second->declEnv) {
                    out.push_back(d.second->declEnv.get());
                    if (first) counted.push_back(d.second->declEnv.get());
                }
                for (auto& m : d.second->methods)
                    if (m.second) {
                        out.push_back(m.second.get());
                        if (first) counted.push_back(m.second.get());
                    }
            }
            for (auto& d : env->traitDecls) {
                bool first = seenHolders.insert(d.second.get()).second;
                for (auto& m : d.second->methods)
                    if (m.defaultFn) {
                        out.push_back(m.defaultFn.get());
                        if (first) counted.push_back(m.defaultFn.get());
                    }
            }
            break;
        }
        case GcKind::Func: {
            Function* fn = static_cast<Function*>(self);
            if (fn->closure) { out.push_back(fn->closure.get()); counted.push_back(fn->closure.get()); }
            for (auto& cell : fn->vmUpvalues)
                if (cell) {
                    if (seenHolders.insert(cell.get()).second) pushValue(cell->v);
                    else reachValue(cell->v);
                }
            // Pooled frame envs are held by this function alone
            // (CachedEnv::release only pools an env nothing else
            // holds, cleared and parentless). Count that reference
            // or a pooled env looks externally rooted forever.
            for (auto& pooled : fn->frameCache.freeEnvs)
                if (pooled) {
                    out.push_back(pooled.get());
                    counted.push_back(pooled.get());
                }
            break;
        }
        case GcKind::Arr: {
            auto* arr = static_cast<std::vector<Value>*>(self);
            for (auto& v : *arr) pushValue(v);
            break;
        }
        case GcKind::Map: {
            auto* m = static_cast<std::map<std::string, Value>*>(self);
            for (auto& kv : *m) pushValue(kv.second);
            break;
        }
    }
}

// Break every outgoing edge of one registered object so shared_ptr
// destruction can finish it. The object itself stays alive until
// the caller's snapshot (or the last outside holder) releases it.
inline void gcBreakObject(GcKind kind, void* self) {
    switch (kind) {
        case GcKind::Env: {
            Env* env = static_cast<Env*>(self);
            env->vars.entries.clear();
            env->vars.index.clear();
            env->consts.names.clear();
            env->aliases.clear();
            env->declKinds.entries.clear();
            env->recordDecls.clear();
            env->traitDecls.clear();
            env->enumDecls.clear();
            env->parent.reset();
            break;
        }
        case GcKind::Func: {
            Function* fn = static_cast<Function*>(self);
            fn->closure.reset();
            fn->vmUpvalues.clear();
            fn->vmChunk.reset();
            fn->frameCache.freeEnvs.clear();
            break;
        }
        case GcKind::Arr:
            static_cast<std::vector<Value>*>(self)->clear();
            break;
        case GcKind::Map:
            static_cast<std::map<std::string, Value>*>(self)->clear();
            break;
    }
}

inline long long gcCollect() {
    if (gcRunning) return 0;
    gcRunning = true;
    gcCollections++;
    auto& reg = gcRegistry();
    // Snapshot: lock every live entry (this adds one reference each,
    // accounted for below) and prune the expired ones.
    struct Live {
        std::shared_ptr<void> keep;
        GcKind kind;
        long internal = 0;
        bool reachable = false;
        std::vector<void*> edges;
        std::vector<void*> counted;
    };
    std::vector<Live> live;
    live.reserve(reg.size());
    std::vector<GcEntry> pruned;
    pruned.reserve(reg.size());
    for (auto& e : reg) {
        if (auto p = e.weak.lock()) {
            live.push_back({p, e.kind, 0, false, {}, {}});
            pruned.push_back(e);
        }
    }
    reg.swap(pruned);
    std::unordered_map<void*, size_t> index;
    index.reserve(live.size() * 2);
    for (size_t i = 0; i < live.size(); i++) index[live[i].keep.get()] = i;
    std::unordered_set<void*> seenHolders;
    for (size_t i = 0; i < live.size(); i++) {
        GcEntry e{live[i].keep, live[i].kind};
        gcEdgesOf(e, live[i].keep.get(), live[i].edges, live[i].counted, seenHolders);
        for (void* t : live[i].counted) {
            auto it = index.find(t);
            if (it != index.end()) live[it->second].internal++;
        }
    }
    // Roots: referenced from outside the registered graph. The +1 is
    // our own snapshot lock.
    std::vector<size_t> stack;
    for (size_t i = 0; i < live.size(); i++) {
        long external = live[i].keep.use_count() - 1 - live[i].internal;
        if (external > 0) { live[i].reachable = true; stack.push_back(i); }
    }
    while (!stack.empty()) {
        size_t i = stack.back(); stack.pop_back();
        for (void* t : live[i].edges) {
            auto it = index.find(t);
            if (it != index.end() && !live[it->second].reachable) {
                live[it->second].reachable = true;
                stack.push_back(it->second);
            }
        }
    }
    long long collected = 0;
    for (auto& o : live) {
        if (o.reachable) continue;
        collected++;
        gcBreakObject(o.kind, o.keep.get());
    }
    gcCollectedTotal += collected;
    long long liveCount = (long long)live.size() - collected;
    long long gap = liveCount < 8192 ? 8192 : (liveCount > 262144 ? 262144 : liveCount);
    gcNextCollectAt = gcAllocTotal + gap;
    gcRunning = false;
    return collected;
    // `live` snapshot releases here; broken cycles now destruct.
}

// Final collect, run by the last Interpreter's destructor after it
// has released its own roots (see interp.hpp). Trial deletion alone
// cannot free the interpreter's own graph at exit: the global env
// holds every named function and each function closes over that
// env, module envs do the same, and a record's RecordType points
// back at its declaring env — all reachable for the whole run, so
// gcCollect correctly kept them, and after the interpreter died
// nobody ran a collect at all. LeakSanitizer then reported the
// whole graph (~150-220 KB for a program with one named function
// or one std import, builtins env included) as leaked at exit.
// Some edges also cannot be counted by gcEdgesOf (AST slot caches
// in VarExpr/AssignExpr, VM field caches in a chunk), which makes
// their targets look externally rooted even to a final gcCollect.
// At this point no interpreter is alive and no Vela value can be
// called again in this process, so break every registered object
// unconditionally and drop the registry's capacity too. A later
// Interpreter (REPL .clear, the next LSP request) starts from an
// empty registry; gcAllocTotal keeps counting so gc_stats stays
// monotonic within the process.
inline long long gcShutdownCollect() {
    if (gcRunning) return 0;
    gcRunning = true;
    gcCollections++;
    struct Live {
        std::shared_ptr<void> keep;
        GcKind kind;
    };
    std::vector<Live> live;
    live.reserve(gcRegistry().size());
    for (auto& e : gcRegistry())
        if (auto p = e.weak.lock()) live.push_back({p, e.kind});
    // Empty the registry (capacity included) before breaking
    // objects: destructors triggered below must not see stale
    // entries, and the vector's own buffer is not left behind.
    std::vector<GcEntry>().swap(gcRegistry());
    for (auto& o : live) gcBreakObject(o.kind, o.keep.get());
    long long collected = (long long)live.size();
    gcCollectedTotal += collected;
    gcNextCollectAt = gcAllocTotal + 8192;
    gcRunning = false;
    return collected;
    // `live` snapshot releases here; the broken graph destructs.
}

