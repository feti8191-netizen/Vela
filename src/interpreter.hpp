// ---------------------------------------------------------------------------
// Interpreter implementation
// ---------------------------------------------------------------------------
// DepthGuard is declared in vela.hpp (the VM unit uses it too).

// ---------------------------------------------------------------------------
// Effects: `touches files, net` / `touches nothing`
// ---------------------------------------------------------------------------
// A declared function promises which outside-world capabilities it
// uses. Two halves enforce the promise:
//   1. Static, at definition time (checkTouchesDeclaration below):
//      walk the body, resolve every name that can be resolved —
//      builtins by their registered native name (so aliases and std
//      wrappers count), namespace members (Net.connect), local
//      function values, and undeclared helper functions recursively
//      (transitive where static). A body that visibly touches more
//      than declared is refused before the function ever runs.
//   2. Runtime backstop (Interpreter::callOnce): declared frames on
//      the touches stack must allow every capability native actually
//      invoked, so a dynamic call the static walk could not see (a
//      function passed in as a parameter, a helper defined later, a
//      record method) still cannot smuggle access in.
// Undeclared functions are unchecked, exactly as before this feature.
// Only files and net are tracked; terminal, clock, randomness and
// environment are deliberately not capabilities here.
static int nativeTouchesMask(const std::string& name) {
    if (name.rfind("net_", 0) == 0 || name.rfind("ws_", 0) == 0 ||
        name == "http_request" || name == "http_serve")
        return 2; // net
    if (name == "run" || name == "run_argv" || name == "parallel_together" ||
        name == "borrow")
        return 3; // a command can touch files and the network
    static const char* files[] = {
        "read_file", "write_file", "append_file", "list_dir",
        "file_exists", "remove_file", "make_dir", "rename_file",
        "copy_file", "fs_stat", "fs_is_link", "fs_remove_tree",
        "sha256_file", "canonical_path", "save_art", "sqlite_open",
        "read_bytes", "write_bytes", "archive_extract",
        "sqlite_exec", "chdir", "cwd", "script_dir", nullptr};
    for (int i = 0; files[i]; i++)
        if (name == files[i]) return 1; // files
    return 0;
}
static std::string touchesText(int mask) {
    if (mask == 0) return "nothing";
    if (mask == 3) return "files, net";
    return mask == 1 ? "files" : "net";
}

namespace {
struct TouchesScanner {
    // First evidence per capability bit, for a plain error message:
    // "read_file at line 4", "helper 'load' (line 2)".
    std::map<int, std::string> evidence;
    std::unordered_set<const Function*> visiting;
    std::string selfName; // root function name (recursion), may be empty
    int rootMask = 0;
    int depth = 0;

    using Bound = std::unordered_set<std::string>;
    using Locals = std::map<std::string, int>; // local fn name -> mask

    void note(int mask, const std::string& what, int line) {
        for (int bit : {1, 2})
            if ((mask & bit) && !evidence.count(bit))
                evidence[bit] = what + " at line " + std::to_string(line);
    }

    // Mask of a resolved function/native value; -1 when the value is
    // not a function at all.
    int valueMask(const Value& v, const std::string& via, int line) {
        if (v.kind == Value::Kind::Native) {
            int m = nativeTouchesMask(v.native->nativeName);
            if (m) note(m, via.empty() ? v.native->nativeName : via, line);
            return m;
        }
        if (v.kind == Value::Kind::Func) {
            auto fn = v.func;
            if (fn->touchesDeclared) {
                if (fn->touchesMask)
                    note(fn->touchesMask,
                         via.empty() ? "'" + fn->name + "'" : via, line);
                return fn->touchesMask;
            }
            int m = scanFunction(fn);
            if (m) note(m, via.empty() ? "helper '" + fn->name + "'" : via, line);
            return m;
        }
        return -1;
    }

    int scanFunction(const std::shared_ptr<Function>& fn) {
        if (!fn || visiting.count(fn.get()) || depth > 128) return 0;
        visiting.insert(fn.get());
        depth++;
        Bound bound;
        for (auto& p : fn->params) bound.insert(p.name);
        Locals locals;
        int mask = 0;
        EnvPtr env = fn->closure;
        for (auto& p : fn->params)
            if (p.defaultValue) mask |= scanExpr(p.defaultValue, env, bound, locals);
        for (auto& c : fn->needs) mask |= scanExpr(c.expr, env, bound, locals);
        for (auto& c : fn->promises) mask |= scanExpr(c.expr, env, bound, locals);
        if (fn->body) mask |= scanBlock(fn->body, env, bound, locals);
        depth--;
        visiting.erase(fn.get());
        return mask;
    }

    // If `e` is a plain function value (name, namespace member, or
    // lambda), its mask; otherwise -1 and the caller scans it as an
    // ordinary expression. Used so `f := read_file;` alone touches
    // nothing, while calling f later counts.
    int aliasMask(const ExprPtr& e, const EnvPtr& env,
                  const Bound& bound, const Locals& locals,
                  const std::string& bindName) {
        if (auto var = dynamic_cast<VarExpr*>(e.get())) {
            if (bound.count(var->name)) {
                auto it = locals.find(var->name);
                return it == locals.end() ? -1 : it->second;
            }
            if (!selfName.empty() && var->name == selfName) return rootMask;
            if (!env) return -1;
            Value* v = env->lookup(var->name);
            if (!v) return -1;
            Value copy = *v;
            int m = valueMask(copy, "", e->line);
            return m;
        }
        if (auto field = dynamic_cast<FieldExpr*>(e.get())) {
            if (auto obj = dynamic_cast<VarExpr*>(field->object.get())) {
                if (!bound.count(obj->name) && env) {
                    Value* v = env->lookup(obj->name);
                    if (v && v->kind == Value::Kind::Map) {
                        auto it = v->map->find(field->field);
                        if (it != v->map->end()) {
                            Value copy = it->second;
                            return valueMask(copy, obj->name + "." + field->field,
                                             e->line);
                        }
                    }
                }
            }
            return -1;
        }
        if (auto lam = dynamic_cast<LambdaExpr*>(e.get())) {
            if (lam->touchesDeclared) return lam->touchesMask;
            // Iterate to a fixed point so a lambda that calls itself
            // through its bind name reports its whole mask.
            int mask = 0;
            for (int pass = 0; pass < 4; pass++) {
                Bound b = bound;
                Locals l = locals;
                for (auto& p : lam->params) b.insert(p.name);
                if (!bindName.empty()) { b.insert(bindName); l[bindName] = mask; }
                int m = 0;
                for (auto& p : lam->params)
                    if (p.defaultValue) m |= scanExpr(p.defaultValue, env, bound, locals);
                for (auto& c : lam->needs) m |= scanExpr(c.expr, env, b, l);
                for (auto& c : lam->promises) m |= scanExpr(c.expr, env, b, l);
                if (lam->body) m |= scanBlock(lam->body, env, b, l);
                if (m == mask) break;
                mask = m;
            }
            return mask;
        }
        return -1;
    }

    int scanBlock(const std::shared_ptr<BlockStmt>& blk, const EnvPtr& env,
                  Bound bound, Locals locals) {
        int mask = 0;
        for (auto& st : blk->stmts) mask |= scanStmt(st, env, bound, locals);
        return mask;
    }

    static void patternBinds(const Pattern& pat, Bound& bound) {
        if (!pat.bind.empty()) bound.insert(pat.bind);
        if (!pat.rest.empty()) bound.insert(pat.rest);
        for (auto& e : pat.elems) patternBinds(e, bound);
        for (auto& e : pat.mapEntries) patternBinds(e.second, bound);
    }

    int scanStmt(const StmtPtr& st, const EnvPtr& env,
                 Bound& bound, Locals& locals) {
        if (auto blk = dynamic_cast<BlockStmt*>(st.get()))
            return scanBlock(std::shared_ptr<BlockStmt>(blk, [](BlockStmt*) {}),
                             env, bound, locals);
        if (auto bind = dynamic_cast<BindStmt*>(st.get())) {
            auto target = dynamic_cast<VarExpr*>(bind->target.get());
            if (target) {
                int m = aliasMask(bind->value, env, bound, locals, target->name);
                bound.insert(target->name);
                if (m >= 0) { locals[target->name] = m; return 0; }
                locals.erase(target->name);
                return scanExpr(bind->value, env, bound, locals);
            }
            return scanExpr(bind->target, env, bound, locals) |
                   scanExpr(bind->value, env, bound, locals);
        }
        if (auto decl = dynamic_cast<FuncDeclStmt*>(st.get())) {
            int m;
            if (decl->touchesDeclared) {
                m = decl->touchesMask;
            } else {
                m = 0;
                for (int pass = 0; pass < 4; pass++) {
                    Bound b = bound;
                    Locals l = locals;
                    for (auto& p : decl->params) b.insert(p.name);
                    b.insert(decl->name);
                    l[decl->name] = m;
                    int got = 0;
                    for (auto& p : decl->params)
                        if (p.defaultValue)
                            got |= scanExpr(p.defaultValue, env, bound, locals);
                    for (auto& c : decl->needs) got |= scanExpr(c.expr, env, b, l);
                    for (auto& c : decl->promises) got |= scanExpr(c.expr, env, b, l);
                    if (decl->body) got |= scanBlock(decl->body, env, b, l);
                    if (got == m) break;
                    m = got;
                }
            }
            bound.insert(decl->name);
            locals[decl->name] = m;
            return 0; // defining it touches nothing; calling it counts
        }
        if (auto imp = dynamic_cast<ImportStmt*>(st.get())) {
            note(1, "import \"" + imp->path + "\" (reading a module file)",
                 imp->line);
            if (!imp->asName.empty()) bound.insert(imp->asName);
            for (auto& n : imp->names) bound.insert(n);
            return 1;
        }
        if (dynamic_cast<CheckStmt*>(st.get()) ||
            dynamic_cast<RecordDeclStmt*>(st.get()) ||
            dynamic_cast<EnumDeclStmt*>(st.get()) ||
            dynamic_cast<TraitDeclStmt*>(st.get()) ||
            dynamic_cast<ImplStmt*>(st.get()))
            return 0; // checked at their own declaration; runtime backstops calls
        if (auto e = dynamic_cast<ExprStmt*>(st.get()))
            return scanExpr(e->expr, env, bound, locals);
        if (auto r = dynamic_cast<ReturnStmt*>(st.get()))
            return r->value ? scanExpr(r->value, env, bound, locals) : 0;
        if (auto g = dynamic_cast<GiveStmt*>(st.get()))
            return scanExpr(g->value, env, bound, locals);
        if (auto t = dynamic_cast<ThrowStmt*>(st.get()))
            return scanExpr(t->value, env, bound, locals);
        if (auto a = dynamic_cast<AssertStmt*>(st.get())) {
            int m = scanExpr(a->cond, env, bound, locals);
            if (a->message) m |= scanExpr(a->message, env, bound, locals);
            return m;
        }
        if (auto d = dynamic_cast<DeferStmt*>(st.get())) {
            Bound b = bound; Locals l = locals;
            return scanStmt(d->body, env, b, l);
        }
        if (auto i = dynamic_cast<IfStmt*>(st.get())) {
            int m = scanExpr(i->cond, env, bound, locals);
            m |= scanBlock(i->thenB, env, bound, locals);
            if (i->elseB) { Bound b = bound; Locals l = locals;
                            m |= scanStmt(i->elseB, env, b, l); }
            return m;
        }
        if (auto w = dynamic_cast<WhileStmt*>(st.get()))
            return scanExpr(w->cond, env, bound, locals) |
                   scanBlock(w->body, env, bound, locals);
        if (auto d = dynamic_cast<DrawStmt*>(st.get()))
            return scanExpr(d->width, env, bound, locals) |
                   scanExpr(d->height, env, bound, locals) |
                   scanBlock(d->body, env, bound, locals);
        if (auto f = dynamic_cast<ForRangeStmt*>(st.get())) {
            int m = scanExpr(f->start, env, bound, locals) |
                    scanExpr(f->end, env, bound, locals);
            if (f->step) m |= scanExpr(f->step, env, bound, locals);
            Bound b = bound; b.insert(f->var);
            return m | scanBlock(f->body, env, b, locals);
        }
        if (auto f = dynamic_cast<ForEachStmt*>(st.get())) {
            int m = scanExpr(f->iterable, env, bound, locals);
            Bound b = bound;
            if (!f->var.empty()) b.insert(f->var);
            for (auto& n : f->destructure) b.insert(n);
            return m | scanBlock(f->body, env, b, locals);
        }
        if (auto t = dynamic_cast<TryCatchStmt*>(st.get())) {
            int m = scanBlock(t->tryBlock, env, bound, locals);
            Bound b = bound;
            if (!t->catchVar.empty()) b.insert(t->catchVar);
            return m | scanBlock(t->catchBlock, env, b, locals);
        }
        return 0; // break / continue
    }

    int scanExpr(const ExprPtr& e, const EnvPtr& env,
                 const Bound& bound, const Locals& locals) {
        if (!e) return 0;
        if (auto var = dynamic_cast<VarExpr*>(e.get())) {
            if (bound.count(var->name)) {
                auto it = locals.find(var->name);
                if (it != locals.end() && it->second) {
                    note(it->second, "'" + var->name + "'", e->line);
                    return it->second;
                }
                return 0;
            }
            if (!selfName.empty() && var->name == selfName) return rootMask;
            if (!env) return 0;
            Value* v = env->lookup(var->name);
            if (!v) return 0; // unknown/dynamic: runtime backstop decides
            Value copy = *v;
            int m = valueMask(copy, "", e->line);
            return m < 0 ? 0 : m;
        }
        if (auto field = dynamic_cast<FieldExpr*>(e.get())) {
            int m = aliasMask(e, env, bound, locals, "");
            if (m >= 0) return m;
            return scanExpr(field->object, env, bound, locals);
        }
        if (dynamic_cast<LambdaExpr*>(e.get())) {
            int m = aliasMask(e, env, bound, locals, "");
            if (m) note(m, "a lambda handed out here", e->line);
            return m < 0 ? 0 : m;
        }
        if (auto a = dynamic_cast<AssignExpr*>(e.get()))
            return scanExpr(a->target, env, bound, locals) |
                   scanExpr(a->value, env, bound, locals);
        if (auto c = dynamic_cast<CallExpr*>(e.get())) {
            int m = scanExpr(c->callee, env, bound, locals);
            for (auto& arg : c->args) m |= scanExpr(arg.expr, env, bound, locals);
            return m;
        }
        if (auto b = dynamic_cast<BinaryExpr*>(e.get()))
            return scanExpr(b->left, env, bound, locals) |
                   scanExpr(b->right, env, bound, locals);
        if (auto u = dynamic_cast<UnaryExpr*>(e.get()))
            return scanExpr(u->operand, env, bound, locals);
        if (auto u = dynamic_cast<MustExpr*>(e.get()))
            return scanExpr(u->operand, env, bound, locals);
        if (auto i = dynamic_cast<IndexExpr*>(e.get()))
            return scanExpr(i->object, env, bound, locals) |
                   scanExpr(i->index, env, bound, locals);
        if (auto s = dynamic_cast<SliceExpr*>(e.get())) {
            int m = scanExpr(s->object, env, bound, locals);
            if (s->start) m |= scanExpr(s->start, env, bound, locals);
            if (s->end) m |= scanExpr(s->end, env, bound, locals);
            if (s->step) m |= scanExpr(s->step, env, bound, locals);
            return m;
        }
        if (auto s = dynamic_cast<StringInterpExpr*>(e.get())) {
            int m = 0;
            for (auto& part : s->parts)
                if (part.expr) m |= scanExpr(part.expr, env, bound, locals);
            return m;
        }
        if (auto r = dynamic_cast<RangeExpr*>(e.get())) {
            int m = scanExpr(r->start, env, bound, locals) |
                    scanExpr(r->end, env, bound, locals);
            if (r->step) m |= scanExpr(r->step, env, bound, locals);
            return m;
        }
        if (auto p = dynamic_cast<PipeExpr*>(e.get()))
            return scanExpr(p->left, env, bound, locals) |
                   scanExpr(p->right, env, bound, locals);
        if (auto mch = dynamic_cast<MatchExpr*>(e.get())) {
            int m = scanExpr(mch->subject, env, bound, locals);
            for (auto& arm : mch->arms) {
                Bound b = bound;
                patternBinds(arm.pat, b);
                if (arm.guard) m |= scanExpr(arm.guard, env, b, locals);
                if (arm.body) m |= scanExpr(arm.body, env, b, locals);
                if (arm.blockBody) m |= scanBlock(arm.blockBody, env, b, locals);
            }
            return m;
        }
        if (auto i = dynamic_cast<IsExpr*>(e.get()))
            return scanExpr(i->operand, env, bound, locals);
        if (auto a = dynamic_cast<ArrayExpr*>(e.get())) {
            int m = 0;
            for (auto& el : a->elems) m |= scanExpr(el.expr, env, bound, locals);
            return m;
        }
        if (auto mp = dynamic_cast<MapExpr*>(e.get())) {
            int m = 0;
            for (auto& en : mp->entries) {
                if (en.key) m |= scanExpr(en.key, env, bound, locals);
                m |= scanExpr(en.value, env, bound, locals);
            }
            return m;
        }
        if (auto d = dynamic_cast<DestructureGetExpr*>(e.get())) {
            int m = scanExpr(d->object, env, bound, locals);
            if (d->fallback) m |= scanExpr(d->fallback, env, bound, locals);
            return m;
        }
        if (auto p = dynamic_cast<PeekExpr*>(e.get())) {
            int m = 0;
            for (auto& arg : p->args) m |= scanExpr(arg.expr, env, bound, locals);
            if (p->pipeValue) m |= scanExpr(p->pipeValue, env, bound, locals);
            return m;
        }
        if (auto s = dynamic_cast<SetLiteralExpr*>(e.get())) {
            int m = 0;
            for (auto& el : s->elems) m |= scanExpr(el, env, bound, locals);
            return m;
        }
        if (auto c = dynamic_cast<CompExpr*>(e.get())) {
            int m = 0;
            Bound b = bound;
            for (auto& cl : c->clauses) {
                m |= scanExpr(cl.source, env, b, locals);
                b.insert(cl.var);
                if (cl.guard) m |= scanExpr(cl.guard, env, b, locals);
            }
            if (c->keyExpr) m |= scanExpr(c->keyExpr, env, b, locals);
            m |= scanExpr(c->valueExpr, env, b, locals);
            return m;
        }
        if (auto t = dynamic_cast<TernaryExpr*>(e.get()))
            return scanExpr(t->cond, env, bound, locals) |
                   scanExpr(t->thenE, env, bound, locals) |
                   scanExpr(t->elseE, env, bound, locals);
        if (auto r = dynamic_cast<RecordConstructExpr*>(e.get())) {
            int m = 0;
            for (auto& sp : r->spreads) m |= scanExpr(sp, env, bound, locals);
            for (auto& f : r->fields) m |= scanExpr(f.second, env, bound, locals);
            return m;
        }
        return 0; // literal
    }
};
} // namespace

void Interpreter::checkTouchesDeclaration(
        const std::shared_ptr<Function>& fn, const std::string& selfName) {
    if (!fn->touchesDeclared) return;
    TouchesScanner scan;
    scan.selfName = selfName;
    scan.rootMask = fn->touchesMask;
    scan.visiting.insert(fn.get());
    int used = 0;
    TouchesScanner::Bound bound;
    for (auto& p : fn->params) bound.insert(p.name);
    TouchesScanner::Locals locals;
    EnvPtr env = fn->closure;
    for (auto& p : fn->params)
        if (p.defaultValue) used |= scan.scanExpr(p.defaultValue, env, bound, locals);
    for (auto& c : fn->needs) used |= scan.scanExpr(c.expr, env, bound, locals);
    for (auto& c : fn->promises) used |= scan.scanExpr(c.expr, env, bound, locals);
    if (fn->body) used |= scan.scanBlock(fn->body, env, bound, locals);
    int extra = used & ~fn->touchesMask;
    if (!extra) return;
    int bit = (extra & 1) ? 1 : 2;
    std::string name = fn->name.empty() ? "<lambda>" : fn->name;
    throw RuntimeError(fn->touchesLine,
        "touches check failed: '" + name + "' declares 'touches " +
        touchesText(fn->touchesMask) + "' but its body touches " +
        touchesText(bit) + " through " + scan.evidence[bit] +
        " — add " + touchesText(bit) + " to the touches clause of '" +
        name + "' (touches " + touchesText(fn->touchesMask | bit) +
        "), or move that work out of '" + name + "'");
}

// `promises` blames the function: it returned an answer that broke
// its own word. `answer` is bound in the snapshot env (parameters as
// passed, so a body that mutates its parameters cannot move the
// goalposts), shadowing any parameter literally named answer.
static void checkPromises(const PendingPromise& pending, const Value& answer,
                          Interpreter& I) {
    pending.env->vars["answer"] = answer;
    for (size_t i = 0; i < pending.clauses.size(); i++) {
        std::string problem;
        bool ok = evalContractClause(pending.clauses[i], pending.env, I, problem);
        if (ok) continue;
        std::string name = pending.fnName.empty() ? "<lambda>" : pending.fnName;
        if (!problem.empty())
            throw RuntimeError(pending.callLine, "contract broken: '" + name +
                "' promises check could not be evaluated: " + problem +
                " — fix the promises clause in '" + name + "'");
        throw RuntimeError(pending.callLine, "contract broken: '" + name +
            "' broke its promises — it answered " + answer.toString(true) +
            ", which its promises clause does not allow. The fault is in '" +
            name + "', not in the caller");
    }
}


// ---------------------------------------------------------------------------
// Flows: lazy generators (`flow name(params) { give value; ... }`)
// ---------------------------------------------------------------------------
// The body runs on its own thread, parked at each `give`. The
// handshake below is the whole concurrency story: exactly one thread
// executes Vela at a time (the consumer parks in flowDrive while the
// body runs; the body parks in GiveStmt while the consumer runs), so
// shared interpreter state needs no locks around evaluation — only
// the per-execution context swap in flowDrive. This is the same
// one-runner discipline cooperative tasks use, applied to suspension
// instead of scheduling. A CPS transform would have to rewrite every
// statement/expression form; the thread keeps give legal anywhere a
// statement is legal in the body (loops, try, match arms via blocks).
Interpreter::FlowContext Interpreter::captureFlowContext() {
    FlowContext c;
    c.defers = std::move(defers); defers.clear();
    c.deferDepth = deferDepth; deferDepth = 0;
    c.invariantChecking = std::move(invariantChecking); invariantChecking.clear();
    c.pendingChecks = std::move(pendingChecks); pendingChecks.clear();
    c.checkDepth = checkDepth; checkDepth = 0;
    c.dirStack = std::move(dirStack); dirStack.clear();
    c.fileStack = std::move(fileStack); fileStack.clear();
    c.funcFiles = std::move(funcFiles); funcFiles.clear();
    return c;
}
void Interpreter::installFlowContext(FlowContext&& c) {
    defers = std::move(c.defers);
    deferDepth = c.deferDepth;
    invariantChecking = std::move(c.invariantChecking);
    pendingChecks = std::move(c.pendingChecks);
    checkDepth = c.checkDepth;
    dirStack = std::move(c.dirStack);
    fileStack = std::move(c.fileStack);
    funcFiles = std::move(c.funcFiles);
}

Value Interpreter::makeFlow(const std::shared_ptr<Function>& fn,
                            std::vector<Value>& args, int line) {
    // Arity/shape errors are reported at the call, like a function;
    // defaults, parameter types, needs, and the body itself are lazy
    // and run on the first pull.
    checkCallableShape(fn, args, line);
    auto st = std::make_shared<FlowState>();
    st->fn = fn;
    st->args = args;
    st->callLine = line;
    st->nestDepth = g_flowNest + 1;
    if (flows.size() > 1024) {
        flows.erase(std::remove_if(flows.begin(), flows.end(),
                    [](const std::weak_ptr<FlowState>& w) { return w.expired(); }),
                    flows.end());
    }
    flows.push_back(st);
    return Value::Flow(st);
}

static void flowRunner(Interpreter* I, std::shared_ptr<FlowState> st) {
    g_activeInterp = I;
    g_currentFlow = st.get();
    g_flowNest = st->nestDepth;
    flowSpinWait(st->turn, 1);
    {
        std::unique_lock<std::mutex> lk(st->m);
        st->cv.wait(lk, [&] { return st->resume; });
    }
    st->giveFuncDepth = Interpreter::funcDepth + 1;
    Value callee = Value::Func(st->fn);
    std::vector<Value> args = st->args;
    FlowState::State finalState = FlowState::State::Done;
    std::exception_ptr error;
    std::vector<std::pair<std::string, int>> frames;
    try {
        Value result = I->callOnce(callee, args, st->callLine, true);
        if (!result.isNil())
            throw RuntimeError(st->callLine,
                "flow '" + st->displayName() + "' answered " +
                result.toString(true) +
                " with '->' — a flow hands values out one at a time with "
                "give; use '-> ;' to finish early");
    } catch (const FlowCloseSignal&) {
        finalState = FlowState::State::Closed;
    } catch (...) {
        finalState = FlowState::State::Failed;
        error = std::current_exception();
        for (const auto& f : Interpreter::errorStack)
            frames.push_back({f.owned.empty() && f.name ? *f.name : f.owned, f.line});
        if (frames.empty())
            frames.push_back({st->displayName(), st->callLine});
        Interpreter::errorStackLive = false;
    }
    // Drop every Value local BEFORE signalling: after the signal the
    // consumer runs Vela again, and destroying shared containers here
    // would race with it.
    args.clear();
    callee = Value::Nil();
    {
        std::lock_guard<std::mutex> lk(st->m);
        st->state = finalState;
        st->error = error;
        st->errorFrames = std::move(frames);
        st->resume = false;
        st->yielded = false;
    }
    st->turn.store(0, std::memory_order_release);
    st->cv.notify_all();
    g_currentFlow = nullptr;
}

void Interpreter::flowDrive(const std::shared_ptr<FlowState>& st, int line,
                            bool close, bool& hasValue, Value& out) {
    hasValue = false;
    bool startThread = false;
    {
        std::lock_guard<std::mutex> lk(st->m);
        if (st->state == FlowState::State::Fresh) {
            // Depth is the pull chain, not the creation site: a relay
            // flow created at top level still nests when an outer flow
            // body is the one pulling it.
            if (g_flowNest + 1 > st->nestDepth) st->nestDepth = g_flowNest + 1;
            if (st->nestDepth > 256)
                throw RuntimeError(line, "flows nested too deeply (limit 256 flows pulling flows) — flatten the pipeline");
            if (liveFlows >= 1024)
                throw RuntimeError(line, "too many flows running at once (limit 1024) — close flows you are done with (flow.close())");
            startThread = true;
            liveFlows++;
        }
        st->closeRequested = close;
        if (close) st->closing = true;
        st->yielded = false;
        st->resume = true;
        st->state = FlowState::State::Running;
    }
    FlowContext consumerCtx = captureFlowContext();
    if (st->ctxValid) installFlowContext(std::move(st->ctx));
    else installFlowContext(FlowContext{});
    st->ctxValid = false;
    if (startThread) {
        try {
            st->th.start([this, st]() { flowRunner(this, st); });
        } catch (...) {
            st->ctx = captureFlowContext();
            st->ctxValid = true;
            installFlowContext(std::move(consumerCtx));
            {
                std::lock_guard<std::mutex> lk(st->m);
                st->state = FlowState::State::Failed;
                st->resume = false;
            }
            liveFlows--;
            st->turn.store(0, std::memory_order_release);
            throw RuntimeError(line, "could not start flow '" + st->displayName() + "' (thread creation failed)");
        }
    }
    st->turn.store(1, std::memory_order_release);
    st->cv.notify_all();
    std::exception_ptr error;
    std::vector<std::pair<std::string, int>> frames;
    bool finished = false;
    flowSpinWait(st->turn, 0);
    {
        std::unique_lock<std::mutex> lk(st->m);
        st->cv.wait(lk, [&] { return st->state != FlowState::State::Running; });
        hasValue = st->yielded;
        if (hasValue) out = st->yieldedValue;
        st->yieldedValue = Value::Nil();
        finished = st->state == FlowState::State::Done ||
                   st->state == FlowState::State::Closed ||
                   st->state == FlowState::State::Failed;
        if (st->state == FlowState::State::Failed) {
            error = st->error;
            frames = st->errorFrames;
        }
    }
    st->ctx = captureFlowContext();
    st->ctxValid = true;
    installFlowContext(std::move(consumerCtx));
    if (finished && st->th.joinable() && !st->joined) {
        st->th.join();
        st->joined = true;
        liveFlows--;
    }
    if (error) {
        // The body's stack, under the puller's frames: one trace from
        // the consumer down into the flow, like a normal call.
        errorStack.clear();
        for (const auto& f : callStack) {
            FrameInfo fi;
            fi.owned = f.owned.empty() && f.name ? *f.name : f.owned;
            fi.line = f.line;
            errorStack.push_back(std::move(fi));
        }
        for (const auto& fr : frames) {
            FrameInfo fi;
            fi.owned = fr.first;
            fi.line = fr.second;
            errorStack.push_back(std::move(fi));
        }
        errorStackLive = true;
        std::rethrow_exception(error);
    }
}

bool Interpreter::flowPull(const std::shared_ptr<FlowState>& st, int line, Value& out) {
    {
        std::lock_guard<std::mutex> lk(st->m);
        switch (st->state) {
            case FlowState::State::Running:
                throw RuntimeError(line, "flow '" + st->displayName() +
                    "' is already running — a flow cannot pull itself");
            case FlowState::State::Done:
            case FlowState::State::Closed:
            case FlowState::State::Failed: {
                std::string how = st->state == FlowState::State::Done ? "already finished"
                                : st->state == FlowState::State::Closed ? "already closed"
                                : "already failed";
                throw RuntimeError(line, "flow '" + st->displayName() + "' is " + how +
                    " — a flow is single-use; call " + st->displayName() +
                    "(...) again for a fresh one");
            }
            default: break;
        }
    }
    bool has = false;
    flowDrive(st, line, false, has, out);
    return has;
}

void Interpreter::flowClose(const std::shared_ptr<FlowState>& st, int line) {
    {
        std::lock_guard<std::mutex> lk(st->m);
        switch (st->state) {
            case FlowState::State::Done:
            case FlowState::State::Closed:
            case FlowState::State::Failed:
                return; // closing a finished flow is a no-op
            case FlowState::State::Fresh:
                st->state = FlowState::State::Closed; // body never ran
                return;
            case FlowState::State::Running:
                throw RuntimeError(line, "flow '" + st->displayName() +
                    "' is running — it cannot close itself");
            default: break;
        }
    }
    bool has = false;
    Value out;
    flowDrive(st, line, true, has, out);
}

std::exception_ptr Interpreter::flowCloseQuiet(const std::shared_ptr<FlowState>& st, int line) {
    // A running flow cannot be closed from inside itself; the error
    // already in flight is the one that matters.
    {
        std::lock_guard<std::mutex> lk(st->m);
        if (st->state == FlowState::State::Running) return nullptr;
    }
    try { flowClose(st, line); }
    catch (...) { return std::current_exception(); }
    return nullptr;
}

void Interpreter::shutdownFlows() {
    // Abandoned suspended flows still get their cleanup: close every
    // flow that never finished so its defers run before we go.
    auto registered = flows;
    flows.clear();
    for (auto& w : registered) {
        auto st = w.lock();
        if (!st) continue;
        if (auto e = flowCloseQuiet(st, st->callLine)) {
            try { std::rethrow_exception(e); }
            catch (const RuntimeError& re) {
                std::cerr << "flow '" << st->displayName()
                          << "' cleanup failed: " << re.what() << "\n";
            } catch (const ErrorSignal& es) {
                std::cerr << "flow '" << st->displayName()
                          << "' cleanup failed: " << es.value.toString(false) << "\n";
            } catch (...) {
                std::cerr << "flow '" << st->displayName() << "' cleanup failed\n";
            }
        }
    }
}

Value Interpreter::call(const Value& calleeIn, std::vector<Value>& argsIn, int lineIn) {
    // No copies on the common path: only a tail call needs owned
    // callee/args to continue the trampoline.
    const Value* callee = &calleeIn;
    std::vector<Value>* args = &argsIn;
    Value ownedCallee;
    std::vector<Value> ownedArgs;
    int line = lineIn;
    std::vector<std::tuple<std::string,int,EnvPtr>> pendingReturnTypes;
    std::vector<PendingPromise> pendingPromises;
    // A tail call may already be pending for a frame OUTSIDE this call:
    // defers run during that frame's unwind, and a defer calling a
    // function must neither consume nor clobber the outer stash. Park
    // it for the duration of this call and put it back on every exit.
    bool hadPending = tailPending;
    Value savedCallee;
    std::vector<Value> savedArgs;
    int savedLine = 0;
    std::vector<std::pair<std::string, EnvPtr>> savedReturnTypes;
    std::vector<PendingPromise> savedPromises;
    if (hadPending) {
        savedCallee = std::move(tailCallee);
        savedArgs = std::move(tailArgs);
        savedLine = tailLine;
        savedReturnTypes = std::move(tailReturnTypes);
        savedPromises = std::move(tailPromises);
        tailPending = false;
        tailCallee = Value::Nil();
        tailArgs.clear();
        tailReturnTypes.clear();
        tailPromises.clear();
    }
    size_t tailTouchesAdded = 0;
    struct TailTouchesGuard {
        size_t& added;
        ~TailTouchesGuard() {
            while (added > 0 && !Interpreter::touchesStack.empty()) {
                Interpreter::touchesStack.pop_back();
                added--;
            }
        }
    } tailTouchesGuard{tailTouchesAdded};
    struct RestorePending {
        bool had;
        Value& calleeSlot; std::vector<Value>& argsSlot; int& lineSlot;
        std::vector<std::pair<std::string, EnvPtr>>& typesSlot;
        std::vector<PendingPromise>& promisesSlot;
        Value callee; std::vector<Value> args; int line;
        std::vector<std::pair<std::string, EnvPtr>> types;
        std::vector<PendingPromise> promises;
        ~RestorePending() {
            if (!had) return;
            Interpreter::tailPending = true;
            calleeSlot = std::move(callee);
            argsSlot = std::move(args);
            lineSlot = line;
            typesSlot = std::move(types);
            promisesSlot = std::move(promises);
        }
    } restore{hadPending, tailCallee, tailArgs, tailLine,
              tailReturnTypes, tailPromises,
              std::move(savedCallee), std::move(savedArgs), savedLine,
              std::move(savedReturnTypes), std::move(savedPromises)};
    while (true) {
        Value result;
        try {
            result = callOnce(*callee, *args, line);
        } catch (...) {
            // The chain is aborted; no tail call from it may leak into
            // whatever catches the error.
            tailTouches.clear();
            tailPending = false;
            tailCallee = Value::Nil();
            tailArgs.clear();
            tailReturnTypes.clear();
            tailPromises.clear();
            throw;
        }
        if (!tailPending) {
            for (auto& rt : pendingReturnTypes) checkType(result, std::get<0>(rt), std::get<1>(rt), std::get<2>(rt), *this, true);
            for (auto& pp : pendingPromises) checkPromises(pp, result, *this);
            return result;
        }
        // Consume the tail call and loop in constant stack. The
        // tail-calling frames' return types and promises still bind
        // the final answer, so they accumulate here.
        tailPending = false;
        for (auto& tf : tailTouches) {
            touchesStack.push_back(tf);
            tailTouchesAdded++;
        }
        tailTouches.clear();
        for (auto& rt : tailReturnTypes)
            pendingReturnTypes.push_back({rt.first, tailLine, rt.second});
        for (auto& pp : tailPromises) pendingPromises.push_back(std::move(pp));
        tailReturnTypes.clear();
        tailPromises.clear();
        ownedCallee = std::move(tailCallee);
        ownedArgs = std::move(tailArgs);
        tailCallee = Value::Nil();
        tailArgs.clear();
        callee = &ownedCallee; args = &ownedArgs; line = tailLine;
    }
}

// Parameter-shape validation shared by plain calls and flow
// creation: duplicate names, variadic placement, trailing defaults,
// arity. Runs no user code, so a flow can check it at call time
// while staying lazy about defaults/types/needs/body.
void Interpreter::checkCallableShape(const std::shared_ptr<Function>& fn,
                                    const std::vector<Value>& args, int line) {
    if (!fn->checked) {
    // A repeated parameter name would silently shadow the earlier one
    for (size_t i = 0; i < fn->params.size(); i++)
        for (size_t j = i + 1; j < fn->params.size(); j++)
            if (fn->params[i].name == fn->params[j].name)
                throw RuntimeError(line, "function '" + fn->name + "' uses parameter name '" +
                                             fn->params[i].name + "' more than once — give each parameter its own name");
    // Defaults must be trailing: f(a := 1, b) used to segfault when a call
    // omitted arguments, because the missing-argument fill dereferenced
    // b's (absent) default. Reject the shape cleanly at call time, the
    // same place duplicate parameter names are rejected.
    for (size_t i = 0; i < fn->params.size(); i++) {
        if (fn->params[i].variadic && i + 1 != fn->params.size())
            throw RuntimeError(line, "variadic parameter '..." + fn->params[i].name +
                "' must be the last parameter");
        if (fn->params[i].variadic && fn->params[i].defaultValue)
            throw RuntimeError(line, "variadic parameter '..." + fn->params[i].name +
                "' cannot have a default — it collects the remaining arguments");
    }
    {
        bool seenDefault = false;
        for (const auto& p : fn->params) {
            if (p.variadic) continue;
            if (p.defaultValue) seenDefault = true;
            else if (seenDefault)
                throw RuntimeError(line, "function '" +
                    (fn->name.empty() ? std::string("<lambda>") : fn->name) +
                    "' has parameter '" + p.name + "' without a default after a parameter " +
                    "with a default — defaults must come last");
        }
    }
    fn->checked = true;
    }
    // Count required (no default) params; a variadic tail is optional
    // and unbounded.
    bool hasVariadic = !fn->params.empty() && fn->params.back().variadic;
    size_t fixedCount = hasVariadic ? fn->params.size() - 1 : fn->params.size();
    size_t required = 0;
    for (size_t i = 0; i < fixedCount; i++) {
        if (!fn->params[i].defaultValue) required++;
        else break; // defaults must be trailing
    }
    if (args.size() < required || (!hasVariadic && args.size() > fn->params.size())) {
        throw RuntimeError(line, "function '" + fn->name + "' expects " +
                                    std::to_string(required) +
                                    (hasVariadic ? " or more"
                                     : required < fn->params.size() ? " to " + std::to_string(fn->params.size()) : "") +
                                    " arguments, got " + std::to_string(args.size()));
    }
}

Value Interpreter::callOnce(const Value& callee, std::vector<Value>& args, int line,
                            bool runFlowBody) {
    if (callee.kind == Value::Kind::Native) {
        // Touches backstop: every declared frame around this call
        // must allow the capability this builtin uses. This catches
        // what the static walk could not see (dynamic callees,
        // helpers defined later, record methods).
        int capMask = nativeTouchesMask(callee.native->nativeName);
        if (capMask) {
            for (auto& frame : touchesStack) {
                int extra = capMask & ~frame.mask;
                if (!extra) continue;
                int bit = (extra & 1) ? 1 : 2;
                throw RuntimeError(line,
                    "touches check failed: '" + frame.name +
                    "' declares 'touches " + touchesText(frame.mask) +
                    "' but this call touches " + touchesText(bit) +
                    " through " + callee.native->nativeName +
                    " — add " + touchesText(bit) +
                    " to the touches clause of '" + frame.name +
                    "' (touches " + touchesText(frame.mask | bit) +
                    "), or move that work out of '" + frame.name + "'");
            }
        }
        // A native that calls back into user code (map/filter/reduce/...)
        // uses several C++ stack frames per Vela level. Charge extra
        // depth so callback-routed recursion hits the clean limit
        // instead of overflowing the real stack (segfault at ~1800).
        depth += 2;
        struct NativeDepthGuard { int& d; ~NativeDepthGuard() { d -= 2; } } ndg{depth};
        try {
            return callee.native->fn(args);
        } catch (const RuntimeError& e) {
        tailPending = false; tailCallee = Value::Nil(); tailArgs.clear();
        tailReturnTypes.clear(); tailPromises.clear();
            // Builtins do not know the caller's line; attach it here so
            // every error points at the line that caused it.
            if (e.line == 0) throw RuntimeError(line, e.what());
            throw;
        }
    }
    if (callee.kind != Value::Kind::Func) {
        throw TypeMismatchError(line, "cannot call a value of type " + typeName(callee) + " (need a function)");
    }

    auto fn = callee.func;
    if (fn->isFlow && !runFlowBody) return makeFlow(fn, args, line);
    checkCallableShape(fn, args, line);
    // Bytecode VM fast path for simple functions; anything with
    // defaults/variadic/types/contracts/touches takes the normal
    // path below, where the VM still runs the body if it compiled.
    if (vmOn && !debugOn && !fn->isFlow && !fn->touchesDeclared &&
        fn->needs.empty() && fn->promises.empty() &&
        (fn->returnType.empty() || fn->returnType == "any") &&
        args.size() == fn->params.size()) {
        bool simple = true;
        for (auto& param : fn->params)
            if (param.variadic || param.defaultValue ||
                !(param.type.empty() || param.type == "any")) simple = false;
        if (simple && vmCompileFunction(*this, fn))
            return vmCallFast(*this, fn, args, line);
    }
    bool hasVariadic = !fn->params.empty() && fn->params.back().variadic;
    size_t fixedCount = hasVariadic ? fn->params.size() - 1 : fn->params.size();
    // Depth guard BEFORE default evaluation: f(x := f()) recursed
    // through defaults without ever counting depth and segfaulted.
    DepthGuard guard(depth);
    if (depth > maxDepth) throw RuntimeError(line, "maximum call depth exceeded (limit " + std::to_string(maxDepth) + ")");
    struct GuardDirectReset {
        int saved;
        GuardDirectReset() : saved(g_guardDirect) { g_guardDirect = 0; }
        ~GuardDirectReset() { g_guardDirect = saved; }
    } guardReset;
    CachedEnv::Guard frameGuard(fn->frameCache, fn->closure);
    const EnvPtr& callEnv = frameGuard.local;
    struct TouchesGuard {
        bool active = false;
        ~TouchesGuard() {
            if (active && !Interpreter::touchesStack.empty())
                Interpreter::touchesStack.pop_back();
        }
    } touchesGuard;
    if (fn->touchesDeclared) {
        touchesStack.push_back({fn->name.empty() ? "<lambda>" : fn->name,
                                fn->touchesMask, line});
        touchesGuard.active = true;
    }
    for (size_t i = 0; i < fn->params.size(); i++) {
        Value argVal;
        if (fn->params[i].variadic) {
            auto rest = gcMake<std::vector<Value>>(GcKind::Arr);
            for (size_t k = i; k < args.size(); k++) rest->push_back(args[k]);
            argVal = Value::Arr(rest);
        } else if (i < args.size() && i < fixedCount) {
            argVal = args[i];
        } else if (fn->params[i].defaultValue) {
            noMustDepth++;
            try { argVal = fn->params[i].defaultValue->eval(callEnv, *this); }
            catch (...) { noMustDepth--; throw; }
            noMustDepth--;
        } else {
            throw RuntimeError(line, "missing argument '" + fn->params[i].name + "'");
        }
        checkType(argVal, fn->params[i].type, line, fn->closure, *this);
        callEnv->defineFast(fn->params[i].name, argVal);
    }

    // `needs` blames the caller: the call itself broke the deal, so
    // the body never runs. A needs clause that cannot even be
    // evaluated (or does not answer true/false) is the function's own
    // broken clause, and is blamed on the function instead.
    for (size_t i = 0; i < fn->needs.size(); i++) {
        std::string problem;
        bool ok = evalContractClause(fn->needs[i], callEnv, *this, problem);
        if (ok) continue;
        std::string name = fn->name.empty() ? "<lambda>" : fn->name;
        if (!problem.empty())
            throw RuntimeError(line, "contract broken: '" + name +
                "' needs check could not be evaluated: " + problem +
                " — fix the needs clause in '" + name + "'");
        throw RuntimeError(line, "contract broken: caller broke '" + name +
            "' needs — '" + name +
            "' may only be called when its needs clause holds. " +
            "The fault is in the caller, not in '" + name + "'");
    }
    // Snapshot the parameters as passed for `promises` (see
    // checkPromises). Only built when there is a promise to keep.
    EnvPtr promiseEnv;
    if (!fn->promises.empty()) {
        promiseEnv = makeEnv(fn->closure);
        for (const auto& param : fn->params) {
            if (param.name == "answer") continue; // answer = the result
            Value* v = callEnv->lookup(param.name);
            promiseEnv->defineFast(param.name, v ? *v : Value::Nil());
        }
    }

    {
        static const std::string lambdaName = "<lambda>";
        FrameInfo fi;
        fi.name = fn->name.empty() ? &lambdaName : &fn->name;
        fi.line = line;
        callStack.push_back(std::move(fi));
    }

    Value result = Value::Nil();
    struct ProfileGuard {
        Interpreter& I; std::string name; std::chrono::steady_clock::time_point t0; bool on;
        ~ProfileGuard() {
            if (!on) return;
            double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            auto& e = I.profile[name]; e.first++; e.second += sec;
        }
    } pg{*this, profiling ? (fn->name.empty() ? std::string("<lambda>") : fn->name) : std::string(),
         profiling ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{}, profiling};
    struct NoMustReset {
        int saved;
        NoMustReset() : saved(Interpreter::noMustDepth) { Interpreter::noMustDepth = 0; }
        ~NoMustReset() { Interpreter::noMustDepth = saved; }
    } noMustReset;
    TryBaseGuard tryBaseGuard;
    funcDepth++;
    try {
        funcFiles.push_back(&fn->sourceFile);
        try {
            if (vmOn && !debugOn && fn->body && vmCompileFunction(*this, fn)) {
                std::vector<Value> paramValues;
                for (size_t i = 0; i < fn->params.size() &&
                                i < callEnv->vars.entries.size(); i++)
                    paramValues.push_back(callEnv->vars.entries[i].second);
                vmRunBody(*this, fn, paramValues);
            } else if (fn->body) {
                fn->body->exec(callEnv, *this);
            }
        }
        catch (...) { funcFiles.pop_back(); throw; }
        funcFiles.pop_back();
        if (returning) { result = returnValue; returning = false; returnValue = Value::Nil(); }
    } catch (const ReturnSignal& r) {
        returning = false;
        result = r.value;
    } catch (const FlowCloseSignal&) {
        // Closing a flow: clean unwind, no error stack, defers already
        // ran in the blocks this passed through.
        tailPending = false; tailCallee = Value::Nil(); tailArgs.clear();
        tailReturnTypes.clear(); tailPromises.clear();
        returning = false;
        funcDepth--;
        callStack.pop_back();
        throw;
    } catch (const BreakSignal&) {
        tailPending = false; tailCallee = Value::Nil(); tailArgs.clear();
        tailReturnTypes.clear(); tailPromises.clear();
        returning = false;
        funcDepth--;
        callStack.pop_back();
        throw RuntimeError(line, "'stop'/'bail' only works inside a loop or repeat");
    } catch (const ContinueSignal&) {
        tailPending = false; tailCallee = Value::Nil(); tailArgs.clear();
        tailReturnTypes.clear(); tailPromises.clear();
        returning = false;
        funcDepth--;
        callStack.pop_back();
        throw RuntimeError(line, "'next'/'skip' only works inside a loop or repeat");
    } catch (const RuntimeError& e) {
        if (!errorStackLive) {
            errorStack = callStack;
            for (auto& f : errorStack) if (f.name) f.owned = *f.name;
            if (!errorStack.empty() && e.line > 0) errorStack.back().line = e.line;
            errorStackLive = true;
        }
        funcDepth--;
        callStack.pop_back();
        // An error inside a module function used to be reported against
        // the import line in the main file. Keep the call-site line and
        // name the module file and its line in the message.
        if (!fn->sourceFile.empty() &&
            std::string(e.what()).find('\n') == std::string::npos &&
            std::string(e.what()).find(fn->sourceFile) == std::string::npos)
            throw RuntimeError(line, std::string(e.what()) + " (inside " +
                               fn->sourceFile + " line " +
                               std::to_string(e.line) + ")");
        throw;
    } catch (const ErrorSignal& e) {
        tailPending = false; tailCallee = Value::Nil(); tailArgs.clear();
        tailReturnTypes.clear(); tailPromises.clear();
        if (!errorStackLive) {
            errorStack = callStack;
            for (auto& f : errorStack) if (f.name) f.owned = *f.name;
            if (!errorStack.empty() && e.line > 0) errorStack.back().line = e.line;
            errorStackLive = true;
        }
        funcDepth--;
        callStack.pop_back();
        throw;
    } catch (...) {
        tailPending = false; tailCallee = Value::Nil(); tailArgs.clear();
        tailReturnTypes.clear(); tailPromises.clear();
        if (!errorStackLive) {
            errorStack = callStack;
            for (auto& f : errorStack) if (f.name) f.owned = *f.name;
            errorStackLive = true;
        }
        funcDepth--;
        callStack.pop_back();
        throw;
    }

    funcDepth--;
    callStack.pop_back();
    if (tailPending) {
        if (touchesGuard.active) {
            tailTouches.push_back(touchesStack.back());
            touchesStack.pop_back();
            touchesGuard.active = false;
        }
        // This frame tail-called: result is a placeholder. Its return
        // annotation and promises travel with the tail call and are
        // checked against the trampoline's final answer in call().
        if (!fn->returnType.empty())
            tailReturnTypes.push_back({fn->returnType, fn->closure});
        if (!fn->promises.empty())
            tailPromises.push_back({fn->name, fn->promises, promiseEnv, line});
        return Value::Nil();
    }
    // A flow's type annotation checks every given value (GiveStmt),
    // not the nil it finishes with; promises are parse-rejected.
    if (!fn->isFlow)
        checkType(result, fn->returnType, line, fn->closure, *this, true);
    if (!fn->promises.empty())
        checkPromises({fn->name, fn->promises, promiseEnv, line}, result, *this);
    return result;
}

void Interpreter::debugHook(int line, const EnvPtr& env) {
    if (!debugOn || line <= 0) return;
    if (!fileStack.empty()) return; // module loading: not main file
    if (!funcFiles.empty() && !funcFiles.back()->empty()) return;
    bool hit = debugBreaks.count(line) > 0;
    bool stepHit = debugStep == 1 || (debugStep == 2 && funcDepth <= debugStepDepth);
    if (!hit && !stepHit) return;
    debugStep = 0;
    std::string src = (line - 1 < (int)debugLines.size()) ? debugLines[line - 1] : "";
    size_t a = src.find_first_not_of(" \t");
    if (a != std::string::npos) src = src.substr(a);
    std::cout << "break line " << line << ": " << src << "\n";
    while (true) {
        std::cout << "vela-debug> " << std::flush;
        std::string cmd;
        if (!std::getline(std::cin, cmd)) { debugOn = false; return; }
        std::istringstream in(cmd);
        std::string word, arg;
        in >> word >> arg;
        if (word == "continue" || word == "c" || word.empty()) return;
        if (word == "step" || word == "s") { debugStep = 1; return; }
        if (word == "next" || word == "n") { debugStep = 2; debugStepDepth = funcDepth; return; }
        if (word == "quit" || word == "q") throw DebugQuit{};
        if (word == "break" || word == "b") {
            int n = std::atoi(arg.c_str());
            if (n > 0) { debugBreaks.insert(n); std::cout << "breakpoint at line " << n << "\n"; }
            else std::cout << "use: break <line>\n";
            continue;
        }
        if (word == "locals" || word == "l") {
            std::map<std::string, Value> seen;
            for (Env* e = env.get(); e && e != builtins.get(); e = e->parent.get())
                for (auto& kv : e->vars)
                    if (!seen.count(kv.first) && kv.first.rfind("__", 0) != 0 &&
                        kv.second.kind != Value::Kind::Native)
                        seen[kv.first] = kv.second;
            if (seen.empty()) std::cout << "  (no locals yet)\n";
            for (auto& kv : seen)
                std::cout << "  " << kv.first << " = " << kv.second.toString(true) << "\n";
            continue;
        }
        if (word == "print" || word == "p") {
            Value* v = arg.empty() ? nullptr : env->lookup(arg);
            if (v && v->kind != Value::Kind::Native)
                std::cout << arg << " = " << v->toString(true) << "\n";
            else std::cout << "no variable '" << arg << "' here\n";
            continue;
        }
        if (word == "stack") {
            if (callStack.empty()) std::cout << "  (top level)\n";
            for (auto it = callStack.rbegin(); it != callStack.rend(); ++it)
                std::cout << "  " << it->format() << "\n";
            continue;
        }
        std::cout << "commands: break <line> | step | next | continue | locals | print <name> | stack | quit\n";
    }
}

void Interpreter::runPendingChecks(size_t mark) {
    // Checks run after the whole program, in the order they were
    // written, each in the scope where it was written — so a check
    // may sit above the function it checks. One failure never hides
    // the rest: every check runs and reports.
    for (size_t i = mark; i < pendingChecks.size(); i++) {
        PendingCheck check = pendingChecks[i];
        std::string failure;
        checkDepth++;
        try {
            check.body->exec(check.env, *this);
            if (returning) {
                returning = false;
                failure = "'->' (return) only works inside a function, not in a check block";
            }
        } catch (const RuntimeError& e) {
            failure = std::string(e.what()) + " (line " + std::to_string(e.line) + ")";
        } catch (const ErrorSignal& e) {
            failure = "thrown " + e.value.toString(false) +
                      " (line " + std::to_string(e.line) + ")";
        } catch (const BreakSignal&) {
            failure = "'stop'/'bail' only works inside a loop or repeat";
        } catch (const ContinueSignal&) {
            failure = "'next'/'skip' only works inside a loop or repeat";
        } catch (const ReturnSignal&) {
            failure = "'->' (return) only works inside a function, not in a check block";
        } catch (...) {
            checkDepth--;
            throw;
        }
        checkDepth--;
        returning = false;
        if (failure.empty()) {
            checksPassed++;
            std::cout << "PASS check \"" << check.name << "\"\n";
        } else {
            checksFailed++;
            std::cout << "FAIL check \"" << check.name << "\": " << failure << "\n";
        }
    }
    pendingChecks.resize(mark);
}

void Interpreter::run(const std::vector<StmtPtr>& program) {
    size_t deferMark = defers.size();
    size_t checkMark = pendingChecks.size();
    int passedBefore = checksPassed;
    int failedBefore = checksFailed;
    try {
        bool ranVm = false;
        if (vmOn && !debugOn) ranVm = vmRunTopLevel(*this, program);
        if (ranVm) {
            if (returning) { returning = false; throw ReturnSignal{returnValue}; }
        } else {
            for (const auto& s : program) {
                debugHook(s->line, global); s->exec(global, *this);
                if (returning) { returning = false; throw ReturnSignal{returnValue}; }
            }
        }
    } catch (...) {
        // Top-level defer runs even when the program fails: plain and
        // when-failed defers run, when-done defers do not. Checks
        // collected by a failed program do not run.
        std::exception_ptr orig = std::current_exception();
        pendingChecks.resize(checkMark);
        std::exception_ptr deferError = runDefers(deferMark, true);
        try { std::rethrow_exception(orig); }
        catch (const ReturnSignal&) {
            rethrowWithDefer(std::make_exception_ptr(RuntimeError(0,
                "'->' (return) only works inside a function")), deferError);
        } catch (const BreakSignal&) {
            rethrowWithDefer(std::make_exception_ptr(RuntimeError(0,
                "'stop'/'bail' only works inside a loop or repeat")), deferError);
        } catch (const ContinueSignal&) {
            rethrowWithDefer(std::make_exception_ptr(RuntimeError(0,
                "'next'/'skip' only works inside a loop or repeat")), deferError);
        } catch (...) {
            rethrowWithDefer(std::current_exception(), deferError);
        }
    }
    // The program finished: run its check blocks (only when checks
    // are on — otherwise none were collected), then top-level defers.
    // A failed check is a failed run, so when-failed defers run and
    // when-done defers do not.
    if (runChecks) runPendingChecks(checkMark);
    bool checksOk = checksFailed == failedBefore;
    std::exception_ptr deferError = runDefers(deferMark, !checksOk);
    int ran = (checksPassed - passedBefore) + (checksFailed - failedBefore);
    if (ran > 0)
        std::cout << "checks: " << (checksPassed - passedBefore) << " passed, "
                  << (checksFailed - failedBefore) << " failed, "
                  << ran << " total\n";
    if (deferError) std::rethrow_exception(deferError);
}



