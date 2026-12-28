// ---------------------------------------------------------------------------
// Bytecode VM
// ---------------------------------------------------------------------------
// A stack-machine compiler + interpreter for the core language.
// Dispatch is per function (and for the main program's top level):
// a function whose body compiles runs on the VM; anything the
// compiler does not handle falls back to the tree-walker for that
// whole function, with identical semantics. Exotic sub-expressions
// (match, comprehensions, slices, record construction, `is`, peek,
// destructuring gets) compile to a tree-walk opcode that evaluates
// that subtree with only the locals/upvalues it actually references
// materialized into an Env and synced back afterwards, so a hot
// loop around a match still runs on the VM and a function with many
// locals does not pay to copy all of them per exotic operation.
// Statements with no VM form (defer, give, check,
// record/enum/trait/impl declarations, import, draw, borrow) make
// the enclosing function fall back; at the main program's top level
// they run as tree-walk statements in the global env.
//
// Locals are slot-indexed. A local captured by a nested function
// gets a shared VmCell the first time a closure captures it; loads
// and stores check for the cell, so capture is by reference exactly
// like a shared Env entry. Upvalues are cells. Names that resolve
// to no local are globals, looked up by name in the closure env
// chain (with a validated slot cache). A `<-` binding whose name
// is not a known local is dynamic, mirroring the tree-walker: it
// assigns an outer/global owner if one exists at runtime, otherwise
// it creates a local; the slot's active flag records which happened.
//
// VELA_VM=0 or --no-vm disables dispatch (pure tree-walk, the
// differential-testing baseline). The debugger always tree-walks.

enum VmOp {
    VM_CONST, VM_NIL, VM_POP, VM_DUP, VM_SWAP,
    VM_LOAD_LOCAL, VM_STORE_LOCAL, VM_DEFINE_LOCAL,
    VM_LOAD_UPVALUE, VM_STORE_UPVALUE,
    VM_LOAD_GLOBAL, VM_STORE_GLOBAL, VM_DEFINE_GLOBAL, VM_BIND_GLOBAL,
    VM_CHECK_GLOBAL_ASSIGN, VM_ASSIGN_OP_GLOBAL, VM_APPEND_GLOBAL,
    VM_LOAD_DYNAMIC_LOCAL, VM_STORE_DYNAMIC_LOCAL, VM_BIND_DYNAMIC_LOCAL,
    VM_CHECK_DYNAMIC_LOCAL, VM_ASSIGN_OP_DYNAMIC_LOCAL, VM_APPEND_DYNAMIC_LOCAL,
    VM_LOAD_DYNAMIC_UPVALUE, VM_STORE_DYNAMIC_UPVALUE,
    VM_CHECK_DYNAMIC_UPVALUE, VM_ASSIGN_OP_DYNAMIC_UPVALUE, VM_APPEND_DYNAMIC_UPVALUE,
    VM_ASSIGN_OP_LOCAL, VM_ASSIGN_OP_UPVALUE, VM_APPEND_LOCAL, VM_APPEND_UPVALUE,
    VM_BINARY, VM_UNARY, VM_TRUTHY, VM_JUMP, VM_JUMP_IF_FALSE, VM_JUMP_IF_TRUE,
    VM_JUMP_IF_NOT_NIL,
    VM_CALL, VM_TAIL_CALL, VM_METHOD_CALL, VM_TAIL_METHOD_CALL,
    VM_CLOSURE, VM_RETURN, VM_TREE_EXPR, VM_TREE_STMT,
    VM_INDEX, VM_FIELD, VM_FIELD_SET, VM_INDEX_SET_CHAIN,
    VM_NEW_ARRAY, VM_ARRAY_PUSH, VM_ARRAY_SPREAD,
    VM_NEW_MAP, VM_MAP_PUT, VM_MAP_SPREAD, VM_NEW_SET, VM_SET_ADD,
    VM_RANGE, VM_CONCAT, VM_TOSTRING, VM_FORMAT,
    VM_CHECK_TYPE, VM_MUST_CHECK, VM_MUST,
    VM_THROW_ERROR, VM_ASSERT_FAIL,
    VM_TRY_PUSH, VM_TRY_POP,
    VM_FOR_RANGE_INIT, VM_FOR_RANGE_NEXT,
    VM_FOREACH_INIT, VM_FOREACH_NEXT, VM_FOREACH_CLOSE,
    VM_DEFINE_FUNC_GLOBAL, VM_HALT, VM_DEFINE_FUNC_LOCAL, VM_RESET_CELL,
    VM_TREE_STMT_LOCAL, VM_CMP_JUMP_FALSE,
    VM_ASSIGN_OP_LOCAL_VAR, VM_ASSIGN_OP_LOCAL_CONST,
    VM_ASSIGN_OP_GLOBAL_VAR, VM_ASSIGN_OP_GLOBAL_CONST,
    VM_ASSIGN_OP_LOCAL_GLOBAL, VM_ASSIGN_OP_GLOBAL_LOCAL,
    VM_BINARY_LOCAL_CONST, VM_CMP_LOCAL_CONST_JUMP_FALSE,
    VM_THROW_BIND_ERROR
};

struct VmInstr {
    int op = 0, a = 0, b = 0, c = 0, line = 1, col = 0;
};

struct VmChunk;
struct VmTreeVar {
    std::string name;
    int kind = 0; // 0 local slot, 1 upvalue index
    int idx = 0;
    bool isConst = false;
    bool dynamic = false;
};
struct VmTreeExpr {
    Expr* expr = nullptr; // owned by the Function body / program AST
    std::vector<VmTreeVar> vars;
};
struct VmClosureTpl {
    std::shared_ptr<VmChunk> chunk; // null when treeOnly
    bool treeOnly = false;
    std::string name;
    std::vector<Param> params;
    std::string returnType;
    std::vector<ContractClause> needs, promises;
    bool touchesDeclared = false;
    int touchesMask = 0;
    bool isFlow = false;
    int line = 1;
    std::shared_ptr<BlockStmt> body;
    // upvalue sources in the creating frame: {kind, idx, dynamic}
    // kind 0 = local slot, 1 = upvalue index
    std::vector<std::array<int, 3>> upvalues;
};
struct VmForeachSpec {
    int stateIdx = 0;
    int varSlot = -1;
    std::vector<int> destructure;
    Stmt* stmt = nullptr; // for the flow path (tree-walk with materialized env)
    std::vector<VmTreeVar> vars;
};
struct VmChunk {
    std::vector<VmInstr> code;
    std::vector<Value> consts;
    std::vector<std::string> names;
    std::vector<VmTreeExpr> trees;
    std::vector<VmClosureTpl> closures;
    std::vector<VmForeachSpec> foreachs;
    std::vector<Stmt*> treeStmts;
    struct TreeStmtLocal { Stmt* stmt = nullptr; std::vector<VmTreeVar> vars; };
    std::vector<TreeStmtLocal> treeStmtsLocal;
    int numSlots = 0;
    int numParams = 0;
    int numIterStates = 0;
    bool hasTree = false;
    bool isTop = false;
    // Global slot cache, one per name. Valid only for the same base
    // env, while no define/alias has happened anywhere since
    // (envDefineGen), and while the entry still holds this name.
    struct GCache {
        const Env* base = nullptr;
        Env* owner = nullptr;
        size_t idx = 0;
        long long gen = -1;
        bool isConst = false;
        bool isAlias = false;
    };
    std::vector<GCache> gcache;
    // Monomorphic inline cache for module member access, one entry
    // per VM_FIELD / VM_METHOD_CALL site (index in instr.c). A hit
    // requires the identical namespace map object (held by shared_ptr
    // so its address cannot be recycled under the cache), its
    // "__module" entry still naming the same module path (user code
    // can overwrite that key), and the module env slot still holding
    // this field name. The value is read live from the module env
    // slot on every hit, so a module variable changed by a module
    // function — or the member rebound to a different function — is
    // seen immediately; nothing is snapshotted. Any other shape
    // (different module at the same site, plain map, record, missing
    // or private member) misses and takes the shared slow path,
    // which refills the entry when the access was a module member.
    struct FieldCache {
        std::shared_ptr<std::map<std::string, Value>> map;
        EnvPtr modEnv;
        std::string modPath;
        size_t idx = 0;
    };
    std::vector<FieldCache> fcaches;
};

// ---- AST scanning helpers -------------------------------------------------
struct VmScan {
    bool hasLambda = false;
    bool hasReturn = false;   // return not inside a nested function
    bool hasExoticStmt = false;
    bool unknown = false;     // node shape the scan does not walk
    std::unordered_set<std::string> refs;  // variable reads / assign targets
    std::unordered_set<std::string> bound; // names bound anywhere inside
};
static void vmScanExpr(Expr* e, VmScan& sc, bool inLambda);
static void vmScanStmt(Stmt* s, VmScan& sc, bool inLambda) {
    if (!s) return;
    if (auto b = dynamic_cast<BlockStmt*>(s)) {
        for (auto& st : b->stmts) vmScanStmt(st.get(), sc, inLambda);
    } else if (auto x = dynamic_cast<ExprStmt*>(s)) {
        vmScanExpr(x->expr.get(), sc, inLambda);
    } else if (auto x = dynamic_cast<BindStmt*>(s)) {
        if (auto ve = dynamic_cast<VarExpr*>(x->target.get())) sc.bound.insert(ve->name);
        else vmScanExpr(x->target.get(), sc, inLambda);
        if (!x->type.empty())
            sc.refs.insert(x->type.substr(0, x->type.find('.')));
        vmScanExpr(x->value.get(), sc, inLambda);
    } else if (auto x = dynamic_cast<IfStmt*>(s)) {
        vmScanExpr(x->cond.get(), sc, inLambda);
        vmScanStmt(x->thenB.get(), sc, inLambda);
        vmScanStmt(x->elseB.get(), sc, inLambda);
    } else if (auto x = dynamic_cast<WhileStmt*>(s)) {
        vmScanExpr(x->cond.get(), sc, inLambda);
        vmScanStmt(x->body.get(), sc, inLambda);
    } else if (auto x = dynamic_cast<DrawStmt*>(s)) {
        sc.hasExoticStmt = true;
        vmScanExpr(x->width.get(), sc, inLambda);
        vmScanExpr(x->height.get(), sc, inLambda);
        vmScanStmt(x->body.get(), sc, inLambda);
    } else if (auto x = dynamic_cast<ForRangeStmt*>(s)) {
        sc.bound.insert(x->var);
        vmScanExpr(x->start.get(), sc, inLambda);
        vmScanExpr(x->end.get(), sc, inLambda);
        vmScanExpr(x->step.get(), sc, inLambda);
        vmScanStmt(x->body.get(), sc, inLambda);
    } else if (auto x = dynamic_cast<ForEachStmt*>(s)) {
        if (!x->var.empty()) sc.bound.insert(x->var);
        for (auto& d : x->destructure) sc.bound.insert(d);
        vmScanExpr(x->iterable.get(), sc, inLambda);
        vmScanStmt(x->body.get(), sc, inLambda);
    } else if (auto x = dynamic_cast<FuncDeclStmt*>(s)) {
        sc.bound.insert(x->name);
        sc.hasLambda = true;
        for (auto& p : x->params) {
            sc.bound.insert(p.name);
            vmScanExpr(p.defaultValue.get(), sc, true);
        }
        for (auto& cl : x->needs) vmScanExpr(cl.expr.get(), sc, true);
        for (auto& cl : x->promises) vmScanExpr(cl.expr.get(), sc, true);
        vmScanStmt(x->body.get(), sc, true);
    } else if (auto x = dynamic_cast<ReturnStmt*>(s)) {
        if (!inLambda) sc.hasReturn = true;
        vmScanExpr(x->value.get(), sc, inLambda);
    } else if (auto x = dynamic_cast<AssertStmt*>(s)) {
        vmScanExpr(x->cond.get(), sc, inLambda);
        vmScanExpr(x->message.get(), sc, inLambda);
    } else if (auto x = dynamic_cast<ThrowStmt*>(s)) {
        vmScanExpr(x->value.get(), sc, inLambda);
    } else if (auto x = dynamic_cast<TryCatchStmt*>(s)) {
        if (!x->catchVar.empty()) sc.bound.insert(x->catchVar);
        vmScanStmt(x->tryBlock.get(), sc, inLambda);
        vmScanStmt(x->catchBlock.get(), sc, inLambda);
    } else if (auto x = dynamic_cast<DeferStmt*>(s)) {
        sc.hasExoticStmt = true;
        vmScanStmt(x->body.get(), sc, inLambda);
    } else if (auto x = dynamic_cast<CheckStmt*>(s)) {
        sc.hasExoticStmt = true;
        vmScanStmt(x->body.get(), sc, inLambda);
    } else if (dynamic_cast<BreakStmt*>(s) || dynamic_cast<ContinueStmt*>(s)) {
    } else {
        // give / record / enum / trait / impl / import / borrow / unknown
        sc.hasExoticStmt = true;
    }
}
static void vmScanExpr(Expr* e, VmScan& sc, bool inLambda) {
    if (!e) return;
    if (auto x = dynamic_cast<VarExpr*>(e)) {
        sc.refs.insert(x->name);
    } else if (auto x = dynamic_cast<AssignExpr*>(e)) {
        if (auto ve = dynamic_cast<VarExpr*>(x->target.get())) sc.refs.insert(ve->name);
        else vmScanExpr(x->target.get(), sc, inLambda);
        vmScanExpr(x->value.get(), sc, inLambda);
    } else if (auto x = dynamic_cast<BinaryExpr*>(e)) {
        vmScanExpr(x->left.get(), sc, inLambda);
        vmScanExpr(x->right.get(), sc, inLambda);
    } else if (auto x = dynamic_cast<UnaryExpr*>(e)) {
        vmScanExpr(x->operand.get(), sc, inLambda);
    } else if (auto x = dynamic_cast<MustExpr*>(e)) {
        vmScanExpr(x->operand.get(), sc, inLambda);
    } else if (auto x = dynamic_cast<CallExpr*>(e)) {
        vmScanExpr(x->callee.get(), sc, inLambda);
        for (auto& a : x->args) vmScanExpr(a.expr.get(), sc, inLambda);
    } else if (auto x = dynamic_cast<IndexExpr*>(e)) {
        vmScanExpr(x->object.get(), sc, inLambda);
        vmScanExpr(x->index.get(), sc, inLambda);
    } else if (auto x = dynamic_cast<FieldExpr*>(e)) {
        vmScanExpr(x->object.get(), sc, inLambda);
    } else if (auto x = dynamic_cast<SliceExpr*>(e)) {
        vmScanExpr(x->object.get(), sc, inLambda);
        vmScanExpr(x->start.get(), sc, inLambda);
        vmScanExpr(x->end.get(), sc, inLambda);
        vmScanExpr(x->step.get(), sc, inLambda);
    } else if (auto x = dynamic_cast<StringInterpExpr*>(e)) {
        for (auto& p : x->parts) if (!p.isLiteral) vmScanExpr(p.expr.get(), sc, inLambda);
    } else if (auto x = dynamic_cast<RangeExpr*>(e)) {
        vmScanExpr(x->start.get(), sc, inLambda);
        vmScanExpr(x->end.get(), sc, inLambda);
        vmScanExpr(x->step.get(), sc, inLambda);
    } else if (auto x = dynamic_cast<PipeExpr*>(e)) {
        vmScanExpr(x->left.get(), sc, inLambda);
        vmScanExpr(x->right.get(), sc, inLambda);
    } else if (auto x = dynamic_cast<MatchExpr*>(e)) {
        vmScanExpr(x->subject.get(), sc, inLambda);
        for (auto& arm : x->arms) {
            // Pattern bindings and the enum name in a variant pattern
            // are resolved in the materialized env; record them so
            // filtering tree vars cannot drop a shadowed local the
            // arm body assigns to, or a local namespace/enum name.
            std::function<void(const Pattern&)> scanPat =
                [&](const Pattern& pat) {
                    if (!pat.bind.empty()) sc.bound.insert(pat.bind);
                    if (!pat.rest.empty()) sc.bound.insert(pat.rest);
                    if (!pat.enumTag.empty())
                        sc.refs.insert(pat.enumTag.substr(
                            0, pat.enumTag.find('.')));
                    for (auto& el : pat.elems) scanPat(el);
                    for (auto& me : pat.mapEntries) scanPat(me.second);
                };
            scanPat(arm.pat);
            vmScanExpr(arm.guard.get(), sc, inLambda);
            vmScanExpr(arm.body.get(), sc, inLambda);
            if (arm.blockBody) vmScanStmt(arm.blockBody.get(), sc, inLambda);
        }
    } else if (auto x = dynamic_cast<IsExpr*>(e)) {
        // `x is T.Point` / `x is Color` resolve T/Color in scope.
        sc.refs.insert(x->typeName.substr(0, x->typeName.find('.')));
        vmScanExpr(x->operand.get(), sc, inLambda);
    } else if (auto x = dynamic_cast<ArrayExpr*>(e)) {
        for (auto& el : x->elems) vmScanExpr(el.expr.get(), sc, inLambda);
    } else if (auto x = dynamic_cast<MapExpr*>(e)) {
        for (auto& en : x->entries) {
            vmScanExpr(en.key.get(), sc, inLambda);
            vmScanExpr(en.value.get(), sc, inLambda);
        }
    } else if (auto x = dynamic_cast<DestructureGetExpr*>(e)) {
        vmScanExpr(x->object.get(), sc, inLambda);
        vmScanExpr(x->fallback.get(), sc, inLambda);
    } else if (auto x = dynamic_cast<PeekExpr*>(e)) {
        for (auto& a : x->args) vmScanExpr(a.expr.get(), sc, inLambda);
        vmScanExpr(x->pipeValue.get(), sc, inLambda);
    } else if (auto x = dynamic_cast<SetLiteralExpr*>(e)) {
        for (auto& el : x->elems) vmScanExpr(el.get(), sc, inLambda);
    } else if (auto x = dynamic_cast<CompExpr*>(e)) {
        vmScanExpr(x->keyExpr.get(), sc, inLambda);
        vmScanExpr(x->valueExpr.get(), sc, inLambda);
        for (auto& cl : x->clauses) {
            sc.bound.insert(cl.var);
            vmScanExpr(cl.source.get(), sc, inLambda);
            vmScanExpr(cl.guard.get(), sc, inLambda);
        }
    } else if (auto x = dynamic_cast<LambdaExpr*>(e)) {
        sc.hasLambda = true;
        for (auto& p : x->params) {
            sc.bound.insert(p.name);
            vmScanExpr(p.defaultValue.get(), sc, true);
        }
        for (auto& cl : x->needs) vmScanExpr(cl.expr.get(), sc, true);
        for (auto& cl : x->promises) vmScanExpr(cl.expr.get(), sc, true);
        vmScanStmt(x->body.get(), sc, true);
    } else if (auto x = dynamic_cast<TernaryExpr*>(e)) {
        vmScanExpr(x->cond.get(), sc, inLambda);
        vmScanExpr(x->thenE.get(), sc, inLambda);
        vmScanExpr(x->elseE.get(), sc, inLambda);
    } else if (auto x = dynamic_cast<RecordConstructExpr*>(e)) {
        if (!x->qualifier.empty()) sc.refs.insert(x->qualifier);
        sc.refs.insert(x->typeName);
        for (auto& f : x->fields) vmScanExpr(f.second.get(), sc, inLambda);
        for (auto& sp : x->spreads) vmScanExpr(sp.get(), sc, inLambda);
    } else if (!dynamic_cast<LiteralExpr*>(e)) {
        sc.unknown = true;
    }
    // LiteralExpr: nothing
}
// Names declared in this function/program (not inside a nested
// function): a nested function referencing one of these before its
// declaration point would see it through the captured env in the
// tree-walker, which slot resolution cannot reproduce — bail then.
static void vmScanDecls(Stmt* s, std::unordered_set<std::string>& out) {
    if (!s) return;
    if (auto b = dynamic_cast<BlockStmt*>(s)) {
        for (auto& st : b->stmts) vmScanDecls(st.get(), out);
    } else if (auto x = dynamic_cast<BindStmt*>(s)) {
        if (auto ve = dynamic_cast<VarExpr*>(x->target.get())) out.insert(ve->name);
    } else if (auto x = dynamic_cast<IfStmt*>(s)) {
        vmScanDecls(x->thenB.get(), out);
        vmScanDecls(x->elseB.get(), out);
    } else if (auto x = dynamic_cast<WhileStmt*>(s)) {
        vmScanDecls(x->body.get(), out);
    } else if (auto x = dynamic_cast<ForRangeStmt*>(s)) {
        out.insert(x->var);
        vmScanDecls(x->body.get(), out);
    } else if (auto x = dynamic_cast<ForEachStmt*>(s)) {
        if (!x->var.empty()) out.insert(x->var);
        for (auto& d : x->destructure) out.insert(d);
        vmScanDecls(x->body.get(), out);
    } else if (auto x = dynamic_cast<FuncDeclStmt*>(s)) {
        out.insert(x->name); // do not descend: nested function's own names
    } else if (auto x = dynamic_cast<TryCatchStmt*>(s)) {
        if (!x->catchVar.empty()) out.insert(x->catchVar);
        vmScanDecls(x->tryBlock.get(), out);
        vmScanDecls(x->catchBlock.get(), out);
    }
}
static bool vmPureExpr(Expr* e) {
    // No calls/assignments/lambdas: re-evaluating cannot run user code.
    if (!e) return true;
    if (dynamic_cast<LiteralExpr*>(e) || dynamic_cast<VarExpr*>(e)) return true;
    if (auto x = dynamic_cast<BinaryExpr*>(e))
        return x->op != "??" && vmPureExpr(x->left.get()) && vmPureExpr(x->right.get());
    if (auto x = dynamic_cast<UnaryExpr*>(e)) return vmPureExpr(x->operand.get());
    if (auto x = dynamic_cast<IndexExpr*>(e))
        return vmPureExpr(x->object.get()) && vmPureExpr(x->index.get());
    if (auto x = dynamic_cast<FieldExpr*>(e)) return vmPureExpr(x->object.get());
    if (auto x = dynamic_cast<TernaryExpr*>(e))
        return vmPureExpr(x->cond.get()) && vmPureExpr(x->thenE.get()) &&
               vmPureExpr(x->elseE.get());
    return false;
}

// ---- Compiler -------------------------------------------------------------
struct VmCompiler {
    Interpreter& I;
    VmCompiler* enclosing = nullptr;
    bool isTop = false;
    std::shared_ptr<VmChunk> chunk = std::make_shared<VmChunk>();
    bool failed = false;
    std::unordered_set<std::string> futureNames;

    struct Local {
        std::string name;
        int slot = -1; // -1 for known globals at top level
        bool isConst = false;
        bool dynamic = false;
        bool isGlobal = false;
        bool isFuncDecl = false;
        int depth = 0;
        bool isDestructure = false;
    };
    std::vector<Local> locals;
    struct Upvalue {
        std::string name;
        int kind = 0; // in enclosing frame: 0 local slot, 1 upvalue index
        int idx = 0;
        bool dynamic = false;
        bool isConst = false;
    };
    std::vector<Upvalue> upvalues;
    int scopeDepth = 0;
    int slotCount = 0;
    int tryDepth = 0;
    std::vector<int> foreachStack; // spec indices enclosing this point
    struct LoopCtx {
        std::vector<int> breaks, continues;
        int continueTarget = -1;
        int tryDepth = 0;
        size_t foreachDepth = 0;
        bool ownForeach = false;
    };
    std::vector<LoopCtx> loops;

    explicit VmCompiler(Interpreter& i) : I(i) {}

    int emitCol = 0; // column of the node being compiled (ColGuard)
    struct ColGuard {
        VmCompiler& c; int prev;
        ColGuard(VmCompiler& cc, int col) : c(cc), prev(cc.emitCol) {
            if (col > 0) c.emitCol = col;
        }
        ~ColGuard() { c.emitCol = prev; }
    };
    int emit(int op, int a, int b, int c, int line) {
        chunk->code.push_back({op, a, b, c, line, emitCol});
        return (int)chunk->code.size() - 1;
    }
    int emit(int op, int line) { return emit(op, 0, 0, 0, line); }
    void patchJump(int at, int target) { chunk->code[at].a = target; }
    int here() const { return (int)chunk->code.size(); }
    int addConst(const Value& v) {
        chunk->consts.push_back(v);
        return (int)chunk->consts.size() - 1;
    }
    int addName(const std::string& n) {
        for (size_t i = 0; i < chunk->names.size(); i++)
            if (chunk->names[i] == n) return (int)i;
        chunk->names.push_back(n);
        chunk->gcache.push_back(VmChunk::GCache{});
        return (int)chunk->names.size() - 1;
    }
    int addFieldCache() {
        chunk->fcaches.push_back(VmChunk::FieldCache{});
        return (int)chunk->fcaches.size() - 1;
    }
    int allocSlot() { return slotCount++; }
    int allocTemp() { return slotCount++; }

    void beginScope() { scopeDepth++; }
    void endScope() {
        scopeDepth--;
        while (!locals.empty() && locals.back().depth > scopeDepth)
            locals.pop_back();
    }
    Local* findLocal(const std::string& name) {
        for (int i = (int)locals.size() - 1; i >= 0; i--)
            if (locals[i].name == name) return &locals[i];
        return nullptr;
    }
    bool localInCurrentScope(const std::string& name) {
        for (int i = (int)locals.size() - 1; i >= 0; i--) {
            if (locals[i].depth < scopeDepth) break;
            if (locals[i].name == name) return true;
        }
        return false;
    }
    // Resolve a name in enclosing compilers as an upvalue of this one.
    // Returns upvalue index or -1. Sets failed on forward capture.
    int resolveUpvalue(const std::string& name) {
        if (!enclosing) return -1;
        if (Local* l = enclosing->findLocal(name)) {
            if (l->isGlobal) return -1; // top-level global: env lookup
            for (size_t i = 0; i < upvalues.size(); i++)
                if (upvalues[i].name == name) return (int)i;
            upvalues.push_back({name, 0, l->slot, l->dynamic, l->isConst});
            return (int)upvalues.size() - 1;
        }
        int outer = enclosing->resolveUpvalue(name);
        if (outer >= 0) {
            for (size_t i = 0; i < upvalues.size(); i++)
                if (upvalues[i].name == name) return (int)i;
            const Upvalue& u = enclosing->upvalues[outer];
            upvalues.push_back({name, 1, outer, u.dynamic, u.isConst});
            return (int)upvalues.size() - 1;
        }
        if (enclosing->failed) failed = true;
        // A name the enclosing function declares later (or in a
        // sibling scope) is visible to this closure through the
        // captured env in the tree-walker. Slots cannot reproduce
        // that, so the enclosing function must fall back. Top-level
        // globals are exempt: they live in the env either way, but
        // block locals of the top level are not globals.
        if (!enclosing->isTop || enclosing->scopeDepth > 0) {
            if (enclosing->futureNames.count(name)) failed = true;
        }
        // Enclosing is the top level at depth 0: the closure env is
        // the global env, so later top-level globals resolve through
        // it and later block locals are not in the chain at all.
        // Neither is a forward-capture problem.
        return -1;
    }
    std::unordered_set<std::string> topGlobals;

    struct Res {
        int kind = 2; // 0 local, 1 upvalue, 2 global, 3 known global
        int idx = -1;
        bool isConst = false;
        bool dynamic = false;
    };
    Res resolve(const std::string& name) {
        if (Local* l = findLocal(name)) {
            if (l->isGlobal) return {3, -1, l->isConst, false};
            return {0, l->slot, l->isConst, l->dynamic};
        }
        int uv = resolveUpvalue(name);
        if (uv >= 0) return {1, uv, upvalues[uv].isConst, upvalues[uv].dynamic};
        return {2, -1, false, false};
    }

    // Locals/upvalues a tree-walk subtree can observe: only names it
    // references or binds. Materializing every local made an `is`,
    // slice, match or named-arg call in a many-local function cost
    // O(locals) per operation (env entries + const set + sync-back),
    // slower than the tree-walker it was accelerating. A subtree
    // cannot observe an unreferenced local: it has no lambda (that
    // bails the whole function), no dynamic name lookup, and every
    // name it can read, assign, or resolve as a type/namespace is
    // collected by vmScanExpr/vmScanStmt into refs/bound. When the
    // scan meets a shape it does not walk, fall back to all vars.
    std::vector<VmTreeVar> treeVars(const VmScan* only = nullptr) {
        std::vector<VmTreeVar> out;
        std::unordered_set<std::string> seen;
        auto wanted = [&](const std::string& name) {
            return !only || only->unknown || only->refs.count(name) ||
                   only->bound.count(name);
        };
        for (int i = (int)locals.size() - 1; i >= 0; i--) {
            const Local& l = locals[i];
            if (l.isGlobal || seen.count(l.name) || !wanted(l.name))
                continue;
            seen.insert(l.name);
            out.push_back({l.name, 0, l.slot, l.isConst, l.dynamic});
        }
        for (size_t i = 0; i < upvalues.size(); i++) {
            if (seen.count(upvalues[i].name) ||
                !wanted(upvalues[i].name)) continue;
            seen.insert(upvalues[i].name);
            out.push_back({upvalues[i].name, 1, (int)i,
                           upvalues[i].isConst, upvalues[i].dynamic});
        }
        return out;
    }
    bool emitTreeExpr(Expr* e, int line, bool tail = false) {
        VmScan sc;
        vmScanExpr(e, sc, false);
        if (sc.hasLambda || sc.hasReturn || sc.hasExoticStmt) {
            failed = true;
            return false;
        }
        VmTreeExpr te;
        te.expr = e;
        te.vars = treeVars(&sc);
        chunk->trees.push_back(std::move(te));
        chunk->hasTree = true;
        // Tail position flows into match arms and whole call/pipe
        // subtrees, exactly as ReturnStmt arms it in the tree-walker.
        bool armTail = tail && !isTop &&
            (dynamic_cast<MatchExpr*>(e) || dynamic_cast<CallExpr*>(e) ||
             dynamic_cast<PipeExpr*>(e));
        emit(VM_TREE_EXPR, (int)chunk->trees.size() - 1, armTail ? 1 : 0, 0, line);
        return true;
    }

    bool emitTreeStmtLocal(Stmt* st, int line) {
        VmScan sc;
        vmScanStmt(st, sc, false);
        if (sc.hasLambda || sc.hasReturn || sc.hasExoticStmt) {
            failed = true;
            return false;
        }
        VmChunk::TreeStmtLocal tsl;
        tsl.stmt = st;
        tsl.vars = treeVars(&sc);
        chunk->treeStmtsLocal.push_back(std::move(tsl));
        chunk->hasTree = true;
        emit(VM_TREE_STMT_LOCAL, (int)chunk->treeStmtsLocal.size() - 1, 0, 0, line);
        return true;
    }

    // Load/store helpers. kind: 0 local, 1 upvalue, 2/3 global.
    void emitLoad(const Res& r, const std::string& name, int line) {
        if (r.kind == 0 && r.dynamic)
            emit(VM_LOAD_DYNAMIC_LOCAL, r.idx, addName(name), 0, line);
        else if (r.kind == 0) emit(VM_LOAD_LOCAL, r.idx, addName(name), 0, line);
        else if (r.kind == 1 && r.dynamic)
            emit(VM_LOAD_DYNAMIC_UPVALUE, r.idx, addName(name), 0, line);
        else if (r.kind == 1) emit(VM_LOAD_UPVALUE, r.idx, 0, 0, line);
        else emit(VM_LOAD_GLOBAL, addName(name), 0, 0, line);
    }
    // Store stack top into an existing binding (bindKind: 0 assign
    // expression messages, 1 `<-` bind messages). Const locals are
    // rejected by the caller (compile bail).
    void emitStore(const Res& r, const std::string& name, int bindKind, int line) {
        if (r.kind == 0 && r.dynamic)
            emit(VM_STORE_DYNAMIC_LOCAL, r.idx, addName(name), bindKind, line);
        else if (r.kind == 0) emit(VM_STORE_LOCAL, r.idx, 0, 0, line);
        else if (r.kind == 1 && r.dynamic)
            emit(VM_STORE_DYNAMIC_UPVALUE, r.idx, addName(name), bindKind, line);
        else if (r.kind == 1) emit(VM_STORE_UPVALUE, r.idx, 0, 0, line);
        else emit(VM_STORE_GLOBAL, addName(name), bindKind, 0, line);
    }
    void emitCheckAssign(const Res& r, const std::string& name, int line) {
        if (r.kind == 0 && r.dynamic)
            emit(VM_CHECK_DYNAMIC_LOCAL, r.idx, addName(name), 0, line);
        else if (r.kind == 1 && r.dynamic)
            emit(VM_CHECK_DYNAMIC_UPVALUE, r.idx, addName(name), 0, line);
        else if (r.kind >= 2)
            emit(VM_CHECK_GLOBAL_ASSIGN, addName(name), 0, 0, line);
        // plain local/upvalue: const already bailed at compile time
    }
    // Stack: rhs. Applies op with the binding's current value,
    // stores, pushes the result (AssignExpr semantics).
    void emitAssignOp(const Res& r, const std::string& name, int bopCodeIn,
                      const std::string& bop, int line, bool noResult = false) {
        int bopCode = bopCodeIn | (noResult ? 256 : 0);
        if (r.kind == 0 && r.dynamic)
            emit(VM_ASSIGN_OP_DYNAMIC_LOCAL, r.idx, bopCode, addName(name), line);
        else if (r.kind == 0)
            emit(VM_ASSIGN_OP_LOCAL, r.idx, bopCode, addName(bop), line);
        else if (r.kind == 1 && r.dynamic)
            emit(VM_ASSIGN_OP_DYNAMIC_UPVALUE, r.idx, bopCode, addName(name), line);
        else if (r.kind == 1)
            emit(VM_ASSIGN_OP_UPVALUE, r.idx, bopCode, addName(bop), line);
        else
            emit(VM_ASSIGN_OP_GLOBAL, addName(name), bopCode, addName(bop), line);
        (void)bop;
    }
    // Stack: rhs. `x <- x + rhs` append-or-add, no result pushed.
    void emitAppend(const Res& r, const std::string& name, int line, int opCol = 0) {
        if (r.kind == 0 && r.dynamic)
            emit(VM_APPEND_DYNAMIC_LOCAL, r.idx, addName(name), opCol, line);
        else if (r.kind == 0) emit(VM_APPEND_LOCAL, r.idx, 0, opCol, line);
        else if (r.kind == 1 && r.dynamic)
            emit(VM_APPEND_DYNAMIC_UPVALUE, r.idx, addName(name), opCol, line);
        else if (r.kind == 1) emit(VM_APPEND_UPVALUE, r.idx, 0, opCol, line);
        else emit(VM_APPEND_GLOBAL, addName(name), 0, opCol, line);
    }

    bool compileFunctionBody(const std::vector<Param>& params,
                             const std::shared_ptr<BlockStmt>& body);
    bool compileNested(const std::string& name, const std::vector<Param>& params,
                       const std::string& returnType,
                       const std::vector<ContractClause>& needs,
                       const std::vector<ContractClause>& promises,
                       bool touchesDeclared, int touchesMask,
                       const std::shared_ptr<BlockStmt>& body, int line,
                       int& tplIdx);
    bool compileExpr(Expr* e, bool tail = false, bool noResult = false);
    int compileCondJumpFalse(Expr* e, int line);
    void patchCondJump(int at, int target);
    bool compileCall(CallExpr* e, bool tail, int pipeTemp);
    bool compileStmt(Stmt* s, bool directTop = false);
    bool compileBlock(BlockStmt* b);
};

static bool vmCapturesName(VmCompiler* c, const std::string& name) {
    for (VmCompiler* x = c; x; x = x->enclosing) {
        if (auto* l = x->findLocal(name)) return !l->isGlobal;
        for (auto& u : x->upvalues) if (u.name == name) return true;
        if (x->futureNames.count(name) && !x->topGlobals.count(name) &&
            !(x->isTop && x->scopeDepth == 0))
            return true;
        if (x->isTop) break;
    }
    return false;
}

bool VmCompiler::compileFunctionBody(const std::vector<Param>& params,
                                     const std::shared_ptr<BlockStmt>& body) {
    chunk->numParams = (int)params.size();
    if (body) vmScanDecls(body.get(), futureNames);
    scopeDepth = 0;
    for (auto& p : params) {
        int slot = allocSlot();
        locals.push_back({p.name, slot, false, false, false, false, 0});
    }
    if (body && !compileBlock(body.get())) return false;
    emit(VM_NIL, body ? body->line : 1);
    emit(VM_RETURN, body ? body->line : 1);
    chunk->numSlots = slotCount;
    return !failed;
}

bool VmCompiler::compileNested(const std::string& name,
                               const std::vector<Param>& params,
                               const std::string& returnType,
                               const std::vector<ContractClause>& needs,
                               const std::vector<ContractClause>& promises,
                               bool touchesDeclared, int touchesMask,
                               const std::shared_ptr<BlockStmt>& body, int line,
                               int& tplIdx) {
    // Parameter defaults and contract clauses are evaluated by the
    // tree-walker in an env whose parent is the closure env. A VM
    // closure's env is the base (global/module) env, so a default or
    // clause referencing an enclosing local cannot work: fall back.
    {
        VmScan sc;
        for (auto& p : params) vmScanExpr(p.defaultValue.get(), sc, true);
        for (auto& cl : needs) vmScanExpr(cl.expr.get(), sc, true);
        for (auto& cl : promises) vmScanExpr(cl.expr.get(), sc, true);
        std::unordered_set<std::string> paramNames;
        for (auto& p : params) paramNames.insert(p.name);
        for (auto& ref : sc.refs) {
            if (paramNames.count(ref)) continue;
            if (vmCapturesName(this, ref)) { failed = true; return false; }
        }
    }
    VmCompiler child(I);
    child.enclosing = this;
    bool ok = child.compileFunctionBody(params, body);
    VmClosureTpl tpl;
    tpl.name = name;
    tpl.params = params;
    tpl.returnType = returnType;
    tpl.needs = needs;
    tpl.promises = promises;
    tpl.touchesDeclared = touchesDeclared;
    tpl.touchesMask = touchesMask;
    tpl.line = line;
    tpl.body = body;
    if (ok && !child.failed) {
        tpl.chunk = child.chunk;
        for (auto& u : child.upvalues)
            tpl.upvalues.push_back({u.kind, u.idx, u.dynamic ? 1 : 0});
        if (child.chunk->hasTree) chunk->hasTree = true;
        I.vmFnCompiled++;
        if (child.chunk->hasTree) I.vmFnTree++;
    } else {
        // Tree-walk closure: only sound if it captures no enclosing
        // local (its env will be the base env, not the block env).
        VmScan sc;
        for (auto& p : params) {
            sc.bound.insert(p.name);
            vmScanExpr(p.defaultValue.get(), sc, true);
        }
        for (auto& cl : needs) vmScanExpr(cl.expr.get(), sc, true);
        for (auto& cl : promises) vmScanExpr(cl.expr.get(), sc, true);
        if (body) vmScanStmt(body.get(), sc, true);
        // No bound-name subtraction: a name bound in an inner scope
        // but read in an outer one still captures, and telling
        // those apart needs full scope analysis. Conservative.
        for (auto& ref : sc.refs) {
            if (vmCapturesName(this, ref)) { failed = true; return false; }
        }
        tpl.treeOnly = true;
        chunk->hasTree = true;
        I.vmFnFallback++;
    }
    chunk->closures.push_back(std::move(tpl));
    tplIdx = (int)chunk->closures.size() - 1;
    return true;
}

bool VmCompiler::compileBlock(BlockStmt* b) {
    if (b->line == -1) { // flat block: shares the parent scope
        for (auto& s : b->stmts) if (!compileStmt(s.get())) return false;
        return true;
    }
    beginScope();
    for (auto& s : b->stmts) {
        if (!compileStmt(s.get())) { endScope(); return false; }
    }
    endScope();
    return true;
}

bool VmCompiler::compileCall(CallExpr* e, bool tail, int pipeTemp) {
    bool simpleArgs = true;
    for (auto& a : e->args) if (!a.name.empty() || a.spread) simpleArgs = false;
    if (!simpleArgs) return false; // caller tree-walks the whole call
    int argc = (int)e->args.size() + (pipeTemp >= 0 ? 1 : 0);
    if (auto fe = dynamic_cast<FieldExpr*>(e->callee.get())) {
        if (fe->optional || !vmPureExpr(fe->object.get())) return false;
        if (!compileExpr(fe->object.get())) return false;
        if (pipeTemp >= 0) emit(VM_LOAD_LOCAL, pipeTemp, 0, 0, e->line);
        for (auto& a : e->args) if (!compileExpr(a.expr.get())) return false;
        emit(tail ? VM_TAIL_METHOD_CALL : VM_METHOD_CALL,
             addName(fe->field), argc, addFieldCache(), e->line);
        return true;
    }
    if (!compileExpr(e->callee.get())) return false;
    if (pipeTemp >= 0) emit(VM_LOAD_LOCAL, pipeTemp, 0, 0, e->line);
    for (auto& a : e->args) if (!compileExpr(a.expr.get())) return false;
    emit(tail ? VM_TAIL_CALL : VM_CALL, argc, 0, 0, e->line);
    return true;
}

int VmCompiler::compileCondJumpFalse(Expr* e, int line) {
    ColGuard colGuard(*this, e->col);
    if (auto x = dynamic_cast<BinaryExpr*>(e)) {
        if (x->opCode == OP_LT || x->opCode == OP_LE || x->opCode == OP_GT ||
            x->opCode == OP_GE || x->opCode == OP_EQ || x->opCode == OP_NE) {
            if (auto ve = dynamic_cast<VarExpr*>(x->left.get()))
                if (auto lit = dynamic_cast<LiteralExpr*>(x->right.get())) {
                    Res r = resolve(ve->name);
                    if (!failed && r.kind == 0 && !r.dynamic &&
                        r.idx < chunk->numParams)
                        return emit(VM_CMP_LOCAL_CONST_JUMP_FALSE, r.idx, 0,
                                    x->opCode | (addConst(lit->value) << 8),
                                    line);
                }
            if (!compileExpr(x->left.get())) return -1;
            if (!compileExpr(x->right.get())) return -1;
            return emit(VM_CMP_JUMP_FALSE, x->opCode, 0, addName(x->op), line);
        }
    }
    if (!compileExpr(e)) return -1;
    return emit(VM_JUMP_IF_FALSE, 0, 0, 0, line);
}
void VmCompiler::patchCondJump(int at, int target) {
    if (chunk->code[at].op == VM_CMP_JUMP_FALSE ||
        chunk->code[at].op == VM_CMP_LOCAL_CONST_JUMP_FALSE)
        chunk->code[at].b = target;
    else chunk->code[at].a = target;
}

bool VmCompiler::compileExpr(Expr* e, bool tail, bool noResult) {
    if (failed) return false;
    ColGuard colGuard(*this, e->col);
    if (auto x = dynamic_cast<LiteralExpr*>(e)) {
        emit(VM_CONST, addConst(x->value), 0, 0, x->line);
        return true;
    }
    if (auto x = dynamic_cast<VarExpr*>(e)) {
        Res r = resolve(x->name);
        if (failed) return false;
        emitLoad(r, x->name, x->line);
        return true;
    }
    if (auto x = dynamic_cast<AssignExpr*>(e)) {
        if (auto ve = dynamic_cast<VarExpr*>(x->target.get())) {
            Res r = resolve(ve->name);
            if (failed) return false;
            if (r.kind <= 1 && r.isConst) {
                // `x := 1; x += 2;` is a runtime error when reached,
                // not a reason to tree-walk the whole function (the
                // branch may never run). The tree-walker checks the
                // binding before evaluating the rhs; mirror that.
                emit(VM_THROW_BIND_ERROR, addName(ve->name), 1, 0, x->line);
                return true;
            }
            if (r.kind >= 1 && r.dynamic && x->bopCode == OP_OTHER) {
                failed = true; return false;
            }
            if (r.kind >= 2 && x->bopCode == OP_OTHER) {
                failed = true; return false;
            }
            int enc = x->bopCode | (noResult ? 256 : 0);
            bool canFuse = x->bopCode != OP_OTHER;
            bool fusableRhs = canFuse &&
                (dynamic_cast<LiteralExpr*>(x->value.get()) ||
                 dynamic_cast<VarExpr*>(x->value.get()));
            // Fused global assign-op opcodes check the target
            // themselves before loading the rhs; other paths need
            // the check before rhs evaluation.
            if (!(r.kind >= 2 && fusableRhs))
                emitCheckAssign(r, ve->name, x->line);
            if (canFuse) if (auto lit = dynamic_cast<LiteralExpr*>(x->value.get())) {
                if (r.kind == 0 && !r.dynamic) {
                    emit(VM_ASSIGN_OP_LOCAL_CONST, r.idx, enc,
                         addConst(lit->value), x->line);
                    return true;
                }
                if (r.kind >= 2) {
                    emit(VM_ASSIGN_OP_GLOBAL_CONST, addName(ve->name), enc,
                         addConst(lit->value), x->line);
                    return true;
                }
            }
            if (canFuse) if (auto rv = dynamic_cast<VarExpr*>(x->value.get())) {
                Res rr = resolve(rv->name);
                if (failed) return false;
                bool rhsLocal = rr.kind == 0 && !rr.dynamic &&
                    !(findLocal(rv->name) && findLocal(rv->name)->isDestructure);
                if (r.kind == 0 && !r.dynamic && rhsLocal) {
                    emit(VM_ASSIGN_OP_LOCAL_VAR, r.idx, enc, rr.idx, x->line);
                    return true;
                }
                if (r.kind == 0 && !r.dynamic && rr.kind >= 2) {
                    emit(VM_ASSIGN_OP_LOCAL_GLOBAL, r.idx, enc,
                         addName(rv->name), x->line);
                    return true;
                }
                if (r.kind >= 2 && rhsLocal) {
                    emit(VM_ASSIGN_OP_GLOBAL_LOCAL, addName(ve->name), enc,
                         rr.idx, x->line);
                    return true;
                }
                if (r.kind >= 2 && rr.kind >= 2) {
                    emit(VM_ASSIGN_OP_GLOBAL_VAR, addName(ve->name), enc,
                         addName(rv->name), x->line);
                    return true;
                }
            }
            if (!compileExpr(x->value.get())) return false;
            emitAssignOp(r, ve->name, x->bopCode, x->bop, x->line, noResult);
            return true;
        }
        if (auto ie = dynamic_cast<IndexExpr*>(x->target.get())) {
            // Replicate the tree-walker: read current, evaluate rhs,
            // apply, then re-evaluate root+indices for the write.
            // Only when root/indices are pure (no user code runs).
            std::vector<IndexExpr*> chain;
            Expr* root = ie;
            while (auto cur = dynamic_cast<IndexExpr*>(root)) {
                chain.push_back(cur);
                root = cur->object.get();
            }
            std::reverse(chain.begin(), chain.end());
            if (!vmPureExpr(root)) {
                if (!emitTreeExpr(e, x->line, tail)) return false;
                if (noResult) emit(VM_POP, x->line);
                return true;
            }
            for (auto* c : chain)
                if (!vmPureExpr(c->index.get())) {
                    if (!emitTreeExpr(e, x->line, tail)) return false;
                    if (noResult) emit(VM_POP, x->line);
                    return true;
                }
            if (!compileExpr(ie)) return false; // current value
            if (!compileExpr(x->value.get())) return false;
            emit(VM_BINARY, x->bopCode, addName(x->bop), 0, x->line);
            if (!compileExpr(root)) return false;
            for (auto* c : chain) if (!compileExpr(c->index.get())) return false;
            // INDEX_SET_CHAIN leaves the stored value on the stack:
            // stack was [newValue, root, idx...] -> [newValue].
            emit(VM_INDEX_SET_CHAIN, (int)chain.size(), 0, 0, x->line);
            if (noResult) emit(VM_POP, x->line);
            return true;
        }
        // Field/other assign-op: tree-walk (it errors there).
        if (!emitTreeExpr(e, x->line, tail)) return false;
        if (noResult) emit(VM_POP, x->line);
        return true;
    }
    if (auto x = dynamic_cast<BinaryExpr*>(e)) {
        if (x->opCode == OP_AND) {
            if (!compileExpr(x->left.get())) return false;
            int jf = emit(VM_JUMP_IF_FALSE, 0, 0, 0, x->line);
            if (!compileExpr(x->right.get())) return false;
            emit(VM_TRUTHY, x->line);
            int jend = emit(VM_JUMP, 0, 0, 0, x->line);
            patchJump(jf, here());
            emit(VM_CONST, addConst(Value::Bool(false)), 0, 0, x->line);
            patchJump(jend, here());
            return true;
        }
        if (x->opCode == OP_OR) {
            if (!compileExpr(x->left.get())) return false;
            int jt = emit(VM_JUMP_IF_TRUE, 0, 0, 0, x->line);
            if (!compileExpr(x->right.get())) return false;
            emit(VM_TRUTHY, x->line);
            int jend = emit(VM_JUMP, 0, 0, 0, x->line);
            patchJump(jt, here());
            emit(VM_CONST, addConst(Value::Bool(true)), 0, 0, x->line);
            patchJump(jend, here());
            return true;
        }
        if (x->opCode == OP_COALESCE) {
            if (!compileExpr(x->left.get())) return false;
            emit(VM_DUP, x->line);
            int jnn = emit(VM_JUMP_IF_NOT_NIL, 0, 0, 0, x->line);
            emit(VM_POP, x->line);
            if (!compileExpr(x->right.get(), tail)) return false;
            patchJump(jnn, here());
            return true;
        }
        if (x->opCode != OP_OTHER)
            if (auto ve = dynamic_cast<VarExpr*>(x->left.get()))
                if (auto lit = dynamic_cast<LiteralExpr*>(x->right.get())) {
                    Res r = resolve(ve->name);
                    if (!failed && r.kind == 0 && !r.dynamic &&
                        r.idx < chunk->numParams) {
                        emit(VM_BINARY_LOCAL_CONST, r.idx,
                             addConst(lit->value), x->opCode, x->line);
                        return true;
                    }
                }
        if (!compileExpr(x->left.get())) return false;
        if (!compileExpr(x->right.get())) return false;
        emit(VM_BINARY, x->opCode, addName(x->op), 0, x->line);
        return true;
    }
    if (auto x = dynamic_cast<UnaryExpr*>(e)) {
        if (!compileExpr(x->operand.get())) return false;
        emit(VM_UNARY, addName(x->op), 0, 0, x->line);
        return true;
    }
    if (auto x = dynamic_cast<MustExpr*>(e)) {
        emit(VM_MUST_CHECK, x->line);
        if (!compileExpr(x->operand.get())) return false;
        emit(VM_MUST, x->line);
        return true;
    }
    if (auto x = dynamic_cast<CallExpr*>(e)) {
        // Peek at compilability without emitting: named/spread args
        // or an impure method receiver tree-walk as one subtree.
        bool simpleArgs = true;
        for (auto& a : x->args) if (!a.name.empty() || a.spread) simpleArgs = false;
        bool methodOk = true;
        if (auto fe = dynamic_cast<FieldExpr*>(x->callee.get()))
            methodOk = !fe->optional && vmPureExpr(fe->object.get());
        if (!simpleArgs || !methodOk) return emitTreeExpr(e, x->line, tail);
        return compileCall(x, tail, -1);
    }
    if (auto x = dynamic_cast<PipeExpr*>(e)) {
        if (auto call = dynamic_cast<CallExpr*>(x->right.get())) {
            bool simpleArgs = true;
            for (auto& a : call->args)
                if (!a.name.empty() || a.spread) simpleArgs = false;
            bool methodOk = true;
            if (auto fe = dynamic_cast<FieldExpr*>(call->callee.get()))
                methodOk = !fe->optional && vmPureExpr(fe->object.get());
            if (!simpleArgs || !methodOk) return emitTreeExpr(e, x->line, tail);
        }
        int temp = allocTemp();
        if (!compileExpr(x->left.get())) return false;
        emit(VM_STORE_LOCAL, temp, 0, 0, x->line);
        if (auto call = dynamic_cast<CallExpr*>(x->right.get())) {
            bool simpleArgs = true;
            for (auto& a : call->args)
                if (!a.name.empty() || a.spread) simpleArgs = false;
            bool methodOk = true;
            if (auto fe = dynamic_cast<FieldExpr*>(call->callee.get()))
                methodOk = !fe->optional && vmPureExpr(fe->object.get());
            if (simpleArgs && methodOk) return compileCall(call, tail, temp);
            failed = true; // unreachable: checked above
            return false;
        }
        if (!compileExpr(x->right.get())) return false;
        emit(VM_LOAD_LOCAL, temp, 0, 0, x->line);
        emit(tail ? VM_TAIL_CALL : VM_CALL, 1, 0, 0, x->line);
        return true;
    }
    if (auto x = dynamic_cast<IndexExpr*>(e)) {
        if (!compileExpr(x->object.get())) return false;
        if (!compileExpr(x->index.get())) return false;
        emit(VM_INDEX, x->line);
        return true;
    }
    if (auto x = dynamic_cast<FieldExpr*>(e)) {
        if (!compileExpr(x->object.get())) return false;
        emit(VM_FIELD, addName(x->field), x->optional ? 1 : 0,
             addFieldCache(), x->line);
        return true;
    }
    if (auto x = dynamic_cast<RangeExpr*>(e)) {
        if (!compileExpr(x->start.get())) return false;
        if (!compileExpr(x->end.get())) return false;
        if (x->step && !compileExpr(x->step.get())) return false;
        emit(VM_RANGE, x->inclusive ? 1 : 0, x->step ? 1 : 0, 0, x->line);
        return true;
    }
    if (auto x = dynamic_cast<StringInterpExpr*>(e)) {
        int n = 0;
        for (auto& p : x->parts) {
            if (p.isLiteral) {
                emit(VM_CONST, addConst(Value::Str(p.text)), 0, 0, x->line);
            } else {
                if (!compileExpr(p.expr.get())) return false;
                if (!p.spec.empty())
                    emit(VM_FORMAT, addName(p.spec), 0, 0, x->line);
                else
                    emit(VM_TOSTRING, x->line);
            }
            n++;
        }
        if (n == 0) emit(VM_CONST, addConst(Value::Str("")), 0, 0, x->line);
        else if (n > 1) emit(VM_CONCAT, n, 0, 0, x->line);
        return true;
    }
    if (auto x = dynamic_cast<ArrayExpr*>(e)) {
        emit(VM_NEW_ARRAY, x->line);
        for (auto& el : x->elems) {
            if (!compileExpr(el.expr.get())) return false;
            emit(el.spread ? VM_ARRAY_SPREAD : VM_ARRAY_PUSH, x->line);
        }
        return true;
    }
    if (auto x = dynamic_cast<MapExpr*>(e)) {
        int tempM = allocTemp();
        int tempE = allocTemp();
        emit(VM_NEW_MAP, x->line);
        emit(VM_STORE_LOCAL, tempM, 0, 0, x->line);
        emit(VM_NEW_MAP, x->line);
        emit(VM_STORE_LOCAL, tempE, 0, 0, x->line);
        for (auto& en : x->entries) {
            if (en.spread) {
                if (!compileExpr(en.value.get())) return false;
                emit(VM_MAP_SPREAD, tempM, 0, 0, x->line);
            } else {
                if (!compileExpr(en.key.get())) return false;
                if (!compileExpr(en.value.get())) return false;
                emit(VM_MAP_PUT, tempM, tempE, 0, x->line);
            }
        }
        emit(VM_LOAD_LOCAL, tempM, 0, 0, x->line);
        return true;
    }
    if (auto x = dynamic_cast<SetLiteralExpr*>(e)) {
        emit(VM_NEW_SET, x->line);
        for (auto& el : x->elems) {
            if (!compileExpr(el.get())) return false;
            emit(VM_SET_ADD, x->line);
        }
        return true;
    }
    if (auto x = dynamic_cast<LambdaExpr*>(e)) {
        int tplIdx = -1;
        if (!compileNested("<lambda>", x->params, x->returnType, x->needs,
                           x->promises, x->touchesDeclared, x->touchesMask,
                           x->body, x->line, tplIdx))
            return false;
        emit(VM_CLOSURE, tplIdx, 0, 0, x->line);
        return true;
    }
    if (auto x = dynamic_cast<TernaryExpr*>(e)) {
        int jf = compileCondJumpFalse(x->cond.get(), x->line);
        if (jf < 0) return false;
        if (!compileExpr(x->thenE.get(), tail)) return false;
        int jend = emit(VM_JUMP, 0, 0, 0, x->line);
        patchCondJump(jf, here());
        if (!compileExpr(x->elseE.get(), tail)) return false;
        patchJump(jend, here());
        return true;
    }
    // Match / comprehension / slice / is / peek / record construct /
    // destructure-get / anything new: tree-walk this subtree.
    return emitTreeExpr(e, e->line, tail);
}

bool VmCompiler::compileStmt(Stmt* s, bool directTop) {
    if (failed) return false;
    ColGuard colGuard(*this, s->col);
    if (auto x = dynamic_cast<BlockStmt*>(s)) return compileBlock(x);
    if (auto x = dynamic_cast<ExprStmt*>(s)) {
        if (dynamic_cast<AssignExpr*>(x->expr.get())) {
            return compileExpr(x->expr.get(), false, true);
        }
        if (!compileExpr(x->expr.get())) return false;
        emit(VM_POP, x->line);
        return true;
    }
    if (auto x = dynamic_cast<BindStmt*>(s)) {
        // s <- s + text append fast path (mirrors BindStmt::exec):
        // only when the right side cannot run user code.
        if (x->op == "<-" && (x->type.empty() || x->type == "str" || x->type == "any")) {
            if (auto ve0 = dynamic_cast<VarExpr*>(x->target.get())) {
                if (auto be = dynamic_cast<BinaryExpr*>(x->value.get())) {
                    if (be->op == "+") {
                        if (auto lv = dynamic_cast<VarExpr*>(be->left.get())) {
                            if (lv->name == ve0->name && vmPureExpr(be->right.get())) {
                                Res r = resolve(ve0->name);
                                if (failed) return false;
                                if (r.kind <= 1 && r.isConst) {
                                    // General bind below evaluates the
                                    // rhs, then throws the const error.
                                } else if (r.kind == 2) {
                                    // Unknown name: the tree-walker's
                                    // fast path needs an existing owner;
                                    // without one it errors on the read.
                                    // Dynamic bind below handles both.
                                } else {
                                    if (!compileExpr(be->right.get())) return false;
                                    emitAppend(r, ve0->name, x->line, be->col);
                                    return true;
                                }
                            }
                        }
                    }
                }
            }
        }
        if (auto ve = dynamic_cast<VarExpr*>(x->target.get())) {
            if (x->op == ":=") {
                if (isTop && scopeDepth == 0) {
                    if (!compileExpr(x->value.get())) return false;
                    if (!x->type.empty() && x->type != "any")
                        emit(VM_CHECK_TYPE, addName(x->type), 0, 0, x->line);
                    emit(VM_DEFINE_GLOBAL, addName(ve->name), 0, 0, x->line);
                    if (!findLocal(ve->name))
                        locals.push_back({ve->name, -1, true, false, true, false, 0});
                    return true;
                }
                if (localInCurrentScope(ve->name)) {
                    // Redeclaring with := in one scope errors when
                    // reached (after rhs + type check, as in
                    // BindStmt::exec); it must not push the whole
                    // function off the VM.
                    Local* existing = findLocal(ve->name);
                    if (!compileExpr(x->value.get())) return false;
                    if (!x->type.empty() && x->type != "any")
                        emit(VM_CHECK_TYPE, addName(x->type), 0, 0, x->line);
                    emit(VM_THROW_BIND_ERROR, addName(ve->name),
                         (existing && existing->isConst) ? 2 : 5, 0,
                         x->line);
                    return true;
                }
                if (!compileExpr(x->value.get())) return false;
                if (!x->type.empty() && x->type != "any")
                    emit(VM_CHECK_TYPE, addName(x->type), 0, 0, x->line);
                int slot = allocSlot();
                locals.push_back({ve->name, slot, true, false, false, false, scopeDepth});
                emit(VM_DEFINE_LOCAL, slot, 0, 0, x->line);
                return true;
            }
            // `<-`
            Res r = resolve(ve->name);
            if (failed) return false;
            if (r.kind <= 1 && r.isConst) {
                // `x := 1; x <- 2;` errors when reached (rhs and type
                // check first, as in BindStmt::exec), but mixing :=
                // declarations with a later <- in a branch that may
                // not run must not tree-walk the whole function.
                if (!compileExpr(x->value.get())) return false;
                if (!x->type.empty() && x->type != "any")
                    emit(VM_CHECK_TYPE, addName(x->type), 0, 0, x->line);
                emit(VM_THROW_BIND_ERROR, addName(ve->name), 0, 0, x->line);
                return true;
            }
            if (!compileExpr(x->value.get())) return false;
            if (!x->type.empty() && x->type != "any")
                emit(VM_CHECK_TYPE, addName(x->type), 0, 0, x->line);
            if (r.kind == 2) {
                if (isTop && scopeDepth == 0) {
                    emit(VM_BIND_GLOBAL, addName(ve->name), 0, 0, x->line);
                    locals.push_back({ve->name, -1, false, false, true, false, 0});
                } else {
                    int slot = allocSlot();
                    locals.push_back({ve->name, slot, false, true, false, false, scopeDepth});
                    emit(VM_BIND_DYNAMIC_LOCAL, slot, addName(ve->name), 0, x->line);
                }
                return true;
            }
            emitStore(r, ve->name, 1, x->line);
            return true;
        }
        if (auto ie = dynamic_cast<IndexExpr*>(x->target.get())) {
            if (x->op == ":=") {
                if (!compileExpr(x->value.get())) return false;
                if (!x->type.empty() && x->type != "any")
                    emit(VM_CHECK_TYPE, addName(x->type), 0, 0, x->line);
                emit(VM_THROW_BIND_ERROR, addName(""), 3, 0, x->line);
                return true;
            }
            std::vector<IndexExpr*> chain;
            Expr* root = ie;
            while (auto cur = dynamic_cast<IndexExpr*>(root)) {
                chain.push_back(cur);
                root = cur->object.get();
            }
            std::reverse(chain.begin(), chain.end());
            if (!compileExpr(x->value.get())) return false;
            if (!x->type.empty() && x->type != "any")
                emit(VM_CHECK_TYPE, addName(x->type), 0, 0, x->line);
            if (!compileExpr(root)) return false;
            for (auto* c : chain) if (!compileExpr(c->index.get())) return false;
            emit(VM_INDEX_SET_CHAIN, (int)chain.size(), 0, 0, x->line);
            emit(VM_POP, x->line);
            return true;
        }
        if (auto fe = dynamic_cast<FieldExpr*>(x->target.get())) {
            if (x->op == ":=") {
                if (!compileExpr(x->value.get())) return false;
                if (!x->type.empty() && x->type != "any")
                    emit(VM_CHECK_TYPE, addName(x->type), 0, 0, x->line);
                emit(VM_THROW_BIND_ERROR, addName(""), 4, 0, x->line);
                return true;
            }
            if (!compileExpr(x->value.get())) return false;
            if (!x->type.empty() && x->type != "any")
                emit(VM_CHECK_TYPE, addName(x->type), 0, 0, x->line);
            if (!compileExpr(fe->object.get())) return false;
            emit(VM_FIELD_SET, addName(fe->field), 0, 0, x->line);
            return true;
        }
        // Slice assignment (and any other bind target shape):
        // tree-walk this one statement with materialized locals.
        return emitTreeStmtLocal(s, x->line);
    }
    if (auto x = dynamic_cast<IfStmt*>(s)) {
        int jf = compileCondJumpFalse(x->cond.get(), x->line);
        if (jf < 0) return false;
        if (!compileBlock(x->thenB.get())) return false;
        if (x->elseB) {
            int jend = emit(VM_JUMP, 0, 0, 0, x->line);
            patchCondJump(jf, here());
            if (!compileStmt(x->elseB.get())) return false;
            patchJump(jend, here());
        } else {
            patchCondJump(jf, here());
        }
        return true;
    }
    if (auto x = dynamic_cast<WhileStmt*>(s)) {
        int condAt = here();
        int jf = compileCondJumpFalse(x->cond.get(), x->line);
        if (jf < 0) return false;
        loops.push_back(LoopCtx{});
        loops.back().continueTarget = condAt;
        loops.back().tryDepth = tryDepth;
        loops.back().foreachDepth = foreachStack.size();
        bool ok = compileBlock(x->body.get());
        LoopCtx ctx = std::move(loops.back());
        loops.pop_back();
        if (!ok) return false;
        emit(VM_JUMP, condAt, 0, 0, x->line);
        patchCondJump(jf, here());
        for (int b : ctx.breaks) patchJump(b, here());
        return true;
    }
    if (auto x = dynamic_cast<ForRangeStmt*>(s)) {
        if (!compileExpr(x->start.get())) return false;
        if (!compileExpr(x->end.get())) return false;
        if (x->step && !compileExpr(x->step.get())) return false;
        int base = allocTemp(); // temps: start, step, count, k
        allocTemp(); allocTemp(); allocTemp();
        beginScope();
        int varSlot = allocSlot();
        locals.push_back({x->var, varSlot, false, false, false, false, scopeDepth});
        int flags = (x->inclusive ? 1 : 0) | (x->step ? 2 : 0) |
                    (x->var == "__times" ? 4 : 0);
        emit(VM_FOR_RANGE_INIT, base, varSlot, flags, x->line);
        int nextAt = here();
        int jend = emit(VM_FOR_RANGE_NEXT, base, varSlot, 0, x->line);
        loops.push_back(LoopCtx{});
        loops.back().continueTarget = nextAt;
        loops.back().tryDepth = tryDepth;
        loops.back().foreachDepth = foreachStack.size();
        bool ok = compileBlock(x->body.get());
        LoopCtx ctx = std::move(loops.back());
        loops.pop_back();
        endScope();
        if (!ok) return false;
        emit(VM_JUMP, nextAt, 0, 0, x->line);
        chunk->code[jend].c = here(); // FOR_RANGE_NEXT end target is in c
        for (int b : ctx.breaks) patchJump(b, here());
        return true;
    }
    if (auto x = dynamic_cast<ForEachStmt*>(s)) {
        if (!compileExpr(x->iterable.get())) return false;
        VmForeachSpec spec;
        spec.stateIdx = chunk->numIterStates++;
        spec.stmt = s;
        beginScope();
        if (!x->destructure.empty()) {
            for (auto& d : x->destructure) {
                int slot = allocSlot();
                locals.push_back({d, slot, false, false, false, false, scopeDepth, true});
                spec.destructure.push_back(slot);
            }
        } else {
            spec.varSlot = allocSlot();
            locals.push_back({x->var, spec.varSlot, false, false, false, false, scopeDepth});
        }
        chunk->foreachs.push_back(spec);
        int specIdx = (int)chunk->foreachs.size() - 1;
        int initAt = emit(VM_FOREACH_INIT, specIdx, 0, 0, x->line);
        int nextAt = here();
        int jend = emit(VM_FOREACH_NEXT, specIdx, 0, 0, x->line);
        chunk->code[jend].b = 0; // end target patched below (in c)
        loops.push_back(LoopCtx{});
        loops.back().continueTarget = nextAt;
        loops.back().tryDepth = tryDepth;
        loops.back().foreachDepth = foreachStack.size();
        loops.back().ownForeach = true;
        foreachStack.push_back(specIdx);
        bool ok = compileBlock(x->body.get());
        foreachStack.pop_back();
        LoopCtx ctx = std::move(loops.back());
        loops.pop_back();
        endScope();
        if (!ok) return false;
        emit(VM_JUMP, nextAt, 0, 0, x->line);
        int endAt = here();
        chunk->code[jend].c = endAt;
        chunk->code[initAt].b = endAt; // flow path jumps straight here
        for (int b : ctx.breaks) patchJump(b, endAt);
        return true;
    }
    if (auto x = dynamic_cast<FuncDeclStmt*>(s)) {
        if (x->isFlow) {
            // Flows run on the tree-walker; only sound as a VM
            // closure if the body captures no enclosing local.
            VmScan sc;
            for (auto& p : x->params) {
                sc.bound.insert(p.name);
                vmScanExpr(p.defaultValue.get(), sc, true);
            }
            if (x->body) vmScanStmt(x->body.get(), sc, true);
            for (auto& ref : sc.refs) {
                if (vmCapturesName(this, ref)) { failed = true; return false; }
            }
            VmClosureTpl tpl;
            tpl.treeOnly = true;
            tpl.isFlow = true;
            tpl.name = x->name;
            tpl.params = x->params;
            tpl.returnType = x->returnType;
            tpl.needs = x->needs;
            tpl.promises = x->promises;
            tpl.touchesDeclared = x->touchesDeclared;
            tpl.touchesMask = x->touchesMask;
            tpl.line = x->line;
            tpl.body = x->body;
            chunk->closures.push_back(std::move(tpl));
            chunk->hasTree = true;
            int tplIdx = (int)chunk->closures.size() - 1;
            emit(VM_CLOSURE, tplIdx, 0, 0, x->line);
        } else {
            // Declare the name before compiling the body so the
            // function can call itself (recursion through its cell).
            bool topGlobal = isTop && scopeDepth == 0;
            int slot = -1;
            size_t localPos = 0;
            if (!topGlobal) {
                if (Local* existing = findLocal(x->name)) {
                    if (existing->depth == scopeDepth && existing->isFuncDecl) {
                        // Redeclaring replaces the env binding; an
                        // old closure's recursion would see the new
                        // function in the tree-walker but its own
                        // cell on the VM. Fall back.
                        failed = true; return false;
                    } else if (existing->depth == scopeDepth) {
                        failed = true; return false;
                    }
                }
                if (slot < 0) {
                    slot = allocSlot();
                    locals.push_back({x->name, slot, true, false, false, true, scopeDepth});
                    localPos = locals.size() - 1;
                }
            }
            int tplIdx = -1;
            if (!compileNested(x->name, x->params, x->returnType, x->needs,
                               x->promises, x->touchesDeclared, x->touchesMask,
                               x->body, x->line, tplIdx))
                return false;
            (void)localPos;
            // Fresh cell per execution (loop iterations), then the
            // closure captures it and DEFINE_FUNC_LOCAL fills it, so
            // recursion through the upvalue sees the function.
            if (!topGlobal) emit(VM_RESET_CELL, slot, 0, 0, x->line);
            emit(VM_CLOSURE, tplIdx, 0, 0, x->line);
            if (topGlobal) {
                emit(VM_DEFINE_FUNC_GLOBAL, addName(x->name), 0, 0, x->line);
                if (!findLocal(x->name))
                    locals.push_back({x->name, -1, true, false, true, true, 0});
                return true;
            }
            emit(VM_DEFINE_FUNC_LOCAL, slot, 0, 0, x->line);
            return true;
        }
        // flow decl define
        if (isTop && scopeDepth == 0) {
            emit(VM_DEFINE_FUNC_GLOBAL, addName(x->name), 0, 0, x->line);
            if (!findLocal(x->name))
                locals.push_back({x->name, -1, true, false, true, true, 0});
            return true;
        }
        if (localInCurrentScope(x->name)) { failed = true; return false; }
        int slot = allocSlot();
        locals.push_back({x->name, slot, true, false, false, true, scopeDepth});
        emit(VM_DEFINE_LOCAL, slot, 0, 0, x->line);
        return true;
    }
    if (auto x = dynamic_cast<ReturnStmt*>(s)) {
        if (x->value) {
            bool tail = !isTop;
            if (!compileExpr(x->value.get(), tail)) return false;
        } else {
            emit(VM_NIL, x->line);
        }
        for (int i = (int)foreachStack.size() - 1; i >= 0; i--)
            emit(VM_FOREACH_CLOSE, foreachStack[i], 0, 0, x->line);
        emit(VM_RETURN, x->line);
        return true;
    }
    if (auto x = dynamic_cast<BreakStmt*>(s)) {
        if (loops.empty()) { failed = true; return false; }
        LoopCtx& ctx = loops.back();
        for (int i = (int)foreachStack.size() - 1; i >= (int)ctx.foreachDepth; i--)
            emit(VM_FOREACH_CLOSE, foreachStack[i], 0, 0, x->line);
        for (int i = tryDepth; i > ctx.tryDepth; i--)
            emit(VM_TRY_POP, x->line);
        int j = emit(VM_JUMP, 0, 0, 0, x->line);
        ctx.breaks.push_back(j);
        return true;
    }
    if (auto x = dynamic_cast<ContinueStmt*>(s)) {
        if (loops.empty()) { failed = true; return false; }
        LoopCtx& ctx = loops.back();
        size_t floorDepth = ctx.foreachDepth + (ctx.ownForeach ? 1 : 0);
        for (int i = (int)foreachStack.size() - 1; i >= (int)floorDepth; i--)
            emit(VM_FOREACH_CLOSE, foreachStack[i], 0, 0, x->line);
        for (int i = tryDepth; i > ctx.tryDepth; i--)
            emit(VM_TRY_POP, x->line);
        emit(VM_JUMP, ctx.continueTarget, 0, 0, x->line);
        return true;
    }
    if (auto x = dynamic_cast<AssertStmt*>(s)) {
        if (!compileExpr(x->cond.get())) return false;
        int jt = emit(VM_JUMP_IF_TRUE, 0, 0, 0, x->line);
        if (x->message) {
            if (!compileExpr(x->message.get())) return false;
            emit(VM_TOSTRING, x->line);
        } else {
            emit(VM_CONST, addConst(Value::Str("assertion failed")), 0, 0, x->line);
        }
        emit(VM_ASSERT_FAIL, x->line);
        patchJump(jt, here());
        return true;
    }
    if (auto x = dynamic_cast<ThrowStmt*>(s)) {
        if (!compileExpr(x->value.get())) return false;
        emit(VM_THROW_ERROR, x->line);
        return true;
    }
    if (auto x = dynamic_cast<TryCatchStmt*>(s)) {
        int catchSlot = -1;
        // Handler address patched after the try block; catch var
        // scope wraps the catch block.
        int pushAt = emit(VM_TRY_PUSH, 0, -1, 0, x->line);
        tryDepth++;
        bool ok = compileBlock(x->tryBlock.get());
        tryDepth--;
        if (!ok) return false;
        emit(VM_TRY_POP, x->line);
        int jend = emit(VM_JUMP, 0, 0, 0, x->line);
        patchJump(pushAt, here());
        beginScope();
        if (!x->catchVar.empty()) {
            catchSlot = allocSlot();
            locals.push_back({x->catchVar, catchSlot, true, false, false, false, scopeDepth});
            emit(VM_DEFINE_LOCAL, catchSlot, 0, 0, x->line);
        } else {
            emit(VM_POP, x->line);
        }
        chunk->code[pushAt].b = catchSlot;
        ok = compileBlock(x->catchBlock.get());
        endScope();
        if (!ok) return false;
        patchJump(jend, here());
        return true;
    }
    // Exotic statements: at the main program's top level they run
    // as tree-walk statements in the global env; inside a function
    // (or nested at top level) the whole unit falls back.
    if (isTop && directTop) {
        if (auto d = dynamic_cast<DrawStmt*>(s)) {
            VmScan sc;
            vmScanStmt(d->body.get(), sc, false);
            if (sc.hasReturn) { failed = true; return false; }
        }
        chunk->treeStmts.push_back(s);
        chunk->hasTree = true;
        emit(VM_TREE_STMT, (int)chunk->treeStmts.size() - 1, 0, 0, s->line);
        return true;
    }
    failed = true;
    return false;
}

// ---- Runtime --------------------------------------------------------------
struct VmFrame {
    std::shared_ptr<VmChunk> chunk;
    std::vector<Value> slots;
    std::vector<std::shared_ptr<VmCell>> cells;
    std::vector<char> active;
    std::vector<char> poison; // destructure names a range/str/bytes repeat never binds
    std::vector<Value> stack;
    std::vector<std::shared_ptr<VmCell>> upvalues;
    EnvPtr baseEnv;
    struct Handler { int ip; size_t stackSize; };
    std::vector<Handler> handlers;
    struct IterState {
        std::vector<Value> items;
        size_t pos = 0;
        int srcKind = 0; // 0 arr/set/str/range, 1 map, 2 tensor, 3 flow
        bool isFlow = false;
        bool flowActive = false;
        Value flowVal;
    };
    std::vector<IterState> iters;

    Value loadLocal(int slot) const {
        if (cells[slot]) return cells[slot]->v;
        return slots[slot];
    }
    void storeLocal(int slot, const Value& v) {
        poison[slot] = 0;
        if (cells[slot]) cells[slot]->v = v;
        else slots[slot] = v;
    }
    void defineLocal(int slot, const Value& v) {
        cells[slot].reset();
        slots[slot] = v;
        active[slot] = 1;
        poison[slot] = 0;
    }
    bool dynamicActiveLocal(int slot) const {
        return cells[slot] ? cells[slot]->active : active[slot] != 0;
    }
    std::shared_ptr<VmCell> ensureCell(int slot) {
        if (!cells[slot]) {
            cells[slot] = std::make_shared<VmCell>();
            cells[slot]->v = slots[slot];
            cells[slot]->active = active[slot] != 0;
        }
        return cells[slot];
    }
    Value& localRef(int slot) {
        return cells[slot] ? cells[slot]->v : slots[slot];
    }
};

struct VmGlobalHit {
    Env* owner = nullptr;
    size_t idx = 0;
    bool isAlias = false;
    bool isConst = false;
    bool found = false;
};
static VmGlobalHit vmGlobalLookup(VmFrame& fr, int nameIdx) {
    VmChunk& chunk = *fr.chunk;
    const std::string& name = chunk.names[nameIdx];
    auto& cache = chunk.gcache[nameIdx];
    // envDefineGen bumps on every define/alias anywhere, so a
    // same-generation cache entry cannot have moved or changed kind.
    if (cache.base == fr.baseEnv.get() && cache.gen == envDefineGen) {
        if (!cache.owner) return {nullptr, 0, cache.isAlias, false, false};
        if (cache.idx < cache.owner->vars.entries.size())
            return {cache.owner, cache.idx, cache.isAlias, cache.isConst, true};
    }
    VmGlobalHit hit;
    for (EnvPtr e = fr.baseEnv; e; e = e->parent) {
        auto it = e->vars.find(name);
        if (it != e->vars.end()) {
            hit.owner = e.get();
            hit.idx = (size_t)(it - e->vars.entries.begin());
            hit.isConst = e->consts.count(name) > 0;
            hit.found = true;
            break;
        }
        bool aliasMiss = false;
        for (auto& al : e->aliases) {
            if (al.first == name) {
                auto mit = al.second.first->vars.find(al.second.second);
                if (mit == al.second.first->vars.end()) { aliasMiss = true; break; }
                hit.owner = al.second.first.get();
                hit.idx = (size_t)(mit - al.second.first->vars.entries.begin());
                hit.isAlias = true;
                hit.isConst = true;
                hit.found = true;
                break;
            }
        }
        if (hit.found) break;
        // VarExpr keeps searching parents after an alias whose
        // module value is missing; mirror that.
        (void)aliasMiss;
    }
    cache.base = fr.baseEnv.get();
    cache.owner = hit.found ? hit.owner : nullptr;
    cache.idx = hit.idx;
    cache.gen = envDefineGen;
    cache.isConst = hit.isConst;
    cache.isAlias = hit.isAlias || fr.baseEnv->isAlias(name);
    if (!hit.found) hit.isAlias = cache.isAlias;
    return hit;
}
static Value vmGlobalLoad(VmFrame& fr, int nameIdx, int line) {
    VmGlobalHit hit = vmGlobalLookup(fr, nameIdx);
    if (!hit.found)
        throw RuntimeError(line, "undefined variable '" +
            fr.chunk->names[nameIdx] +
            "' — create it first with := (fixed) or <- (changeable)");
    return hit.owner->vars.entries[hit.idx].second;
}
static void vmGlobalCheckAssign(VmFrame& fr, int nameIdx, int line) {
    const std::string& name = fr.chunk->names[nameIdx];
    VmGlobalHit hit = vmGlobalLookup(fr, nameIdx);
    if (hit.isAlias)
        throw RuntimeError(line, "cannot assign to imported name '" + name +
            "' — imports are fixed bindings; change it inside its module");
    if (!hit.found)
        throw RuntimeError(line, "undefined variable '" + name +
            "' — create it first with := (fixed) or <- (changeable)");
    if (hit.isConst)
        throw RuntimeError(line, hit.owner && !hit.owner->parent
            ? builtinNameError(name)
            : "cannot assign to immutable variable '" + name + "'");
}
static void vmGlobalStore(VmFrame& fr, int nameIdx, const Value& v,
                          int bindKind, int line) {
    const std::string& name = fr.chunk->names[nameIdx];
    if (bindKind == 1) {
        VmGlobalHit hit = vmGlobalLookup(fr, nameIdx);
        if (hit.isAlias)
            throw RuntimeError(line, "cannot change '" + name +
                "' — it is an imported name (fixed binding); change it inside its module");
        if (!hit.found) { // define in the base env, like BindStmt
            fr.baseEnv->define(name, v, false);
            return;
        }
        if (hit.isConst)
            throw RuntimeError(line,
                hit.owner && !hit.owner->parent
                    ? builtinNameError(name)
                    : "cannot change '" + name +
                      "' — it was created with := (immutable). "
                      "Use <- when you first create it if it needs to change. "
                      "Example: score <- 0; score <- score + 1;  (not score := 0)");
        hit.owner->vars.entries[hit.idx].second = v;
        return;
    }
    vmGlobalCheckAssign(fr, nameIdx, line);
    VmGlobalHit hit = vmGlobalLookup(fr, nameIdx);
    hit.owner->vars.entries[hit.idx].second = v;
}
// Inline-cache hit for a module member read. See VmChunk::FieldCache
// for the validation rules; the value comes live from the module
// env slot, never from a snapshot taken at fill time.
static bool vmFieldCacheHit(VmChunk& chunk, int cacheIdx, const Value& obj,
                            const std::string& field, Value& out) {
    if (obj.kind != Value::Kind::Map || cacheIdx < 0 ||
        cacheIdx >= (int)chunk.fcaches.size())
        return false;
    const VmChunk::FieldCache& fc = chunk.fcaches[cacheIdx];
    if (!fc.modEnv || fc.map != obj.map) return false;
    // User code can overwrite the namespace map's "__module" key
    // (Math["__module"] <- "x"); the slow path then stops treating
    // the map as that module, and so must the cache.
    auto mit = obj.map->find("__module");
    if (mit == obj.map->end() || mit->second.kind != Value::Kind::Str ||
        mit->second.s != fc.modPath)
        return false;
    const auto& entries = fc.modEnv->vars.entries;
    if (fc.idx >= entries.size() || entries[fc.idx].first != field)
        return false;
    out = entries[fc.idx].second;
    return true;
}
// Record a successful slow-path access when it was a public module
// member. Anything else leaves the entry untouched (a polymorphic
// site simply keeps missing to the slow path).
static void vmFieldCacheFill(Interpreter& I, VmChunk& chunk, int cacheIdx,
                             const Value& obj, const std::string& field) {
    if (obj.kind != Value::Kind::Map || cacheIdx < 0 ||
        cacheIdx >= (int)chunk.fcaches.size())
        return;
    if (field.empty() || field[0] == '_') return;
    auto mit = obj.map->find("__module");
    if (mit == obj.map->end() || mit->second.kind != Value::Kind::Str)
        return;
    auto cit = I.moduleCache.find(mit->second.s);
    if (cit == I.moduleCache.end()) return;
    auto vit = cit->second->vars.find(field);
    if (vit == cit->second->vars.end()) return;
    VmChunk::FieldCache& fc = chunk.fcaches[cacheIdx];
    fc.map = obj.map;
    fc.modEnv = cit->second;
    fc.modPath = mit->second.s;
    fc.idx = (size_t)(vit - cit->second->vars.entries.begin());
}
// Plain-map/record field read without fieldGet's six map lookups
// (module check twice, __record, __tag, __set, then the field).
// Exact only when the map is not a module namespace (no "__module"
// key at all — a spoofed one takes the slow path, which decides
// whether it names a loaded module) and the field is present and
// not an internal "__" key: fieldGet returns that value for plain
// maps, records, enum payloads and sets alike. Missing fields,
// internal keys and non-maps miss to fieldGet for its errors.
static bool vmPlainFieldHit(const Value& obj, const std::string& field,
                            Value& out) {
    if (obj.kind != Value::Kind::Map) return false;
    if (field.size() >= 2 && field[0] == '_' && field[1] == '_')
        return false;
    auto it = obj.map->find(field);
    if (it == obj.map->end()) return false;
    if (obj.map->find("__module") != obj.map->end()) return false;
    out = it->second;
    return true;
}
// Plain-map index read/write without the slow path's repeated
// shape probes. indexGetModule + indexGet walk the ordered map
// seven times per read ("__module" in moduleMember, "__module"
// again in syncModuleMap, "__set", "__record", "__tag", "__set"
// again, then the key); indexSet walks it four times
// ("__record", "__tag", "__set", then operator[]). Every internal
// shape key ("__module", "__record", "__tag", "__set", and the
// rest) starts with "__", and in the ordered map all "__*" keys
// sort into one contiguous block starting at lower_bound("__")
// (a key like "_a" sorts after the whole block, "_" before it),
// so one lower_bound proves no internal key is present at all.
// With none present the slow paths are exact no-ops around the
// key lookup itself: no module namespace to sync or read a
// member from, no record/enum/set shape to refuse, and a missing
// key reads as nil. Any "__*" key at all — a real shape key, a
// spoofed one, or a user's own "__foo" — misses to the shared
// slow path, which decides what it means, so errors and shaped
// semantics are unchanged. Nothing is cached across accesses, so
// a map that gains or loses an internal key between two reads is
// re-probed every time. Two tree walks instead of seven (read) or
// four (write).
static bool vmMapHasInternalKey(
        const std::map<std::string, Value>& m) {
    static const std::string kInternalPrefix = "__";
    auto it = m.lower_bound(kInternalPrefix);
    return it != m.end() && it->first.size() >= 2 &&
           it->first[0] == '_' && it->first[1] == '_';
}
static bool vmPlainIndexGet(const Value& obj, const Value& idx,
                            Value& out) {
    if (obj.kind != Value::Kind::Map || idx.kind != Value::Kind::Str)
        return false;
    if (vmMapHasInternalKey(*obj.map)) return false;
    auto it = obj.map->find(idx.s);
    out = it == obj.map->end() ? Value::Nil() : it->second;
    return true;
}
// Write twin of vmPlainIndexGet. A "__*" key itself always takes
// the slow path (writing one can change the map's shape, and the
// slow path owns that decision); writing any other key into a
// map with no internal keys cannot create a shape. The
// annotation guard check indexSet performs is kept, in the same
// position (after the shape probes, before the mutation), and
// lower_bound + emplace_hint reuses the one key walk for both
// the existing-key and insert cases instead of operator[]'s
// second walk.
static bool vmPlainIndexSet(Value& obj, const Value& idx,
                            const Value& val, int line) {
    if (obj.kind != Value::Kind::Map || idx.kind != Value::Kind::Str)
        return false;
    if (idx.s.size() >= 2 && idx.s[0] == '_' && idx.s[1] == '_')
        return false;
    if (vmMapHasInternalKey(*obj.map)) return false;
    checkAnnotationMutation(obj, val, line, "index assignment");
    auto it = obj.map->lower_bound(idx.s);
    if (it != obj.map->end() && it->first == idx.s) it->second = val;
    else obj.map->emplace_hint(it, idx.s, val);
    return true;
}
static std::string vmBopString(int code) {
    switch (code) {
        case OP_ADD: return "+"; case OP_SUB: return "-";
        case OP_MUL: return "*"; case OP_DIV: return "/";
        case OP_MOD: return "%"; case OP_POW: return "**";
        case OP_LT: return "<"; case OP_LE: return "<=";
        case OP_GT: return ">"; case OP_GE: return ">=";
        case OP_EQ: return "=="; case OP_NE: return "!=";
        case OP_AT: return "@"; case OP_IN: return "in";
        default: return "?";
    }
}
static Value vmApplyBinary(Interpreter& I, int code, const std::string& op,
                           const Value& a, const Value& b, int line) {
    if (code == OP_ADD && a.kind == Value::Kind::Map) {
        Value plusOut;
        if (evalPlus(I, a, b, line, plusOut)) return plusOut;
    }
    return applyBinaryCode(code, op, a, b, line);
}
// Assign-op / append against a stored slot, with in-place string
// append (strings are values; other names keep their own copy) and
// an in-place numeric path. The result is copied out ONLY when the
// caller uses it: copying the slot unconditionally copied the whole
// growing string on every discarded append, reintroducing the
// quadratic the in-place append exists to avoid (round-3 profile).
static Value vmAssignOpRef(Interpreter& I, Value& slot, const Value& rhs,
                           int bopCode, const std::string& bop, int line,
                           bool wantResult = true, int opCol = 0) {
    if (slot.kind == Value::Kind::Num && rhs.kind == Value::Kind::Num) {
        double x = slot.n, y = rhs.n;
        switch (bopCode) {
            case OP_ADD: slot.n = x + y; goto done;
            case OP_SUB: slot.n = x - y; goto done;
            case OP_MUL: slot.n = x * y; goto done;
            case OP_DIV:
                if (y == 0.0) throw RuntimeError(line, "division by zero");
                slot.n = x / y; goto done;
            case OP_MOD:
                if (y == 0.0) throw RuntimeError(line, "modulo by zero");
                slot.n = std::fmod(x, y); goto done;
            case OP_POW: slot.n = std::pow(x, y); goto done;
            default: break;
        }
    }
    if (bopCode == OP_ADD && slot.kind == Value::Kind::Str &&
        rhs.kind == Value::Kind::Str) {
        slot.s += rhs.s;
        slot.noteStrAppended();
        goto done;
    }
    if (opCol > 0) g_errCol = opCol;
    slot = vmApplyBinary(I, bopCode, bop, slot, rhs, line);
done:
    return wantResult ? slot : Value::Nil();
}
// `s <- s + rhs` where s is a global (BindStmt append fast path).
// Error precedence must match the tree-walker, which evaluates the
// whole RHS before checking the binding: `a := [0]; a <- a + a;`
// is an operator error, not an immutability error (S7). So when
// the append is not plain text+text, compute slot+rhs first (it
// throws, or runs impl Plus), then check alias/const, then store.
static void vmAppendGlobal(Interpreter& I, VmFrame& fr, int nameIdx,
                           const Value& rhs, int line, int opCol = 0, int stmtCol = 0) {
    const std::string& name = fr.chunk->names[nameIdx];
    VmGlobalHit hit = vmGlobalLookup(fr, nameIdx);
    if (!hit.found)
        throw RuntimeError(line, "undefined variable '" + name +
            "' — create it first with := (fixed) or <- (changeable)");
    Value& slot = hit.owner->vars.entries[hit.idx].second;
    auto checkBinding = [&]() {
        if (hit.isAlias)
            throw RuntimeError(line, "cannot change '" + name +
                "' — it is an imported name (fixed binding); change it inside its module");
        if (hit.isConst)
            throw RuntimeError(line,
                hit.owner && !hit.owner->parent
                    ? builtinNameError(name)
                    : "cannot change '" + name +
                      "' — it was created with := (immutable). "
                      "Use <- when you first create it if it needs to change. "
                      "Example: score <- 0; score <- score + 1;  (not score := 0)");
    };
    if (slot.kind == Value::Kind::Str && rhs.kind == Value::Kind::Str) {
        checkBinding();
        slot.s += rhs.s;
        slot.noteStrAppended();
        return;
    }
    if (opCol > 0) g_errCol = opCol;
    Value result = vmApplyBinary(I, OP_ADD, "+", slot, rhs, line);
    if (stmtCol > 0) g_errCol = stmtCol;
    checkBinding();
    slot = result;
}

static EnvPtr vmMaterialize(VmFrame& fr, const std::vector<VmTreeVar>& vars,
                            std::vector<char>& included) {
    EnvPtr env = makeEnv(fr.baseEnv);
    included.assign(vars.size(), 0);
    for (size_t i = 0; i < vars.size(); i++) {
        const VmTreeVar& tv = vars[i];
        Value v;
        if (tv.kind == 0) {
            if (fr.poison[tv.idx]) continue;
            if (tv.dynamic && !fr.dynamicActiveLocal(tv.idx)) continue;
            v = fr.loadLocal(tv.idx);
        } else {
            if (tv.dynamic && !fr.upvalues[tv.idx]->active) continue;
            v = fr.upvalues[tv.idx]->v;
        }
        env->vars.entries.push_back({tv.name, v});
        if (tv.isConst) env->consts.insert(tv.name);
        included[i] = 1;
    }
    return env;
}
static void vmSyncBack(VmFrame& fr, const std::vector<VmTreeVar>& vars,
                       const std::vector<char>& included, const EnvPtr& env) {
    size_t pos = 0;
    for (size_t i = 0; i < vars.size(); i++) {
        if (!included[i]) continue;
        if (pos >= env->vars.entries.size()) break;
        Value v = env->vars.entries[pos++].second;
        const VmTreeVar& tv = vars[i];
        if (tv.kind == 0) fr.storeLocal(tv.idx, v);
        else fr.upvalues[tv.idx]->v = v;
    }
}

static bool vmFnSimple(const std::shared_ptr<Function>& fn) {
    if (fn->isFlow || fn->touchesDeclared || !fn->needs.empty() ||
        !fn->promises.empty() ||
        !(fn->returnType.empty() || fn->returnType == "any"))
        return false;
    for (auto& param : fn->params)
        if (param.variadic || param.defaultValue ||
            !(param.type.empty() || param.type == "any"))
            return false;
    return true;
}
static void vmForeachSnapshot(Interpreter& I, VmFrame& fr,
                              const VmForeachSpec& spec, const Value& it,
                              int line) {
    auto& st = fr.iters[spec.stateIdx];
    st.items.clear();
    st.pos = 0;
    st.isFlow = false;
    st.flowActive = false;
    bool destructure = !spec.destructure.empty();
    if (it.kind == Value::Kind::Flow) {
        st.srcKind = 3;
        st.isFlow = true;
        st.flowActive = true;
        st.flowVal = it;
        return;
    }
    if (it.kind == Value::Kind::Arr) {
        st.srcKind = 0;
        st.items = *it.arr;
        return;
    }
    if (it.kind == Value::Kind::Map && isSetMap(it)) {
        st.srcKind = 0;
        for (const auto& kv : *it.map) {
            if (kv.first.size() >= 2 && kv.first[0] == '_' && kv.first[1] == '_')
                continue;
            st.items.push_back(snapshotValue(kv.second));
        }
        return;
    }
    if (it.kind == Value::Kind::Map) {
        st.srcKind = 1;
        for (const auto& kv : *it.map) {
            if (kv.first.size() >= 2 && kv.first[0] == '_' && kv.first[1] == '_')
                continue;
            if (it.map->count("__tag") && !kv.first.empty() &&
                kv.first[0] >= '0' && kv.first[0] <= '9' &&
                kv.first.find_first_not_of("0123456789") == std::string::npos)
                continue;
            auto pair = gcMake<std::vector<Value>>(GcKind::Arr);
            pair->push_back(Value::Str(kv.first));
            pair->push_back(kv.second);
            if (destructure) {
                while (pair->size() < spec.destructure.size())
                    pair->push_back(Value::Nil());
            }
            st.items.push_back(Value::Arr(pair));
        }
        return;
    }
    if (it.kind == Value::Kind::Bytes) {
        st.srcKind = destructure ? 4 : 0;
        for (unsigned char c : it.s) st.items.push_back(Value::Num(c));
        return;
    }
    if (it.kind == Value::Kind::Range) {
        st.srcKind = destructure ? 4 : 0;
        double step = it.rangeStep == 0 ? 1.0 : it.rangeStep;
        double count = rangeCount(it.rangeStart, it.rangeEnd, step, it.rangeIncl);
        for (double k = 0; k < count; k += 1)
            st.items.push_back(Value::Num(it.rangeStart + k * step));
        return;
    }
    if (it.kind == Value::Kind::Str) {
        st.srcKind = destructure ? 4 : 0;
        for (const auto& c : utf8Chars(it.s)) st.items.push_back(Value::Str(c));
        return;
    }
    if (it.kind == Value::Kind::Tensor) {
        st.srcKind = 2;
        const TensorData& t = *it.tensor;
        if (t.shape.empty())
            throw TypeMismatchError(line, "cannot iterate over a scalar tensor");
        long long n = t.shape[0];
        long long block = tensorNumel(t.shape) / (n == 0 ? 1 : n);
        for (long long i = 0; i < n; i++) {
            st.items.push_back(t.shape.size() == 1
                ? Value::Num(t.data[static_cast<size_t>(i)])
                : makeTensor(std::vector<long long>(t.shape.begin() + 1, t.shape.end()),
                             std::vector<double>(t.data.begin() + i * block,
                                                 t.data.begin() + (i + 1) * block),
                             t.device));
        }
        return;
    }
    (void)I;
    throw TypeMismatchError(line, "cannot iterate over value of type " + typeName(it));
}
static void vmForeachBind(VmFrame& fr, const VmForeachSpec& spec,
                          const Value& v, int srcKind, int line) {
    if (spec.destructure.empty()) {
        fr.defineLocal(spec.varSlot, v);
        return;
    }
    if (srcKind == 4) {
        // repeat [a, b] over a range/string/bytes never binds a/b
        // in the tree-walker; reading them is an undefined-variable
        // error, reproduced via the poison flag on load.
        for (int slot : spec.destructure) {
            fr.defineLocal(slot, Value::Nil());
            fr.poison[slot] = 1;
        }
        return;
    }
    if (srcKind == 2) { // tensor row
        if (v.kind == Value::Kind::Tensor && v.tensor->shape.size() == 1) {
            for (size_t d = 0; d < spec.destructure.size(); d++)
                fr.defineLocal(spec.destructure[d],
                    d < v.tensor->data.size()
                        ? Value::Num(v.tensor->data[d]) : Value::Nil());
            return;
        }
        throw RuntimeError(line, "cannot destructure tensor row in repeat");
    }
    if (v.kind == Value::Kind::Arr) {
        if (v.arr->size() < spec.destructure.size())
            throw RuntimeError(line, "cannot destructure " +
                std::to_string(v.arr->size()) + " values into " +
                std::to_string(spec.destructure.size()) + " names in repeat");
        for (size_t i = 0; i < spec.destructure.size(); i++)
            fr.defineLocal(spec.destructure[i], (*v.arr)[i]);
        return;
    }
    if (v.kind == Value::Kind::Map) {
        for (size_t i = 0; i < spec.destructure.size(); i++) {
            auto kit = v.map->find(std::to_string(i));
            fr.defineLocal(spec.destructure[i],
                           kit == v.map->end() ? Value::Nil() : kit->second);
        }
        return;
    }
    throw RuntimeError(line, "cannot destructure value in repeat (need array or pair)");
}

static Value vmMakeClosure(Interpreter& I, VmFrame& fr, int tplIdx, int line) {
    const VmClosureTpl& tpl = fr.chunk->closures[tplIdx];
    auto fn = gcMake<Function>(GcKind::Func);
    if (!I.fileStack.empty()) fn->sourceFile = I.fileStack.back();
    fn->name = tpl.name;
    fn->params = tpl.params;
    fn->returnType = tpl.returnType;
    fn->needs = tpl.needs;
    fn->promises = tpl.promises;
    fn->touchesDeclared = tpl.touchesDeclared;
    fn->touchesMask = tpl.touchesMask;
    fn->touchesLine = tpl.line;
    fn->body = tpl.body;
    fn->isFlow = tpl.isFlow;
    fn->closure = fr.baseEnv;
    gcRegisterEnvChain(fr.baseEnv);
    for (auto& src : tpl.upvalues) {
        if (src[0] == 0) fn->vmUpvalues.push_back(fr.ensureCell(src[1]));
        else fn->vmUpvalues.push_back(fr.upvalues[src[1]]);
    }
    if (tpl.chunk) {
        fn->vmState = 1;
        fn->vmSimple = vmFnSimple(fn);
        fn->vmChunk = tpl.chunk;
    }
    I.checkTouchesDeclaration(fn, tpl.name == "<lambda>" ? "" : tpl.name);
    (void)line;
    return Value::Func(fn);
}

static Value vmCallDirect(Interpreter& I, Value& callee,
                          std::vector<Value>& args, int line);
static Value vmRunChunk(Interpreter& I, const std::shared_ptr<VmChunk>& chunk,
                        const EnvPtr& baseEnv,
                        const std::vector<Value>& paramValues,
                        const std::vector<std::shared_ptr<VmCell>>& upvalues) {
    // Pooled frames: recursion re-enters vmRunChunk, so frames are
    // acquired by depth and their vectors keep capacity between
    // calls instead of allocating per call.
    static thread_local std::vector<std::unique_ptr<VmFrame>> framePool;
    static thread_local int frameDepth = 0;
    if (frameDepth == (int)framePool.size())
        framePool.push_back(std::make_unique<VmFrame>());
    VmFrame& fr = *framePool[frameDepth++];
    struct FrameGuard {
        VmFrame& fr;
        int& depth;
        ~FrameGuard() {
            fr.stack.clear();
            fr.handlers.clear();
            fr.iters.clear();
            fr.cells.clear();
            fr.upvalues.clear();
            fr.baseEnv.reset();
            fr.chunk.reset();
            depth--;
        }
    } frameGuard{fr, frameDepth};
    fr.chunk = chunk;
    fr.baseEnv = baseEnv;
    fr.slots.assign(chunk->numSlots, Value::Nil());
    fr.cells.assign(chunk->numSlots, nullptr);
    fr.active.assign(chunk->numSlots, 0);
    fr.poison.assign(chunk->numSlots, 0);
    for (size_t i = 0; i < paramValues.size() && i < fr.slots.size(); i++) {
        fr.slots[i] = paramValues[i];
        fr.active[i] = 1;
    }
    fr.upvalues = upvalues;
    fr.iters.assign(chunk->numIterStates, VmFrame::IterState{});
    fr.stack.clear();
    fr.handlers.clear();
    if (fr.stack.capacity() < 64) fr.stack.reserve(64);
    int savedTryDepth = I.tryDepth;
    size_t ip = 0;
    auto pop = [&]() {
        Value v = std::move(fr.stack.back());
        fr.stack.pop_back();
        return v;
    };
    auto closeFlowsQuiet = [&]() -> std::exception_ptr {
        std::exception_ptr first = nullptr;
        for (auto& st : fr.iters) {
            if (st.flowActive) {
                st.flowActive = false;
                if (auto e = I.flowCloseQuiet(st.flowVal.flow, 0))
                    if (!first) first = e;
            }
        }
        return first;
    };
    while (true) {
        try {
            while (ip < chunk->code.size()) {
                const VmInstr& in = chunk->code[ip++];
                // Publish the instruction's position as the error
                // context (tree-walk guards do the same per node).
                if (g_errLine != in.line || g_errCol != in.col) {
                    g_errLine = in.line; g_errCol = in.col;
                }
                switch (in.op) {
                case VM_CONST: fr.stack.push_back(chunk->consts[in.a]); break;
                case VM_NIL: fr.stack.push_back(Value::Nil()); break;
                case VM_POP: fr.stack.pop_back(); break;
                case VM_DUP: fr.stack.push_back(fr.stack.back()); break;
                case VM_SWAP: std::swap(fr.stack[fr.stack.size()-1],
                                        fr.stack[fr.stack.size()-2]); break;
                case VM_LOAD_LOCAL:
                    if (fr.poison[in.a])
                        throw RuntimeError(in.line, "undefined variable '" +
                            chunk->names[in.b] +
                            "' — create it first with := (fixed) or <- (changeable)");
                    fr.stack.push_back(fr.loadLocal(in.a)); break;
                case VM_STORE_LOCAL: fr.storeLocal(in.a, pop()); break;
                case VM_DEFINE_LOCAL: fr.defineLocal(in.a, pop()); break;
                case VM_RESET_CELL: fr.cells[in.a].reset(); break;
                case VM_DEFINE_FUNC_LOCAL: {
                    Value v = pop();
                    fr.slots[in.a] = v;
                    fr.active[in.a] = 1;
                    if (fr.cells[in.a]) {
                        fr.cells[in.a]->v = v;
                        fr.cells[in.a]->active = true;
                    }
                    break;
                }
                case VM_LOAD_UPVALUE:
                    fr.stack.push_back(fr.upvalues[in.a]->v); break;
                case VM_STORE_UPVALUE: fr.upvalues[in.a]->v = pop(); break;
                case VM_LOAD_GLOBAL:
                    fr.stack.push_back(vmGlobalLoad(fr, in.a, in.line)); break;
                case VM_STORE_GLOBAL:
                    vmGlobalStore(fr, in.a, pop(), in.b, in.line); break;
                case VM_DEFINE_GLOBAL: {
                    Value v = pop();
                    const std::string& name = chunk->names[in.a];
                    if (baseEnv->vars.count(name)) {
                        bool wasConst = baseEnv->consts.count(name) > 0;
                        throw RuntimeError(in.line,
                            "cannot use := on '" + name + "' again — name already exists in this scope"
                            + (wasConst ? " as immutable" : "") + ". "
                            "Rule: := creates a name once (fixed). To change a value, create it with <- then update with <-. "
                            "Example: count <- 0; count <- count + 1;");
                    }
                    baseEnv->define(name, v, true);
                    break;
                }
                case VM_BIND_GLOBAL:
                    vmGlobalStore(fr, in.a, pop(), 1, in.line); break;
                case VM_DEFINE_FUNC_GLOBAL: {
                    Value v = pop();
                    const std::string& name = chunk->names[in.a];
                    checkDeclaration(baseEnv, name, "function", in.line);
                    baseEnv->define(name, v, true);
                    baseEnv->declKinds[name] = "function";
                    break;
                }
                case VM_CHECK_GLOBAL_ASSIGN:
                    vmGlobalCheckAssign(fr, in.a, in.line); break;
                case VM_LOAD_DYNAMIC_LOCAL:
                    if (fr.dynamicActiveLocal(in.a))
                        fr.stack.push_back(fr.loadLocal(in.a));
                    else
                        fr.stack.push_back(vmGlobalLoad(fr, in.b, in.line));
                    break;
                case VM_LOAD_DYNAMIC_UPVALUE:
                    if (fr.upvalues[in.a]->active)
                        fr.stack.push_back(fr.upvalues[in.a]->v);
                    else
                        fr.stack.push_back(vmGlobalLoad(fr, in.b, in.line));
                    break;
                case VM_BIND_DYNAMIC_LOCAL: {
                    Value v = pop();
                    const std::string& name = chunk->names[in.b];
                    VmGlobalHit hit = vmGlobalLookup(fr, in.b);
                    if (hit.isAlias)
                        throw RuntimeError(in.line, "cannot change '" + name +
                            "' — it is an imported name (fixed binding); change it inside its module");
                    if (hit.found && hit.isConst &&
                        hit.owner == I.builtins.get() && I.funcDepth > 0) {
                        // Mutable local shadow of a builtin (see
                        // BindStmt in exec.hpp): define the local,
                        // leave the builtin untouched.
                        fr.defineLocal(in.a, v);
                    } else if (hit.found) {
                        if (hit.isConst)
                            throw RuntimeError(in.line,
                                hit.owner && !hit.owner->parent
                                    ? builtinNameError(name)
                                    : "cannot change '" + name +
                                      "' — it was created with := (immutable). "
                                      "Use <- when you first create it if it needs to change. "
                                      "Example: score <- 0; score <- score + 1;  (not score := 0)");
                        hit.owner->vars.entries[hit.idx].second = v;
                        fr.active[in.a] = 0;
                        if (fr.cells[in.a]) fr.cells[in.a]->active = false;
                    } else {
                        fr.defineLocal(in.a, v);
                    }
                    break;
                }
                case VM_STORE_DYNAMIC_LOCAL: {
                    Value v = pop();
                    if (fr.dynamicActiveLocal(in.a)) fr.storeLocal(in.a, v);
                    else vmGlobalStore(fr, in.b, v, in.c, in.line);
                    break;
                }
                case VM_STORE_DYNAMIC_UPVALUE: {
                    Value v = pop();
                    if (fr.upvalues[in.a]->active) fr.upvalues[in.a]->v = v;
                    else vmGlobalStore(fr, in.b, v, in.c, in.line);
                    break;
                }
                case VM_CHECK_DYNAMIC_LOCAL:
                    if (!fr.dynamicActiveLocal(in.a))
                        vmGlobalCheckAssign(fr, in.b, in.line);
                    break;
                case VM_CHECK_DYNAMIC_UPVALUE:
                    if (!fr.upvalues[in.a]->active)
                        vmGlobalCheckAssign(fr, in.b, in.line);
                    break;
                case VM_ASSIGN_OP_LOCAL: {
                    Value rhs = pop();
                    Value res = vmAssignOpRef(I, fr.localRef(in.a), rhs,
                        in.b & 255, chunk->names[in.c], in.line, !(in.b & 256));
                    if (!(in.b & 256)) fr.stack.push_back(res);
                    break;
                }
                case VM_ASSIGN_OP_UPVALUE: {
                    Value rhs = pop();
                    Value res = vmAssignOpRef(I, fr.upvalues[in.a]->v, rhs,
                        in.b & 255, chunk->names[in.c], in.line, !(in.b & 256));
                    if (!(in.b & 256)) fr.stack.push_back(res);
                    break;
                }
                case VM_ASSIGN_OP_DYNAMIC_LOCAL: {
                    Value rhs = pop();
                    if (fr.dynamicActiveLocal(in.a)) {
                        Value res = vmAssignOpRef(I, fr.localRef(in.a), rhs,
                            in.b & 255, vmBopString(in.b & 255), in.line, !(in.b & 256));
                        if (!(in.b & 256)) fr.stack.push_back(res);
                    } else {
                        VmGlobalHit hit = vmGlobalLookup(fr, in.c);
                        Value res = vmAssignOpRef(I,
                            hit.owner->vars.entries[hit.idx].second, rhs,
                            in.b & 255, vmBopString(in.b & 255), in.line, !(in.b & 256));
                        if (!(in.b & 256)) fr.stack.push_back(res);
                    }
                    break;
                }
                case VM_ASSIGN_OP_DYNAMIC_UPVALUE: {
                    Value rhs = pop();
                    if (fr.upvalues[in.a]->active) {
                        Value res = vmAssignOpRef(I, fr.upvalues[in.a]->v, rhs,
                            in.b & 255, vmBopString(in.b & 255), in.line, !(in.b & 256));
                        if (!(in.b & 256)) fr.stack.push_back(res);
                    } else {
                        VmGlobalHit hit = vmGlobalLookup(fr, in.c);
                        Value res = vmAssignOpRef(I,
                            hit.owner->vars.entries[hit.idx].second, rhs,
                            in.b & 255, vmBopString(in.b & 255), in.line, !(in.b & 256));
                        if (!(in.b & 256)) fr.stack.push_back(res);
                    }
                    break;
                }
                case VM_ASSIGN_OP_GLOBAL: {
                    Value rhs = pop();
                    VmGlobalHit hit = vmGlobalLookup(fr, in.a);
                    Value res = vmAssignOpRef(I,
                        hit.owner->vars.entries[hit.idx].second, rhs,
                        in.b & 255, chunk->names[in.c], in.line, !(in.b & 256));
                    if (!(in.b & 256)) fr.stack.push_back(res);
                    break;
                }
                case VM_CMP_JUMP_FALSE: {
                    Value b = std::move(fr.stack.back());
                    fr.stack.pop_back();
                    Value a = std::move(fr.stack.back());
                    fr.stack.pop_back();
                    bool r;
                    if (a.kind == Value::Kind::Num && b.kind == Value::Kind::Num) {
                        switch (in.a) {
                            case OP_LT: r = a.n < b.n; break;
                            case OP_LE: r = a.n <= b.n; break;
                            case OP_GT: r = a.n > b.n; break;
                            case OP_GE: r = a.n >= b.n; break;
                            case OP_EQ: r = a.n == b.n; break;
                            default: r = a.n != b.n; break;
                        }
                    } else {
                        r = truthy(vmApplyBinary(I, in.a, chunk->names[in.c],
                                                 a, b, in.line));
                    }
                    if (!r) ip = (size_t)in.b;
                    break;
                }
                case VM_ASSIGN_OP_LOCAL_VAR: {
                    Value rhs = fr.loadLocal(in.c);
                    Value res = vmAssignOpRef(I, fr.localRef(in.a), rhs,
                        in.b & 255, vmBopString(in.b & 255), in.line, !(in.b & 256));
                    if (!(in.b & 256)) fr.stack.push_back(res);
                    break;
                }
                case VM_ASSIGN_OP_LOCAL_CONST: {
                    Value res = vmAssignOpRef(I, fr.localRef(in.a),
                        chunk->consts[in.c], in.b & 255,
                        vmBopString(in.b & 255), in.line, !(in.b & 256));
                    if (!(in.b & 256)) fr.stack.push_back(res);
                    break;
                }
                case VM_ASSIGN_OP_LOCAL_GLOBAL: {
                    Value rhs = vmGlobalLoad(fr, in.c, in.line);
                    Value res = vmAssignOpRef(I, fr.localRef(in.a), rhs,
                        in.b & 255, vmBopString(in.b & 255), in.line, !(in.b & 256));
                    if (!(in.b & 256)) fr.stack.push_back(res);
                    break;
                }
                case VM_ASSIGN_OP_GLOBAL_VAR: {
                    VmGlobalHit hit = vmGlobalLookup(fr, in.a);
                    if (hit.isAlias || !hit.found || hit.isConst)
                        vmGlobalCheckAssign(fr, in.a, in.line);
                    Value rhs = vmGlobalLoad(fr, in.c, in.line);
                    Value res = vmAssignOpRef(I,
                        hit.owner->vars.entries[hit.idx].second, rhs,
                        in.b & 255, vmBopString(in.b & 255), in.line, !(in.b & 256));
                    if (!(in.b & 256)) fr.stack.push_back(res);
                    break;
                }
                case VM_ASSIGN_OP_GLOBAL_CONST: {
                    VmGlobalHit hit = vmGlobalLookup(fr, in.a);
                    if (hit.isAlias || !hit.found || hit.isConst)
                        vmGlobalCheckAssign(fr, in.a, in.line);
                    Value res = vmAssignOpRef(I,
                        hit.owner->vars.entries[hit.idx].second,
                        chunk->consts[in.c], in.b & 255,
                        vmBopString(in.b & 255), in.line, !(in.b & 256));
                    if (!(in.b & 256)) fr.stack.push_back(res);
                    break;
                }
                case VM_ASSIGN_OP_GLOBAL_LOCAL: {
                    VmGlobalHit hit = vmGlobalLookup(fr, in.a);
                    if (hit.isAlias || !hit.found || hit.isConst)
                        vmGlobalCheckAssign(fr, in.a, in.line);
                    Value rhs = fr.loadLocal(in.c);
                    Value res = vmAssignOpRef(I,
                        hit.owner->vars.entries[hit.idx].second, rhs,
                        in.b & 255, vmBopString(in.b & 255), in.line, !(in.b & 256));
                    if (!(in.b & 256)) fr.stack.push_back(res);
                    break;
                }
                case VM_APPEND_LOCAL: {
                    Value rhs = pop();
                    vmAssignOpRef(I, fr.localRef(in.a), rhs, OP_ADD, "+", in.line, false, in.c);
                    break;
                }
                case VM_APPEND_UPVALUE: {
                    Value rhs = pop();
                    vmAssignOpRef(I, fr.upvalues[in.a]->v, rhs, OP_ADD, "+", in.line, false, in.c);
                    break;
                }
                case VM_APPEND_DYNAMIC_LOCAL: {
                    Value rhs = pop();
                    if (fr.dynamicActiveLocal(in.a)) {
                        vmAssignOpRef(I, fr.localRef(in.a), rhs, OP_ADD, "+", in.line, false, in.c);
                    } else {
                        vmAppendGlobal(I, fr, in.b, rhs, in.line, in.c, in.col);
                    }
                    break;
                }
                case VM_APPEND_DYNAMIC_UPVALUE: {
                    Value rhs = pop();
                    if (fr.upvalues[in.a]->active) {
                        vmAssignOpRef(I, fr.upvalues[in.a]->v, rhs, OP_ADD, "+", in.line, false, in.c);
                    } else {
                        vmAppendGlobal(I, fr, in.b, rhs, in.line, in.c, in.col);
                    }
                    break;
                }
                case VM_APPEND_GLOBAL: {
                    Value rhs = pop();
                    vmAppendGlobal(I, fr, in.a, rhs, in.line, in.c, in.col);
                    break;
                }
                case VM_BINARY_LOCAL_CONST: {
                    const Value& b = chunk->consts[in.b];
                    Value a = fr.loadLocal(in.a);
                    if (a.kind == Value::Kind::Num &&
                        b.kind == Value::Kind::Num) {
                        double x = a.n, y = b.n;
                        switch (in.c) {
                            case OP_ADD: fr.stack.push_back(Value::Num(x + y)); break;
                            case OP_SUB: fr.stack.push_back(Value::Num(x - y)); break;
                            case OP_MUL: fr.stack.push_back(Value::Num(x * y)); break;
                            case OP_DIV:
                                if (y == 0.0) throw RuntimeError(in.line, "division by zero");
                                fr.stack.push_back(Value::Num(x / y)); break;
                            case OP_MOD:
                                if (y == 0.0) throw RuntimeError(in.line, "modulo by zero");
                                fr.stack.push_back(Value::Num(std::fmod(x, y))); break;
                            case OP_LT: fr.stack.push_back(Value::Bool(x < y)); break;
                            case OP_LE: fr.stack.push_back(Value::Bool(x <= y)); break;
                            case OP_GT: fr.stack.push_back(Value::Bool(x > y)); break;
                            case OP_GE: fr.stack.push_back(Value::Bool(x >= y)); break;
                            case OP_EQ: fr.stack.push_back(Value::Bool(x == y)); break;
                            case OP_NE: fr.stack.push_back(Value::Bool(x != y)); break;
                            default:
                                fr.stack.push_back(vmApplyBinary(
                                    I, in.c, vmBopString(in.c), a, b, in.line));
                                break;
                        }
                    } else {
                        fr.stack.push_back(vmApplyBinary(
                            I, in.c, vmBopString(in.c), a, b, in.line));
                    }
                    break;
                }
                case VM_CMP_LOCAL_CONST_JUMP_FALSE: {
                    const Value& b = chunk->consts[in.c >> 8];
                    Value a = fr.loadLocal(in.a);
                    bool r;
                    if (a.kind == Value::Kind::Num &&
                        b.kind == Value::Kind::Num) {
                        switch (in.c & 255) {
                            case OP_LT: r = a.n < b.n; break;
                            case OP_LE: r = a.n <= b.n; break;
                            case OP_GT: r = a.n > b.n; break;
                            case OP_GE: r = a.n >= b.n; break;
                            case OP_EQ: r = a.n == b.n; break;
                            default: r = a.n != b.n; break;
                        }
                    } else {
                        r = truthy(vmApplyBinary(I, in.c & 255,
                            vmBopString(in.c & 255), a, b, in.line));
                    }
                    if (!r) ip = (size_t)in.b;
                    break;
                }
                case VM_BINARY: {
                    Value b = std::move(fr.stack.back());
                    fr.stack.pop_back();
                    Value& a = fr.stack.back();
                    // Numeric fast path, identical to applyBinaryCode.
                    if (a.kind == Value::Kind::Num && b.kind == Value::Kind::Num) {
                        double x = a.n, y = b.n;
                        switch (in.a) {
                            case OP_ADD: a.n = x + y; continue;
                            case OP_SUB: a.n = x - y; continue;
                            case OP_MUL: a.n = x * y; continue;
                            case OP_DIV:
                                if (y == 0.0) throw RuntimeError(in.line, "division by zero");
                                a.n = x / y; continue;
                            case OP_MOD:
                                if (y == 0.0) throw RuntimeError(in.line, "modulo by zero");
                                a.n = std::fmod(x, y); continue;
                            case OP_LT: a.kind = Value::Kind::Bool; a.b = x < y; continue;
                            case OP_LE: a.kind = Value::Kind::Bool; a.b = x <= y; continue;
                            case OP_GT: a.kind = Value::Kind::Bool; a.b = x > y; continue;
                            case OP_GE: a.kind = Value::Kind::Bool; a.b = x >= y; continue;
                            case OP_EQ: a.kind = Value::Kind::Bool; a.b = x == y; continue;
                            case OP_NE: a.kind = Value::Kind::Bool; a.b = x != y; continue;
                            default: break;
                        }
                    }
                    // String fast path: append in place on the stack
                    // copy instead of allocating a fresh Value chain.
                    if (a.kind == Value::Kind::Str &&
                        b.kind == Value::Kind::Str) {
                        if (in.a == OP_ADD) { a.s += b.s; a.noteStrAppended(); break; }
                        if (in.a == OP_EQ) { a = Value::Bool(a.s == b.s); break; }
                        if (in.a == OP_NE) { a = Value::Bool(a.s != b.s); break; }
                    }
                    a = vmApplyBinary(I, in.a, chunk->names[in.b],
                                      a, b, in.line);
                    break;
                }
                case VM_UNARY:
                    fr.stack.back() = applyUnary(chunk->names[in.a],
                                                 fr.stack.back(), in.line);
                    break;
                case VM_TRUTHY:
                    fr.stack.back() = Value::Bool(truthy(fr.stack.back()));
                    break;
                case VM_JUMP: ip = (size_t)in.a; break;
                case VM_JUMP_IF_FALSE:
                    if (!truthy(pop())) ip = (size_t)in.a;
                    break;
                case VM_JUMP_IF_TRUE:
                    if (truthy(pop())) ip = (size_t)in.a;
                    break;
                case VM_JUMP_IF_NOT_NIL: {
                    Value v = pop();
                    if (!v.isNil()) ip = (size_t)in.a;
                    break;
                }
                case VM_CALL:
                case VM_TAIL_CALL: {
                    int argc = in.a;
                    static thread_local std::vector<std::unique_ptr<std::vector<Value>>> argsPool;
                    static thread_local int argsDepth = 0;
                    if (argsDepth == (int)argsPool.size())
                        argsPool.push_back(std::make_unique<std::vector<Value>>());
                    std::vector<Value>& args = *argsPool[argsDepth++];
                    struct ArgsGuard {
                        std::vector<Value>& args;
                        int& depth;
                        ~ArgsGuard() { args.clear(); depth--; }
                    } argsGuard{args, argsDepth};
                    args.assign(std::make_move_iterator(fr.stack.end() - argc),
                                std::make_move_iterator(fr.stack.end()));
                    fr.stack.resize(fr.stack.size() - argc);
                    Value callee = pop();
                    bool inFlowBody = g_currentFlow &&
                        I.funcDepth == g_currentFlow->giveFuncDepth;
                    if (in.op == VM_TAIL_CALL &&
                        callee.kind == Value::Kind::Func &&
                        I.tryDepth == savedTryDepth && !inFlowBody && !chunk->isTop) {
                        I.tailPending = true;
                        I.tailCallee = callee;
                        I.tailArgs = std::move(args);
                        I.tailLine = in.line;
                        fr.stack.push_back(Value::Nil());
                    } else {
                        fr.stack.push_back(vmCallDirect(I, callee, args, in.line));
                    }
                    break;
                }
                case VM_METHOD_CALL:
                case VM_TAIL_METHOD_CALL: {
                    int argc = in.b;
                    std::vector<Value> args(fr.stack.end() - argc, fr.stack.end());
                    fr.stack.resize(fr.stack.size() - argc);
                    Value obj = pop();
                    const std::string& field = chunk->names[in.a];
                    Value callee;
                    bool hasSelf = false;
                    // Cache hit: read the member live from the module
                    // env, skipping syncModuleMap's full namespace
                    // rebuild (clear + copy of every public member)
                    // that the slow path below pays on every call.
                    bool cached = vmFieldCacheHit(*chunk, in.c, obj, field,
                                                  callee);
                    if (!cached) {
                        syncModuleMap(obj, I);
                        if (obj.kind == Value::Kind::Map) {
                            auto it = obj.map->find(field);
                            if (it != obj.map->end()) {
                                callee = it->second;
                            } else {
                                callee = fieldGet(I, obj, field, false,
                                                  in.line);
                            }
                        } else {
                            callee = fieldGet(I, obj, field, false, in.line);
                        }
                        vmFieldCacheFill(I, *chunk, in.c, obj, field);
                    }
                    if (callee.kind == Value::Kind::Func &&
                        !callee.func->params.empty() &&
                        callee.func->params[0].name == "self")
                        hasSelf = true;
                    if (hasSelf) args.insert(args.begin(), obj);
                    bool inFlowBody = g_currentFlow &&
                        I.funcDepth == g_currentFlow->giveFuncDepth;
                    if (in.op == VM_TAIL_METHOD_CALL &&
                        callee.kind == Value::Kind::Func &&
                        I.tryDepth == savedTryDepth && !inFlowBody && !chunk->isTop) {
                        I.tailPending = true;
                        I.tailCallee = callee;
                        I.tailArgs = std::move(args);
                        I.tailLine = in.line;
                        fr.stack.push_back(Value::Nil());
                    } else {
                        fr.stack.push_back(vmCallDirect(I, callee, args, in.line));
                    }
                    break;
                }
                case VM_CLOSURE:
                    fr.stack.push_back(vmMakeClosure(I, fr, in.a, in.line));
                    break;
                case VM_HALT:
                    I.tryDepth = savedTryDepth;
                    closeFlowsQuiet();
                    return Value::Nil();
                case VM_RETURN: {
                    Value v = pop();
                    I.returning = true;
                    I.returnValue = v;
                    I.tryDepth = savedTryDepth;
                    closeFlowsQuiet();
                    return v;
                }
                case VM_TREE_EXPR: {
                    const VmTreeExpr& te = chunk->trees[in.a];
                    std::vector<char> included;
                    EnvPtr env = vmMaterialize(fr, te.vars, included);
                    bool inFlowBody = g_currentFlow &&
                        I.funcDepth == g_currentFlow->giveFuncDepth;
                    I.tailArmed = in.b != 0 &&
                        I.tryDepth == savedTryDepth && !inFlowBody;
                    Value v;
                    try {
                        v = te.expr->eval(env, I);
                    } catch (...) {
                        I.tailArmed = false;
                        vmSyncBack(fr, te.vars, included, env);
                        throw;
                    }
                    I.tailArmed = false;
                    vmSyncBack(fr, te.vars, included, env);
                    fr.stack.push_back(v);
                    break;
                }
                case VM_TREE_STMT: {
                    I.tailArmed = false;
                    chunk->treeStmts[in.a]->exec(baseEnv, I);
                    if (I.returning) {
                        I.tryDepth = savedTryDepth;
                        closeFlowsQuiet();
                        return I.returnValue;
                    }
                    break;
                }
                case VM_TREE_STMT_LOCAL: {
                    const auto& tsl = chunk->treeStmtsLocal[in.a];
                    std::vector<char> included;
                    EnvPtr env = vmMaterialize(fr, tsl.vars, included);
                    I.tailArmed = false;
                    try {
                        tsl.stmt->exec(env, I);
                    } catch (...) {
                        vmSyncBack(fr, tsl.vars, included, env);
                        throw;
                    }
                    vmSyncBack(fr, tsl.vars, included, env);
                    break;
                }
                case VM_INDEX: {
                    Value idx = pop();
                    Value obj = pop();
                    Value v;
                    if (!vmPlainIndexGet(obj, idx, v))
                        v = indexGetModule(I, obj, idx, in.line);
                    fr.stack.push_back(v);
                    break;
                }
                case VM_FIELD: {
                    Value obj = pop();
                    const std::string& field = chunk->names[in.a];
                    Value v;
                    if (vmFieldCacheHit(*chunk, in.c, obj, field, v) ||
                        vmPlainFieldHit(obj, field, v)) {
                        fr.stack.push_back(v);
                        break;
                    }
                    v = fieldGet(I, obj, field, in.b != 0, in.line);
                    vmFieldCacheFill(I, *chunk, in.c, obj, field);
                    fr.stack.push_back(v);
                    break;
                }
                case VM_FIELD_SET: {
                    Value obj = pop();
                    Value v = pop();
                    fieldSet(I, obj, chunk->names[in.a], v, in.line, baseEnv);
                    break;
                }
                case VM_INDEX_SET_CHAIN: {
                    int depth = in.a;
                    std::vector<Value> idxs(fr.stack.end() - depth, fr.stack.end());
                    fr.stack.resize(fr.stack.size() - depth);
                    Value obj = pop();
                    Value v = fr.stack.back();
                    std::function<void(Value&, size_t)> setAt =
                        [&](Value& cur, size_t d) {
                            if (d + 1 == idxs.size()) {
                                if (!vmPlainIndexSet(cur, idxs[d], v,
                                                     in.line))
                                    indexSet(cur, idxs[d], v, in.line);
                                return;
                            }
                            Value child;
                            if (!vmPlainIndexGet(cur, idxs[d], child))
                                child = indexGet(cur, idxs[d], in.line);
                            setAt(child, d + 1);
                            if (!vmPlainIndexSet(cur, idxs[d], child,
                                                 in.line))
                                indexSet(cur, idxs[d], child, in.line);
                        };
                    setAt(obj, 0);
                    // Stored value stays on the stack.
                    break;
                }
                case VM_NEW_ARRAY: {
                    auto arr = gcMake<std::vector<Value>>(GcKind::Arr);
                    fr.stack.push_back(Value::Arr(arr));
                    break;
                }
                case VM_ARRAY_PUSH: {
                    Value v = pop();
                    fr.stack.back().arr->push_back(v);
                    break;
                }
                case VM_ARRAY_SPREAD: {
                    Value val = pop();
                    auto& out = *fr.stack.back().arr;
                    if (val.kind == Value::Kind::Arr) {
                        for (const auto& e : *val.arr) out.push_back(e);
                    } else if (val.kind == Value::Kind::Bytes) {
                        for (unsigned char c : val.s) out.push_back(Value::Num(c));
                    } else if (val.kind == Value::Kind::Range) {
                        double step = val.rangeStep == 0 ? 1.0 : val.rangeStep;
                        double count = rangeCount(val.rangeStart, val.rangeEnd,
                                                  step, val.rangeIncl);
                        if (count > 10000000)
                            throw RuntimeError(in.line, "range spread would build " +
                                std::to_string(static_cast<long long>(count)) +
                                " values — too many to hold in memory; repeat over the range instead of spreading it");
                        for (double k = 0; k < count; k += 1)
                            out.push_back(Value::Num(val.rangeStart + k * step));
                    } else if (val.kind == Value::Kind::Map && isSetMap(val)) {
                        for (const auto& kv : *val.map) {
                            if (kv.first.size() >= 2 && kv.first[0] == '_' &&
                                kv.first[1] == '_') continue;
                            out.push_back(snapshotValue(kv.second));
                        }
                    } else if (val.kind == Value::Kind::Tensor) {
                        const TensorData& t = *val.tensor;
                        if (t.shape.empty())
                            throw RuntimeError(in.line, "cannot spread a scalar tensor — use item(t) for its number");
                        long long n = t.shape[0];
                        long long block = tensorNumel(t.shape) / (n == 0 ? 1 : n);
                        for (long long i = 0; i < n; i++) {
                            if (t.shape.size() == 1) {
                                out.push_back(Value::Num(t.data[static_cast<size_t>(i)]));
                            } else {
                                out.push_back(makeTensor(
                                    std::vector<long long>(t.shape.begin() + 1, t.shape.end()),
                                    std::vector<double>(t.data.begin() + i * block,
                                                        t.data.begin() + (i + 1) * block),
                                    t.device));
                            }
                        }
                    } else if (val.kind == Value::Kind::Flow) {
                        Value item;
                        size_t pulled = 0;
                        while (I.flowPull(val.flow, in.line, item)) {
                            out.push_back(item);
                            if (++pulled > 10000000) {
                                I.flowCloseQuiet(val.flow, in.line);
                                throw RuntimeError(in.line,
                                    "spread of this flow would build over 10000000 "
                                    "values — too many to hold in memory; repeat "
                                    "over the flow and stop early instead");
                            }
                        }
                    } else {
                        throw RuntimeError(in.line, "spread expects array, bytes, set, range, tensor or flow");
                    }
                    break;
                }
                case VM_NEW_MAP: {
                    auto m = gcMake<std::map<std::string, Value>>(GcKind::Map);
                    fr.stack.push_back(Value::Map(m));
                    break;
                }
                case VM_MAP_PUT: {
                    Value v = pop();
                    Value k = pop();
                    if (k.kind != Value::Kind::Str)
                        throw RuntimeError(in.line, "map keys must be strings");
                    Value& explicitMap = fr.localRef(in.b);
                    if (explicitMap.map->count(k.s))
                        throw RuntimeError(in.line, "duplicate key '" + k.s +
                            "' in map literal — keep one of them");
                    (*explicitMap.map)[k.s] = Value::Bool(true);
                    (*fr.localRef(in.a).map)[k.s] = v;
                    break;
                }
                case VM_MAP_SPREAD: {
                    Value src = pop();
                    if (src.kind != Value::Kind::Map || isSetMap(src) ||
                        src.map->count("__enum") || src.map->count("__channel") ||
                        src.map->count("__sqlite"))
                        throw RuntimeError(in.line, "map spread %{...m} expects a map to copy entries from, got " +
                            typeName(src) + " — example: cfg := %{...defaults, size: 14};");
                    syncModuleMap(src, I);
                    bool shaped = isShapedMap(src);
                    auto& m = *fr.localRef(in.a).map;
                    for (const auto& kv : *src.map) {
                        if (shaped && isInternalKey(kv.first)) continue;
                        if (shaped && (kv.second.kind == Value::Kind::Func ||
                                       kv.second.kind == Value::Kind::Native)) continue;
                        if (src.map->count("__tag") && !kv.first.empty() &&
                            kv.first.find_first_not_of("0123456789") == std::string::npos)
                            continue;
                        m[kv.first] = kv.second;
                    }
                    break;
                }
                case VM_NEW_SET: {
                    auto m = gcMake<std::map<std::string, Value>>(GcKind::Map);
                    (*m)["__set"] = Value::Str(setToken());
                    fr.stack.push_back(Value::Map(m));
                    break;
                }
                case VM_SET_ADD: {
                    Value v = pop();
                    checkSetMember(v, in.line);
                    (*fr.stack.back().map)[setKey(v)] = snapshotValue(v);
                    break;
                }
                case VM_RANGE: {
                    double st = 1.0;
                    Value stepV;
                    if (in.b) stepV = pop();
                    Value e = pop();
                    Value s = pop();
                    if (!isNumeric(s) || !isNumeric(e))
                        throw RuntimeError(in.line, "range bounds must be numbers");
                    if (in.b) {
                        if (!isNumeric(stepV))
                            throw RuntimeError(in.line, "range step must be a number");
                        st = numericToDouble(stepV);
                    }
                    if (st == 0.0)
                        throw RuntimeError(in.line, "range step cannot be 0");
                    double sd = numericToDouble(s), ed = numericToDouble(e);
                    if (!std::isfinite(sd) || !std::isfinite(ed) || !std::isfinite(st))
                        throw RuntimeError(in.line, "range bounds must be finite");
                    fr.stack.push_back(Value::Range(sd, ed, in.a != 0, st));
                    break;
                }
                case VM_CONCAT: {
                    std::string out;
                    size_t start = fr.stack.size() - in.a;
                    size_t total = 0;
                    for (size_t i = start; i < fr.stack.size(); i++)
                        total += fr.stack[i].s.size();
                    out.reserve(total);
                    for (size_t i = start; i < fr.stack.size(); i++)
                        out += fr.stack[i].s;
                    fr.stack.resize(start);
                    fr.stack.push_back(Value::Str(std::move(out)));
                    break;
                }
                case VM_TOSTRING: {
                    Value v = pop();
                    fr.stack.push_back(Value::Str(v.toString(false)));
                    break;
                }
                case VM_FORMAT: {
                    Value v = pop();
                    fr.stack.push_back(Value::Str(
                        formatWithSpec(v, chunk->names[in.a], in.line)));
                    break;
                }
                case VM_CHECK_TYPE:
                    checkType(fr.stack.back(), chunk->names[in.a], in.line,
                              baseEnv, I);
                    break;
                case VM_MUST_CHECK:
                    if (I.noMustDepth > 0)
                        throw RuntimeError(in.line,
                            "'must' does not work inside a needs/promises/always clause "
                            "or a parameter/field default — there is no enclosing "
                            "function for it to return the err from. Move the fallible "
                            "step into the function body: x := must parse_age(text);");
                    if (I.funcDepth == 0)
                        throw RuntimeError(in.line,
                            "'must' only works inside a function — it hands the err "
                            "result back from the enclosing function. At top level, "
                            "check r.ok yourself or use Result.unwrap(r) from "
                            "std/result.vel. Example inside a function: "
                            "x := must parse_age(text);");
                    break;
                case VM_MUST: {
                    Value r = pop();
                    bool shape = r.kind == Value::Kind::Map && !isSetMap(r) &&
                                 r.map->size() == 2;
                    if (shape) {
                        auto okIt = r.map->find("ok");
                        shape = okIt != r.map->end() &&
                                okIt->second.kind == Value::Kind::Bool &&
                                r.map->count(okIt->second.b ? "value" : "error") == 1;
                    }
                    if (!shape)
                        throw RuntimeError(in.line,
                            "'must' needs a result from Result.ok(...) / Result.err(...) "
                            "(std/result.vel), got " + typeName(r) + " " + r.toString(true) +
                            " — example: x := must parse_age(text); where parse_age "
                            "answers Result.ok(age) or Result.err(\"not a number\")");
                    if (r.map->at("ok").b) {
                        fr.stack.push_back(r.map->at("value"));
                    } else {
                        throw ReturnSignal{r};
                    }
                    break;
                }
                case VM_THROW_BIND_ERROR: {
                    const std::string& name = chunk->names[in.a];
                    if (in.b == 1)
                        throw RuntimeError(in.line,
                            "cannot assign to immutable variable '" +
                            name + "'");
                    if (in.b == 2 || in.b == 5)
                        throw RuntimeError(in.line,
                            "cannot use := on '" + name +
                            "' again — name already exists in this scope" +
                            (in.b == 2 ? " as immutable" : "") +
                            ". Rule: := creates a name once (fixed). "
                            "To change a value, create it with <- then "
                            "update with <-. Example: count <- 0; "
                            "count <- count + 1;");
                    if (in.b == 3)
                        throw RuntimeError(in.line,
                            "':=' cannot be used for index targets "
                            "(use '<-')");
                    if (in.b == 4)
                        throw RuntimeError(in.line,
                            "':=' cannot be used for field targets "
                            "(use '<-')");
                    throw RuntimeError(in.line,
                        "cannot change '" + name +
                        "' — it was created with := (immutable). "
                        "Use <- when you first create it if it needs "
                        "to change. Example: score <- 0; "
                        "score <- score + 1;  (not score := 0)");
                }
                case VM_THROW_ERROR: {
                    Value v = pop();
                    throw ErrorSignal{v, in.line, in.col};
                }
                case VM_ASSERT_FAIL: {
                    Value v = pop();
                    throw RuntimeError(in.line, v.s);
                }
                case VM_TRY_PUSH:
                    fr.handlers.push_back({in.a, fr.stack.size()});
                    I.tryDepth++;
                    break;
                case VM_TRY_POP:
                    fr.handlers.pop_back();
                    I.tryDepth--;
                    break;
                case VM_FOR_RANGE_INIT: {
                    double st = 1.0;
                    Value stepV;
                    if (in.c & 2) stepV = pop();
                    Value e = pop();
                    Value s = pop();
                    if (!isNumeric(s) || !isNumeric(e))
                        throw RuntimeError(in.line, "range bounds must be numbers");
                    double sd = numericToDouble(s), ed = numericToDouble(e);
                    if (in.c & 2) {
                        if (!isNumeric(stepV))
                            throw RuntimeError(in.line, "range step must be a number");
                        st = numericToDouble(stepV);
                        if (st == 0.0)
                            throw RuntimeError(in.line, "range step cannot be 0");
                    }
                    if (!std::isfinite(sd) || !std::isfinite(ed) || !std::isfinite(st))
                        throw RuntimeError(in.line, "range bounds must be finite");
                    if ((in.c & 4) && (ed < 0 || ed != std::floor(ed)))
                        throw RuntimeError(in.line, "repeat N times needs a whole number of times, got " + numToString(ed));
                    fr.slots[in.a] = Value::Num(sd);
                    fr.slots[in.a + 1] = Value::Num(st);
                    fr.slots[in.a + 2] = Value::Num(
                        rangeCount(sd, ed, st, (in.c & 1) != 0));
                    fr.slots[in.a + 3] = Value::Num(0);
                    break;
                }
                case VM_FOR_RANGE_NEXT: {
                    double k = fr.slots[in.a + 3].n;
                    if (k >= fr.slots[in.a + 2].n) {
                        ip = (size_t)in.c;
                    } else {
                        fr.defineLocal(in.b, Value::Num(
                            fr.slots[in.a].n + k * fr.slots[in.a + 1].n));
                        fr.slots[in.a + 3] = Value::Num(k + 1);
                    }
                    break;
                }
                case VM_FOREACH_INIT: {
                    Value it = pop();
                    vmForeachSnapshot(I, fr, chunk->foreachs[in.a], it, in.line);
                    break;
                }
                case VM_FOREACH_NEXT: {
                    const VmForeachSpec& spec = chunk->foreachs[in.a];
                    auto& st = fr.iters[spec.stateIdx];
                    if (st.isFlow) {
                        Value item;
                        if (!I.flowPull(st.flowVal.flow, in.line, item)) {
                            st.flowActive = false;
                            ip = (size_t)in.c;
                        } else {
                            vmForeachBind(fr, spec, item, 3, in.line);
                        }
                    } else if (st.pos >= st.items.size()) {
                        ip = (size_t)in.c;
                    } else {
                        Value item = st.items[st.pos++];
                        vmForeachBind(fr, spec, item, st.srcKind, in.line);
                    }
                    break;
                }
                case VM_FOREACH_CLOSE: {
                    const VmForeachSpec& spec = chunk->foreachs[in.a];
                    auto& st = fr.iters[spec.stateIdx];
                    if (st.flowActive) {
                        st.flowActive = false;
                        I.flowClose(st.flowVal.flow, in.line);
                    }
                    break;
                }
                default:
                    throw RuntimeError(in.line, "internal VM error: bad opcode");
                }
            }
            I.tryDepth = savedTryDepth;
            closeFlowsQuiet();
            return Value::Nil();
        } catch (const ErrorSignal& e) {
            if (!fr.handlers.empty()) {
                auto h = fr.handlers.back();
                fr.handlers.pop_back();
                I.tryDepth--;
                fr.stack.resize(h.stackSize);
                fr.stack.push_back(e.value);
                I.returning = false;
                I.errorStackLive = false;
                ip = (size_t)h.ip;
                continue;
            }
            I.tryDepth = savedTryDepth;
            std::exception_ptr orig = std::current_exception();
            rethrowWithDefer(orig, closeFlowsQuiet());
        } catch (const RuntimeError& e) {
            if (!fr.handlers.empty()) {
                auto h = fr.handlers.back();
                fr.handlers.pop_back();
                I.tryDepth--;
                fr.stack.resize(h.stackSize);
                fr.stack.push_back(Value::Str(e.what()));
                I.returning = false;
                I.errorStackLive = false;
                ip = (size_t)h.ip;
                continue;
            }
            I.tryDepth = savedTryDepth;
            std::exception_ptr orig = std::current_exception();
            rethrowWithDefer(orig, closeFlowsQuiet());
        } catch (...) {
            I.tryDepth = savedTryDepth;
            std::exception_ptr orig = std::current_exception();
            rethrowWithDefer(orig, closeFlowsQuiet());
        }
    }
}

// ---- Entry points ---------------------------------------------------------
bool vmCompileFunction(Interpreter& I, const std::shared_ptr<Function>& fn) {
    if (fn->vmState != 0) return fn->vmState == 1;
    VmCompiler c(I);
    bool ok = fn->body && c.compileFunctionBody(fn->params, fn->body);
    if (ok && !c.failed) {
        fn->vmState = 1;
        fn->vmSimple = vmFnSimple(fn);
        fn->vmChunk = c.chunk;
        I.vmFnCompiled++;
        if (c.chunk->hasTree) I.vmFnTree++;
        return true;
    }
    if (std::getenv("VELA_VM_DEBUG"))
        std::cerr << "vm: function fallback: "
                  << (fn->name.empty() ? "<lambda>" : fn->name) << "\n";
    fn->vmState = 2;
    I.vmFnFallback++;
    return false;
}

Value vmRunBody(Interpreter& I, const std::shared_ptr<Function>& fn,
                       const std::vector<Value>& paramValues) {
    auto chunk = std::static_pointer_cast<VmChunk>(fn->vmChunk);
    return vmRunChunk(I, chunk, fn->closure, paramValues, fn->vmUpvalues);
}

// Fast call path for simple functions (no defaults/variadic/types/
// contracts/touches): skips the Env frame entirely. Everything the
// tree-walk call sets up that is observable — depth limit, call
// stack, funcDepth, profile, error stack, tail-call stash — is
// reproduced here.
Value vmCallFast(Interpreter& I, const std::shared_ptr<Function>& fn,
                        std::vector<Value>& args, int line) {
    DepthGuard guard(I.depth);
    if (I.depth > I.maxDepth)
        throw RuntimeError(line, "maximum call depth exceeded (limit " +
                           std::to_string(I.maxDepth) + ")");
    struct GuardDirectReset {
        int saved;
        GuardDirectReset() : saved(g_guardDirect) { g_guardDirect = 0; }
        ~GuardDirectReset() { g_guardDirect = saved; }
    } guardReset;
    {
        static const std::string lambdaName = "<lambda>";
        Interpreter::FrameInfo fi;
        fi.name = fn->name.empty() ? &lambdaName : &fn->name;
        fi.line = line;
        I.callStack.push_back(std::move(fi));
    }
    struct ProfileGuard {
        Interpreter& I; std::string name;
        std::chrono::steady_clock::time_point t0; bool on;
        ~ProfileGuard() {
            if (!on) return;
            double sec = std::chrono::duration<double>(
                std::chrono::steady_clock::now() - t0).count();
            auto& e = I.profile[name]; e.first++; e.second += sec;
        }
    } pg{I, I.profiling ? (fn->name.empty() ? std::string("<lambda>") : fn->name)
                        : std::string(),
         I.profiling ? std::chrono::steady_clock::now()
                     : std::chrono::steady_clock::time_point{}, I.profiling};
    struct NoMustReset {
        int saved;
        NoMustReset() : saved(Interpreter::noMustDepth) {
            Interpreter::noMustDepth = 0;
        }
        ~NoMustReset() { Interpreter::noMustDepth = saved; }
    } noMustReset;
    Interpreter::TryBaseGuard tryBaseGuard;
    I.funcDepth++;
    Value result = Value::Nil();
    auto clearTail = [&]() {
        I.tailPending = false;
        I.tailCallee = Value::Nil();
        I.tailArgs.clear();
        I.tailReturnTypes.clear();
        I.tailPromises.clear();
    };
    try {
        I.funcFiles.push_back(&fn->sourceFile);
        try { result = vmRunBody(I, fn, args); }
        catch (...) { I.funcFiles.pop_back(); throw; }
        I.funcFiles.pop_back();
        if (I.returning) {
            result = I.returnValue;
            I.returning = false;
            I.returnValue = Value::Nil();
        }
    } catch (const ReturnSignal& r) {
        I.returning = false;
        result = r.value;
    } catch (const FlowCloseSignal&) {
        clearTail();
        I.returning = false;
        I.funcDepth--;
        I.callStack.pop_back();
        throw;
    } catch (const BreakSignal&) {
        clearTail();
        I.returning = false;
        I.funcDepth--;
        I.callStack.pop_back();
        throw RuntimeError(line, "'stop'/'bail' only works inside a loop or repeat");
    } catch (const ContinueSignal&) {
        clearTail();
        I.returning = false;
        I.funcDepth--;
        I.callStack.pop_back();
        throw RuntimeError(line, "'next'/'skip' only works inside a loop or repeat");
    } catch (const RuntimeError& e) {
        if (!I.errorStackLive) {
            I.errorStack = I.callStack;
            for (auto& f : I.errorStack) if (f.name) f.owned = *f.name;
            if (!I.errorStack.empty() && e.line > 0)
                I.errorStack.back().line = e.line;
            I.errorStackLive = true;
        }
        I.funcDepth--;
        I.callStack.pop_back();
        if (!fn->sourceFile.empty() &&
            std::string(e.what()).find('\n') == std::string::npos &&
            std::string(e.what()).find(fn->sourceFile) == std::string::npos)
            throw RuntimeError(line, std::string(e.what()) + " (inside " +
                               fn->sourceFile + " line " +
                               std::to_string(e.line) + ")");
        throw;
    } catch (const ErrorSignal& e) {
        clearTail();
        if (!I.errorStackLive) {
            I.errorStack = I.callStack;
            for (auto& f : I.errorStack) if (f.name) f.owned = *f.name;
            if (!I.errorStack.empty() && e.line > 0)
                I.errorStack.back().line = e.line;
            I.errorStackLive = true;
        }
        I.funcDepth--;
        I.callStack.pop_back();
        throw;
    } catch (...) {
        clearTail();
        if (!I.errorStackLive) {
            I.errorStack = I.callStack;
            for (auto& f : I.errorStack) if (f.name) f.owned = *f.name;
            I.errorStackLive = true;
        }
        I.funcDepth--;
        I.callStack.pop_back();
        throw;
    }
    I.funcDepth--;
    I.callStack.pop_back();
    return result;
}

static Value vmCallDirect(Interpreter& I, Value& callee,
                          std::vector<Value>& args, int line) {
    // Direct fast dispatch from VM call sites, bypassing the
    // I.call/callOnce layers for simple compiled functions. A tail
    // call made by a fast frame is consumed here in a loop; a
    // non-fast tail target goes through I.call, which owns the
    // trampoline and promise/return-type checks for its chain.
    if (I.tailPending) return I.call(callee, args, line);
    Value ownedCallee;
    std::vector<Value> ownedArgs;
    Value* curCallee = &callee;
    std::vector<Value>* curArgs = &args;
    int curLine = line;
    while (true) {
        if (curCallee->kind == Value::Kind::Func && I.vmOn && !I.debugOn) {
            auto fn = curCallee->func;
            if (fn->checked && fn->vmSimple &&
                curArgs->size() == fn->params.size() &&
                vmCompileFunction(I, fn)) {
                Value result = vmCallFast(I, fn, *curArgs, curLine);
                if (!I.tailPending) return result;
                ownedCallee = std::move(I.tailCallee);
                ownedArgs = std::move(I.tailArgs);
                curLine = I.tailLine;
                I.tailPending = false;
                I.tailCallee = Value::Nil();
                I.tailArgs.clear();
                I.tailReturnTypes.clear();
                I.tailPromises.clear();
                curCallee = &ownedCallee;
                curArgs = &ownedArgs;
                continue;
            }
        }
        return I.call(*curCallee, *curArgs, curLine);
    }
}

bool vmRunTopLevel(Interpreter& I, const std::vector<StmtPtr>& program) {
    VmCompiler c(I);
    c.isTop = true;
    c.chunk->isTop = true;
    for (auto& s : program) {
        vmScanDecls(s.get(), c.futureNames);
        if (auto b = dynamic_cast<BindStmt*>(s.get())) {
            if (auto ve = dynamic_cast<VarExpr*>(b->target.get()))
                c.topGlobals.insert(ve->name);
        } else if (auto f = dynamic_cast<FuncDeclStmt*>(s.get())) {
            c.topGlobals.insert(f->name);
        }
    }
    c.scopeDepth = 0;
    for (auto& s : program) {
        if (!c.compileStmt(s.get(), true)) {
            if (std::getenv("VELA_VM_DEBUG"))
                std::cerr << "vm: top-level fallback at line " << s->line << "\n";
            I.vmTopFallback++;
            return false;
        }
    }
    c.emit(VM_HALT, 1);
    c.chunk->numSlots = c.slotCount;
    I.vmTopCompiled++;
    vmRunChunk(I, c.chunk, I.global, {}, {});
    return true;
}

