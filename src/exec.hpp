// ---------------------------------------------------------------------------
// Statement execution
// ---------------------------------------------------------------------------
// Evaluate one contract clause. A clause must answer true or false:
// anything else (or an error while evaluating) is a broken clause, and
// the caller of this helper blames whoever wrote the clause — for a
// `needs` that is false the caller is blamed, for a `needs` that
// cannot even be evaluated the function that wrote it is.
bool evalContractClause(const ContractClause& clause, const EnvPtr& env,
                               Interpreter& I, std::string& problem) {
    Value v;
    // A clause is never in tail position: a call inside it must
    // actually run, not become the enclosing function's tail call.
    bool tail = I.tailArmed;
    I.tailArmed = false;
    I.noMustDepth++;
    try {
        v = clause.expr->eval(env, I);
    } catch (const RuntimeError& e) {
        I.noMustDepth--;
        I.tailArmed = tail;
        problem = e.what();
        return false;
    } catch (const ErrorSignal& e) {
        I.noMustDepth--;
        I.tailArmed = tail;
        problem = "thrown " + e.value.toString(false);
        return false;
    } catch (...) {
        I.noMustDepth--;
        I.tailArmed = tail;
        throw;
    }
    I.noMustDepth--;
    I.tailArmed = tail;
    if (v.kind != Value::Kind::Bool) {
        problem = "it answered " + v.toString(true) + " (" + typeName(v) +
                  "), not true or false";
        return false;
    }
    problem.clear();
    return v.b;
}

// Throw orig, naming a defer failure alongside it when there is one:
// the error already in flight is the root cause and wins, but a defer
// failure must never vanish silently.
[[noreturn]] void rethrowWithDefer(std::exception_ptr orig,
                                          std::exception_ptr deferError) {
    if (!deferError) std::rethrow_exception(orig);
    std::string extra;
    try { std::rethrow_exception(deferError); }
    catch (const RuntimeError& de) { extra = de.what(); }
    catch (const ErrorSignal& de) { extra = de.value.toString(false); }
    catch (...) { extra = "unknown error"; }
    try { std::rethrow_exception(orig); }
    catch (const RuntimeError& e) {
        throw RuntimeError(e.line, std::string(e.what()) +
                           " (also, a defer failed: " + extra + ")", e.col);
    } catch (const ErrorSignal& e) {
        throw ErrorSignal{Value::Str(e.value.toString(false) +
                           " (also, a defer failed: " + extra + ")"), e.line, e.col};
    }
}

std::exception_ptr Interpreter::runDefers(size_t mark, bool failed) {
    std::exception_ptr firstError = nullptr;
    while (defers.size() > mark) {
        DeferEntry d = defers.back();
        defers.pop_back();
        // defer when done runs only on a clean exit (falling off the
        // end, -> return, stop/bail, next/skip); defer when failed
        // runs only when an error or throw leaves the scope. An error
        // caught inside the scope never reaches here as a failure.
        if (d.kind == 1 && failed) continue;
        if (d.kind == 2 && !failed) continue;
        deferDepth++;
        // A defer runs while the enclosing return may already be
        // pending (returning/returnValue set). That pending return
        // must be invisible inside the defer: a function called from
        // a defer used to see returning=true, stop after its first
        // statement, and answer the outer function's return value —
        // and the outer function then answered nil. Save and restore
        // around every defer, error or not.
        bool savedReturning = returning;
        Value savedReturnValue = returnValue;
        returning = false;
        returnValue = Value::Nil();
        // Same for a pending tail call: `-> f();` stashes f for the
        // trampoline before defers run, so without parking, a defer
        // that returns (or must-propagates an err) was silently
        // overridden by the stashed call answering instead. Park the
        // stash; restore it only when the defer finishes cleanly —
        // a defer error or return replaces the outer return, tail
        // call included. A tail call stashed by the defer's own
        // `-> g();` stays, so the trampoline still answers with g().
        bool savedTailPending = tailPending;
        Value savedTailCallee = std::move(tailCallee);
        std::vector<Value> savedTailArgs = std::move(tailArgs);
        int savedTailLine = tailLine;
        auto savedTailTypes = std::move(tailReturnTypes);
        auto savedTailPromises = std::move(tailPromises);
        tailPending = false;
        tailCallee = Value::Nil();
        tailArgs.clear();
        tailReturnTypes.clear();
        tailPromises.clear();
        bool deferThrew = false;
        try { d.body->exec(d.env, *this); }
        catch (...) {
            deferThrew = true;
            if (!firstError) firstError = std::current_exception();
        }
        if (!deferThrew) {
            tailPending = savedTailPending;
            tailCallee = std::move(savedTailCallee);
            tailArgs = std::move(savedTailArgs);
            tailLine = savedTailLine;
            tailReturnTypes = std::move(savedTailTypes);
            tailPromises = std::move(savedTailPromises);
        }
        returning = savedReturning;
        returnValue = savedReturnValue;
        deferDepth--;
    }
    return firstError;
}

void Interpreter::checkRecordAlways(const std::shared_ptr<RecordType>& rt,
                                    const Value& obj, int line) {
    if (!rt || rt->always.empty()) return;
    void* self = obj.map.get();
    for (void* p : invariantChecking)
        if (p == self)
            throw RuntimeError(line, "record '" + rt->name +
                "' always broken: its always check tried to change the same " +
                rt->name + " while it was being checked — an always clause " +
                "must only read the record, never change it");
    // Fields are in scope by their bare names, and the record itself
    // as `self` (unless a field is literally named self).
    EnvPtr scope = makeEnv(rt->declEnv);
    bool hasSelfField = false;
    for (const auto& f : rt->fields) if (f.first == "self") hasSelfField = true;
    if (!hasSelfField) scope->defineFast("self", obj);
    for (const auto& f : rt->fields) {
        auto it = obj.map->find(f.first);
        scope->defineFast(f.first, it == obj.map->end() ? Value::Nil() : it->second);
    }
    invariantChecking.push_back(self);
    struct Guard {
        Interpreter& I;
        ~Guard() { I.invariantChecking.pop_back(); }
    } guard{*this};
    for (size_t i = 0; i < rt->always.size(); i++) {
        std::string problem;
        bool ok = evalContractClause(rt->always[i], scope, *this, problem);
        if (ok) continue;
        std::string fields;
        for (const auto& f : rt->fields) {
            auto it = obj.map->find(f.first);
            if (!fields.empty()) fields += ", ";
            fields += f.first + " = " +
                      (it == obj.map->end() ? std::string("nil")
                                            : it->second.toString(true));
        }
        if (!problem.empty())
            throw RuntimeError(line, "record '" + rt->name +
                "' always check could not be evaluated: " + problem +
                " (" + fields + ") — fix the always clause in record '" +
                rt->name + "'");
        throw RuntimeError(line, "record '" + rt->name + "' always broken: " +
            fields + " — every " + rt->name +
            " must keep its always clause true");
    }
}

Value BlockStmt::execImpl(const EnvPtr& env, Interpreter& I) {
    // line == -1 means flat block (destructuring) — share parent env
    if (line == -1) {
        for (const auto& s : stmts) { if (I.debugOn) I.debugHook(s->line, env); s->exec(env, I); if (I.returning) break; }
        return Value::Nil();
    }
    CachedEnv::Guard envGuard(envCache, env);
    const EnvPtr& child = envGuard.local;
    size_t deferMark = I.defers.size();
    try {
        for (const auto& s : stmts) { if (I.debugOn) I.debugHook(s->line, child); s->exec(child, I); if (I.returning) break; }
    } catch (const ReturnSignal&) {
        // Returning is not a failure: plain + when-done defers run, and
        // a defer error replaces the return.
        if (auto e = I.runDefers(deferMark, false)) std::rethrow_exception(e);
        throw;
    } catch (const BreakSignal&) {
        if (auto e = I.runDefers(deferMark, false)) std::rethrow_exception(e);
        throw;
    } catch (const ContinueSignal&) {
        if (auto e = I.runDefers(deferMark, false)) std::rethrow_exception(e);
        throw;
    } catch (const FlowCloseSignal&) {
        // Closing a flow early is a clean end: plain + when-done
        // defers run, when-failed do not. A defer failure replaces
        // the close and propagates to whoever closed it.
        if (auto e = I.runDefers(deferMark, false)) std::rethrow_exception(e);
        throw;
    } catch (...) {
        // An error is already in flight: plain + when-failed defers
        // run, the original error wins, a defer failure is named in it.
        std::exception_ptr orig = std::current_exception();
        rethrowWithDefer(orig, I.runDefers(deferMark, true));
    }
    if (auto e = I.runDefers(deferMark, false)) { I.returning = false; std::rethrow_exception(e); }
    return Value::Nil();
}

Value ExprStmt::execImpl(const EnvPtr& env, Interpreter& I) {
    return expr->eval(env, I);
}

// Field write shared by the tree-walker and the bytecode VM
// (record field/type checks, always-invariant rollback, shaped
// value protection), so both engines behave identically.
void fieldSet(Interpreter& I, Value obj, const std::string& field,
                     const Value& v, int line, const EnvPtr& env) {
if (obj.kind != Value::Kind::Map) {
    throw RuntimeError(line, "cannot assign field on type " + typeName(obj));
}
auto rit = obj.map->find("__record");
std::shared_ptr<RecordType> recordType;
if (rit != obj.map->end() && rit->second.kind == Value::Kind::Str) {
    std::shared_ptr<RecordType>& rt = recordType;
    auto tokIt = obj.map->find("__record_token");
    if (tokIt != obj.map->end() && tokIt->second.kind == Value::Kind::Str) {
        auto byTok = I.recordByToken.find(tokIt->second.s);
        if (byTok != I.recordByToken.end()) rt = byTok->second;
    }
    if (rt) {
        bool declared = false;
        for (const auto& df : rt->fields) {
            if (df.first == field) { declared = true; checkType(v, df.second, line, env, I); }
        }
        if (!declared)
            throw RuntimeError(line, "record '" + rit->second.s + "' has no field '" + field + "'");
    } else if (!obj.map->count(field)) {
        throw RuntimeError(line, "record '" + rit->second.s + "' has no field '" + field + "'");
    }
} else {
    // Sets and enum values have a fixed shape; adding a field
    // would corrupt their internals (a set would gain a member
    // that is not a member, an enum payload would desync).
    auto tit = obj.map->find("__tag");
    if (tit != obj.map->end() && tit->second.kind == Value::Kind::Str)
        throw RuntimeError(line, "enum value '" + tit->second.s + "' cannot be changed — make a new one instead");
    if (isSetMap(obj))
        throw RuntimeError(line, "a set has no fields to assign — use set_add(s, x) / set_remove(s, x)");
    auto eit = obj.map->find("__enum");
    if (eit != obj.map->end() && eit->second.kind == Value::Kind::Str)
        throw RuntimeError(line, "enum '" + eit->second.s + "' cannot be changed — its variants are fixed");
}
if (!recordType) checkAnnotationMutation(obj, v, line, "field assignment");
if (recordType && !recordType->always.empty()) {
    // Tentative assignment: if the new value breaks the
    // record's `always`, put the old value back — a failed
    // assignment must never leave a broken record behind.
    auto oldIt = obj.map->find(field);
    bool hadOld = oldIt != obj.map->end();
    Value oldValue = hadOld ? oldIt->second : Value::Nil();
    (*obj.map)[field] = v;
    try {
        I.checkRecordAlways(recordType, obj, line);
    } catch (...) {
        if (hadOld) (*obj.map)[field] = oldValue;
        else obj.map->erase(field);
        throw;
    }
    return;
}
(*obj.map)[field] = v;
}

Value BindStmt::execImpl(const EnvPtr& env, Interpreter& I) {
    // s <- s + text : append in place instead of copying the whole
    // string each time (quadratic in a loop). Strings are values, so
    // other names holding the old text keep their own copy.
    if (op == "<-" && (type.empty() || type == "str" || type == "any")) {
        if (auto ve0 = dynamic_cast<VarExpr*>(target.get())) {
            if (auto be = dynamic_cast<BinaryExpr*>(value.get())) {
                if (be->op == "+") {
                    if (auto lv = dynamic_cast<VarExpr*>(be->left.get())) {
                        if (lv->name == ve0->name && !env->isAlias(ve0->name)) {
                            Env* owner0 = env->owner(ve0->name);
                            // Only when the right side cannot run code
                            // that mutates the slot mid-expression:
                            // s <- s + f() must keep left-to-right
                            // value semantics (f may change s).
                            std::function<bool(Expr*)> simple = [&](Expr* e) -> bool {
                                if (dynamic_cast<LiteralExpr*>(e) ||
                                    dynamic_cast<VarExpr*>(e)) return true;
                                if (auto b2 = dynamic_cast<BinaryExpr*>(e))
                                    return simple(b2->left.get()) && simple(b2->right.get());
                                if (auto ix = dynamic_cast<IndexExpr*>(e))
                                    return simple(ix->object.get()) && simple(ix->index.get());
                                if (auto fe = dynamic_cast<FieldExpr*>(e))
                                    return simple(fe->object.get());
                                return false;
                            };
                            if (owner0 && !owner0->consts.count(ve0->name) &&
                                simple(be->right.get())) {
                                Value& slot = owner0->vars[ve0->name];
                                if (slot.kind == Value::Kind::Str) {
                                    Value rhs = be->right->eval(env, I);
                                    if (rhs.kind == Value::Kind::Str) {
                                        owner0->vars[ve0->name].s += rhs.s;
                                        owner0->vars[ve0->name].noteStrAppended();
                                        return Value::Nil();
                                    }
                                    // fall through to normal error path
                                }
                            }
                        }
                    }
                }
            }
        }
    }
    Value v = value->eval(env, I);
    checkType(v, type, line, env, I);

    if (auto ve = dynamic_cast<VarExpr*>(target.get())) {
        if (op == ":=") {
            if (env->vars.count(ve->name)) {
                bool wasConst = env->consts.count(ve->name) > 0;
                throw RuntimeError(line,
                    "cannot use := on '" + ve->name + "' again — name already exists in this scope"
                    + (wasConst ? " as immutable" : "") + ". "
                    "Rule: := creates a name once (fixed). To change a value, create it with <- then update with <-. "
                    "Example: count <- 0; count <- count + 1;");
            }
            env->define(ve->name, v, true);
        } else {
            if (env->isAlias(ve->name))
                throw RuntimeError(line, "cannot change '" + ve->name + "' — it is an imported name (fixed binding); change it inside its module");
            Env* owner = env->owner(ve->name);
            if (owner) {
                if (owner->consts.count(ve->name)) {
                    // Mutable local shadow of a builtin: inside a
                    // function, `log <- []` creates a changeable
                    // local in the current scope; the builtin itself
                    // is untouched and visible again outside. At top
                    // level it still throws — a global shadow would
                    // silently replace the builtin for every later
                    // function. A user global of the same name (owner
                    // is the global/module env, not builtins) keeps
                    // the usual assignment/immutability rules.
                    if (owner == I.builtins.get() && I.funcDepth > 0) {
                        env->define(ve->name, v, false);
                        return Value::Nil();
                    }
                    if (owner == I.builtins.get())
                        throw RuntimeError(line, builtinNameError(ve->name));
                    throw RuntimeError(line,
                        "cannot change '" + ve->name + "' — it was created with := (immutable). "
                        "Use <- when you first create it if it needs to change. "
                        "Example: score <- 0; score <- score + 1;  (not score := 0)");
                }
                owner->vars[ve->name] = v;
            } else {
                env->define(ve->name, v, false);
            }
        }
        return Value::Nil();
    }

    if (auto ie = dynamic_cast<IndexExpr*>(target.get())) {
        if (op == ":=") {
            throw RuntimeError(line, "':=' cannot be used for index targets (use '<-')");
        }
        assignIndexTarget(ie, env, I, v, line);
        return Value::Nil();
    }

    if (auto fe = dynamic_cast<FieldExpr*>(target.get())) {
        if (op == ":=") {
            throw RuntimeError(line, "':=' cannot be used for field targets (use '<-')");
        }
        fieldSet(I, fe->object->eval(env, I), fe->field, v, line, env);
        return Value::Nil();
    }

    // Slice assignment: a[1:3] <- [x, y]  or  a[2:4] <- []
    if (auto se = dynamic_cast<SliceExpr*>(target.get())) {
        if (op == ":=") {
            throw RuntimeError(line, "':=' cannot be used for slice targets (use '<-')");
        }
        Value obj = se->object->eval(env, I);
        if (obj.kind != Value::Kind::Arr) {
            throw RuntimeError(line, "slice assignment expects an array");
        }
        if (v.kind != Value::Kind::Arr) {
            throw RuntimeError(line, "slice assignment value must be an array");
        }
        for (const auto& elem : *v.arr)
            checkAnnotationMutation(obj, elem, line, "slice assignment");
        long long n = static_cast<long long>(obj.arr->size());
        long long stepVal = 1;
        if (se->step) {
            Value stv = se->step->eval(env, I);
            if (!isNumeric(stv) || !numericWholeClamped(stv, stepVal))
                throw RuntimeError(line, "slice step must be a whole number — round it first with floor(...) or round(...)");
            if (stepVal == 0) throw RuntimeError(line, "slice step cannot be 0");
        }
        auto resolveIdx = [&](ExprPtr& ep, long long def) -> long long {
            if (!ep) return def;
            Value vv = ep->eval(env, I);
            long long i = 0;
            if (!isNumeric(vv) || !numericWholeClamped(vv, i))
                throw RuntimeError(line, "slice index must be a whole number — round it first with floor(...) or round(...)");
            if (i < 0) i += n;
            return i;
        };
        if (stepVal != 1) {
            // Stepped slice assignment writes exactly the selected
            // slots (it used to ignore the step and replace the whole
            // array — silent data loss).
            long long s = resolveIdx(se->start, stepVal > 0 ? 0 : n - 1);
            long long e = resolveIdx(se->end, stepVal > 0 ? n : -1);
            std::vector<long long> idxs;
            if (stepVal > 0) {
                if (s < 0) s = 0;
                if (e > n) e = n;
                for (long long i = s; i < e; i += stepVal)
                    if (i >= 0 && i < n) idxs.push_back(i);
            } else {
                if (s >= n) s = n - 1;
                for (long long i = s; i > e; i += stepVal)
                    if (i >= 0 && i < n) idxs.push_back(i);
            }
            if (v.arr->size() != idxs.size())
                throw RuntimeError(line, "slice assignment with step " +
                    std::to_string(stepVal) + " selects " +
                    std::to_string(idxs.size()) + " slots but got " +
                    std::to_string(v.arr->size()) + " values — sizes must match");
            for (size_t k = 0; k < idxs.size(); k++)
                (*obj.arr)[static_cast<size_t>(idxs[k])] = (*v.arr)[k];
            return Value::Nil();
        }
        long long s = resolveIdx(se->start, 0);
        long long e = resolveIdx(se->end, n);
        if (s < 0) s = 0;
        if (e > n) e = n;
        if (s > e) s = e;
        // Rebuild array: prefix + replacement + suffix
        auto out = gcMake<std::vector<Value>>(GcKind::Arr);
        for (long long i = 0; i < s; i++) out->push_back((*obj.arr)[static_cast<size_t>(i)]);
        for (const auto& x : *v.arr) out->push_back(x);
        for (long long i = e; i < n; i++) out->push_back((*obj.arr)[static_cast<size_t>(i)]);
        *obj.arr = *out;
        return Value::Nil();
    }

    throw RuntimeError(line, "invalid binding target");
}

Value IfStmt::execImpl(const EnvPtr& env, Interpreter& I) {
    if (truthy(cond->eval(env, I))) return thenB->exec(env, I);
    if (elseB) return elseB->exec(env, I);
    return Value::Nil();
}

Value WhileStmt::execImpl(const EnvPtr& env, Interpreter& I) {
    while (!I.returning && truthy(cond->eval(env, I))) {
        try {
            body->exec(env, I);
        } catch (const BreakSignal&) {
            break;
        } catch (const ContinueSignal&) {
            continue;
        }
    }
    return Value::Nil();
}

Value DrawStmt::execImpl(const EnvPtr& env, Interpreter& I) {
    Value wv = width->eval(env, I);
    Value hv = height->eval(env, I);
    if (wv.kind != Value::Kind::Num || hv.kind != Value::Kind::Num)
        throw RuntimeError(line, "draw WIDTH by HEIGHT expects number sizes");
    std::vector<Value> args = { wv, hv };
    Value* canvasPtr = I.global->lookup("canvas");
    if (!canvasPtr) throw RuntimeError(line, "canvas builtin missing");
    Value canvasFn = *canvasPtr;
    I.call(canvasFn, args, line);
    if (body) return body->exec(env, I);
    return Value::Nil();
}


Value ForRangeStmt::execImpl(const EnvPtr& env, Interpreter& I) {
    Value sv = start->eval(env, I);
    Value ev = end->eval(env, I);
    if (!isNumeric(sv) || !isNumeric(ev)) {
        throw RuntimeError(line, "range bounds must be numbers");
    }
    double s = numericToDouble(sv), e = numericToDouble(ev);
    double st = 1.0;
    if (step) {
        Value stv = step->eval(env, I);
        if (!isNumeric(stv)) throw RuntimeError(line, "range step must be a number");
        st = numericToDouble(stv);
        if (st == 0.0) throw RuntimeError(line, "range step cannot be 0");
    }
    if (!std::isfinite(s) || !std::isfinite(e) || !std::isfinite(st)) {
        throw RuntimeError(line, "range bounds must be finite");
    }
    if (var == "__times" && (e < 0 || e != std::floor(e))) {
        throw RuntimeError(line, "repeat N times needs a whole number of times, got " + numToString(e));
    }
    double count = rangeCount(s, e, st, inclusive);
    for (double k = 0; k < count; k += 1) {
        double i = s + k * st;
        EnvPtr iter = makeEnv(env);
        iter->define(var, Value::Num(i), false);
        try {
            body->exec(iter, I);
        } catch (const BreakSignal&) {
            break;
        } catch (const ContinueSignal&) {
            continue;
        }
        if (I.returning) return Value::Nil();
    }
    return Value::Nil();
}

Value ForEachStmt::execImpl(const EnvPtr& env, Interpreter& I) {
    Value it = iterable->eval(env, I);

    auto runBody = [&](EnvPtr iter) {
        try {
            body->exec(iter, I);
            if (I.returning) return false;
            return true; // continue
        } catch (const BreakSignal&) {
            return false;
        } catch (const ContinueSignal&) {
            return true;
        }
    };

    if (it.kind == Value::Kind::Flow) {
        // Pull one value at a time: the body and the flow body take
        // turns, so an endless flow with `stop` inside works. Leaving
        // early (stop, -> return, or an error in the body) closes the
        // flow so its defers run; exhausting it runs them too.
        auto bindItem = [&](EnvPtr iter, const Value& v) {
            if (!destructure.empty()) {
                if (v.kind == Value::Kind::Arr) {
                    if (v.arr->size() < destructure.size())
                        throw RuntimeError(line, "cannot destructure " +
                            std::to_string(v.arr->size()) + " values into " +
                            std::to_string(destructure.size()) + " names in repeat");
                    for (size_t i = 0; i < destructure.size(); i++)
                        iter->define(destructure[i], (*v.arr)[i], false);
                } else if (v.kind == Value::Kind::Map) {
                    for (size_t i = 0; i < destructure.size(); i++) {
                        auto kit = v.map->find(std::to_string(i));
                        iter->define(destructure[i],
                                     kit == v.map->end() ? Value::Nil() : kit->second,
                                     false);
                    }
                } else {
                    throw RuntimeError(line, "cannot destructure value in repeat (need array or pair)");
                }
            } else {
                iter->define(var, v, false);
            }
        };
        try {
            Value item;
            while (I.flowPull(it.flow, line, item)) {
                EnvPtr iter = makeEnv(env);
                bindItem(iter, item);
                if (!runBody(iter)) {
                    I.flowClose(it.flow, line);
                    break;
                }
            }
        } catch (...) {
            // Body/destructure error with the flow still suspended:
            // close it so cleanup runs, original error wins.
            std::exception_ptr orig = std::current_exception();
            rethrowWithDefer(orig, I.flowCloseQuiet(it.flow, line));
        }
        return Value::Nil();
    }

    if (it.kind == Value::Kind::Arr) {
        std::vector<Value> snapshot = *it.arr;
        for (const auto& v : snapshot) {
            EnvPtr iter = makeEnv(env);
            if (!destructure.empty()) {
                if (v.kind == Value::Kind::Arr) {
                    if (v.arr->size() < destructure.size())
                        throw RuntimeError(line, "cannot destructure " +
                            std::to_string(v.arr->size()) + " values into " +
                            std::to_string(destructure.size()) + " names in repeat");
                    for (size_t i = 0; i < destructure.size(); i++)
                        iter->define(destructure[i], (*v.arr)[i], false);
                } else if (v.kind == Value::Kind::Map) {
                    // pair-like map: prefer [k,v] from keys "0","1" or first two entries
                    for (size_t i = 0; i < destructure.size(); i++) {
                        auto kit = v.map->find(std::to_string(i));
                        Value el = (kit != v.map->end()) ? kit->second : Value::Nil();
                        iter->define(destructure[i], el, false);
                    }
                } else {
                    throw RuntimeError(line, "cannot destructure value in repeat (need array or pair)");
                }
            } else {
                iter->define(var, v, false);
            }
            if (!runBody(iter)) break;
        }
        return Value::Nil();
    }

    // Set iteration: repeat x in #{...} { } yields the member values
    // themselves (snapshot first, like arrays). Sets are stored as maps
    // with typed internal keys, so this branch must come before the map
    // branch or members leak out as [internalKey, value] pairs.
    if (it.kind == Value::Kind::Map && isSetMap(it)) {
        std::vector<Value> snapshot;
        for (const auto& kv : *it.map) {
            if (kv.first.size() >= 2 && kv.first[0] == '_' && kv.first[1] == '_') continue;
            // A copy, not the stored member: mutating what repeat
            // hands you must not rewrite the set behind its key.
            snapshot.push_back(snapshotValue(kv.second));
        }
        for (const auto& v : snapshot) {
            EnvPtr iter = makeEnv(env);
            if (!destructure.empty()) {
                if (v.kind == Value::Kind::Arr) {
                    if (v.arr->size() < destructure.size())
                        throw RuntimeError(line, "cannot destructure " +
                            std::to_string(v.arr->size()) + " values into " +
                            std::to_string(destructure.size()) + " names in repeat");
                    for (size_t i = 0; i < destructure.size(); i++)
                        iter->define(destructure[i], (*v.arr)[i], false);
                } else if (v.kind == Value::Kind::Map) {
                    for (size_t i = 0; i < destructure.size(); i++) {
                        auto kit = v.map->find(std::to_string(i));
                        Value el = (kit != v.map->end()) ? kit->second : Value::Nil();
                        iter->define(destructure[i], el, false);
                    }
                } else {
                    throw RuntimeError(line, "cannot destructure value in repeat (need array or pair)");
                }
            } else {
                iter->define(var, v, false);
            }
            if (!runBody(iter)) break;
        }
        return Value::Nil();
    }

    // Map iteration: repeat [k, v] in map { }  or  repeat e in map { } with e = [k,v]
    if (it.kind == Value::Kind::Map) {
        std::vector<std::pair<std::string, Value>> snapshot;
        for (const auto& kv : *it.map) {
            if (kv.first.size() >= 2 && kv.first[0] == '_' && kv.first[1] == '_') continue; // skip __markers
            // Enum payloads store fields twice (positional "0" + name);
            // iteration shows the named field once.
            if (it.map->count("__tag") && !kv.first.empty() &&
                kv.first[0] >= '0' && kv.first[0] <= '9' &&
                kv.first.find_first_not_of("0123456789") == std::string::npos) continue;
            snapshot.push_back(kv);
        }
        for (const auto& kv : snapshot) {
            EnvPtr iter = makeEnv(env);
            if (!destructure.empty()) {
                if (destructure.size() >= 1) iter->define(destructure[0], Value::Str(kv.first), false);
                if (destructure.size() >= 2) iter->define(destructure[1], kv.second, false);
                for (size_t i = 2; i < destructure.size(); i++)
                    iter->define(destructure[i], Value::Nil(), false);
            } else {
                auto pair = gcMake<std::vector<Value>>(GcKind::Arr);
                pair->push_back(Value::Str(kv.first));
                pair->push_back(kv.second);
                iter->define(var, Value::Arr(pair), false);
            }
            if (!runBody(iter)) break;
        }
        return Value::Nil();
    }

    if (it.kind == Value::Kind::Range) {
        double step = it.rangeStep == 0 ? 1.0 : it.rangeStep;
        double count = rangeCount(it.rangeStart, it.rangeEnd, step, it.rangeIncl);
        for (double k = 0; k < count; k += 1) {
            EnvPtr iter = makeEnv(env);
            iter->define(var, Value::Num(it.rangeStart + k * step), false);
            try {
                body->exec(iter, I);
            } catch (const BreakSignal&) {
                break;
            } catch (const ContinueSignal&) {
                continue;
            }
            if (I.returning) return Value::Nil();
        }
        return Value::Nil();
    }

    if (it.kind == Value::Kind::Bytes) {
        std::string snapshot = it.s;
        for (unsigned char c : snapshot) {
            EnvPtr iter = makeEnv(env);
            iter->define(var, Value::Num(c), false);
            if (!runBody(iter)) break;
        }
        return Value::Nil();
    }

    if (it.kind == Value::Kind::Str) {
        for (const auto& c : utf8Chars(it.s)) {
            EnvPtr iter = makeEnv(env);
            iter->define(var, Value::Str(c), false);
            try {
                body->exec(iter, I);
            } catch (const BreakSignal&) {
                break;
            } catch (const ContinueSignal&) {
                continue;
            }
            if (I.returning) return Value::Nil();
        }
        return Value::Nil();
    }

    if (it.kind == Value::Kind::Map) {
        std::vector<std::string> keys;
        keys.reserve(it.map->size());
        for (const auto& kv : *it.map) keys.push_back(kv.first);

        for (const auto& k : keys) {
            auto mit = it.map->find(k);
            if (mit == it.map->end()) continue;
            EnvPtr iter = makeEnv(env);
            iter->define(var, Value::Str(k), false);
            try {
                body->exec(iter, I);
            } catch (const BreakSignal&) {
                break;
            } catch (const ContinueSignal&) {
                continue;
            }
            if (I.returning) return Value::Nil();
        }
        return Value::Nil();
    }

    if (it.kind == Value::Kind::Tensor) {
        const TensorData& t = *it.tensor;
        if (t.shape.empty())
            throw TypeMismatchError(line, "cannot iterate over a scalar tensor");
        long long n = t.shape[0];
        long long block = tensorNumel(t.shape) / (n == 0 ? 1 : n);
        for (long long i = 0; i < n; i++) {
            EnvPtr iter = makeEnv(env);
            Value row = (t.shape.size() == 1)
                ? Value::Num(t.data[static_cast<size_t>(i)])
                : makeTensor(std::vector<long long>(t.shape.begin() + 1, t.shape.end()),
                             std::vector<double>(t.data.begin() + i * block,
                                                 t.data.begin() + (i + 1) * block),
                             t.device);
            if (!destructure.empty()) {
                if (row.kind == Value::Kind::Arr) {
                    for (size_t d = 0; d < destructure.size(); d++)
                        iter->define(destructure[d],
                                     d < row.arr->size() ? (*row.arr)[d] : Value::Nil(), false);
                } else if (row.kind == Value::Kind::Tensor && row.tensor->shape.size() == 1) {
                    for (size_t d = 0; d < destructure.size(); d++)
                        iter->define(destructure[d],
                                     d < row.tensor->data.size()
                                         ? Value::Num(row.tensor->data[d]) : Value::Nil(), false);
                } else {
                    throw RuntimeError(line, "cannot destructure tensor row in repeat");
                }
            } else {
                iter->define(var, row, false);
            }
            if (!runBody(iter)) break;
        }
        return Value::Nil();
    }

    throw TypeMismatchError(line, "cannot iterate over value of type " + typeName(it));
}

// A declaration may replace an earlier declaration of the same kind
// (redeclaring a function/record/enum/trait), but it must never
// silently overwrite a variable: `x := 1; x() ==> 2;` used to replace
// the fixed binding with no error, breaking the := promise.
void checkDeclaration(const EnvPtr& env, const std::string& name,
                             const std::string& kind, int line) {
    if (!env->vars.count(name)) return;
    auto it = env->declKinds.find(name);
    if (it != env->declKinds.end() && it->second == kind) return;
    throw RuntimeError(line, "cannot declare " + kind + " '" + name +
                       "' — the name '" + name + "' already exists in this scope" +
                       (env->consts.count(name) ? " as a fixed (:=) binding" : "") +
                       ". Rename one of them, or declare the " + kind +
                       " in an inner scope.");
}

Value FuncDeclStmt::execImpl(const EnvPtr& env, Interpreter& I) {
    checkDeclaration(env, name, "function", line);
    auto fn = gcMake<Function>(GcKind::Func);
    fn->name = name;
    fn->params = params;
    fn->returnType = returnType;
    fn->needs = needs;
    fn->promises = promises;
    fn->touchesDeclared = touchesDeclared;
    fn->touchesMask = touchesMask;
    fn->touchesLine = line;
    fn->body = body;
    fn->isFlow = isFlow;
    fn->closure = env;
    gcRegisterEnvChain(env);
    if (!I.fileStack.empty()) fn->sourceFile = I.fileStack.back();
    I.checkTouchesDeclaration(fn, name);
    env->define(name, Value::Func(fn), true);
    env->declKinds[name] = "function";
    return Value::Nil();
}

Value ReturnStmt::execImpl(const EnvPtr& env, Interpreter& I) {
    // Tail call: `-> f(args);` as the last act of a function reuses the
    // frame (trampoline in Interpreter::call), so tail recursion runs in
    // constant stack. Skipped only inside a try in this same frame,
    // where catch must see errors; a try in an outer frame stays on
    // the stack under the trampoline and still catches, so it does
    // not disable tail calls in deeper frames.
    if (value && I.funcDepth > 0 && I.tryDepth == I.tryBase()) {
        // Tail position flows through match arms, ternary branches and
        // the right side of ?? — not only a bare call.
        // No tail call directly in a flow body: the trampoline would
        // run the target at the body's own funcDepth, where a `give`
        // inside it would wrongly suspend this flow.
        bool inFlowBody = g_currentFlow &&
                          I.funcDepth == g_currentFlow->giveFuncDepth;
        bool tailCapable = !inFlowBody &&
                           (dynamic_cast<CallExpr*>(value.get()) ||
                           dynamic_cast<MatchExpr*>(value.get()) ||
                           dynamic_cast<TernaryExpr*>(value.get()) ||
                           dynamic_cast<PipeExpr*>(value.get()) ||
                           (dynamic_cast<BinaryExpr*>(value.get()) &&
                            dynamic_cast<BinaryExpr*>(value.get())->op == "??"));
        I.tailArmed = tailCapable;
        Value v;
        try { v = value->eval(env, I); } catch (...) { I.tailArmed = false; throw; }
        I.tailArmed = false;
        if (I.deferDepth > 0) throw ReturnSignal{v};
        I.returning = true; I.returnValue = v;
        return Value::Nil();
    }
    Value v = value ? value->eval(env, I) : Value::Nil();
    if (I.deferDepth > 0) throw ReturnSignal{v};
    I.returning = true; I.returnValue = v;
    return Value::Nil();
}

Value BreakStmt::execImpl(const EnvPtr&, Interpreter&) {
    throw BreakSignal{};
}

Value ContinueStmt::execImpl(const EnvPtr&, Interpreter&) {
    throw ContinueSignal{};
}

Value AssertStmt::execImpl(const EnvPtr& env, Interpreter& I) {
    if (!truthy(cond->eval(env, I))) {
        std::string msg = "assertion failed";
        if (message) msg = message->eval(env, I).toString(false);
        throw RuntimeError(line, msg);
    }
    return Value::Nil();
}

Value DeferStmt::execImpl(const EnvPtr& env, Interpreter& I) {
    I.defers.push_back({env, body, kind});
    return Value::Nil();
}

Value GiveStmt::execImpl(const EnvPtr& env, Interpreter& I) {
    FlowState* st = g_currentFlow;
    if (!st)
        throw RuntimeError(line,
            "'give' only works inside a flow body — example: "
            "flow count(n) { repeat i from 1 through n { give i; } }");
    if (I.funcDepth != st->giveFuncDepth)
        throw RuntimeError(line,
            "'give' only works directly in the flow body, not inside a "
            "function called from it — return the value to the flow and "
            "give it there");
    if (I.deferDepth > 0)
        throw RuntimeError(line,
            "'give' cannot run inside a defer — cleanup cannot hand "
            "out more values");
    if (st->closing)
        throw RuntimeError(line, "flow '" + st->displayName() +
            "' is closing — it cannot give more values");
    Value v = value->eval(env, I);
    const std::string& want = st->fn->returnType;
    if (!want.empty() && want != "any") {
        try { checkType(v, want, line, st->fn->closure, I, true); }
        catch (const RuntimeError&) {
            throw RuntimeError(line, "flow '" + st->displayName() +
                "' gave " + v.toString(true) + " (" + typeName(v) +
                ") but every give must be " + want);
        }
    }
    // Hand the value over and park until the consumer pulls again
    // (or closes us, which unwinds from exactly here). Spin briefly
    // first: the consumer is usually already waiting to pull again,
    // and parking here would pay a futex wake-up per value.
    bool close = false;
    {
        std::lock_guard<std::mutex> lk(st->m);
        st->yieldedValue = v;
        st->yielded = true;
        st->resume = false;
        st->state = FlowState::State::Suspended;
    }
    st->turn.store(0, std::memory_order_release);
    st->cv.notify_all();
    flowSpinWait(st->turn, 1);
    {
        std::unique_lock<std::mutex> lk(st->m);
        st->cv.wait(lk, [&] { return st->resume; });
        close = st->closeRequested;
        if (close) st->closing = true;
    }
    if (close) throw FlowCloseSignal{};
    return Value::Nil();
}

Value CheckStmt::execImpl(const EnvPtr& env, Interpreter& I) {
    // Skipped on a normal run: check blocks are tests, not program.
    if (!I.runChecks) return Value::Nil();
    // A check inside a check is just part of the outer check.
    if (I.checkDepth > 0) return body->exec(env, I);
    I.pendingChecks.push_back({name, body, env, line});
    return Value::Nil();
}

Value ThrowStmt::execImpl(const EnvPtr& env, Interpreter& I) {
    throw ErrorSignal{value->eval(env, I), line, col};
}

Value TryCatchStmt::execImpl(const EnvPtr& env, Interpreter& I) {
    try {
        I.tryDepth++;
        Value r;
        try { r = tryBlock->exec(env, I); } catch (...) { I.tryDepth--; throw; }
        I.tryDepth--;
        return r;
    } catch (const ErrorSignal& e) {
        I.returning = false;
        I.errorStackLive = false; // kept for stack_trace() in the catch
        auto local = makeEnv(env);
        if (!catchVar.empty()) local->define(catchVar, e.value, true);
        return catchBlock->exec(local, I);
    } catch (const RuntimeError& e) {
        I.returning = false;
        I.errorStackLive = false; // kept for stack_trace() in the catch
        auto local = makeEnv(env);
        if (!catchVar.empty()) local->define(catchVar, Value::Str(e.what()), true);
        return catchBlock->exec(local, I);
    }
}

Value RecordDeclStmt::execImpl(const EnvPtr& env, Interpreter& I) {
    checkDeclaration(env, name, "record", line);
    for (size_t i = 0; i < fields.size(); i++)
        for (size_t j = i + 1; j < fields.size(); j++)
            if (fields[i].first == fields[j].first)
                throw RuntimeError(line, "record '" + name + "' declares field '" +
                    fields[i].first + "' twice — keep one of them");
    for (size_t i = 0; i < methods.size(); i++) {
        for (const auto& f : fields)
            if (methods[i]->name == f.first)
                throw RuntimeError(line, "record '" + name + "' has both a field and a method named '" +
                    f.first + "' — rename one of them");
        for (size_t j = i + 1; j < methods.size(); j++)
            if (methods[i]->name == methods[j]->name)
                throw RuntimeError(line, "record '" + name + "' declares method '" +
                    methods[i]->name + "' twice — keep one of them");
    }
    auto rt = std::make_shared<RecordType>();
    rt->name = name;
    rt->id = I.nextRecordId++;
    {
        std::random_device rd;
        uint64_t h = ((uint64_t)rd() << 32) ^ rd() ^
                     (uint64_t)std::chrono::steady_clock::now().time_since_epoch().count();
        char buf[32]; std::snprintf(buf, sizeof(buf), "%016llx", (unsigned long long)h);
        rt->token = buf;
    }
    rt->fields = fields;
    rt->defaults = defaults;
    rt->always = always;
    rt->declEnv = env;
    for (auto& fn : methods) {
        if (!I.fileStack.empty()) fn->sourceFile = I.fileStack.back();
        fn->closure = env;
        gcRegisterEnvChain(env);
        I.checkTouchesDeclaration(fn, "");
        rt->methods.push_back({fn->name, fn});
    }
    // Redeclaring a record keeps earlier impl methods (unless the new
    // declaration overrides them) and trait impls — they used to vanish
    // silently. Old instances keep the old shape: `p is P` is false for
    // them, but type(p) still answers "P".
    // Same-scope redeclaration keeps earlier impl methods (unless the
    // new declaration overrides them) and trait impls. A declaration
    // in an inner scope shadows without touching the outer type.
    std::shared_ptr<RecordType> old;
    for (auto& d : env->recordDecls) if (d.first == name) old = d.second;
    if (old) {
        for (auto& m : old->methods) {
            bool overridden = false;
            for (auto& nm : rt->methods) if (nm.first == m.first) overridden = true;
            if (!overridden) rt->methods.push_back(m);
        }
        for (auto& kv : I.traitImpls)
            if (kv.second.erase(old->token)) kv.second.insert(rt->token);
        if (I.plusImpls.erase(old->token)) I.plusImpls.insert(rt->token);
    }
    bool replaced = false;
    for (auto& d : env->recordDecls)
        if (d.first == name) { d.second = rt; replaced = true; }
    if (!replaced) env->recordDecls.push_back({name, rt});
    I.recordByToken[rt->token] = rt;
    I.recordTokenNames[rt->token] = name;
    env->define(name, Value::Str(name), true);
    env->declKinds[name] = "record";
    return Value::Nil();
}

Value EnumDeclStmt::execImpl(const EnvPtr& env, Interpreter& I) {
    checkDeclaration(env, name, "enum", line);
    for (size_t i = 0; i < variants.size(); i++) {
        for (size_t a = 0; a < variants[i].fields.size(); a++)
            for (size_t b = a + 1; b < variants[i].fields.size(); b++)
                if (variants[i].fields[a] == variants[i].fields[b])
                    throw RuntimeError(line, "enum variant '" + name + "." + variants[i].name +
                        "' declares field '" + variants[i].fields[a] + "' twice — keep one of them");
        for (size_t j = i + 1; j < variants.size(); j++)
            if (variants[i].name == variants[j].name)
                throw RuntimeError(line, "enum '" + name + "' declares variant '" +
                    variants[i].name + "' twice — keep one of them");
    }
    auto info = std::make_shared<EnumDeclInfo>();
    for (const auto& vd : variants) {
        info->variants[vd.name] = vd.fields;
        info->variantOrder.push_back(vd.name);
    }
    std::string enumToken;
    {
        std::random_device rd;
        uint64_t h = ((uint64_t)rd() << 32) ^ rd() ^
                     (uint64_t)std::chrono::steady_clock::now().time_since_epoch().count();
        char buf[32]; std::snprintf(buf, sizeof(buf), "%016llx", (unsigned long long)h);
        enumToken = buf;
    }
    info->token = enumToken;
    I.enumTokenSet.insert(enumToken);
    bool replacedEnum = false;
    for (auto& d : env->enumDecls)
        if (d.first == name) { d.second = info; replacedEnum = true; }
    if (!replacedEnum) env->enumDecls.push_back({name, info});
    auto m = gcMake<std::map<std::string, Value>>(GcKind::Map);
    (*m)["__enum"] = Value::Str(name);
    (*m)["__enum_token"] = Value::Str(enumToken);
    for (const auto& vd : variants) {
        std::string tag = name + "." + vd.name;
        if (vd.fields.empty()) {
            (*m)[vd.name] = Value::Str(tag);
        } else {
            // Constructor: Shape.Circle(r) -> %{__tag: "Shape.Circle", 0: r, ...}
            auto nf = std::make_shared<NativeFunction>();
            nf->paramNames = vd.fields;
            nf->displayName = tag;
            auto fieldNames = vd.fields;
            auto tagCopy = tag;
            auto tokenCopy = enumToken;
            nf->fn = [fieldNames, tagCopy, tokenCopy](std::vector<Value>& args) -> Value {
                if (args.size() != fieldNames.size())
                    throw RuntimeError(0, "enum variant '" + tagCopy + "' expects " +
                        std::to_string(fieldNames.size()) + " argument(s)");
                auto mm = gcMake<std::map<std::string, Value>>(GcKind::Map);
                (*mm)["__tag"] = Value::Str(tagCopy);
                (*mm)["__enum_token"] = Value::Str(tokenCopy);
                for (size_t i = 0; i < fieldNames.size(); i++) {
                    (*mm)[std::to_string(i)] = args[i];
                    (*mm)[fieldNames[i]] = args[i];
                }
                return Value::Map(mm);
            };
            (*m)[vd.name] = Value::Native(nf);
        }
    }
    env->define(name, Value::Map(m), true);
    env->declKinds[name] = "enum";
    return Value::Nil();
}

Value TraitDeclStmt::execImpl(const EnvPtr& env, Interpreter& I) {
    checkDeclaration(env, name, "trait", line);
    for (size_t i = 0; i < methods.size(); i++) {
        for (size_t j = i + 1; j < methods.size(); j++)
            if (methods[i].name == methods[j].name)
                throw RuntimeError(line, "trait '" + name + "' declares method '" +
                    methods[i].name + "' twice — keep one of them");
        for (size_t a = 0; a < methods[i].params.size(); a++) {
            if (methods[i].params[a].name == "self")
                throw RuntimeError(line, "trait '" + name + "' method '" + methods[i].name +
                    "' cannot name a parameter 'self' — self is implicit");
            for (size_t b = a + 1; b < methods[i].params.size(); b++)
                if (methods[i].params[a].name == methods[i].params[b].name)
                    throw RuntimeError(line, "trait '" + name + "' method '" + methods[i].name +
                        "' declares parameter '" + methods[i].params[a].name + "' twice");
        }
    }
    // Plus is the one reserved operator trait: exactly plus(other).
    // Declaring it with any other shape would promise an overload
    // Vela does not have (there is no ==, -, * overload at all).
    if (name == "Plus") {
        bool shapeOk = methods.size() == 1 && methods[0].name == "plus" &&
                       methods[0].params.size() == 1 &&
                       methods[0].params[0].name == "other" &&
                       !methods[0].params[0].variadic &&
                       !methods[0].params[0].defaultValue;
        if (!shapeOk)
            throw RuntimeError(line,
                "trait Plus is reserved for the + operator and must declare exactly "
                "plus(other) — example: trait Plus { plus(other) } "
                "then impl Plus for Point { plus(other) ==> ... }");
    }
    auto td = std::make_shared<TraitDecl>();
    td->id = I.nextTraitId++;
    td->methods = methods;
    for (auto& sig : td->methods)
        if (sig.defaultFn) {
            sig.defaultFn->closure = env;
            gcRegisterEnvChain(env);
            I.checkTouchesDeclaration(sig.defaultFn, "");
        }
    bool replaced = false;
    for (auto& d : env->traitDecls)
        if (d.first == name) { d.second = td; replaced = true; }
    if (!replaced) env->traitDecls.push_back({name, td});
    env->define(name, Value::Str(name), true);
    env->declKinds[name] = "trait";
    return Value::Nil();
}

Value ImplStmt::execImpl(const EnvPtr& env, Interpreter& I) {
    static const char* builtins[] = {"num", "bigint", "decimal", "str", "bytes", "bool",
        "arr", "array", "map", "set", "range", "fn", "function", "nil", "tensor", "flow", "any"};
    for (const char* b : builtins)
        if (typeName == b)
            throw RuntimeError(line, "impl " +
                (traitName.empty() ? std::string() : traitName + " ") + "for " + typeName +
                " is not allowed — built-in types cannot gain trait or operator impls; "
                "+ on numbers and strings is fixed and cannot be redefined. "
                "Declare a record and impl " +
                (traitName.empty() ? std::string("methods") : traitName) + " for that record");
    auto rt = env->findRecord(typeName);
    if (!rt) {
        throw RuntimeError(line, "impl for unknown record type '" + typeName + "' — declare the record first");
    }
    std::shared_ptr<TraitDecl> td;
    bool synthesizedPlus = false;
    if (!traitName.empty()) {
        td = env->findTrait(traitName);
        if (!td && traitName == "Plus") {
            // Plus needs no declaration: impl Plus for Point { plus(other) ==> ... }
            td = std::make_shared<TraitDecl>();
            td->id = I.nextTraitId++;
            TraitMethodSig sig;
            sig.name = "plus";
            sig.line = line;
            Param other; other.name = "other";
            sig.params.push_back(other);
            td->methods.push_back(sig);
            synthesizedPlus = true;
        }
        if (!td) {
            throw RuntimeError(line, "unknown trait '" + traitName + "'");
        }
        if (I.traitImpls[td->id].count(rt->token))
            throw RuntimeError(line, "record '" + typeName + "' already implements trait '" +
                traitName + "' — one impl per trait per record; add methods to the first impl");
        // A trait impl may only define the trait's own methods: an
        // extra name here is almost always a typo for a trait method.
        for (const auto& m : methods) {
            bool known = false;
            for (const auto& sig : td->methods) if (sig.name == m->name) known = true;
            if (!known) {
                std::string names;
                for (const auto& sig : td->methods) {
                    if (!names.empty()) names += ", ";
                    names += sig.name;
                }
                throw RuntimeError(line, "impl " + traitName + " for " + typeName +
                    " defines '" + m->name + "', which trait '" + traitName +
                    "' does not declare (its methods: " + names +
                    ") — check the spelling, or use impl " + typeName + " { ... } for extra methods");
            }
        }
    }
    for (size_t i = 0; i < methods.size(); i++) {
        for (size_t j = i + 1; j < methods.size(); j++)
            if (methods[i]->name == methods[j]->name)
                throw RuntimeError(line, "impl for '" + typeName + "' declares method '" +
                    methods[i]->name + "' twice — keep one of them");
        for (const auto& f : rt->fields)
            if (methods[i]->name == f.first)
                throw RuntimeError(line, "impl method '" + methods[i]->name +
                    "' would replace field '" + f.first + "' of record '" + typeName +
                    "' — rename one of them");
        for (const auto& m : rt->methods)
            if (m.first == methods[i]->name)
                throw RuntimeError(line, "record '" + typeName + "' already has a method '" +
                    methods[i]->name + "' — an impl cannot silently replace it; rename one of them");
    }
    // Signature checking: arity, parameter names (named arguments make
    // them part of the call), variadic/default shape, and annotations.
    // An impl that omits an annotation inherits the trait's, so calls
    // are still type-checked; a conflicting annotation is an error.
    auto sigText = [](const TraitMethodSig& sig) {
        std::string out = sig.name + "(";
        for (size_t i = 0; i < sig.params.size(); i++) {
            if (i) out += ", ";
            if (sig.params[i].variadic) out += "...";
            out += sig.params[i].name;
            if (sig.params[i].type != "any") out += ": " + sig.params[i].type;
        }
        out += ")";
        if (sig.returnType != "any") out += " : " + sig.returnType;
        return out;
    };
    std::function<void(const TraitMethodSig&, const std::shared_ptr<Function>&, bool)> checkSig =
        [&](const TraitMethodSig& sig, const std::shared_ptr<Function>& fn, bool apply) {
        size_t given = fn->params.empty() ? 0 : fn->params.size() - 1; // minus self
        std::string where = "impl " + traitName + " for " + typeName +
                            " method '" + sig.name + "'";
        if (given != sig.params.size())
            throw RuntimeError(line, where + " has the wrong number of parameters: trait declares " +
                sigText(sig) + " (" + std::to_string(sig.params.size()) +
                " parameter(s)) but the impl gives " + std::to_string(given) +
                " — match the trait signature exactly");
        for (size_t i = 0; i < sig.params.size(); i++) {
            Param& ip = fn->params[i + 1];
            const Param& tp = sig.params[i];
            if (ip.name != tp.name)
                throw RuntimeError(line, where + " parameter " + std::to_string(i + 1) +
                    " is named '" + ip.name + "' but the trait calls it '" + tp.name +
                    "' — parameter names are part of the signature (named arguments)");
            if (ip.variadic != tp.variadic)
                throw RuntimeError(line, where + " parameter '" + tp.name +
                    (tp.variadic ? "' must be variadic (...)" : "' must not be variadic (...)") +
                    " to match " + sigText(sig));
            if (ip.type != "any" && tp.type != "any" && ip.type != tp.type)
                throw RuntimeError(line, where + " parameter '" + tp.name + "' is annotated " +
                    ip.type + " but the trait declares " + tp.type +
                    " — annotations must agree with " + sigText(sig));
            if (ip.defaultValue && !tp.defaultValue)
                throw RuntimeError(line, where + " parameter '" + tp.name +
                    "' has a default the trait does not declare — match " + sigText(sig));
            if (apply) {
                if (ip.type == "any") ip.type = tp.type;
                if (!ip.defaultValue && tp.defaultValue) ip.defaultValue = tp.defaultValue;
            }
        }
        // A trait `touches` clause caps the impl: declaring more is
        // an error, declaring nothing inherits the trait's promise.
        if (sig.touchesDeclared && fn->touchesDeclared &&
            (fn->touchesMask & ~sig.touchesMask)) {
            auto capName = [](int bit) { return bit == 1 ? "files" : "net"; };
            int extra = (fn->touchesMask & ~sig.touchesMask) & 1 ? 1 : 2;
            throw RuntimeError(line, where + " declares touches " +
                capName(extra) + " but trait '" + traitName +
                "' only allows touches " +
                (sig.touchesMask == 0 ? std::string("nothing")
                 : sig.touchesMask == 3 ? std::string("files, net")
                 : capName(sig.touchesMask)) +
                " — an impl may touch less than its trait, never more");
        }
        if (apply && sig.touchesDeclared && !fn->touchesDeclared) {
            fn->touchesDeclared = true;
            fn->touchesMask = sig.touchesMask;
            fn->touchesLine = line;
        }
        std::string implRet = fn->returnType.empty() ? "any" : fn->returnType;
        if (implRet != "any" && sig.returnType != "any" && implRet != sig.returnType)
            throw RuntimeError(line, where + " returns " + implRet +
                " but the trait declares " + sig.returnType +
                " — annotations must agree with " + sigText(sig));
        if (apply && implRet == "any") fn->returnType = sig.returnType;
        if (traitName == "Plus") {
            // Same-record only: plus(other) takes and returns this record.
            std::string ptype = fn->params.size() > 1 ? fn->params[1].type : "any";
            if (apply && ptype == "any") ptype = sig.params[0].type;
            if (ptype != "any" && ptype != typeName)
                throw RuntimeError(line, where + " parameter 'other' is annotated " + ptype +
                    " — Plus is same-record only, so other must be " + typeName + " (or unannotated)");
            std::string rtype = apply ? fn->returnType : implRet;
            if (rtype == "any" && sig.returnType != "any") rtype = sig.returnType;
            if (rtype != "any" && rtype != typeName)
                throw RuntimeError(line, where + " returns " + rtype +
                    " — Plus is same-record only, so it must return " + typeName + " (or be unannotated)");
        }
    };
    struct PendingDefault { TraitMethodSig sig; };
    std::vector<PendingDefault> pendingDefaults;
    if (td) {
        // Validate everything before changing the record.
        for (const auto& sig : td->methods) {
            std::shared_ptr<Function> found;
            for (const auto& m : methods) if (m->name == sig.name) found = m;
            if (!found)
                for (const auto& m : rt->methods) if (m.first == sig.name) found = m.second;
            if (found) {
                checkSig(sig, found, false);
            } else if (sig.defaultFn) {
                for (const auto& f : rt->fields)
                    if (sig.name == f.first)
                        throw RuntimeError(line, "trait '" + traitName + "' default method '" +
                            sig.name + "' would replace field '" + f.first + "' of record '" +
                            typeName + "' — rename one of them");
                pendingDefaults.push_back({sig});
            } else {
                throw RuntimeError(line, "impl " + traitName + " for " + typeName +
                    " missing method '" + sig.name + "' — trait declares " + sigText(sig) +
                    "; add it to the impl (or give the trait a default body)");
            }
        }
        for (const auto& sig : td->methods) {
            std::shared_ptr<Function> found;
            for (const auto& m : methods) if (m->name == sig.name) found = m;
            if (!found)
                for (const auto& m : rt->methods) if (m.first == sig.name) found = m.second;
            if (found) checkSig(sig, found, true);
        }
    }
    for (auto& fn : methods) {
        if (!I.fileStack.empty()) fn->sourceFile = I.fileStack.back();
        fn->closure = env;
        gcRegisterEnvChain(env);
        I.checkTouchesDeclaration(fn, "");
        if (fn->params.empty() || fn->params[0].name != "self") {
            Param selfP; selfP.name = "self";
            fn->params.insert(fn->params.begin(), selfP);
        }
        rt->methods.push_back({fn->name, fn});
    }
    for (auto& pd : pendingDefaults) {
        auto fn = gcMake<Function>(GcKind::Func, *pd.sig.defaultFn);
        rt->methods.push_back({pd.sig.name, fn});
    }
    if (td) {
        I.traitImpls[td->id].insert(rt->token);
        if (traitName == "Plus") I.plusImpls.insert(rt->token);
        if (synthesizedPlus) {
            // Register so `x is Plus` and Plus annotations work.
            bool replaced = false;
            for (auto& d : env->traitDecls)
                if (d.first == "Plus") { d.second = td; replaced = true; }
            if (!replaced) env->traitDecls.push_back({"Plus", td});
            if (!env->vars.count("Plus")) {
                env->define("Plus", Value::Str("Plus"), true);
                env->declKinds["Plus"] = "trait";
            }
        }
    }
    return Value::Nil();
}


// loadModule implemented after Parser class

