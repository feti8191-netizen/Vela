// ---------------------------------------------------------------------------
// Expression evaluation
// ---------------------------------------------------------------------------
Value LiteralExpr::evalImpl(const EnvPtr&, Interpreter&) { return value; }

Value VarExpr::evalImpl(const EnvPtr& env, Interpreter&) {
    if (cacheEnv.get() == env.get() && cacheGen == envDefineGen && cacheOwner &&
        cacheIdx < cacheOwner->vars.entries.size() &&
        cacheOwner->vars.entries[cacheIdx].first == name)
        return cacheOwner->vars.entries[cacheIdx].second;
    for (EnvPtr e = env; e; e = e->parent) {
        auto it = e->vars.find(name);
        if (it != e->vars.end()) {
            cacheEnv = env; cacheOwner = e;
            cacheIdx = (size_t)(it - e->vars.entries.begin());
            cacheGen = envDefineGen;
            return it->second;
        }
        for (auto& al : e->aliases) {
            if (al.first == name) {
                auto mit = al.second.first->vars.find(al.second.second);
                if (mit == al.second.first->vars.end()) break;
                cacheEnv = env; cacheOwner = al.second.first;
                cacheIdx = (size_t)(mit - al.second.first->vars.entries.begin());
                cacheGen = envDefineGen;
                return mit->second;
            }
        }
    }
    throw RuntimeError(line, "undefined variable '" + name + "' — create it first with := (fixed) or <- (changeable)");
}

// Nested index assignment with write-back: a[0][1] <- 99 must reach
// the parent. A tensor row is a copy, so mutating the child alone was
// a silent no-op; writing the child back into the parent fixes it
// (lists/maps share storage, so write-back is harmless there).
void assignIndexTarget(IndexExpr* ie, const EnvPtr& env, Interpreter& I,
                              const Value& v, int line) {
    std::vector<IndexExpr*> chain;
    Expr* root = ie;
    while (auto cur = dynamic_cast<IndexExpr*>(root)) {
        chain.push_back(cur);
        root = cur->object.get();
    }
    std::reverse(chain.begin(), chain.end());
    Value obj = root->eval(env, I);
    std::vector<Value> idxs;
    for (auto* e : chain) idxs.push_back(e->index->eval(env, I));
    std::function<void(Value&, size_t)> setAt = [&](Value& cur, size_t depth) {
        if (depth + 1 == idxs.size()) { indexSet(cur, idxs[depth], v, line); return; }
        Value child = indexGet(cur, idxs[depth], line);
        setAt(child, depth + 1);
        indexSet(cur, idxs[depth], child, line);
    };
    setAt(obj, 0);
}

// Limited operator overload: `a + b` where a's record has a checked
// `impl Plus for Record`. Same-record only, result must be that record.
// No other operator overloads exist: == is always structural equality,
// and a plain plus() method without impl Plus is never called by +.
bool evalPlus(Interpreter& I, const Value& a, const Value& b, int line, Value& out) {
    if (a.kind != Value::Kind::Map) return false;
    auto tok = a.map->find("__record_token");
    if (tok == a.map->end() || tok->second.kind != Value::Kind::Str) return false;
    if (!I.plusImpls.count(tok->second.s)) return false;
    auto rtIt = I.recordByToken.find(tok->second.s);
    std::string recName = rtIt != I.recordByToken.end() ? rtIt->second->name : typeName(a);
    bool sameRecord = false;
    if (b.kind == Value::Kind::Map) {
        auto btok = b.map->find("__record_token");
        sameRecord = btok != b.map->end() && btok->second.kind == Value::Kind::Str &&
                     btok->second.s == tok->second.s;
    }
    if (!sameRecord)
        throw TypeMismatchError(line, "operator '+' on " + recName +
            " (impl Plus) needs another " + recName + " on the right — Plus is "
            "same-record only, got " + typeName(b));
    auto mit = a.map->find("plus");
    if (mit == a.map->end() ||
        (mit->second.kind != Value::Kind::Func && mit->second.kind != Value::Kind::Native))
        throw RuntimeError(line, recName + " implements Plus but this value carries no "
            "plus method — it was built before the impl; build it after impl Plus for " + recName);
    std::vector<Value> args{a, b};
    Value result = I.call(mit->second, args, line);
    bool resultSame = false;
    if (result.kind == Value::Kind::Map) {
        auto rtok = result.map->find("__record_token");
        resultSame = rtok != result.map->end() && rtok->second.kind == Value::Kind::Str &&
                     rtok->second.s == tok->second.s;
    }
    if (!resultSame)
        throw RuntimeError(line, "impl Plus for " + recName + " plus(other) must return a " +
            recName + ", got " + typeName(result) + " — Plus is same-record only");
    out = result;
    return true;
}

Value AssignExpr::evalImpl(const EnvPtr& env, Interpreter& I) {
    if (targetKind < 0)
        targetKind = dynamic_cast<VarExpr*>(target.get()) ? 0
                   : dynamic_cast<IndexExpr*>(target.get()) ? 1 : 2;
    if (targetKind == 0) {
        auto ve = static_cast<VarExpr*>(target.get());
        bool cached = cacheEnv.get() == env.get() && cacheGen == envDefineGen &&
                      cacheOwner && cacheIdx < cacheOwner->vars.entries.size() &&
                      cacheOwner->vars.entries[cacheIdx].first == ve->name;
        if (!cached) {
            if (env->isAlias(ve->name))
                throw RuntimeError(line, "cannot assign to imported name '" + ve->name + "' — imports are fixed bindings; change it inside its module");
            Env* owner = env->owner(ve->name);
            if (!owner) throw RuntimeError(line, "undefined variable '" + ve->name + "' — create it first with := (fixed) or <- (changeable)");
            if (owner->consts.count(ve->name)) {
                throw RuntimeError(line, owner == I.builtins.get()
                    ? builtinNameError(ve->name)
                    : "cannot assign to immutable variable '" + ve->name + "'");
            }
            // Cache owner by identity: find its EnvPtr in the chain.
            for (EnvPtr e = env; e; e = e->parent)
                if (e.get() == owner) { cacheOwner = e; break; }
            auto it = owner->vars.find(ve->name);
            cacheIdx = (size_t)(it - owner->vars.entries.begin());
            cacheEnv = env;
            cacheGen = envDefineGen;
        }
        Value rhs = value->eval(env, I);
        Value& slot = cacheOwner->vars.entries[cacheIdx].second;
        // Fast path: text += appends in place (amortized) instead of
        // copying the whole string every time, which made building a
        // long string in a loop quadratic. Safe because strings are
        // values in Vela: any other name holding the old text has its
        // own copy and does not see the append.
        if (op == "+=" && slot.kind == Value::Kind::Str &&
            rhs.kind == Value::Kind::Str) {
            slot.s += rhs.s;
            slot.noteStrAppended(); // grown text, old index cache is stale
            return slot;
        }
        if (bopCode == OP_ADD) {
            Value plusOut;
            if (evalPlus(I, slot, rhs, line, plusOut)) { slot = plusOut; return slot; }
        }
        slot = applyBinaryCode(bopCode, bop, slot, rhs, line);
        return slot;
    }
    if (targetKind == 1) {
        auto ie = static_cast<IndexExpr*>(target.get());
        Value cur = ie->eval(env, I);
        Value rhs = value->eval(env, I);
        Value nv;
        if (!(bopCode == OP_ADD && evalPlus(I, cur, rhs, line, nv)))
            nv = applyBinaryCode(bopCode, bop, cur, rhs, line);
        assignIndexTarget(ie, env, I, nv, line);
        return nv;
    }
    throw RuntimeError(line, "invalid assignment target");
}

Value BinaryExpr::evalImpl(const EnvPtr& env, Interpreter& I) {
    if (opCode == OP_AND) {
        Value l = left->eval(env, I);
        if (!truthy(l)) return Value::Bool(false);
        return Value::Bool(truthy(right->eval(env, I)));
    }
    if (opCode == OP_OR) {
        Value l = left->eval(env, I);
        if (truthy(l)) return Value::Bool(true);
        return Value::Bool(truthy(right->eval(env, I)));
    }
    if (opCode == OP_COALESCE) {
        bool tail = I.tailArmed; I.tailArmed = false;
        Value l = left->eval(env, I);
        if (!l.isNil()) return l;
        I.tailArmed = tail;
        Value r = right->eval(env, I);
        I.tailArmed = false;
        return r;
    }
    I.tailArmed = false;
    Value l = left->eval(env, I);
    Value r = right->eval(env, I);
    if (opCode == OP_ADD) {
        Value plusOut;
        if (evalPlus(I, l, r, line, plusOut)) return plusOut;
    }
    return applyBinaryCode(opCode, op, l, r, line);
}

Value applyUnary(const std::string& op, const Value& v, int line) {
    if (op == "-") {
        if (v.kind == Value::Kind::Big) return Value::Big(bigNeg(*v.big));
        if (v.kind == Value::Kind::Dec) return Value::Dec(DecVal{bigNeg(*v.big), v.decScale});
        if (v.kind == Value::Kind::Tensor)
            return tensorUnary(*v.tensor, 0, [](double x) { return -x; });
        if (v.kind != Value::Kind::Num) throw TypeMismatchError(line, "unary '-' expects a number or a tensor");
        return Value::Num(-v.n);
    }
    if (op == "!") return Value::Bool(!truthy(v));
    if (op == "~") {
        if (v.kind == Value::Kind::Big) {
            BigInt one; one.sign = 1; one.mag = {1};
            return Value::Big(bigNeg(bigAdd(*v.big, one))); // ~x == -x-1
        }
        if (v.kind != Value::Kind::Num) throw TypeMismatchError(line, "unary '~' expects a number");
        return Value::Num(static_cast<double>(~toBitwiseInt(v.n, line, "~")));
    }
    throw RuntimeError(line, "unknown unary operator '" + op + "'");
}

Value UnaryExpr::evalImpl(const EnvPtr& env, Interpreter& I) {
    return applyUnary(op, operand->eval(env, I), line);
}

Value MustExpr::evalImpl(const EnvPtr& env, Interpreter& I) {
    // must is a return in expression clothing, so it needs a function
    // to return from. Checked before the operand runs: a misplaced
    // must must not fire the fallible call's side effects first.
    if (I.noMustDepth > 0)
        throw RuntimeError(line,
            "'must' does not work inside a needs/promises/always clause "
            "or a parameter/field default — there is no enclosing "
            "function for it to return the err from. Move the fallible "
            "step into the function body: x := must parse_age(text);");
    if (I.funcDepth == 0)
        throw RuntimeError(line,
            "'must' only works inside a function — it hands the err "
            "result back from the enclosing function. At top level, "
            "check r.ok yourself or use Result.unwrap(r) from "
            "std/result.vel. Example inside a function: "
            "x := must parse_age(text);");
    // The operand call is never a tail call: must has to look at the
    // result before deciding, so the frame must still be here.
    I.tailArmed = false;
    Value r = operand->eval(env, I);
    // Exactly the std/result shape: %{ok: true, value: v} or
    // %{ok: false, error: e} — nothing more, nothing less. A forged
    // or half-built map is a plain error here, never quietly read as
    // ok or err (the same rule std/result's own readers enforce).
    bool shape = r.kind == Value::Kind::Map && !isSetMap(r) &&
                 r.map->size() == 2;
    if (shape) {
        auto okIt = r.map->find("ok");
        shape = okIt != r.map->end() && okIt->second.kind == Value::Kind::Bool &&
                r.map->count(okIt->second.b ? "value" : "error") == 1;
    }
    if (!shape)
        throw RuntimeError(line,
            "'must' needs a result from Result.ok(...) / Result.err(...) "
            "(std/result.vel), got " + typeName(r) + " " + r.toString(true) +
            " — example: x := must parse_age(text); where parse_age "
            "answers Result.ok(age) or Result.err(\"not a number\")");
    if (r.map->at("ok").b) return r.map->at("value");
    // Err: return it from the enclosing function right now. Throwing
    // the return signal (instead of setting the returning flag) stops
    // the rest of the enclosing expression too — in
    // `must f() + side_effect()` the right side never runs — while
    // blocks still run their defers (when-done included: this is a
    // return, not a failure) and try/catch does not catch it.
    throw ReturnSignal{r};
}

void syncModuleMap(Value& obj, Interpreter& I);
void CallExpr::prepare(const EnvPtr& env, Interpreter& I, Value& calleeOut, std::vector<Value>& argsOut,
                       const Value* pipeValue) {
    if (!simpleChecked) {
        simpleChecked = true;
        simpleCall = !dynamic_cast<FieldExpr*>(callee.get());
        if (simpleCall)
            for (const auto& a : args)
                if (!a.name.empty() || a.spread) { simpleCall = false; break; }
    }
    if (simpleCall) {
        calleeOut = callee->eval(env, I);
        argsOut.clear();
        argsOut.reserve(args.size() + (pipeValue ? 1 : 0));
        if (pipeValue) argsOut.push_back(*pipeValue);
        for (const auto& a : args) argsOut.push_back(a.expr->eval(env, I));
        return;
    }
    Value calleeVal;
    Value methodSelf;
    bool hasSelf = false;
    // Method sugar: only if first param is named "self" (so import namespaces still work)
    if (auto fe = dynamic_cast<FieldExpr*>(this->callee.get())) {
        methodSelf = fe->object->eval(env, I);
        syncModuleMap(methodSelf, I);
        if (methodSelf.kind == Value::Kind::Map) {
            auto it = methodSelf.map->find(fe->field);
            if (it != methodSelf.map->end() && it->second.kind == Value::Kind::Func) {
                calleeVal = it->second;
                if (!calleeVal.func->params.empty() && calleeVal.func->params[0].name == "self") {
                    hasSelf = true;
                }
            } else if (it != methodSelf.map->end()) {
                calleeVal = it->second;
            } else {
                calleeVal = this->callee->eval(env, I);
            }
        } else {
            calleeVal = this->callee->eval(env, I);
        }
    } else {
        calleeVal = this->callee->eval(env, I);
    }
    Value callee = calleeVal;
    // Evaluate arguments once, expanding f(...xs) spreads in order.
    struct EArg { std::string name; Value value; };
    std::vector<EArg> eargs;
    // A piped value is the first positional argument: x |> f(b := 2)
    // binds x to the first parameter and b by name, and spreads in the
    // call expand like any other call. The pipe used to bypass this
    // whole path, silently treating names positionally.
    if (pipeValue) eargs.push_back({"", *pipeValue});
    for (const auto& a : args) {
        Value v = a.expr->eval(env, I);
        if (a.spread) {
            if (v.kind == Value::Kind::Arr) {
                for (const auto& e : *v.arr) eargs.push_back({"", e});
            } else if (v.kind == Value::Kind::Range) {
                double countD = rangeCount(v.rangeStart, v.rangeEnd, v.rangeStep == 0 ? 1.0 : v.rangeStep, v.rangeIncl);
                long long count = (long long)countD;
                if (count > 1000000)
                    throw RuntimeError(line, "spread of a range into a call is too large");
                for (long long k = 0; k < count; k++)
                    eargs.push_back({"", Value::Num(v.rangeStart + k * v.rangeStep)});
            } else if (v.kind == Value::Kind::Flow) {
                Value item;
                size_t pulled = 0;
                while (I.flowPull(v.flow, line, item)) {
                    eargs.push_back({"", item});
                    if (++pulled > 1000000) {
                        I.flowCloseQuiet(v.flow, line);
                        throw RuntimeError(line, "spread of a flow into a call is too large");
                    }
                }
            } else {
                throw RuntimeError(line, "spread in a call expects an array, e.g. f(...xs) — got " +
                                             typeName(v));
            }
        } else {
            eargs.push_back({a.name, v});
        }
    }
    // Named args: resolve against function params
    bool anyNamed = false;
    for (const auto& a : eargs) if (!a.name.empty()) anyNamed = true;

    if (anyNamed && callee.kind == Value::Kind::Native &&
        !callee.native->paramNames.empty()) {
        // Enum variant constructor: S.R(h := 4, w := 3) must bind by
        // name. Names used to be ignored, so reordering silently
        // swapped the fields.
        const auto& names = callee.native->paramNames;
        std::vector<Value> vals(names.size());
        std::vector<bool> filled(names.size(), false);
        size_t positional = 0;
        for (const auto& a : eargs) {
            Value v = a.value;
            if (a.name.empty()) {
                while (positional < names.size() && filled[positional]) positional++;
                if (positional >= names.size())
                    throw RuntimeError(line, "too many arguments to '" +
                                       callee.native->displayName + "'");
                vals[positional] = v;
                filled[positional] = true;
                positional++;
            } else {
                bool found = false;
                for (size_t i = 0; i < names.size(); i++) {
                    if (names[i] == a.name) {
                        if (filled[i])
                            throw RuntimeError(line, "argument '" + a.name +
                                               "' was given more than once");
                        vals[i] = v;
                        filled[i] = true;
                        found = true;
                        break;
                    }
                }
                if (!found)
                    throw RuntimeError(line, "unknown argument name '" + a.name +
                                       "' for '" + callee.native->displayName + "'");
            }
        }
        for (size_t i = 0; i < names.size(); i++)
            if (!filled[i])
                throw RuntimeError(line, "missing argument '" + names[i] +
                                   "' for '" + callee.native->displayName + "'");
        calleeOut = callee; argsOut = vals; return;
    }

    if (anyNamed && callee.kind == Value::Kind::Native &&
        callee.native->paramNames.empty()) {
        // Builtins take positional arguments; a name used to be
        // silently ignored, so len(x := [1,2]) looked meaningful.
        for (const auto& a : args)
            if (!a.name.empty())
                throw RuntimeError(line, "unknown argument name '" + a.name +
                    "' — builtins take positional arguments, e.g. len(xs) not len(x := xs)");
    }

    if (anyNamed && callee.kind == Value::Kind::Func) {
        auto fn = callee.func;
        bool hasVariadic = !fn->params.empty() && fn->params.back().variadic;
        size_t fixedCount = hasVariadic ? fn->params.size() - 1 : fn->params.size();
        std::vector<Value> vals(fn->params.size());
        std::vector<bool> filled(fn->params.size(), false);
        std::vector<Value> restVals;
        size_t positional = 0;
        if (hasSelf && fixedCount > 0) {
            // Method call with named arguments: b.get(k := 5) must still
            // receive b as self. Without this the named path forgot the
            // receiver and reported "missing argument 'self'".
            vals[0] = methodSelf;
            filled[0] = true;
            positional = 1;
        }
        for (const auto& a : eargs) {
            Value v = a.value;
            if (a.name.empty()) {
                while (positional < fixedCount && filled[positional]) positional++;
                if (positional >= fixedCount) {
                    if (!hasVariadic)
                        throw RuntimeError(line, "too many arguments to '" + fn->name + "'");
                    restVals.push_back(v);
                    continue;
                }
                vals[positional] = v;
                filled[positional] = true;
                positional++;
            } else {
                bool found = false;
                for (size_t i = 0; i < fixedCount; i++) {
                    if (fn->params[i].name == a.name) {
                        if (filled[i])
                            throw RuntimeError(line, "argument '" + a.name + "' was given more than once");
                        vals[i] = v;
                        filled[i] = true;
                        found = true;
                        break;
                    }
                }
                if (!found) throw RuntimeError(line, "unknown argument name '" + a.name + "'");
            }
        }
        // Fill defaults for missing
        for (size_t i = 0; i < fixedCount; i++) {
            if (!filled[i]) {
                if (fn->params[i].defaultValue) {
                    // defaults filled inside call — pass a sentinel by using call with partial
                    // Simpler: build args list only for filled + let call handle defaults
                } else {
                    throw RuntimeError(line, "missing argument '" + fn->params[i].name + "'");
                }
            }
        }
        // Evaluate defaults here for missing arguments.
        std::vector<Value> ordered;
        EnvPtr tmp = makeEnv(fn->closure);
        for (size_t i = 0; i < fixedCount; i++) {
            if (filled[i]) {
                ordered.push_back(vals[i]);
                tmp->define(fn->params[i].name, vals[i], false);
            } else if (fn->params[i].defaultValue) {
                if (++I.depth > I.maxDepth) { I.depth--; throw RuntimeError(line, "maximum call depth exceeded (limit " + std::to_string(I.maxDepth) + ")"); }
                Value d;
                I.noMustDepth++;
                try { d = fn->params[i].defaultValue->eval(tmp, I); }
                catch (...) { I.noMustDepth--; I.depth--; throw; }
                I.noMustDepth--;
                I.depth--;
                ordered.push_back(d);
                tmp->define(fn->params[i].name, d, false);
            } else {
                throw RuntimeError(line, "missing argument '" + fn->params[i].name + "'");
            }
        }
        for (auto& rv : restVals) ordered.push_back(rv);
        calleeOut = callee; argsOut = ordered; return;
    }

    std::vector<Value> vals;
    if (hasSelf) vals.push_back(methodSelf);
    vals.reserve(vals.size() + eargs.size());
    for (const auto& a : eargs) vals.push_back(a.value);
    calleeOut = callee; argsOut = vals;
}

Value CallExpr::evalImpl(const EnvPtr& env, Interpreter& I) {
    bool tail = I.tailArmed;
    I.tailArmed = false; // arguments/callee are not in tail position
    Value callee; std::vector<Value> vals;
    prepare(env, I, callee, vals);
    if (tail && callee.kind == Value::Kind::Func) {
        I.tailPending = true;
        I.tailCallee = callee;
        I.tailArgs = std::move(vals);
        I.tailLine = line;
        return Value::Nil(); // placeholder; the trampoline produces the answer
    }
    return I.call(callee, vals, line);
}

// Namespace maps are live views: refresh public entries from the
// module env before reading, so module variables changed after import
// are seen (selective/bare imports use Env aliases for the same job).
void syncModuleMap(Value& obj, Interpreter& I) {
    if (obj.kind != Value::Kind::Map) return;
    auto mit = obj.map->find("__module");
    if (mit == obj.map->end() || mit->second.kind != Value::Kind::Str) return;
    auto cit = I.moduleCache.find(mit->second.s);
    if (cit == I.moduleCache.end()) return;
    std::string path = mit->second.s;
    obj.map->clear();
    (*obj.map)["__module"] = Value::Str(path);
    for (const auto& kv : cit->second->vars) {
        if (!kv.first.empty() && kv.first[0] == '_') continue;
        (*obj.map)[kv.first] = kv.second;
    }
}
bool isInternalKey(const std::string& k) {
    return k == "__set" || k == "__record" || k == "__record_id" ||
           k == "__record_token" || k == "__tag" || k == "__enum" ||
           k == "__module" || k == "__channel" || k == "__sqlite" ||
           k == "__enum_token";
}
bool isShapedMap(const Value& v) {
    if (v.kind != Value::Kind::Map) return false;
    if (isSetMap(v)) return true;
    for (const char* k : {"__record","__tag","__enum","__module","__channel","__sqlite"})
        if (v.map->count(k)) return true;
    return false;
}

// Module member read without rebuilding the whole namespace map:
// look the name up in the module env directly (LANG-09). Returns
// false when obj is not a module namespace.
static bool moduleMember(const Value& obj, const std::string& name,
                         Interpreter& I, Value& out,
                         int line = 0, bool optional = false) {
    if (obj.kind != Value::Kind::Map) return false;
    auto mit = obj.map->find("__module");
    if (mit == obj.map->end() || mit->second.kind != Value::Kind::Str) return false;
    auto cit = I.moduleCache.find(mit->second.s);
    if (cit == I.moduleCache.end()) return false;
    // A missing module member is a typo, not nil: plain maps answer
    // nil for a missing key, but a module namespace has a fixed
    // shape, like a record. ?. still answers nil.
    std::string modName = mit->second.s;
    {
        size_t slash = modName.find_last_of('/');
        if (slash != std::string::npos) modName = modName.substr(slash + 1);
        if (modName.size() > 4 &&
            modName.substr(modName.size() - 4) == ".vel")
            modName = modName.substr(0, modName.size() - 4);
    }
    if (!name.empty() && name[0] == '_') {
        if (optional) { out = Value::Nil(); return true; }
        throw RuntimeError(line, "module '" + modName + "' has no public member '" +
                           name + "' — names starting with _ are private to the module");
    }
    auto vit = cit->second->vars.find(name);
    if (vit == cit->second->vars.end()) {
        if (optional) { out = Value::Nil(); return true; }
        // Did-you-mean: closest public name by edit distance, or a
        // shared prefix (make vs make_heap).
        auto editDist = [](const std::string& a, const std::string& b) {
            std::vector<std::vector<size_t>> d(a.size() + 1,
                                               std::vector<size_t>(b.size() + 1));
            for (size_t i = 0; i <= a.size(); i++) d[i][0] = i;
            for (size_t j = 0; j <= b.size(); j++) d[0][j] = j;
            for (size_t i = 1; i <= a.size(); i++)
                for (size_t j = 1; j <= b.size(); j++)
                    d[i][j] = std::min({d[i-1][j] + 1, d[i][j-1] + 1,
                        d[i-1][j-1] + (a[i-1] == b[j-1] ? 0 : 1)});
            return d[a.size()][b.size()];
        };
        std::string best; size_t bestScore = SIZE_MAX;
        for (const auto& kv : cit->second->vars) {
            if (!kv.first.empty() && kv.first[0] == '_') continue;
            size_t score = editDist(name, kv.first);
            size_t common = 0;
            while (common < name.size() && common < kv.first.size() &&
                   name[common] == kv.first[common]) common++;
            if (common >= 3) score = std::min(score, (size_t)2);
            if (score < bestScore) { bestScore = score; best = kv.first; }
        }
        throw RuntimeError(line, "module '" + modName + "' has no member '" + name + "'" +
            (bestScore <= 2 ? " — did you mean '" + best + "'?" : "") +
            " (use ?. for a maybe-missing member, or has(module, \"" + name + "\") to test)");
    }
    out = vit->second;
    return true;
}

Value indexGetModule(Interpreter& I, Value obj, const Value& idx, int line) {
    if (idx.kind == Value::Kind::Str) {
        Value member;
        if (moduleMember(obj, idx.s, I, member, line)) return member;
    }
    syncModuleMap(obj, I);
    return indexGet(obj, idx, line);
}

Value IndexExpr::evalImpl(const EnvPtr& env, Interpreter& I) {
    Value obj = object->eval(env, I);
    Value idx = index->eval(env, I);
    return indexGetModule(I, obj, idx, line);
}

// Field read shared by the tree-walker and the bytecode VM, so both
// engines give identical answers and identical errors.
Value fieldGet(Interpreter& I, Value obj, const std::string& field,
                      bool optional, int line) {
    {
        Value member;
        if (moduleMember(obj, field, I, member, line, optional)) return member;
    }
    syncModuleMap(obj, I);
    if (obj.isNil()) {
        if (optional) return Value::Nil();
        throw TypeMismatchError(line, "cannot access field on nil");
    }
    if (obj.kind == Value::Kind::Map) {
        // Records, enum payloads and sets have a fixed shape: reading a
        // field they do not have is a typo, not nil. (Writing such a field
        // and reading an unknown enum variant already threw; a plain map
        // still returns nil for a missing key, and ?. still returns nil.)
        auto rit = obj.map->find("__record");
        auto tit = obj.map->find("__tag");
        bool isSet = isSetMap(obj) > 0;
        bool shaped = (rit != obj.map->end() && rit->second.kind == Value::Kind::Str) ||
                      (tit != obj.map->end() && tit->second.kind == Value::Kind::Str) || isSet;
        auto it = obj.map->find(field);
        bool internalKey = field.size() >= 2 && field[0] == '_' && field[1] == '_';
        if (it == obj.map->end() || (shaped && internalKey)) {
            if (optional) return Value::Nil();
            auto eit = obj.map->find("__enum");
            if (eit != obj.map->end() && eit->second.kind == Value::Kind::Str) {
                std::string variants;
                for (const auto& kv : *obj.map) {
                    if (kv.first == "__enum" || kv.first == "__enum_token") continue;
                    if (!variants.empty()) variants += ", ";
                    variants += kv.first;
                }
                throw RuntimeError(line, "enum '" + eit->second.s + "' has no variant '" + field +
                                          "' (variants: " + variants + ")");
            }
            if (rit != obj.map->end() && rit->second.kind == Value::Kind::Str) {
                std::string fields;
                for (const auto& kv : *obj.map) {
                    if (kv.first == "__record" || kv.first == "__record_id" ||
                        kv.first == "__record_token") continue;
                    if (!fields.empty()) fields += ", ";
                    fields += kv.first;
                }
                throw RuntimeError(line, "record '" + rit->second.s + "' has no field '" + field +
                                          "' (fields: " + fields + ")");
            }
            if (tit != obj.map->end() && tit->second.kind == Value::Kind::Str) {
                std::string fields;
                for (const auto& kv : *obj.map) {
                    if (kv.first == "__tag" || kv.first == "__enum_token") continue;
                    if (!kv.first.empty() && kv.first[0] >= '0' && kv.first[0] <= '9') continue;
                    if (!fields.empty()) fields += ", ";
                    fields += kv.first;
                }
                throw RuntimeError(line, "enum value '" + tit->second.s + "' has no field '" + field +
                                          "' (fields: " + fields + ")");
            }
            if (isSet)
                throw RuntimeError(line, "a set has no field '" + field +
                                          "' — use len(s), contains(s, x), or repeat x in s");
            return Value::Nil();
        }
        return it->second;
    }
    if (obj.kind == Value::Kind::Flow) {
        auto st = obj.flow;
        if (field == "done")
            return Value::Bool(st->state == FlowState::State::Done ||
                               st->state == FlowState::State::Closed ||
                               st->state == FlowState::State::Failed);
        if (field == "next" || field == "close") {
            // A native bound to this one flow instance. next() answers
            // %{done: false, value: x}, or %{done: true, value: nil}
            // on the pull that finds the end — so giving nil is never
            // confused with finishing. Pulling again after that is a
            // reuse error (a flow is single-use).
            auto native = std::make_shared<NativeFunction>();
            native->displayName = field;
            bool isNext = field == "next";
            int l = line;
            Interpreter* interp = &I;
            native->fn = [st, isNext, l, interp](std::vector<Value>& args) -> Value {
                if (!args.empty())
                    throw RuntimeError(l, std::string("flow.") +
                        (isNext ? "next" : "close") + "() takes no arguments");
                if (!isNext) {
                    interp->flowClose(st, l);
                    return Value::Nil();
                }
                Value out;
                bool has = interp->flowPull(st, l, out);
                auto m = gcMake<std::map<std::string, Value>>(GcKind::Map);
                (*m)["done"] = Value::Bool(!has);
                (*m)["value"] = has ? out : Value::Nil();
                return Value::Map(m);
            };
            return Value::Native(native);
        }
        if (optional) return Value::Nil();
        throw RuntimeError(line, "a flow has no field '" + field +
            "' — use repeat x in flow, flow.next(), flow.close(), or flow.done");
    }
    if (obj.kind == Value::Kind::Bytes) {
        if (field == "len" || field == "size")
            return Value::Num(static_cast<double>(obj.s.size()));
        if (field == "to_text" || field == "hex" || field == "base64") {
            auto native = std::make_shared<NativeFunction>();
            native->displayName = field;
            std::string raw = obj.s;
            int l = line;
            native->fn = [raw, field = field, l](std::vector<Value>& args) -> Value {
                if (!args.empty())
                    throw RuntimeError(l, "bytes." + field + "() takes no arguments");
                if (field == "hex") return Value::Str(bytesToHex(raw));
                if (field == "base64") return Value::Str(bytesToBase64(raw));
                size_t badAt = 0;
                if (!validUtf8(raw, badAt))
                    throw RuntimeError(l, "to_text: these bytes are not valid UTF-8 text (bad byte at position " +
                                              std::to_string(badAt) + ") — keep them as bytes, or use hex()/base64() to show them");
                return Value::Str(raw);
            };
            return Value::Native(native);
        }
        if (optional) return Value::Nil();
        throw RuntimeError(line, "bytes has no field '" + field +
            "' — use len(data), data[i], data[a:b], data.to_text(), data.hex(), or data.base64()");
    }
    if (obj.kind == Value::Kind::Tensor) {
        const TensorData& t = *obj.tensor;
        if (field == "shape") {
            auto arr = gcMake<std::vector<Value>>(GcKind::Arr);
            for (long long d : t.shape) arr->push_back(Value::Num(static_cast<double>(d)));
            return Value::Arr(arr);
        }
        if (field == "ndim") return Value::Num(static_cast<double>(t.shape.size()));
        if (field == "size") return Value::Num(static_cast<double>(tensorNumel(t.shape)));
        if (field == "device") return Value::Str(t.device);
        if (optional) return Value::Nil();
        throw RuntimeError(line, "a tensor has no field '" + field +
                                     "' (fields: shape, ndim, size, device)");
    }
    if (optional) return Value::Nil();
    throw TypeMismatchError(line, "cannot access field on type " + typeName(obj));
}

Value FieldExpr::evalImpl(const EnvPtr& env, Interpreter& I) {
    return fieldGet(I, object->eval(env, I), field, optional, line);
}

Value SliceExpr::evalImpl(const EnvPtr& env, Interpreter& I) {
    Value obj = object->eval(env, I);
    long long stepVal = 1;
    if (step) {
        Value stv = step->eval(env, I);
        if (!isNumeric(stv)) throw RuntimeError(line, "slice step must be number");
        if (!numericWholeClamped(stv, stepVal))
            throw RuntimeError(line, "slice step must be a whole number — round it first with floor(...) or round(...)");
        if (stepVal == 0) throw RuntimeError(line, "slice step cannot be 0");
    }
    auto resolve = [&](ExprPtr& ep, long long def, long long n) -> long long {
        if (!ep) return def;
        Value v = ep->eval(env, I);
        if (!isNumeric(v)) throw RuntimeError(line, "slice index must be number");
        // Clamp instead of casting: [1,2,3][0:1e20] is the whole list,
        // not [] from an overflowing cast.
        long long i = 0;
        if (!numericWholeClamped(v, i))
            throw RuntimeError(line, "slice index must be a whole number — round it first with floor(...) or round(...)");
        if (i < 0) i += n;
        return i;
    };
    if (obj.kind == Value::Kind::Arr) {
        long long n = static_cast<long long>(obj.arr->size());
        long long s, e;
        if (stepVal > 0) {
            s = resolve(start, 0, n);
            e = resolve(end, n, n);
            if (s < 0) s = 0;
            if (e > n) e = n;
        } else {
            s = resolve(start, n - 1, n);
            e = resolve(end, -1, n);
            if (s >= n) s = n - 1;
        }
        auto out = gcMake<std::vector<Value>>(GcKind::Arr);
        if (stepVal > 0) {
            for (long long i = s; i < e; i += stepVal)
                if (i >= 0 && i < n) out->push_back((*obj.arr)[static_cast<size_t>(i)]);
        } else {
            for (long long i = s; i > e; i += stepVal)
                if (i >= 0 && i < n) out->push_back((*obj.arr)[static_cast<size_t>(i)]);
        }
        return Value::Arr(out);
    }
    if (obj.kind == Value::Kind::Str) {
        auto offsets = utf8Offsets(obj);
        long long n = static_cast<long long>(offsets.size()) - 1;
        long long s, e;
        if (stepVal > 0) {
            s = resolve(start, 0, n);
            e = resolve(end, n, n);
            if (s < 0) s = 0;
            if (e > n) e = n;
        } else {
            s = resolve(start, n - 1, n);
            e = resolve(end, -1, n);
            if (s >= n) s = n - 1;
        }
        std::string out;
        if (stepVal == 1 && s < e) {
            // Contiguous characters are one byte range in the source.
            size_t begin = offsets[static_cast<size_t>(s)];
            size_t finish = offsets[static_cast<size_t>(e)];
            out = obj.s.substr(begin, finish - begin);
        } else if (stepVal > 0) {
            for (long long i = s; i < e; i += stepVal)
                if (i >= 0 && i < n)
                    out.append(obj.s, offsets[static_cast<size_t>(i)],
                               offsets[static_cast<size_t>(i) + 1] -
                                   offsets[static_cast<size_t>(i)]);
        } else {
            for (long long i = s; i > e; i += stepVal)
                if (i >= 0 && i < n)
                    out.append(obj.s, offsets[static_cast<size_t>(i)],
                               offsets[static_cast<size_t>(i) + 1] -
                                   offsets[static_cast<size_t>(i)]);
        }
        return Value::Str(out);
    }
    if (obj.kind == Value::Kind::Bytes) {
        long long n = static_cast<long long>(obj.s.size());
        long long s, e;
        if (stepVal > 0) {
            s = resolve(start, 0, n);
            e = resolve(end, n, n);
            if (s < 0) s = 0;
            if (e > n) e = n;
        } else {
            s = resolve(start, n - 1, n);
            e = resolve(end, -1, n);
            if (s >= n) s = n - 1;
        }
        std::string out;
        if (stepVal > 0) {
            for (long long i = s; i < e; i += stepVal)
                if (i >= 0 && i < n) out += obj.s[static_cast<size_t>(i)];
        } else {
            for (long long i = s; i > e; i += stepVal)
                if (i >= 0 && i < n) out += obj.s[static_cast<size_t>(i)];
        }
        return Value::Bytes(out);
    }
    if (obj.kind == Value::Kind::Tensor) {
        const TensorData& t = *obj.tensor;
        if (t.shape.empty())
            throw RuntimeError(line, "a scalar tensor cannot be sliced");
        long long n = t.shape[0];
        long long s2, e2;
        if (stepVal > 0) {
            s2 = resolve(start, 0, n); e2 = resolve(end, n, n);
            if (s2 < 0) s2 = 0;
            if (e2 > n) e2 = n;
        } else {
            s2 = resolve(start, n - 1, n); e2 = resolve(end, -1, n);
            if (s2 >= n) s2 = n - 1;
        }
        long long block = tensorNumel(t.shape) / (n == 0 ? 1 : n);
        std::vector<double> out;
        long long rows = 0;
        auto takeRow = [&](long long i) {
            out.insert(out.end(), t.data.begin() + i * block,
                       t.data.begin() + (i + 1) * block);
            rows++;
        };
        if (stepVal > 0) { for (long long i = s2; i < e2; i += stepVal) if (i >= 0 && i < n) takeRow(i); }
        else { for (long long i = s2; i > e2; i += stepVal) if (i >= 0 && i < n) takeRow(i); }
        std::vector<long long> oshape = t.shape;
        oshape[0] = rows;
        return makeTensor(oshape, std::move(out), t.device);
    }
    throw RuntimeError(line, "slice expects array, string, bytes, or tensor");
}

Value IsExpr::evalImpl(const EnvPtr& env, Interpreter& I) {
    Value v = operand->eval(env, I);

    // Readable emptiness checks: x is empty / x is not empty
    if (this->typeName == "empty" || this->typeName == "not_empty") {
        bool emp = false;
        if (v.kind == Value::Kind::Nil) emp = true;
        else if (v.kind == Value::Kind::Str) emp = v.s.empty();
        else if (v.kind == Value::Kind::Bytes) emp = v.s.empty();
        else if (v.kind == Value::Kind::Arr) emp = v.arr->empty();
        else if (v.kind == Value::Kind::Tensor) emp = v.tensor->data.empty();
        else if (v.kind == Value::Kind::Map) {
            // ignore internal markers for sets/records
            size_t n = 0;
            for (const auto& kv : *v.map)
                if (!(kv.first.size() >= 2 && kv.first[0] == '_' && kv.first[1] == '_')) n++;
            emp = (n == 0);
        }
        else emp = false;
        if (this->typeName == "empty") return Value::Bool(emp);
        return Value::Bool(!emp);
    }

    // `any` accepts every value, matching `x: any := v` annotations.
    if (this->typeName == "any") return Value::Bool(true);

    // Dotted type through a module namespace: p is T.Point, x is T.Shape.
    // Resolve T in scope; if it is a namespace map holding that name,
    // test against what it actually is (record name / enum descriptor)
    // instead of silently answering false.
    {
        size_t dot = this->typeName.find('.');
        if (dot != std::string::npos) {
            std::string nsName = this->typeName.substr(0, dot);
            std::string member = this->typeName.substr(dot + 1);
            Value* ns = env->lookup(nsName);
            if (ns && ns->kind == Value::Kind::Map && ns->map->count(member)) {
                // S.P where S is the enum itself: variant check, not a
                // namespace member (unit variants are plain strings).
                auto eit = ns->map->find("__enum");
                if (eit != ns->map->end() && eit->second.kind == Value::Kind::Str &&
                    eit->second.s == nsName) {
                    if (v.kind == Value::Kind::Str) return Value::Bool(v.s == this->typeName);
                    if (v.kind == Value::Kind::Map) {
                        auto tit = v.map->find("__tag");
                        return Value::Bool(tit != v.map->end() &&
                                           tit->second.kind == Value::Kind::Str &&
                                           tit->second.s == this->typeName);
                    }
                    return Value::Bool(false);
                }
                const Value& desc = ns->map->at(member);
                if (desc.kind == Value::Kind::Str) {
                    // Record descriptor: the record's name.
                    if (v.kind == Value::Kind::Map) {
                        auto rit = v.map->find("__record");
                        return Value::Bool(rit != v.map->end() &&
                                           rit->second.kind == Value::Kind::Str &&
                                           rit->second.s == desc.s);
                    }
                    return Value::Bool(false);
                }
                if (desc.kind == Value::Kind::Map && desc.map->count("__enum")) {
                    std::string enumName = desc.map->at("__enum").s;
                    if (v.kind == Value::Kind::Map) {
                        auto tit = v.map->find("__tag");
                        if (tit != v.map->end() && tit->second.kind == Value::Kind::Str) {
                            std::string prefix = enumName + ".";
                            return Value::Bool(
                                tit->second.s.compare(0, prefix.size(), prefix) == 0);
                        }
                        return Value::Bool(false);
                    }
                    if (v.kind == Value::Kind::Str) {
                        std::string prefix = enumName + ".";
                        return Value::Bool(
                            v.s.compare(0, prefix.size(), prefix) == 0 &&
                            desc.map->count(v.s.substr(prefix.size())));
                    }
                    return Value::Bool(false);
                }
            }
        }
    }

    // `x is Trait`: true only for a record instance whose type has a
    // checked `impl Trait for Type` AND which actually carries the trait
    // methods (an instance built before the impl does not gain them).
    auto traitDecl = env->findTrait(this->typeName);
    if (traitDecl) {
        if (v.kind != Value::Kind::Map) return Value::Bool(false);
        auto rit = v.map->find("__record");
        if (rit == v.map->end() || rit->second.kind != Value::Kind::Str)
            return Value::Bool(false);
        std::string recordToken;
        {
            auto tok = v.map->find("__record_token");
            if (tok == v.map->end() || tok->second.kind != Value::Kind::Str ||
                !I.recordByToken.count(tok->second.s)) return Value::Bool(false);
            recordToken = tok->second.s;
        }
        auto implIt = I.traitImpls.find(traitDecl->id);
        if (implIt == I.traitImpls.end() || !implIt->second.count(recordToken))
            return Value::Bool(false);
        for (const auto& sig : traitDecl->methods) {
            auto mit = v.map->find(sig.name);
            if (mit == v.map->end() ||
                (mit->second.kind != Value::Kind::Func &&
                 mit->second.kind != Value::Kind::Native))
                return Value::Bool(false);
        }
        return Value::Bool(true);
    }

    // A record instance built before the record was redeclared belongs
    // to the old shape: `p is P` must be false for it, not true for both
    // shapes at once. (Instances with no id predate this check.)
    {
        // Scoped record lookup: the declaration visible HERE decides.
        // An instance of an outer/shadowed declaration with the same
        // name is not this type.
        auto rt = env->findRecord(this->typeName);
        if (rt) {
            if (v.kind != Value::Kind::Map) return Value::Bool(false);
            auto tok = v.map->find("__record_token");
            return Value::Bool(tok != v.map->end() &&
                               tok->second.kind == Value::Kind::Str &&
                               tok->second.s == rt->token);
        }
    }
    {
        // Forged enum payload %{"__tag": "Shape.Circle", ...} is a map,
        // not a Shape, unless it carries the declaration's token.
        std::string base = this->typeName.substr(0, this->typeName.find('.'));
        auto ed = env->findEnum(base);
        if (v.kind == Value::Kind::Map && v.map->count("__tag")) {
            auto tok = v.map->find("__enum_token");
            bool real = tok != v.map->end() && tok->second.kind == Value::Kind::Str &&
                        I.enumTokenSet.count(tok->second.s);
            if (!real) return Value::Bool(false);
            if (ed && tok->second.s != ed->token) return Value::Bool(false);
        }
    }
    std::string actual = ::typeName(v);
    if (actual == this->typeName) return Value::Bool(true);
    if (this->typeName == "array" && actual == "arr") return Value::Bool(true);
    if (this->typeName == "function" && actual == "fn") return Value::Bool(true);

    if (v.kind == Value::Kind::Map) {
        if (isSetMap(v) && this->typeName == "set")
            return Value::Bool(true);
        auto rit = v.map->find("__record");
        if (rit != v.map->end() && rit->second.kind == Value::Kind::Str) {
            if (rit->second.s == this->typeName) return Value::Bool(true);
        }
        // Enum with data: __tag "Shape.Circle" matches Shape or Shape.Circle
        auto tit = v.map->find("__tag");
        if (tit != v.map->end() && tit->second.kind == Value::Kind::Str) {
            const std::string& tag = tit->second.s;
            if (tag == this->typeName) return Value::Bool(true);
            std::string prefix = this->typeName + ".";
            if (tag.size() > prefix.size() && tag.compare(0, prefix.size(), prefix) == 0)
                return Value::Bool(true);
        }
        auto eit = v.map->find("__enum");
        if (eit != v.map->end() && eit->second.kind == Value::Kind::Str &&
            eit->second.s == this->typeName)
            return Value::Bool(true);
    }
    // Unit variant qualified: S.P is S.P (and S.P is S below).
    if (v.kind == Value::Kind::Str && v.s == this->typeName) {
        std::string base = this->typeName.substr(0, this->typeName.find('.'));
        Value* enumVal = env->lookup(base);
        if (enumVal && enumVal->kind == Value::Kind::Map &&
            enumVal->map->count("__enum") &&
            enumVal->map->count(this->typeName.substr(base.size() + 1)))
            return Value::Bool(true);
    }
    // Unit enum variant string: "Color.Red" matches Color — but only when
    // Color really is a declared enum, so any dotted string ("a.b" is a)
    // does not accidentally pass a type check.
    if (v.kind == Value::Kind::Str) {
        Value* enumVal = env->lookup(this->typeName);
        if (enumVal && enumVal->kind == Value::Kind::Map) {
            auto eit = enumVal->map->find("__enum");
            if (eit != enumVal->map->end() && eit->second.kind == Value::Kind::Str &&
                eit->second.s == this->typeName) {
                std::string prefix = this->typeName + ".";
                if (v.s.size() > prefix.size() && v.s.compare(0, prefix.size(), prefix) == 0 &&
                    enumVal->map->count(v.s.substr(prefix.size())))
                    return Value::Bool(true);
            }
        }
    }
    // A type name that is neither built in nor declared is almost always a
    // typo (1 is number / x is Ponit). It used to silently return false,
    // so the check never fired. A matching record/enum value above still
    // returns true even if its type was declared in another module.
    static const char* builtins[] = {"num", "str", "bool", "arr", "array", "map",
                                     "set", "range", "fn", "function", "nil", "any", "tensor",
                                     "bigint", "decimal", "flow", "bytes"};
    bool known = false;
    for (const char* b : builtins) if (this->typeName == b) known = true;
    if (!known && env->findRecord(this->typeName)) known = true;
    if (!known && env->findTrait(this->typeName)) known = true;
    if (!known && env->lookup(this->typeName)) known = true;
    if (!known) {
        std::string base = this->typeName.substr(0, this->typeName.find('.'));
        if (base != this->typeName && (env->findRecord(base) || env->lookup(base))) known = true;
    }
    if (!known)
        throw RuntimeError(line, "unknown type '" + this->typeName + "' in 'is' check — built-in types are " +
                                     "num, bigint, decimal, str, bytes, bool, arr, map, set, range, fn, nil, tensor, flow (or a record/enum you declared); " +
                                     "check the spelling");
    return Value::Bool(false);
}

// ---------------------------------------------------------------------------
// Interpolation format specs: ${total:.2f} ${share:.1%} ${n:,}
// ${name:<12} ${id:hex}
//
// Grammar: [fill][align][width][,][.precision][type]
//   align  < left, > right, ^ centre   (default: numbers right, text left)
//   width  minimum width in characters; a leading 0 zero-pads numbers
//   ,      thousands grouping for numbers
//   .N     fixed/percent decimal places, or text truncation length
//   type   f fixed, % percent (x100 + %), hex/HEX/bin/oct whole numbers
// Exact kinds stay exact: decimal/bigint formatting never detours
// through double, and decimal rounding is half-even like decimal_round.
// ---------------------------------------------------------------------------
struct FormatSpec {
    char align = 0;        // 0, '<', '>', '^'
    std::string fill = " ";
    bool hasFill = false;
    long long width = 0;
    bool zeroPad = false;
    bool group = false;
    long long precision = -1;
    std::string type;      // "", "f", "%", "hex", "HEX", "bin", "oct"
};

static bool parseFormatSpec(const std::string& spec, FormatSpec& out, std::string& err) {
    size_t i = 0;
    auto isAlign = [](char c) { return c == '<' || c == '>' || c == '^'; };
    // Optional fill: one character (UTF-8 aware) directly before align.
    if (spec.size() >= 2 && isAlign(spec[1]) && !std::isdigit((unsigned char)spec[0]) &&
        spec[0] != '.' && spec[0] != ',') {
        out.fill = spec.substr(0, 1);
        out.hasFill = true;
        i = 1;
    } else if (spec.size() >= 3) {
        // Multi-byte fill character, e.g. "·<12".
        auto chars = utf8Chars(spec);
        if (chars.size() >= 2 && chars[1].size() == 1 && isAlign(chars[1][0]) &&
            chars[0].size() > 1) {
            out.fill = chars[0];
            out.hasFill = true;
            i = chars[0].size();
        }
    }
    if (i < spec.size() && isAlign(spec[i])) out.align = spec[i++];
    size_t widthStart = i;
    long long width = 0;
    while (i < spec.size() && std::isdigit((unsigned char)spec[i])) {
        width = width * 10 + (spec[i] - '0');
        if (width > 100000) { err = "width is too large (over 100000)"; return false; }
        i++;
    }
    if (i > widthStart) {
        out.width = width;
        // A leading zero with more digits after it zero-pads: 06, 012.
        if (spec[widthStart] == '0' && i - widthStart > 1) out.zeroPad = true;
    }
    if (i < spec.size() && spec[i] == ',') { out.group = true; i++; }
    if (i < spec.size() && spec[i] == '.') {
        i++;
        if (i >= spec.size() || !std::isdigit((unsigned char)spec[i])) {
            err = "'.' needs a number of decimal places after it, e.g. .2f";
            return false;
        }
        long long prec = 0;
        while (i < spec.size() && std::isdigit((unsigned char)spec[i])) {
            prec = prec * 10 + (spec[i] - '0');
            if (prec > 10000) { err = "precision is too large (over 10000)"; return false; }
            i++;
        }
        out.precision = prec;
    }
    std::string rest = spec.substr(i);
    if (rest.empty() || rest == "f" || rest == "%" || rest == "hex" ||
        rest == "HEX" || rest == "bin" || rest == "oct") {
        out.type = rest;
    } else {
        err = "unknown format type '" + rest + "'";
        return false;
    }
    if (out.zeroPad && out.align) {
        err = "zero-padding (06) cannot combine with < > ^ alignment";
        return false;
    }
    if ((out.type == "hex" || out.type == "HEX" || out.type == "bin" ||
         out.type == "oct") && out.precision >= 0) {
        err = "decimal places (.2) do not apply to " + out.type;
        return false;
    }
    if ((out.type == "hex" || out.type == "HEX" || out.type == "bin" ||
         out.type == "oct") && out.group) {
        err = "thousands grouping (,) does not apply to " + out.type;
        return false;
    }
    if (spec.empty()) { err = "the format spec is empty"; return false; }
    return true;
}

bool validFormatSpec(const std::string& spec, std::string& err) {
    FormatSpec fs;
    return parseFormatSpec(spec, fs, err);
}

// Insert thousands separators into the integer part of a decimal text
// ("-1234567.89" -> "-1,234,567.89"); exponent text is left alone.
static std::string groupThousands(const std::string& text) {
    size_t start = (!text.empty() && text[0] == '-') ? 1 : 0;
    size_t dot = text.find('.', start);
    size_t intEnd = dot == std::string::npos ? text.size() : dot;
    if (text.find_first_of("eE", start) != std::string::npos) return text;
    if (intEnd - start <= 3) return text;
    std::string out = text.substr(0, start);
    size_t first = (intEnd - start) % 3;
    if (first == 0) first = 3;
    out += text.substr(start, first);
    for (size_t i = start + first; i < intEnd; i += 3) {
        out += ',';
        out += text.substr(i, 3);
    }
    out += text.substr(intEnd);
    return out;
}

// Whole-number value as an exact BigInt, or false when fractional /
// non-finite / not a number at all.
static bool wholeBigInt(const Value& v, BigInt& out) {
    if (v.kind == Value::Kind::Big) { out = *v.big; return true; }
    if (v.kind == Value::Kind::Dec) {
        DecVal d = decOf(v);
        DecVal whole = decToWhole(d, "round");
        if (decCmp(d, whole) != 0) return false;
        out = whole.coeff;
        return true;
    }
    if (v.kind == Value::Kind::Num) {
        bool ok = false;
        out = bigFromDouble(v.n, ok);
        return ok;
    }
    return false;
}

static std::string bigInBase(const BigInt& v, int base, bool upper) {
    if (v.sign == 0) return "0";
    BigInt mag = v; mag.sign = 1;
    BigInt divisor; divisor.sign = 1; divisor.mag = {(uint32_t)base};
    std::string digits;
    const char* table = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    while (mag.sign != 0) {
        BigInt q, r;
        bigDivModMag(mag, divisor, q, r);
        digits += table[r.mag.empty() ? 0 : r.mag[0]];
        mag = q;
    }
    if (v.sign < 0) digits += '-';
    std::reverse(digits.begin(), digits.end());
    return digits;
}

std::string formatWithSpec(const Value& v, const std::string& specText, int line) {
    FormatSpec fs;
    std::string err;
    if (!parseFormatSpec(specText, fs, err))
        throw RuntimeError(line, "bad format spec ':" + specText + "' — " + err +
            ". Examples: ${total:.2f} ${share:.1%} ${n:,} ${name:<12} ${id:hex}");
    bool numeric = isNumeric(v);
    std::string base;
    auto needNumber = [&]() {
        if (!numeric)
            throw RuntimeError(line, "format spec ':" + specText + "' needs a number, got " +
                typeName(v) + " — use :<12 style alignment for text");
    };
    if (fs.type == "f" || fs.type == "%" || (fs.type.empty() && fs.precision >= 0 && numeric)) {
        needNumber();
        long long prec = fs.precision >= 0 ? fs.precision : 6;
        if (v.kind == Value::Kind::Num) {
            double x = v.n * (fs.type == "%" ? 100.0 : 1.0);
            if (std::isnan(x)) base = "nan";
            else if (std::isinf(x)) base = x > 0 ? "inf" : "-inf";
            else {
                std::vector<char> buf((size_t)prec + 512);
                std::snprintf(buf.data(), buf.size(), "%.*f", (int)prec, x);
                base = buf.data();
            }
        } else {
            // Exact path: decimal/bigint never detour through double.
            DecVal d;
            toDecimal(v, d);
            bool negative = d.coeff.sign < 0;
            if (fs.type == "%") {
                BigInt hundred; hundred.sign = 1; hundred.mag = {100};
                d.coeff = bigMul(d.coeff, hundred);
            }
            base = decToString(decRound(d, (int)prec));
            // Keep the sign of a value that rounds to zero, like the
            // plain-number path: -0.001d with .2f is "-0.00".
            if (negative && (base.empty() || base[0] != '-')) base = "-" + base;
        }
        if (fs.group) base = groupThousands(base);
        if (fs.type == "%") base += '%';
    } else if (fs.type == "hex" || fs.type == "HEX" || fs.type == "bin" || fs.type == "oct") {
        needNumber();
        BigInt whole;
        if (!wholeBigInt(v, whole))
            throw RuntimeError(line, "format spec ':" + specText + "' needs a whole number, got " +
                v.toString(false) + " — round it first with floor(...) or round(...)");
        int baseN = fs.type == "bin" ? 2 : fs.type == "oct" ? 8 : 16;
        base = bigInBase(whole, baseN, fs.type == "HEX");
    } else if (fs.group) {
        needNumber();
        if (v.kind == Value::Kind::Num && !std::isfinite(v.n)) {
            base = numToString(v.n);
        } else {
            // Group the exact decimal text: a plain number groups by
            // its printed form, expanded (1e15 -> 1,000,000,000,000,000).
            DecVal d;
            toDecimal(v, d);
            base = groupThousands(decToString(d));
        }
    } else if (fs.precision >= 0) {
        // Text precision truncates by character, not byte.
        if (v.kind != Value::Kind::Str)
            throw RuntimeError(line, "format spec ':" + specText +
                "' with decimal places needs a number or text, got " + typeName(v));
        auto chars = utf8Chars(v.s);
        if ((long long)chars.size() > fs.precision) chars.resize((size_t)fs.precision);
        for (const auto& c : chars) base += c;
    } else {
        base = v.toString(false);
    }
    // Width / alignment, counted in characters.
    long long len = (long long)utf8Chars(base).size();
    if (fs.width <= len) return base;
    long long pad = fs.width - len;
    if (fs.zeroPad && numeric) {
        // Zeros go after the sign: -0042, not 000-42.
        size_t signLen = (!base.empty() && base[0] == '-') ? 1 : 0;
        return base.substr(0, signLen) + std::string((size_t)pad, '0') +
               base.substr(signLen);
    }
    char align = fs.align ? fs.align : (numeric ? '>' : '<');
    std::string fillText;
    for (long long i = 0; i < pad; i++) fillText += fs.fill;
    if (align == '<') return base + fillText;
    if (align == '>') return fillText + base;
    long long left = pad / 2;
    std::string leftText, rightText;
    for (long long i = 0; i < left; i++) leftText += fs.fill;
    for (long long i = left; i < pad; i++) rightText += fs.fill;
    return leftText + base + rightText;
}

Value StringInterpExpr::evalImpl(const EnvPtr& env, Interpreter& I) {
    std::string out;
    for (const auto& p : parts) {
        if (p.isLiteral) out += p.text;
        else if (!p.spec.empty()) out += formatWithSpec(p.expr->eval(env, I), p.spec, line);
        else out += p.expr->eval(env, I).toString(false);
    }
    return Value::Str(out);
}

Value DestructureGetExpr::evalImpl(const EnvPtr& env, Interpreter& I) {
    I.tailArmed = false;
    Value obj = object->eval(env, I);
    if (isMap) {
        if (obj.kind != Value::Kind::Map)
            throw RuntimeError(line, "map destructuring needs a map, got " + typeName(obj) +
                " — example: %{name: n := \"anon\"} := user;");
        syncModuleMap(obj, I);
        if (isSetMap(obj))
            throw RuntimeError(line, "a set cannot be destructured by key — sets have no keys; "
                                     "use repeat x in s, or sorted(Set.to_list(s)) from std/set.vel first");
        auto it = obj.map->find(key);
        // Present (even present-nil) wins; only an absent key — or a
        // record/enum internal or method slot — fires the default.
        if (it != obj.map->end() && !isInternalKey(key) &&
            !(isShapedMap(obj) && (it->second.kind == Value::Kind::Func ||
                                   it->second.kind == Value::Kind::Native)))
            return it->second;
        return fallback->eval(env, I);
    }
    if (obj.kind == Value::Kind::Arr) {
        if (index < (long long)obj.arr->size()) return (*obj.arr)[(size_t)index];
        return fallback->eval(env, I);
    }
    if (obj.kind == Value::Kind::Str) {
        auto chars = utf8Chars(obj.s);
        if (index < (long long)chars.size()) return Value::Str(chars[(size_t)index]);
        return fallback->eval(env, I);
    }
    if (obj.kind == Value::Kind::Bytes) {
        if (index < (long long)obj.s.size())
            return Value::Num(static_cast<unsigned char>(obj.s[(size_t)index]));
        return fallback->eval(env, I);
    }
    if (obj.kind == Value::Kind::Tensor) {
        if (!obj.tensor->shape.empty() && index < obj.tensor->shape[0])
            return indexGet(obj, Value::Num((double)index), line);
        if (!obj.tensor->shape.empty()) return fallback->eval(env, I);
        return indexGet(obj, Value::Num((double)index), line); // scalar: honest error
    }
    if (obj.kind == Value::Kind::Map) {
        // Same honest errors as plain positional destructuring.
        return indexGet(obj, Value::Num((double)index), line);
    }
    throw TypeMismatchError(line, "cannot destructure value of type " + typeName(obj) +
        " by position — example: [a, b := 0] := [1];");
}

Value PeekExpr::evalImpl(const EnvPtr& env, Interpreter& I) {
    I.tailArmed = false;
    Value* peekVal = env->lookup("peek");
    bool builtin = peekVal && peekVal->kind == Value::Kind::Native &&
                   peekVal->native->displayName == "peek";
    if (!builtin) {
        // A user peek shadows the built-in: call it exactly as written
        // (pipe form passes the piped value first, like any pipe).
        if (!peekVal)
            throw RuntimeError(line, "undefined variable 'peek'");
        Value callee = *peekVal;
        std::vector<Value> vals;
        if (pipeValue) vals.push_back(pipeValue->eval(env, I));
        for (const auto& a : args) {
            if (a.spread) {
                Value v = a.expr->eval(env, I);
                if (v.kind != Value::Kind::Arr)
                    throw RuntimeError(line, "spread in a call expects an array, e.g. f(...xs) — got " +
                                                 typeName(v));
                for (const auto& e : *v.arr) vals.push_back(e);
            } else {
                vals.push_back(a.expr->eval(env, I));
            }
        }
        return I.call(callee, vals, line);
    }
    for (const auto& a : args) {
        if (!a.name.empty())
            throw RuntimeError(line, "unknown argument name '" + a.name +
                "' — peek takes positional arguments, e.g. peek(total) or peek(total, \"sum\")");
        if (a.spread)
            throw RuntimeError(line, "peek does not take a spread — example: peek(total);");
    }
    // Direct: peek(value[, label]). Pipe: value |> peek[(label)].
    size_t want = pipeValue ? 1 : 2;
    if (args.size() > want || (!pipeValue && args.empty()))
        throw RuntimeError(line, "peek expects peek(value) or peek(value, \"label\") — "
                                 "in a pipe: value |> peek or value |> peek(\"label\")");
    Value value = pipeValue ? pipeValue->eval(env, I) : args[0].expr->eval(env, I);
    std::string label;
    const ExprPtr* labelExpr = nullptr;
    if (pipeValue && args.size() == 1) labelExpr = &args[0].expr;
    if (!pipeValue && args.size() == 2) labelExpr = &args[1].expr;
    if (labelExpr) {
        Value lv = (*labelExpr)->eval(env, I);
        if (lv.kind != Value::Kind::Str)
            throw RuntimeError(line, "peek label must be text, got " + typeName(lv) +
                " — example: peek(total, \"sum\")");
        label = lv.s;
    }
    std::string file = I.mainFile;
    if (!I.fileStack.empty()) file = I.fileStack.back();
    if (!I.funcFiles.empty() && !I.funcFiles.back()->empty()) file = *I.funcFiles.back();
    std::cerr << file << ":" << line << ": ";
    if (!label.empty()) std::cerr << label << ": ";
    std::cerr << text << " = " << value.toString(true) << "\n";
    return value;
}

Value RangeExpr::evalImpl(const EnvPtr& env, Interpreter& I) {
    Value s = start->eval(env, I);
    Value e = end->eval(env, I);
    if (!isNumeric(s) || !isNumeric(e))
        throw RuntimeError(line, "range bounds must be numbers");
    double st = 1.0;
    if (step) {
        Value sv = step->eval(env, I);
        if (!isNumeric(sv)) throw RuntimeError(line, "range step must be a number");
        st = numericToDouble(sv);
    }
    if (st == 0.0) throw RuntimeError(line, "range step cannot be 0");
    double sd = numericToDouble(s), ed = numericToDouble(e);
    if (!std::isfinite(sd) || !std::isfinite(ed) || !std::isfinite(st)) throw RuntimeError(line, "range bounds must be finite");
    return Value::Range(sd, ed, inclusive, st);
}

Value PipeExpr::evalImpl(const EnvPtr& env, Interpreter& I) {
    bool tail = I.tailArmed; I.tailArmed = false;
    Value leftVal = left->eval(env, I);
    // If right is a call, prepend leftVal to its arguments
    if (auto call = dynamic_cast<CallExpr*>(right.get())) {
        Value callee; std::vector<Value> args;
        call->prepare(env, I, callee, args, &leftVal);
        if (tail && callee.kind == Value::Kind::Func) {
            I.tailPending = true;
            I.tailCallee = callee;
            I.tailArgs = std::move(args);
            I.tailLine = line;
            return Value::Nil();
        }
        return I.call(callee, args, line);
    }
    // Otherwise treat right as a function and call it with leftVal
    Value fn = right->eval(env, I);
    std::vector<Value> args{leftVal};
    if (tail && fn.kind == Value::Kind::Func) {
        I.tailPending = true;
        I.tailCallee = fn;
        I.tailArgs = std::move(args);
        I.tailLine = line;
        return Value::Nil();
    }
    return I.call(fn, args, line);
}

// ---- Match exhaustiveness / pattern shape helpers -------------------------
static void patternBindNames(const Pattern& p, std::vector<std::string>& out) {
    if (p.kind == Pattern::PKind::Binding) {
        if (std::find(out.begin(), out.end(), p.bind) == out.end()) out.push_back(p.bind);
    }
    if (!p.rest.empty() && p.rest != "_" &&
        std::find(out.begin(), out.end(), p.rest) == out.end()) out.push_back(p.rest);
    for (const auto& e : p.elems) patternBindNames(e, out);
    for (const auto& e : p.mapEntries) patternBindNames(e.second, out);
}
bool patternIsCatchAll(const Pattern& p) {
    if (p.kind == Pattern::PKind::Wildcard || p.kind == Pattern::PKind::Binding) return true;
    if (p.kind == Pattern::PKind::Or)
        for (const auto& e : p.elems) if (patternIsCatchAll(e)) return true;
    return false;
}
bool patternCoversVariant(const Pattern& p, const std::string& tag, size_t arity) {
    if (p.kind == Pattern::PKind::Or) {
        for (const auto& e : p.elems) if (patternCoversVariant(e, tag, arity)) return true;
        return false;
    }
    if (p.kind == Pattern::PKind::Literal)
        return p.literal.kind == Value::Kind::Str && p.literal.s == tag;
    if (p.kind == Pattern::PKind::EnumData && p.enumTag == tag) {
        if (p.elems.size() != arity) return false;
        for (const auto& e : p.elems) if (!patternIsCatchAll(e)) return false;
        return true;
    }
    return false;
}
static bool patternCoversBool(const Pattern& p, bool want) {
    if (p.kind == Pattern::PKind::Or) {
        for (const auto& e : p.elems) if (patternCoversBool(e, want)) return true;
        return false;
    }
    return p.kind == Pattern::PKind::Literal &&
           p.literal.kind == Value::Kind::Bool && p.literal.b == want;
}
static void patternEnumRefs(const Pattern& p, std::vector<std::string>& out) {
    if (p.kind == Pattern::PKind::Or) {
        for (const auto& e : p.elems) patternEnumRefs(e, out);
        return;
    }
    // Only unquoted enum patterns name an enum; a quoted "E.A"
    // string pattern is a string, even if an enum E exists.
    std::string tag = p.enumTag;
    if (tag.empty()) return;
    size_t dot = tag.find('.');
    if (dot == std::string::npos) return;
    std::string name = tag.substr(0, dot);
    if (std::find(out.begin(), out.end(), name) == out.end()) out.push_back(name);
}
static bool patternHasBool(const Pattern& p) {
    if (p.kind == Pattern::PKind::Or) {
        for (const auto& e : p.elems) if (patternHasBool(e)) return true;
        return false;
    }
    return p.kind == Pattern::PKind::Literal && p.literal.kind == Value::Kind::Bool;
}
std::string describePattern(const Pattern& p) {
    switch (p.kind) {
        case Pattern::PKind::Wildcard: return "_";
        case Pattern::PKind::Binding: return p.bind;
        case Pattern::PKind::Literal:
            return p.literal.kind == Value::Kind::Str &&
                   p.literal.s.find('.') != std::string::npos
                       ? p.literal.s : p.literal.toString(true);
        case Pattern::PKind::EnumData: {
            std::string out = p.enumTag + "(";
            for (size_t i = 0; i < p.elems.size(); i++) {
                if (i) out += ", ";
                out += describePattern(p.elems[i]);
            }
            return out + ")";
        }
        case Pattern::PKind::Or: {
            std::string out;
            for (size_t i = 0; i < p.elems.size(); i++) {
                if (i) out += " | ";
                out += describePattern(p.elems[i]);
            }
            return out;
        }
        case Pattern::PKind::Range: {
            auto num = [](double x) {
                if (x == std::floor(x) && std::abs(x) < 1e15)
                    return std::to_string((long long)x);
                return std::to_string(x);
            };
            return num(p.rangeLo) + (p.rangeInclusive ? " through " : " to ") + num(p.rangeHi);
        }
        case Pattern::PKind::Array: {
            std::string out = "[";
            for (size_t i = 0; i < p.elems.size(); i++) {
                if (i) out += ", ";
                out += describePattern(p.elems[i]);
            }
            if (!p.rest.empty()) out += (p.elems.empty() ? "..." : ", ...") + p.rest;
            return out + "]";
        }
        case Pattern::PKind::Map: {
            std::string out = "%{";
            for (size_t i = 0; i < p.mapEntries.size(); i++) {
                if (i) out += ", ";
                out += p.mapEntries[i].first + ": " + describePattern(p.mapEntries[i].second);
            }
            return out + "}";
        }
    }
    return "_";
}
// Empty string = exhaustive (or not an enum/bool match we can judge).
// A guarded arm never counts toward coverage: its guard may fail.
std::string matchExhaustivenessError(const std::vector<MatchArm>& arms,
                                            const EnvPtr& env, const Value* subject,
                                            bool condStyle) {
    if (condStyle) return "";
    for (const auto& arm : arms)
        if (!arm.guard && patternIsCatchAll(arm.pat)) return "";
    std::vector<std::string> enums;
    for (const auto& arm : arms) patternEnumRefs(arm.pat, enums);
    // Keep only names that really are enums here (a plain string literal
    // like "a.b" is not an enum pattern), plus the subject's own enum.
    std::vector<std::string> realEnums;
    for (const auto& name : enums) {
        auto ed = env ? env->findEnum(name) : nullptr;
        if (!ed) continue;
        // At least one referenced variant must exist in that enum.
        bool anyVariant = false;
        for (const auto& arm : arms)
            for (const auto& vname : ed->variantOrder)
                if (patternCoversVariant(arm.pat, name + "." + vname, ed->variants[vname].size()))
                    anyVariant = true;
        // EnumData refs count even with a narrowed payload pattern.
        if (!anyVariant) {
            std::function<void(const Pattern&)> scan = [&](const Pattern& p) {
                if (p.kind == Pattern::PKind::EnumData &&
                    p.enumTag.rfind(name + ".", 0) == 0) anyVariant = true;
                if (p.kind == Pattern::PKind::Or)
                    for (const auto& e : p.elems) scan(e);
            };
            for (const auto& arm : arms) scan(arm.pat);
        }
        if (anyVariant) realEnums.push_back(name);
    }
    if (subject && env) {
        std::string tag;
        if (subject->kind == Value::Kind::Str) tag = subject->s;
        else if (subject->kind == Value::Kind::Map) {
            auto tit = subject->map->find("__tag");
            if (tit != subject->map->end() && tit->second.kind == Value::Kind::Str) tag = tit->second.s;
        }
        size_t dot = tag.find('.');
        if (dot != std::string::npos) {
            std::string name = tag.substr(0, dot);
            auto ed = env->findEnum(name);
            if (ed && ed->variants.count(tag.substr(dot + 1))) {
                bool real = subject->kind == Value::Kind::Str;
                if (!real) {
                    auto tok = subject->map->find("__enum_token");
                    real = tok != subject->map->end() && tok->second.kind == Value::Kind::Str &&
                           tok->second.s == ed->token;
                }
                if (real && std::find(realEnums.begin(), realEnums.end(), name) == realEnums.end())
                    realEnums.insert(realEnums.begin(), name);
            }
        }
    }
    for (const auto& name : realEnums) {
        auto ed = env->findEnum(name);
        if (!ed || ed->variantOrder.empty()) continue;
        std::string missing;
        for (const auto& vname : ed->variantOrder) {
            bool covered = false;
            for (const auto& arm : arms)
                if (!arm.guard && patternCoversVariant(arm.pat, name + "." + vname,
                                                       ed->variants[vname].size()))
                    covered = true;
            if (!covered) {
                if (!missing.empty()) missing += ", ";
                missing += name + "." + vname;
            }
        }
        if (!missing.empty())
            return "non-exhaustive match on " + name + " — missing " + missing +
                   "; add an arm for each missing variant or a final _ => ... arm";
    }
    bool boolMatch = subject && subject->kind == Value::Kind::Bool;
    if (!boolMatch) for (const auto& arm : arms) if (patternHasBool(arm.pat)) boolMatch = true;
    if (boolMatch) {
        std::string missing;
        for (bool want : {true, false}) {
            bool covered = false;
            for (const auto& arm : arms)
                if (!arm.guard && patternCoversBool(arm.pat, want)) covered = true;
            if (!covered) {
                if (!missing.empty()) missing += ", ";
                missing += want ? "true" : "false";
            }
        }
        if (!missing.empty())
            return "non-exhaustive match on bool — missing " + missing +
                   "; add an arm for the missing value or a final _ => ... arm";
    }
    return "";
}

bool Pattern::match(const Value& v, const EnvPtr& binds) const {
    switch (kind) {
        case PKind::Wildcard:
            return true;
        case PKind::Binding: {
            // A name used twice in one pattern must match the same value
            // both times ([a, a] matches [1, 1], not [1, 2]) instead of
            // the second binding silently hiding the first.
            auto existing = binds->vars.find(bind);
            if (existing != binds->vars.end())
                return valuesEqual(existing->second, v);
            binds->define(bind, v, true);
            return true;
        }
        case PKind::Literal:
            return valuesEqual(v, literal);
        case PKind::Or: {
            // Each alternative starts from the same bindings: a failed
            // alternative must not leave half-bound names behind.
            auto savedVars = binds->vars;
            auto savedConsts = binds->consts.names;
            for (const auto& alt : elems) {
                binds->vars = savedVars;
                binds->consts.names = savedConsts;
                if (alt.match(v, binds)) return true;
            }
            binds->vars = savedVars;
            binds->consts.names = savedConsts;
            return false;
        }
        case PKind::Range: {
            if (!isNumeric(v)) return false;
            double x = numericToDouble(v);
            return x >= rangeLo && (rangeInclusive ? x <= rangeHi : x < rangeHi);
        }
        case PKind::Array: {
            if (v.kind != Value::Kind::Arr) return false;
            const auto& arr = *v.arr;
            if (!rest.empty()) {
                if (arr.size() < elems.size()) return false;
                for (size_t i = 0; i < elems.size(); i++) {
                    if (!elems[i].match(arr[i], binds)) return false;
                }
                auto restArr = gcMake<std::vector<Value>>(GcKind::Arr);
                for (size_t i = elems.size(); i < arr.size(); i++) restArr->push_back(arr[i]);
                if (binds->vars.count(rest) &&
                    !valuesEqual(binds->vars.at(rest), Value::Arr(restArr)))
                    return false;
                binds->define(rest, Value::Arr(restArr), true);
                return true;
            }
            if (arr.size() != elems.size()) return false;
            for (size_t i = 0; i < elems.size(); i++) {
                if (!elems[i].match(arr[i], binds)) return false;
            }
            return true;
        }
        case PKind::Map: {
            if (v.kind != Value::Kind::Map) return false;
            for (const auto& e : mapEntries) {
                // A missing key does not match — binding it to nil hid
                // misspelled keys. Use _ or a guard for "maybe present".
                auto it = v.map->find(e.first);
                if (it == v.map->end()) return false;
                if (!e.second.match(it->second, binds)) return false;
            }
            return true;
        }
        case PKind::EnumData: {
            // Value is map with __tag == enumTag and numbered/named fields
            if (v.kind != Value::Kind::Map) return false;
            auto it = v.map->find("__tag");
            if (it == v.map->end() || it->second.kind != Value::Kind::Str) return false;
            if (it->second.s != enumTag) return false;
            // Bind payload fields by order: elems[i] matches map field names stored in order under __fields array
            // or positional keys "0","1",...
            // Payload count must match exactly: S.Circle(r, q) must not
            // match a Circle that carries only one value (q was nil).
            size_t payload = 0;
            while (v.map->count(std::to_string(payload))) payload++;
            if (payload != elems.size()) return false;
            for (size_t i = 0; i < elems.size(); i++) {
                if (!elems[i].match(v.map->at(std::to_string(i)), binds)) return false;
            }
            return true;
        }
    }
    return false;
}

// Validate enum patterns before matching: S.Z(w, h) with a typo'd
// variant, Nope.R(...) with an unknown enum, or S.R(w) with the wrong
// payload count used to silently never match, so a typo quietly routed
// to the catch-all arm. Construction already errors on these; patterns
// now do too.
static void validatePattern(const Pattern& p, Interpreter& I, const EnvPtr& env) {
    if (p.kind == Pattern::PKind::Or) {
        // Every alternative must bind the same names, or the arm body
        // could read a name that only some alternatives bound.
        std::vector<std::string> first;
        if (!p.elems.empty()) patternBindNames(p.elems[0], first);
        std::sort(first.begin(), first.end());
        for (size_t i = 1; i < p.elems.size(); i++) {
            std::vector<std::string> names;
            patternBindNames(p.elems[i], names);
            std::sort(names.begin(), names.end());
            if (names != first)
                throw RuntimeError(p.line,
                    "or-pattern alternatives must bind the same names — "
                    "one side binds different names than the other; "
                    "bind the same names in every alternative or use _");
        }
    }
    if (!p.enumTag.empty()) {
        // EnumData (Shape.Circle(r)) and unit variants (Color.Red,
        // a Literal carrying enumTag) alike. A quoted "Color.Red"
        // string pattern has no enumTag and is just a string.
        size_t dot = p.enumTag.find('.');
        std::string enumName = p.enumTag.substr(0, dot);
        std::string variant = dot == std::string::npos ? "" : p.enumTag.substr(dot + 1);
        auto ed = env->findEnum(enumName);
        if (!ed)
            throw RuntimeError(p.line, "unknown enum '" + enumName +
                               "' in match pattern '" + p.enumTag +
                               "' — declare the enum first and check the spelling");
        auto vit = ed->variants.find(variant);
        if (vit == ed->variants.end()) {
            std::string known;
            for (const auto& kv : ed->variants) {
                if (!known.empty()) known += ", ";
                known += kv.first;
            }
            throw RuntimeError(p.line, "enum '" + enumName + "' has no variant '" +
                               variant + "' in match pattern (variants: " + known + ")");
        }
        // Wrong payload count is NOT an error: it simply does not match
        // (pinned by the audit suite, so a later arm with the right
        // count can still win). Only unknown enum/variant names error,
        // because those are always typos.
    }
    for (const auto& e : p.elems) validatePattern(e, I, env);
    for (const auto& e : p.mapEntries) validatePattern(e.second, I, env);
}

Value MatchExpr::evalImpl(const EnvPtr& env, Interpreter& I) {
    bool tail = I.tailArmed; I.tailArmed = false;
    for (const auto& arm : arms) validatePattern(arm.pat, I, env);
    Value subj = subject->eval(env, I);
    {
        std::string missing = matchExhaustivenessError(arms, env, &subj, condStyle);
        if (!missing.empty()) throw RuntimeError(line, missing);
    }
    for (const auto& arm : arms) {
        if (arm.pat.kind == Pattern::PKind::EnumData && subj.kind == Value::Kind::Map) {
            std::string base = arm.pat.enumTag.substr(0, arm.pat.enumTag.find('.'));
            auto ed = env->findEnum(base);
            if (ed) {
                auto tok = subj.map->find("__enum_token");
                if (tok == subj.map->end() || tok->second.kind != Value::Kind::Str ||
                    tok->second.s != ed->token) continue; // forged/other enum payload
            }
        }
        EnvPtr binds = makeEnv(env);
        if (!arm.pat.match(subj, binds)) continue;
        if (arm.guard) {
            try {
                g_guardDirect++;
                bool ok;
                try { ok = truthy(arm.guard->eval(binds, I)); }
                catch (...) { g_guardDirect--; throw; }
                g_guardDirect--;
                if (!ok) continue;
            } catch (const TypeMismatchError& e) {
                // A guard whose own expression cannot compare its value
                // (n < 0 when n is a list) means "arm does not match".
                // A mismatch raised inside a function the guard calls,
                // and every other error, surfaces (LANG-02).
                if (!e.direct) throw;
                continue;
            }
        }
        if (arm.blockBody) return arm.blockBody->exec(binds, I);
        if (arm.body) {
            I.tailArmed = tail;
            Value r = arm.body->eval(binds, I);
            I.tailArmed = false;
            return r;
        }
        return Value::Nil();
    }
    throw RuntimeError(line, "no matching arm in match — add a final _ => ... arm to cover remaining cases");
}

Value ArrayExpr::evalImpl(const EnvPtr& env, Interpreter& I) {
    I.tailArmed = false;
    auto v = gcMake<std::vector<Value>>(GcKind::Arr);
    for (const auto& e : elems) {
        Value val = e.expr->eval(env, I);
        if (e.spread) {
            if (val.kind == Value::Kind::Arr) {
                for (const auto& x : *val.arr) v->push_back(x);
            } else if (val.kind == Value::Kind::Bytes) {
                for (unsigned char c : val.s) v->push_back(Value::Num(c));
            } else if (val.kind == Value::Kind::Range) {
                // [...(0 to 10 by 2)] must step by 2 like repeat does;
                // it used to ignore the step and yield every number.
                double step = val.rangeStep == 0 ? 1.0 : val.rangeStep;
                double count = rangeCount(val.rangeStart, val.rangeEnd,
                                          step, val.rangeIncl);
                if (count > 10000000)
                    throw RuntimeError(line, "range spread would build " +
                        std::to_string(static_cast<long long>(count)) +
                        " values — too many to hold in memory; repeat over the range instead of spreading it");
                for (double k = 0; k < count; k += 1)
                    v->push_back(Value::Num(val.rangeStart + k * step));
            } else if (val.kind == Value::Kind::Map && isSetMap(val)) {
                // [...s] spreads members, exactly like repeat x in s
                // (copies, so mutating the list cannot rewrite s).
                for (const auto& kv : *val.map) {
                    if (kv.first.size() >= 2 && kv.first[0] == '_' &&
                        kv.first[1] == '_') continue;
                    v->push_back(snapshotValue(kv.second));
                }
            } else if (val.kind == Value::Kind::Tensor) {
                // [...t] spreads rows, exactly like repeat x in t:
                // numbers for 1-D, sub-tensors for higher dimensions.
                const TensorData& t = *val.tensor;
                if (t.shape.empty())
                    throw RuntimeError(line, "cannot spread a scalar tensor — use item(t) for its number");
                long long n = t.shape[0];
                long long block = tensorNumel(t.shape) / (n == 0 ? 1 : n);
                for (long long i = 0; i < n; i++) {
                    if (t.shape.size() == 1) {
                        v->push_back(Value::Num(t.data[static_cast<size_t>(i)]));
                    } else {
                        v->push_back(makeTensor(
                            std::vector<long long>(t.shape.begin() + 1, t.shape.end()),
                            std::vector<double>(t.data.begin() + i * block,
                                                t.data.begin() + (i + 1) * block),
                            t.device));
                    }
                }
            } else if (val.kind == Value::Kind::Flow) {
                Value item;
                size_t pulled = 0;
                while (I.flowPull(val.flow, line, item)) {
                    v->push_back(item);
                    if (++pulled > 10000000) {
                        I.flowCloseQuiet(val.flow, line);
                        throw RuntimeError(line,
                            "spread of this flow would build over 10000000 "
                            "values — too many to hold in memory; repeat "
                            "over the flow and stop early instead");
                    }
                }
            } else {
                throw RuntimeError(line, "spread expects array, bytes, set, range, tensor or flow");
            }
        } else {
            v->push_back(val);
        }
    }
    return Value::Arr(v);
}

Value MapExpr::evalImpl(const EnvPtr& env, Interpreter& I) {
    I.tailArmed = false;
    auto m = gcMake<std::map<std::string, Value>>(GcKind::Map);
    // Keys written out explicitly in this literal: writing one twice
    // is still an error, but a spread may be overridden by a later
    // entry (and may override an earlier one) — later wins.
    std::unordered_set<std::string> explicitKeys;
    for (const auto& e : entries) {
        if (e.spread) {
            Value src = e.value->eval(env, I);
            if (src.kind != Value::Kind::Map || isSetMap(src) ||
                src.map->count("__enum") || src.map->count("__channel") ||
                src.map->count("__sqlite"))
                throw RuntimeError(line, "map spread %{...m} expects a map to copy entries from, got " +
                    typeName(src) + " — example: cfg := %{...defaults, size: 14};");
            syncModuleMap(src, I);
            bool shaped = isShapedMap(src);
            for (const auto& kv : *src.map) {
                // A record/enum/module spread copies its visible
                // fields only: internals and methods never leak in.
                if (shaped && isInternalKey(kv.first)) continue;
                if (shaped && (kv.second.kind == Value::Kind::Func ||
                               kv.second.kind == Value::Kind::Native)) continue;
                if (src.map->count("__tag") && !kv.first.empty() &&
                    kv.first.find_first_not_of("0123456789") == std::string::npos)
                    continue; // enum payload positional slots
                (*m)[kv.first] = kv.second;
            }
            continue;
        }
        Value k = e.key->eval(env, I);
        if (k.kind != Value::Kind::Str) throw RuntimeError(line, "map keys must be strings");
        if (explicitKeys.count(k.s))
            throw RuntimeError(line, "duplicate key '" + k.s + "' in map literal — keep one of them");
        explicitKeys.insert(k.s);
        (*m)[k.s] = e.value->eval(env, I);
    }
    return Value::Map(m);
}

Value SetLiteralExpr::evalImpl(const EnvPtr& env, Interpreter& I) {
    I.tailArmed = false;
    auto m = gcMake<std::map<std::string, Value>>(GcKind::Map);
    (*m)["__set"] = Value::Str(setToken());
    for (const auto& e : elems) {
        Value v = e->eval(env, I);
        checkSetMember(v, line);
        (*m)[setKey(v)] = snapshotValue(v);
    }
    return Value::Map(m);
}


// Snapshot any iterable the way repeat does, for comprehensions.
static std::vector<Value> iterableSnapshot(const Value& it, int line, Interpreter& I) {
    std::vector<Value> out;
    if (it.kind == Value::Kind::Flow) {
        // A comprehension builds a whole collection, so it pulls the
        // flow to the end (like every other source it snapshots).
        Value item;
        while (I.flowPull(it.flow, line, item)) {
            out.push_back(item);
            if (out.size() > 10000000) {
                I.flowCloseQuiet(it.flow, line);
                throw RuntimeError(line,
                    "comprehension over this flow would build over "
                    "10000000 values — too many to hold in memory; "
                    "repeat over the flow and stop early instead");
            }
        }
        return out;
    }
    if (it.kind == Value::Kind::Arr) return *it.arr;
    if (it.kind == Value::Kind::Range) {
        double step = it.rangeStep == 0 ? 1.0 : it.rangeStep;
        double count = rangeCount(it.rangeStart, it.rangeEnd, step, it.rangeIncl);
        if (count > 10000000)
            throw RuntimeError(line, "comprehension over this range would build " +
                std::to_string(static_cast<long long>(count)) +
                " values — too many to hold in memory; narrow the range");
        for (double k = 0; k < count; k += 1)
            out.push_back(Value::Num(it.rangeStart + k * step));
        return out;
    }
    if (it.kind == Value::Kind::Str) {
        for (const auto& c : utf8Chars(it.s)) out.push_back(Value::Str(c));
        return out;
    }
    if (it.kind == Value::Kind::Bytes) {
        for (unsigned char c : it.s) out.push_back(Value::Num(c));
        return out;
    }
    if (it.kind == Value::Kind::Map && isSetMap(it)) {
        for (const auto& kv : *it.map)
            if (!(kv.first.size() >= 2 && kv.first[0] == '_' && kv.first[1] == '_'))
                out.push_back(snapshotValue(kv.second));
        return out;
    }
    if (it.kind == Value::Kind::Map) {
        for (const auto& kv : *it.map) {
            if (kv.first.size() >= 2 && kv.first[0] == '_' && kv.first[1] == '_') continue;
            if (it.map->count("__tag") && !kv.first.empty() &&
                kv.first.find_first_not_of("0123456789") == std::string::npos) continue;
            auto pair = gcMake<std::vector<Value>>(GcKind::Arr);
            pair->push_back(Value::Str(kv.first));
            pair->push_back(kv.second);
            out.push_back(Value::Arr(pair));
        }
        return out;
    }
    if (it.kind == Value::Kind::Tensor) {
        const TensorData& t = *it.tensor;
        if (t.shape.empty())
            throw RuntimeError(line, "cannot comprehend over a scalar tensor");
        long long n = t.shape[0];
        long long block = tensorNumel(t.shape) / (n == 0 ? 1 : n);
        for (long long i = 0; i < n; i++)
            out.push_back(t.shape.size() == 1
                ? Value::Num(t.data[static_cast<size_t>(i)])
                : makeTensor(std::vector<long long>(t.shape.begin() + 1, t.shape.end()),
                             std::vector<double>(t.data.begin() + i * block,
                                                 t.data.begin() + (i + 1) * block),
                             t.device));
        return out;
    }
    throw RuntimeError(line, "cannot repeat over value of type " + typeName(it) +
        " in a comprehension");
}

Value CompExpr::evalImpl(const EnvPtr& env, Interpreter& I) {
    I.tailArmed = false;
    auto list = gcMake<std::vector<Value>>(GcKind::Arr);
    auto map = gcMake<std::map<std::string, Value>>(GcKind::Map);
    if (kind == 2) (*map)["__set"] = Value::Str(setToken());
    std::function<void(size_t, const EnvPtr&)> walk = [&](size_t ci, const EnvPtr& scope) {
        if (ci == clauses.size()) {
            Value v = valueExpr->eval(scope, I);
            if (kind == 0) list->push_back(v);
            else if (kind == 2) {
                checkSetMember(v, line);
                (*map)[setKey(v)] = snapshotValue(v);
            }
            else {
                Value k = keyExpr->eval(scope, I);
                if (k.kind != Value::Kind::Str)
                    throw RuntimeError(line, "map comprehension keys must be strings, got " +
                        typeName(k));
                (*map)[k.s] = v; // duplicate keys: last wins, like a map literal
            }
            return;
        }
        const CompClause& cl = clauses[ci];
        for (const Value& item : iterableSnapshot(cl.source->eval(scope, I), line, I)) {
            EnvPtr iter = makeEnv(scope);
            iter->define(cl.var, item, false);
            if (cl.guard && !truthy(cl.guard->eval(iter, I))) continue;
            walk(ci + 1, iter);
            if (I.returning) return;
        }
    };
    walk(0, env);
    return kind == 0 ? Value::Arr(list) : Value::Map(map);
}

Value LambdaExpr::evalImpl(const EnvPtr& env, Interpreter& I) {
    auto fn = gcMake<Function>(GcKind::Func);
    if (!I.fileStack.empty()) fn->sourceFile = I.fileStack.back();
    fn->name = "<lambda>";
    fn->params = params;
    fn->returnType = returnType;
    fn->needs = needs;
    fn->promises = promises;
    fn->touchesDeclared = touchesDeclared;
    fn->touchesMask = touchesMask;
    fn->touchesLine = line;
    fn->body = body;
    fn->closure = env;
    gcRegisterEnvChain(env);
    I.checkTouchesDeclaration(fn, "");
    return Value::Func(fn);
}

Value TernaryExpr::evalImpl(const EnvPtr& env, Interpreter& I) {
    bool tail = I.tailArmed; I.tailArmed = false;
    bool c = truthy(cond->eval(env, I));
    I.tailArmed = tail;
    Value r = c ? thenE->eval(env, I) : elseE->eval(env, I);
    I.tailArmed = false;
    return r;
}

