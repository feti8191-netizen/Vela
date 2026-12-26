// ---------------------------------------------------------------------------
// Static name check (vela check / LSP): undefined variables and :=
// redeclaration in the same scope, without running the program (S8).
// Conservative by design — a diagnostic is only emitted when the name
// provably cannot resolve:
//   * builtins and every name declared in an enclosing scope count;
//   * inside a function/check/defer body (deferred code), a name
//     declared anywhere in the file counts, because by the time the
//     body runs the whole file has executed (forward references to
//     later globals are legal Vela);
//   * a bare import (`import "m.vel";`) brings in names this file
//     cannot list, so undefined-name diagnostics are suppressed for
//     the whole file rather than guessed at.
// Redeclaration is exact: `:=` on a name already bound in the same
// scope always throws at runtime, so it is always reported.
// ---------------------------------------------------------------------------
static std::vector<std::pair<int, std::string>>
checkNames(const std::vector<StmtPtr>& program) {
    static const std::set<std::string> builtins = [] {
        Interpreter probe;
        std::set<std::string> names;
        for (const auto& kv : probe.builtins->vars) names.insert(kv.first);
        return names;
    }();
    std::vector<std::pair<int, std::string>> diags;
    std::set<std::pair<int, std::string>> reported;
    std::set<std::string> anywhere; // every name declared in the file
    bool bareImport = false;
    std::vector<std::set<std::string>> scopes(1);
    int deferred = 0;

    std::function<void(const ExprPtr&)> collectExpr;
    std::function<void(const StmtPtr&)> collectStmt;
    auto collectPattern = [&](const Pattern& pat, auto&& self) -> void {
        if (!pat.bind.empty()) anywhere.insert(pat.bind);
        if (!pat.rest.empty()) anywhere.insert(pat.rest);
        for (const auto& e : pat.elems) self(e, self);
        for (const auto& me : pat.mapEntries) self(me.second, self);
    };
    collectExpr = [&](const ExprPtr& e) {
        if (!e) return;
        if (auto lam = dynamic_cast<LambdaExpr*>(e.get())) {
            for (auto& prm : lam->params) {
                anywhere.insert(prm.name);
                collectExpr(prm.defaultValue);
            }
            for (auto& cl : lam->needs) collectExpr(cl.expr);
            for (auto& cl : lam->promises) collectExpr(cl.expr);
            if (lam->body) for (auto& st : lam->body->stmts) collectStmt(st);
            return;
        }
        if (auto comp = dynamic_cast<CompExpr*>(e.get())) {
            for (auto& cl : comp->clauses) {
                anywhere.insert(cl.var);
                collectExpr(cl.source); collectExpr(cl.guard);
            }
            collectExpr(comp->keyExpr); collectExpr(comp->valueExpr);
            return;
        }
        if (auto m = dynamic_cast<MatchExpr*>(e.get())) {
            collectExpr(m->subject);
            for (auto& arm : m->arms) {
                collectPattern(arm.pat, collectPattern);
                collectExpr(arm.guard); collectExpr(arm.body);
                if (arm.blockBody)
                    for (auto& st : arm.blockBody->stmts) collectStmt(st);
            }
            return;
        }
        if (auto b = dynamic_cast<BinaryExpr*>(e.get())) {
            collectExpr(b->left); collectExpr(b->right);
        } else if (auto u = dynamic_cast<UnaryExpr*>(e.get())) collectExpr(u->operand);
        else if (auto u = dynamic_cast<MustExpr*>(e.get())) collectExpr(u->operand);
        else if (auto c = dynamic_cast<CallExpr*>(e.get())) {
            collectExpr(c->callee);
            for (auto& a : c->args) collectExpr(a.expr);
        } else if (auto ix = dynamic_cast<IndexExpr*>(e.get())) {
            collectExpr(ix->object); collectExpr(ix->index);
        } else if (auto f = dynamic_cast<FieldExpr*>(e.get())) collectExpr(f->object);
        else if (auto sl = dynamic_cast<SliceExpr*>(e.get())) {
            collectExpr(sl->object); collectExpr(sl->start);
            collectExpr(sl->end); collectExpr(sl->step);
        } else if (auto si = dynamic_cast<StringInterpExpr*>(e.get())) {
            for (auto& part : si->parts) collectExpr(part.expr);
        } else if (auto r = dynamic_cast<RangeExpr*>(e.get())) {
            collectExpr(r->start); collectExpr(r->end); collectExpr(r->step);
        } else if (auto pp = dynamic_cast<PipeExpr*>(e.get())) {
            collectExpr(pp->left); collectExpr(pp->right);
        } else if (auto is = dynamic_cast<IsExpr*>(e.get())) collectExpr(is->operand);
        else if (auto ar = dynamic_cast<ArrayExpr*>(e.get())) {
            for (auto& el : ar->elems) collectExpr(el.expr);
        } else if (auto mp = dynamic_cast<MapExpr*>(e.get())) {
            for (auto& en : mp->entries) { collectExpr(en.key); collectExpr(en.value); }
        } else if (auto dg = dynamic_cast<DestructureGetExpr*>(e.get())) {
            collectExpr(dg->object); collectExpr(dg->fallback);
        } else if (auto pk = dynamic_cast<PeekExpr*>(e.get())) {
            for (auto& a : pk->args) collectExpr(a.expr);
            collectExpr(pk->pipeValue);
        } else if (auto st = dynamic_cast<SetLiteralExpr*>(e.get())) {
            for (auto& el : st->elems) collectExpr(el);
        } else if (auto t = dynamic_cast<TernaryExpr*>(e.get())) {
            collectExpr(t->cond); collectExpr(t->thenE); collectExpr(t->elseE);
        } else if (auto rc = dynamic_cast<RecordConstructExpr*>(e.get())) {
            for (auto& f : rc->fields) collectExpr(f.second);
            for (auto& sp : rc->spreads) collectExpr(sp);
        } else if (auto as = dynamic_cast<AssignExpr*>(e.get())) {
            collectExpr(as->target); collectExpr(as->value);
        }
    };
    collectStmt = [&](const StmtPtr& st) {
        if (!st) return;
        if (auto blk = dynamic_cast<BlockStmt*>(st.get())) {
            for (auto& s2 : blk->stmts) collectStmt(s2);
        } else if (auto es = dynamic_cast<ExprStmt*>(st.get())) collectExpr(es->expr);
        else if (auto bind = dynamic_cast<BindStmt*>(st.get())) {
            if (auto ve = dynamic_cast<VarExpr*>(bind->target.get()))
                anywhere.insert(ve->name);
            collectExpr(bind->target); collectExpr(bind->value);
        } else if (auto ifs = dynamic_cast<IfStmt*>(st.get())) {
            collectExpr(ifs->cond); collectStmt(ifs->thenB); collectStmt(ifs->elseB);
        } else if (auto wh = dynamic_cast<WhileStmt*>(st.get())) {
            collectExpr(wh->cond); collectStmt(wh->body);
        } else if (auto dr = dynamic_cast<DrawStmt*>(st.get())) {
            collectExpr(dr->width); collectExpr(dr->height); collectStmt(dr->body);
        } else if (auto fr = dynamic_cast<ForRangeStmt*>(st.get())) {
            anywhere.insert(fr->var);
            collectExpr(fr->start); collectExpr(fr->end); collectExpr(fr->step);
            collectStmt(fr->body);
        } else if (auto fe = dynamic_cast<ForEachStmt*>(st.get())) {
            anywhere.insert(fe->var);
            for (auto& d : fe->destructure) anywhere.insert(d);
            collectExpr(fe->iterable); collectStmt(fe->body);
        } else if (auto fn = dynamic_cast<FuncDeclStmt*>(st.get())) {
            anywhere.insert(fn->name);
            for (auto& prm : fn->params) {
                anywhere.insert(prm.name); collectExpr(prm.defaultValue);
            }
            for (auto& cl : fn->needs) collectExpr(cl.expr);
            for (auto& cl : fn->promises) collectExpr(cl.expr);
            collectStmt(fn->body);
        } else if (auto gv = dynamic_cast<GiveStmt*>(st.get())) collectExpr(gv->value);
        else if (auto rt = dynamic_cast<ReturnStmt*>(st.get())) collectExpr(rt->value);
        else if (auto as = dynamic_cast<AssertStmt*>(st.get())) {
            collectExpr(as->cond); collectExpr(as->message);
        } else if (auto df = dynamic_cast<DeferStmt*>(st.get())) collectStmt(df->body);
        else if (auto ck = dynamic_cast<CheckStmt*>(st.get())) collectStmt(ck->body);
        else if (auto th = dynamic_cast<ThrowStmt*>(st.get())) collectExpr(th->value);
        else if (auto tc = dynamic_cast<TryCatchStmt*>(st.get())) {
            collectStmt(tc->tryBlock);
            anywhere.insert(tc->catchVar);
            collectStmt(tc->catchBlock);
        } else if (auto rec = dynamic_cast<RecordDeclStmt*>(st.get())) {
            anywhere.insert(rec->name);
            for (auto& d : rec->defaults) collectExpr(d.second);
            for (auto& cl : rec->always) collectExpr(cl.expr);
            for (auto& m : rec->methods) {
                for (auto& prm : m->params) {
                    anywhere.insert(prm.name); collectExpr(prm.defaultValue);
                }
                for (auto& cl : m->needs) collectExpr(cl.expr);
                for (auto& cl : m->promises) collectExpr(cl.expr);
                collectStmt(m->body);
            }
        } else if (auto en = dynamic_cast<EnumDeclStmt*>(st.get())) {
            anywhere.insert(en->name);
        } else if (auto tr = dynamic_cast<TraitDeclStmt*>(st.get())) {
            anywhere.insert(tr->name);
            for (auto& m : tr->methods) if (m.defaultFn) collectStmt(m.defaultFn->body);
        } else if (auto im = dynamic_cast<ImplStmt*>(st.get())) {
            for (auto& m : im->methods) {
                for (auto& prm : m->params) {
                    anywhere.insert(prm.name); collectExpr(prm.defaultValue);
                }
                collectStmt(m->body);
            }
        } else if (auto imp = dynamic_cast<ImportStmt*>(st.get())) {
            if (!imp->asName.empty()) anywhere.insert(imp->asName);
            for (auto& n : imp->names) anywhere.insert(n);
            if (imp->asName.empty() && imp->names.empty()) bareImport = true;
        } else if (auto bo = dynamic_cast<BorrowStmt*>(st.get())) {
            anywhere.insert(bo->asName);
        }
    };
    for (const auto& st : program) collectStmt(st);

    auto use = [&](const std::string& name, int line) {
        if (name.empty() || bareImport) return;
        if (name.size() >= 2 && name[0] == '_' && name[1] == '_') return;
        if (builtins.count(name)) return;
        for (const auto& sc : scopes) if (sc.count(name)) return;
        if (deferred > 0 && anywhere.count(name)) return;
        if (!reported.insert({line, name}).second) return;
        diags.push_back({line, "error: undefined variable '" + name +
            "' — create it first with := (fixed) or <- (changeable), "
            "or check the spelling"});
    };
    auto define = [&](const std::string& name) {
        if (!name.empty()) scopes.back().insert(name);
    };
    auto inChain = [&](const std::string& name) {
        if (builtins.count(name)) return true;
        for (const auto& sc : scopes) if (sc.count(name)) return true;
        return false;
    };

    std::function<void(const ExprPtr&)> walkExpr;
    std::function<void(const StmtPtr&)> walkStmt;
    auto walkParamsAndBody = [&](const std::vector<Param>& params,
                                 const std::vector<ContractClause>& needs,
                                 const std::vector<ContractClause>& promises,
                                 const std::shared_ptr<BlockStmt>& body,
                                 const std::string& selfName) {
        scopes.push_back({});
        if (!selfName.empty()) define(selfName);
        define("self");
        for (const auto& prm : params) {
            deferred++;
            walkExpr(prm.defaultValue);
            deferred--;
            define(prm.name);
        }
        for (const auto& cl : needs) walkExpr(cl.expr);
        scopes.push_back({"answer"});
        for (const auto& cl : promises) walkExpr(cl.expr);
        scopes.pop_back();
        deferred++;
        walkStmt(body);
        deferred--;
        scopes.pop_back();
    };
    auto patternBinds = [&](const Pattern& pat, auto&& self) -> void {
        if (!pat.bind.empty()) define(pat.bind);
        if (!pat.rest.empty()) define(pat.rest);
        if (!pat.enumTag.empty()) {
            size_t dot = pat.enumTag.find('.');
            if (dot != std::string::npos) use(pat.enumTag.substr(0, dot), pat.line);
        }
        for (const auto& e : pat.elems) self(e, self);
        for (const auto& me : pat.mapEntries) self(me.second, self);
    };
    walkExpr = [&](const ExprPtr& e) {
        if (!e) return;
        if (auto ve = dynamic_cast<VarExpr*>(e.get())) { use(ve->name, ve->line); return; }
        if (auto lam = dynamic_cast<LambdaExpr*>(e.get())) {
            walkParamsAndBody(lam->params, lam->needs, lam->promises, lam->body, "");
            return;
        }
        if (auto comp = dynamic_cast<CompExpr*>(e.get())) {
            scopes.push_back({});
            for (auto& cl : comp->clauses) {
                walkExpr(cl.source);
                define(cl.var);
                walkExpr(cl.guard);
            }
            walkExpr(comp->keyExpr);
            walkExpr(comp->valueExpr);
            scopes.pop_back();
            return;
        }
        if (auto m = dynamic_cast<MatchExpr*>(e.get())) {
            walkExpr(m->subject);
            for (auto& arm : m->arms) {
                scopes.push_back({});
                patternBinds(arm.pat, patternBinds);
                walkExpr(arm.guard);
                walkExpr(arm.body);
                walkStmt(arm.blockBody);
                scopes.pop_back();
            }
            return;
        }
        if (auto rc = dynamic_cast<RecordConstructExpr*>(e.get())) {
            use(rc->qualifier.empty() ? rc->typeName : rc->qualifier, rc->line);
            for (auto& f : rc->fields) walkExpr(f.second);
            for (auto& sp : rc->spreads) walkExpr(sp);
            return;
        }
        if (auto as = dynamic_cast<AssignExpr*>(e.get())) {
            walkExpr(as->target); // += and friends read the target first
            walkExpr(as->value);
            return;
        }
        // Generic child walk for the remaining expression shapes.
        if (auto b = dynamic_cast<BinaryExpr*>(e.get())) {
            walkExpr(b->left); walkExpr(b->right);
        } else if (auto u = dynamic_cast<UnaryExpr*>(e.get())) walkExpr(u->operand);
        else if (auto u = dynamic_cast<MustExpr*>(e.get())) walkExpr(u->operand);
        else if (auto c = dynamic_cast<CallExpr*>(e.get())) {
            walkExpr(c->callee);
            for (auto& a : c->args) walkExpr(a.expr);
        } else if (auto ix = dynamic_cast<IndexExpr*>(e.get())) {
            walkExpr(ix->object); walkExpr(ix->index);
        } else if (auto f = dynamic_cast<FieldExpr*>(e.get())) walkExpr(f->object);
        else if (auto sl = dynamic_cast<SliceExpr*>(e.get())) {
            walkExpr(sl->object); walkExpr(sl->start);
            walkExpr(sl->end); walkExpr(sl->step);
        } else if (auto si = dynamic_cast<StringInterpExpr*>(e.get())) {
            for (auto& part : si->parts) walkExpr(part.expr);
        } else if (auto r = dynamic_cast<RangeExpr*>(e.get())) {
            walkExpr(r->start); walkExpr(r->end); walkExpr(r->step);
        } else if (auto pp = dynamic_cast<PipeExpr*>(e.get())) {
            walkExpr(pp->left); walkExpr(pp->right);
        } else if (auto is = dynamic_cast<IsExpr*>(e.get())) walkExpr(is->operand);
        else if (auto ar = dynamic_cast<ArrayExpr*>(e.get())) {
            for (auto& el : ar->elems) walkExpr(el.expr);
        } else if (auto mp = dynamic_cast<MapExpr*>(e.get())) {
            for (auto& en : mp->entries) { walkExpr(en.key); walkExpr(en.value); }
        } else if (auto dg = dynamic_cast<DestructureGetExpr*>(e.get())) {
            walkExpr(dg->object); walkExpr(dg->fallback);
        } else if (auto pk = dynamic_cast<PeekExpr*>(e.get())) {
            for (auto& a : pk->args) walkExpr(a.expr);
            walkExpr(pk->pipeValue);
        } else if (auto st = dynamic_cast<SetLiteralExpr*>(e.get())) {
            for (auto& el : st->elems) walkExpr(el);
        } else if (auto t = dynamic_cast<TernaryExpr*>(e.get())) {
            walkExpr(t->cond); walkExpr(t->thenE); walkExpr(t->elseE);
        }
    };
    walkStmt = [&](const StmtPtr& st) {
        if (!st) return;
        if (auto blk = dynamic_cast<BlockStmt*>(st.get())) {
            if (blk->line == -1) { // flat destructuring block: same scope
                for (auto& s2 : blk->stmts) walkStmt(s2);
                return;
            }
            scopes.push_back({});
            for (auto& s2 : blk->stmts) walkStmt(s2);
            scopes.pop_back();
        } else if (auto es = dynamic_cast<ExprStmt*>(st.get())) walkExpr(es->expr);
        else if (auto bind = dynamic_cast<BindStmt*>(st.get())) {
            walkExpr(bind->value);
            if (auto ve = dynamic_cast<VarExpr*>(bind->target.get())) {
                if (bind->op == ":=") {
                    if (scopes.back().count(ve->name)) {
                        if (reported.insert({bind->line, ":=" + ve->name}).second)
                            diags.push_back({bind->line,
                                "error: cannot use := on '" + ve->name +
                                "' again — name already exists in this scope; "
                                "use <- to change a value created with <-, "
                                "or pick a new name"});
                    }
                    define(ve->name);
                } else {
                    if (!inChain(ve->name)) define(ve->name);
                }
            } else {
                walkExpr(bind->target);
            }
        } else if (auto ifs = dynamic_cast<IfStmt*>(st.get())) {
            walkExpr(ifs->cond); walkStmt(ifs->thenB); walkStmt(ifs->elseB);
        } else if (auto wh = dynamic_cast<WhileStmt*>(st.get())) {
            walkExpr(wh->cond); walkStmt(wh->body);
        } else if (auto dr = dynamic_cast<DrawStmt*>(st.get())) {
            walkExpr(dr->width); walkExpr(dr->height); walkStmt(dr->body);
        } else if (auto fr = dynamic_cast<ForRangeStmt*>(st.get())) {
            walkExpr(fr->start); walkExpr(fr->end); walkExpr(fr->step);
            scopes.push_back({fr->var});
            walkStmt(fr->body);
            scopes.pop_back();
        } else if (auto fe = dynamic_cast<ForEachStmt*>(st.get())) {
            walkExpr(fe->iterable);
            scopes.push_back({});
            define(fe->var);
            for (auto& d : fe->destructure) define(d);
            walkStmt(fe->body);
            scopes.pop_back();
        } else if (auto fn = dynamic_cast<FuncDeclStmt*>(st.get())) {
            define(fn->name);
            walkParamsAndBody(fn->params, fn->needs, fn->promises, fn->body, fn->name);
        } else if (auto gv = dynamic_cast<GiveStmt*>(st.get())) walkExpr(gv->value);
        else if (auto rt = dynamic_cast<ReturnStmt*>(st.get())) walkExpr(rt->value);
        else if (auto as = dynamic_cast<AssertStmt*>(st.get())) {
            walkExpr(as->cond); walkExpr(as->message);
        } else if (auto df = dynamic_cast<DeferStmt*>(st.get())) {
            deferred++; walkStmt(df->body); deferred--;
        } else if (auto ck = dynamic_cast<CheckStmt*>(st.get())) {
            deferred++; walkStmt(ck->body); deferred--;
        } else if (auto th = dynamic_cast<ThrowStmt*>(st.get())) walkExpr(th->value);
        else if (auto tc = dynamic_cast<TryCatchStmt*>(st.get())) {
            walkStmt(tc->tryBlock);
            scopes.push_back({tc->catchVar});
            walkStmt(tc->catchBlock);
            scopes.pop_back();
        } else if (auto rec = dynamic_cast<RecordDeclStmt*>(st.get())) {
            define(rec->name);
            scopes.push_back({});
            for (auto& f : rec->fields) define(f.first);
            for (auto& d : rec->defaults) { deferred++; walkExpr(d.second); deferred--; }
            for (auto& cl : rec->always) walkExpr(cl.expr);
            scopes.pop_back();
            for (auto& m : rec->methods)
                walkParamsAndBody(m->params, m->needs, m->promises, m->body, "");
        } else if (auto en = dynamic_cast<EnumDeclStmt*>(st.get())) {
            define(en->name);
        } else if (auto tr = dynamic_cast<TraitDeclStmt*>(st.get())) {
            define(tr->name);
            for (auto& m : tr->methods)
                if (m.defaultFn)
                    walkParamsAndBody(m.defaultFn->params, m.defaultFn->needs,
                                      m.defaultFn->promises, m.defaultFn->body, "");
        } else if (auto im = dynamic_cast<ImplStmt*>(st.get())) {
            for (auto& m : im->methods)
                walkParamsAndBody(m->params, m->needs, m->promises, m->body, "");
        } else if (auto imp = dynamic_cast<ImportStmt*>(st.get())) {
            if (!imp->asName.empty()) define(imp->asName);
            for (auto& n : imp->names) define(n);
        } else if (auto bo = dynamic_cast<BorrowStmt*>(st.get())) {
            define(bo->asName);
        }
    };
    for (const auto& st : program) walkStmt(st);
    std::sort(diags.begin(), diags.end());
    return diags;
}

