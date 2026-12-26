// ---------------------------------------------------------------------------
// Static contract check (vela check): constant/range-decidable
// needs/promises warnings. This never runs the program and never
// guesses: a warning is emitted only when constant folding or
// interval arithmetic PROVES the clause false (or trivially true),
// a needs set is contradictory, a return value cannot satisfy a
// promises clause, or a call site provably breaks a needs clause.
// Anything undecidable is left to the runtime contract checks.
// Warnings do not fail `vela check` (match diagnostics still do).
// ---------------------------------------------------------------------------
namespace vela_contracts {
struct Interval {
    bool known = false;
    double lo = 0, hi = 0;
    bool loOpen = false, hiOpen = false;
    static Interval point(double v) { Interval i; i.known = true; i.lo = i.hi = v; return i; }
    static Interval range(double a, double b, bool ao = false, bool bo = false) {
        Interval i; i.known = true; i.lo = a; i.hi = b; i.loOpen = ao; i.hiOpen = bo; return i;
    }
    bool empty() const {
        return known && (lo > hi || (lo == hi && (loOpen || hiOpen)));
    }
};
struct Const {
    bool known = false;
    int kind = 0; // 0 num, 1 bool, 2 str, 3 nil
    double num = 0; bool boolean = false; std::string str;
    static Const ofNum(double v) { Const c; c.known = true; c.num = v; return c; }
    static Const ofBool(bool v) { Const c; c.known = true; c.kind = 1; c.boolean = v; return c; }
    static Const ofStr(std::string v) { Const c; c.known = true; c.kind = 2; c.str = std::move(v); return c; }
    static Const ofNil() { Const c; c.known = true; c.kind = 3; return c; }
};
using Env = std::map<std::string, Interval>;
using ConstEnv = std::map<std::string, Const>;
struct FnInfo {
    std::string name;
    std::vector<Param> params;
    std::vector<ContractClause> needs, promises;
    std::shared_ptr<BlockStmt> body;
    int line = 1;
    std::string recordName; // set for record/impl methods (self ranges)
};
// A record type known to the analyzer: field defaults, `always`
// clauses, and methods, for construction/field/method-call checks.
struct RecordInfo {
    std::string name;
    int id = -1;
    std::vector<std::string> fields;
    std::map<std::string, ExprPtr> defaults;
    std::vector<ContractClause> always;
    std::map<std::string, FnInfo> methods;
    const void* declPtr = nullptr; // identity of the declaration
};
// Functions/records known to the analyzer, for interprocedural
// answer intervals from promises clauses. Set during checkContracts.
static const std::map<std::string, FnInfo>* g_contractFns = nullptr;
static const std::map<std::string, RecordInfo>* g_contractRecords = nullptr;
static int g_contractCallDepth = 0;
// Env keys for record tracking ride inside the interval Env so
// branch/loop copies flow correctly: "a.balance" is a field
// interval (identifiers cannot contain '.'), "\x01rec:a" holds the
// RecordInfo id of the record bound to `a` as a point interval.
static std::string recKey(const std::string& var) { return "\x01rec:" + var; }
static std::string fieldKey(const std::string& var, const std::string& f) {
    return var + "." + f;
}
// Linear form: sum of coeff*var + constant. Proves relational
// clauses intervals cannot: answer == balance - amount when the
// return is balance - amount, x + 1 > x, answer > amount when the
// return is amount + fee with fee narrowed positive is interval
// work; exact cancellation is linear work.
struct LinForm {
    bool known = false;
    std::map<std::string, double> coeff;
    double constant = 0;
};
using LinEnv = std::map<std::string, LinForm>;

// Substitute variables (and `self.field`) in a contract clause with
// caller/construction expressions. Only shapes the analyzer
// understands are rebuilt; anything else (a lambda, which could
// shadow a substituted name) is returned untouched, so a clause
// that cannot be substituted faithfully simply stays undecidable.
static ExprPtr substVars(const ExprPtr& e,
                         const std::map<std::string, ExprPtr>& subst) {
    if (!e) return e;
    if (auto var = dynamic_cast<VarExpr*>(e.get())) {
        auto it = subst.find(var->name);
        return it == subst.end() ? e : it->second;
    }
    if (auto fld = dynamic_cast<FieldExpr*>(e.get())) {
        if (auto obj = dynamic_cast<VarExpr*>(fld->object.get())) {
            auto it = subst.find(obj->name + "." + fld->field);
            if (it != subst.end()) return it->second;
        }
        auto obj = substVars(fld->object, subst);
        if (obj == fld->object) return e;
        return std::make_shared<FieldExpr>(obj, fld->field, fld->optional,
                                           fld->line);
    }
    if (auto bin = dynamic_cast<BinaryExpr*>(e.get()))
        return std::make_shared<BinaryExpr>(bin->op,
            substVars(bin->left, subst), substVars(bin->right, subst),
            bin->line);
    if (auto un = dynamic_cast<UnaryExpr*>(e.get()))
        return std::make_shared<UnaryExpr>(un->op,
            substVars(un->operand, subst), un->line);
    if (auto call = dynamic_cast<CallExpr*>(e.get())) {
        std::vector<CallArg> args;
        for (auto& a : call->args)
            args.push_back({a.name, substVars(a.expr, subst), a.spread});
        return std::make_shared<CallExpr>(
            substVars(call->callee, subst), args, call->line);
    }
    if (auto ter = dynamic_cast<TernaryExpr*>(e.get()))
        return std::make_shared<TernaryExpr>(substVars(ter->cond, subst),
            substVars(ter->thenE, subst), substVars(ter->elseE, subst),
            ter->line);
    if (auto rng = dynamic_cast<RangeExpr*>(e.get()))
        return std::make_shared<RangeExpr>(substVars(rng->start, subst),
            substVars(rng->end, subst), rng->inclusive,
            substVars(rng->step, subst), rng->line);
    if (auto idx = dynamic_cast<IndexExpr*>(e.get()))
        return std::make_shared<IndexExpr>(substVars(idx->object, subst),
            substVars(idx->index, subst), idx->line);
    if (auto must = dynamic_cast<MustExpr*>(e.get()))
        return std::make_shared<MustExpr>(substVars(must->operand, subst),
                                          must->line);
    if (auto is = dynamic_cast<IsExpr*>(e.get())) {
        auto copy = std::make_shared<IsExpr>(substVars(is->operand, subst),
                                             is->typeName, is->line);
        return copy;
    }
    return e;
}
// Variable names an expression reads (field reads count as
// "obj.field"); lambda/comp/match binders are not descended into,
// so a name bound there never masquerades as a free variable.
static void collectVars(const ExprPtr& e, std::set<std::string>& out) {
    if (!e) return;
    if (auto var = dynamic_cast<VarExpr*>(e.get())) { out.insert(var->name); return; }
    if (auto fld = dynamic_cast<FieldExpr*>(e.get())) {
        if (auto obj = dynamic_cast<VarExpr*>(fld->object.get()))
            out.insert(obj->name + "." + fld->field);
        else collectVars(fld->object, out);
        return;
    }
    if (auto bin = dynamic_cast<BinaryExpr*>(e.get())) {
        collectVars(bin->left, out); collectVars(bin->right, out);
    } else if (auto un = dynamic_cast<UnaryExpr*>(e.get()))
        collectVars(un->operand, out);
    else if (auto call = dynamic_cast<CallExpr*>(e.get())) {
        collectVars(call->callee, out);
        for (auto& a : call->args) collectVars(a.expr, out);
    } else if (auto ter = dynamic_cast<TernaryExpr*>(e.get())) {
        collectVars(ter->cond, out); collectVars(ter->thenE, out);
        collectVars(ter->elseE, out);
    } else if (auto rng = dynamic_cast<RangeExpr*>(e.get())) {
        collectVars(rng->start, out); collectVars(rng->end, out);
        collectVars(rng->step, out);
    } else if (auto idx = dynamic_cast<IndexExpr*>(e.get())) {
        collectVars(idx->object, out); collectVars(idx->index, out);
    } else if (auto must = dynamic_cast<MustExpr*>(e.get()))
        collectVars(must->operand, out);
    else if (auto is = dynamic_cast<IsExpr*>(e.get()))
        collectVars(is->operand, out);
    else if (auto arr = dynamic_cast<ArrayExpr*>(e.get())) {
        for (auto& el : arr->elems) collectVars(el.expr, out);
    }
}

static Const constOf(const ExprPtr& e, const ConstEnv& env);
static Interval intervalOf(const ExprPtr& e, const Env& env, const ConstEnv& cenv);
static LinForm linOf(const ExprPtr& e, const ConstEnv& cenv,
                     const LinEnv* lenv = nullptr);
// Tri-state clause truth: 1 provably true, -1 provably false, 0 unknown.
static int clauseTruth(const ExprPtr& e, const Env& env, const ConstEnv& cenv,
                       const LinEnv* lenv = nullptr);
static bool narrowFromClause(const ExprPtr& e, Env& env,
                             const ConstEnv& cenv, bool polarity = true);

static Const constOf(const ExprPtr& e, const ConstEnv& env) {
    if (!e) return Const{};
    if (auto lit = dynamic_cast<LiteralExpr*>(e.get())) {
        const Value& v = lit->value;
        if (v.kind == Value::Kind::Num && std::isfinite(v.n)) return Const::ofNum(v.n);
        if (v.kind == Value::Kind::Bool) return Const::ofBool(v.b);
        if (v.kind == Value::Kind::Str) return Const::ofStr(v.s);
        if (v.kind == Value::Kind::Nil) return Const::ofNil();
        return Const{};
    }
    if (auto var = dynamic_cast<VarExpr*>(e.get())) {
        auto it = env.find(var->name);
        return it == env.end() ? Const{} : it->second;
    }
    if (auto fld = dynamic_cast<FieldExpr*>(e.get())) {
        if (auto obj = dynamic_cast<VarExpr*>(fld->object.get())) {
            auto it = env.find(fieldKey(obj->name, fld->field));
            if (it != env.end()) return it->second;
        }
        return Const{};
    }
    if (auto un = dynamic_cast<UnaryExpr*>(e.get())) {
        Const a = constOf(un->operand, env);
        if (!a.known) return Const{};
        if (un->op == "-" && a.kind == 0) return Const::ofNum(-a.num);
        if (un->op == "!" && a.kind == 1) return Const::ofBool(!a.boolean);
        if (un->op == "not" && a.kind == 1) return Const::ofBool(!a.boolean);
        return Const{};
    }
    if (auto bin = dynamic_cast<BinaryExpr*>(e.get())) {
        if (bin->op == "&&" || bin->op == "and" || bin->op == "||" || bin->op == "or") {
            // From the children directly: clauseTruth(e) here would
            // call constOf(e) again and recurse forever on any
            // `a or b` the contract analyzer touched (stack overflow
            // in `vela check std/text.vel`).
            Const a = constOf(bin->left, env), b = constOf(bin->right, env);
            bool aBool = a.known && a.kind == 1, bBool = b.known && b.kind == 1;
            bool isOr = bin->op == "||" || bin->op == "or";
            if (isOr && ((aBool && a.boolean) || (bBool && b.boolean)))
                return Const::ofBool(true);
            if (!isOr && ((aBool && !a.boolean) || (bBool && !b.boolean)))
                return Const::ofBool(false);
            if (aBool && bBool)
                return Const::ofBool(isOr ? (a.boolean || b.boolean)
                                          : (a.boolean && b.boolean));
            return Const{};
        }
        Const a = constOf(bin->left, env), b = constOf(bin->right, env);
        if (!a.known || !b.known) return Const{};
        if (a.kind == 0 && b.kind == 0) {
            if (bin->op == "+") return Const::ofNum(a.num + b.num);
            if (bin->op == "-") return Const::ofNum(a.num - b.num);
            if (bin->op == "*") return Const::ofNum(a.num * b.num);
            if (bin->op == "/" && b.num != 0) return Const::ofNum(a.num / b.num);
            if (bin->op == "%" && b.num != 0) return Const::ofNum(std::fmod(a.num, b.num));
            if (bin->op == "<") return Const::ofBool(a.num < b.num);
            if (bin->op == "<=") return Const::ofBool(a.num <= b.num);
            if (bin->op == ">") return Const::ofBool(a.num > b.num);
            if (bin->op == ">=") return Const::ofBool(a.num >= b.num);
            if (bin->op == "==") return Const::ofBool(a.num == b.num);
            if (bin->op == "!=") return Const::ofBool(a.num != b.num);
        }
        if (bin->op == "==" || bin->op == "!=") {
            bool eq = a.kind == b.kind &&
                      (a.kind == 1 ? a.boolean == b.boolean
                       : a.kind == 2 ? a.str == b.str : a.kind == 3);
            return Const::ofBool(bin->op == "==" ? eq : !eq);
        }
        if (bin->op == "+" && a.kind == 2 && b.kind == 2)
            return Const::ofStr(a.str + b.str);
        return Const{};
    }
    if (auto ter = dynamic_cast<TernaryExpr*>(e.get())) {
        Const c = constOf(ter->cond, env);
        if (c.known && c.kind == 1)
            return constOf(c.boolean ? ter->thenE : ter->elseE, env);
    }
    return Const{};
}

// Parameter -> argument expression for a call (positional, named,
// then defaults). ok=false on spread arguments, where the mapping
// is not statically known.
static std::map<std::string, ExprPtr> boundArgs(
        const std::vector<Param>& params, const CallExpr* call, bool& ok) {
    std::map<std::string, ExprPtr> bound;
    ok = true;
    size_t positional = 0;
    for (auto& a : call->args) {
        if (a.spread) { ok = false; return bound; }
        if (!a.name.empty()) bound[a.name] = a.expr;
        else if (positional < params.size())
            bound[params[positional++].name] = a.expr;
    }
    for (auto& prm : params)
        if (!bound.count(prm.name) && prm.defaultValue)
            bound[prm.name] = prm.defaultValue;
    return bound;
}

static LinForm linOf(const ExprPtr& e, const ConstEnv& cenv,
                     const LinEnv* lenv) {
    LinForm out;
    if (!e) return out;
    Const c = constOf(e, cenv);
    if (c.known && c.kind == 0) {
        out.known = true; out.constant = c.num; return out;
    }
    if (auto fld = dynamic_cast<FieldExpr*>(e.get())) {
        if (auto obj = dynamic_cast<VarExpr*>(fld->object.get())) {
            std::string key = fieldKey(obj->name, fld->field);
            if (lenv) {
                auto it = lenv->find(key);
                if (it != lenv->end()) return it->second;
            }
            out.known = true;
            out.coeff[key] = 1;
            return out;
        }
        return out;
    }
    if (auto call = dynamic_cast<CallExpr*>(e.get())) {
        // Promises propagation: f(x) with `promises answer == x + 1`
        // has the linear form of x + 1 at the call site, so a
        // caller's `promises answer > x` over `-> f(x);` is
        // decidable. Only when the equality mentions parameters
        // alone (a closure global could be shadowed by the caller).
        if (g_contractFns && g_contractCallDepth < 4) {
            if (auto callee = dynamic_cast<VarExpr*>(call->callee.get())) {
                auto fit = g_contractFns->find(callee->name);
                if (fit != g_contractFns->end()) {
                    bool ok = false;
                    auto bound = boundArgs(fit->second.params, call, ok);
                    if (ok) {
                        std::set<std::string> paramNames;
                        for (auto& p : fit->second.params)
                            paramNames.insert(p.name);
                        for (auto& cl : fit->second.promises) {
                            auto bin = dynamic_cast<BinaryExpr*>(cl.expr.get());
                            if (!bin || bin->op != "==") continue;
                            ExprPtr form;
                            auto isAnswer = [](const ExprPtr& x) {
                                auto v = dynamic_cast<VarExpr*>(x.get());
                                return v && v->name == "answer";
                            };
                            if (isAnswer(bin->left)) form = bin->right;
                            else if (isAnswer(bin->right)) form = bin->left;
                            if (!form) continue;
                            std::set<std::string> vars;
                            collectVars(form, vars);
                            bool paramsOnly = true;
                            for (auto& v : vars)
                                if (!paramNames.count(v)) paramsOnly = false;
                            if (!paramsOnly) continue;
                            LinEnv penv;
                            bool allBound = true;
                            for (auto& v : vars) {
                                auto bit = bound.find(v);
                                if (bit == bound.end()) { allBound = false; break; }
                                // A default evaluates in the callee's
                                // closure; only a constant default has
                                // a caller-side linear form.
                                bool isDefault = false;
                                for (auto& p : fit->second.params)
                                    if (p.name == v && p.defaultValue == bit->second)
                                        isDefault = true;
                                if (isDefault &&
                                    !constOf(bit->second, ConstEnv{}).known) {
                                    allBound = false; break;
                                }
                                LinForm lf = linOf(bit->second, cenv, lenv);
                                if (!lf.known) { allBound = false; break; }
                                penv[v] = lf;
                            }
                            if (!allBound) continue;
                            // Empty const env: the form's names are
                            // the callee's parameters, not the
                            // caller's same-named constants; penv
                            // already carries the argument forms.
                            g_contractCallDepth++;
                            LinForm result = linOf(form, ConstEnv{}, &penv);
                            g_contractCallDepth--;
                            if (result.known) return result;
                        }
                    }
                }
            }
        }
        return out;
    }
    if (auto var = dynamic_cast<VarExpr*>(e.get())) {
        if (lenv) {
            auto it = lenv->find(var->name);
            if (it != lenv->end()) return it->second;
        }
        out.known = true;
        out.coeff[var->name] = 1;
        return out;
    }
    if (auto un = dynamic_cast<UnaryExpr*>(e.get())) {
        LinForm a = linOf(un->operand, cenv, lenv);
        if (!a.known) return out;
        if (un->op == "-") {
            for (auto& kv : a.coeff) kv.second = -kv.second;
            a.constant = -a.constant;
            return a;
        }
        if (un->op == "+") return a;
        return out;
    }
    if (auto bin = dynamic_cast<BinaryExpr*>(e.get())) {
        LinForm a = linOf(bin->left, cenv, lenv);
        LinForm b = linOf(bin->right, cenv, lenv);
        if (!a.known || !b.known) return out;
        if (bin->op == "+" || bin->op == "-") {
            double sign = bin->op == "+" ? 1 : -1;
            out.known = true;
            out.coeff = a.coeff;
            for (const auto& kv : b.coeff) {
                double v = out.coeff[kv.first] + sign * kv.second;
                if (v == 0) out.coeff.erase(kv.first);
                else out.coeff[kv.first] = v;
            }
            out.constant = a.constant + sign * b.constant;
            return out;
        }
        if (bin->op == "*" || bin->op == "/") {
            const LinForm* form = nullptr;
            double k = 0;
            if (a.coeff.empty()) { form = &b; k = a.constant; }
            else if (b.coeff.empty() && bin->op == "*") {
                form = &a; k = b.constant;
            } else if (b.coeff.empty() && b.constant != 0) {
                form = &a; k = 1.0 / b.constant;
            }
            if (!form) return out;
            out.known = true;
            for (const auto& kv : form->coeff)
                if (kv.second * k != 0) out.coeff[kv.first] = kv.second * k;
            out.constant = form->constant * k;
            return out;
        }
    }
    return out;
}

// Answer interval of a known function/method call from its
// promises: reaching code after the call means the call returned,
// so needs held on entry and promises hold for the answer.
// `selfFields` (methods) seeds "self.<field>" and bare field
// intervals from the receiver's known ranges / `always` clauses.
static Interval promisedAnswer(const FnInfo& fn, const CallExpr* call,
                               const Env& env, const ConstEnv& cenv,
                               const Env* selfFields = nullptr) {
    const double INF = std::numeric_limits<double>::infinity();
    if (fn.promises.empty() || g_contractCallDepth >= 4) return Interval{};
    bool ok = false;
    auto bound = boundArgs(fn.params, call, ok);
    if (!ok) return Interval{};
    Env penv;
    ConstEnv pcenv;
    if (selfFields) penv = *selfFields;
    for (auto& kv : bound) {
        // A default evaluates in the callee's closure; only a
        // constant default is known on the caller side.
        bool isDefault = false;
        for (auto& p : fn.params)
            if (p.name == kv.first && p.defaultValue == kv.second)
                isDefault = true;
        if (isDefault) {
            Const cv = constOf(kv.second, ConstEnv{});
            if (cv.known) {
                pcenv[kv.first] = cv;
                if (cv.kind == 0) penv[kv.first] = Interval::point(cv.num);
            }
            continue;
        }
        Interval iv = intervalOf(kv.second, env, cenv);
        if (iv.known) penv[kv.first] = iv;
        Const cv = constOf(kv.second, cenv);
        if (cv.known) pcenv[kv.first] = cv;
    }
    for (auto& cl : fn.needs) {
        g_contractCallDepth++;
        narrowFromClause(cl.expr, penv, pcenv);
        g_contractCallDepth--;
    }
    Env answerEnv = penv;
    answerEnv["answer"] = Interval::range(-INF, INF);
    for (auto& cl : fn.promises) {
        g_contractCallDepth++;
        narrowFromClause(cl.expr, answerEnv, pcenv);
        g_contractCallDepth--;
    }
    if (answerEnv["answer"].known &&
        (answerEnv["answer"].lo > -INF || answerEnv["answer"].hi < INF))
        return answerEnv["answer"];
    return Interval{};
}

static Interval intervalOf(const ExprPtr& e, const Env& env, const ConstEnv& cenv) {
    if (!e) return Interval{};
    Const c = constOf(e, cenv);
    if (c.known && c.kind == 0) return Interval::point(c.num);
    if (auto var = dynamic_cast<VarExpr*>(e.get())) {
        auto it = env.find(var->name);
        return it == env.end() ? Interval{} : it->second;
    }
    if (auto fld = dynamic_cast<FieldExpr*>(e.get())) {
        // Record field range: from construction, assignment, or
        // the record's `always` clauses (seeded as "var.field").
        if (auto obj = dynamic_cast<VarExpr*>(fld->object.get())) {
            auto it = env.find(fieldKey(obj->name, fld->field));
            if (it != env.end()) return it->second;
        }
        return Interval{};
    }
    if (auto un = dynamic_cast<UnaryExpr*>(e.get())) {
        Interval a = intervalOf(un->operand, env, cenv);
        if (a.known && un->op == "-")
            return Interval::range(-a.hi, -a.lo, a.hiOpen, a.loOpen);
        if (a.known && un->op == "+") return a;
        return Interval{};
    }
    if (auto call = dynamic_cast<CallExpr*>(e.get())) {
        if (auto callee = dynamic_cast<VarExpr*>(call->callee.get())) {
            const std::string& name = callee->name;
            auto argIv = [&](size_t i) {
                return i < call->args.size() && call->args[i].name.empty()
                    ? intervalOf(call->args[i].expr, env, cenv)
                    : Interval{};
            };
            const double INF = std::numeric_limits<double>::infinity();
            if (name == "len" && call->args.size() == 1)
                return Interval::range(0, INF);
            if (name == "abs" && call->args.size() == 1) {
                Interval a = argIv(0);
                if (a.known)
                    return Interval::range(
                        a.lo >= 0 ? a.lo : a.hi <= 0 ? -a.hi : 0,
                        std::max(std::fabs(a.lo), std::fabs(a.hi)));
            }
            if ((name == "floor" || name == "ceil" || name == "round") &&
                call->args.size() == 1) {
                Interval a = argIv(0);
                if (a.known && std::isfinite(a.lo) && std::isfinite(a.hi)) {
                    if (name == "floor")
                        return Interval::range(std::floor(a.lo), std::floor(a.hi));
                    if (name == "ceil")
                        return Interval::range(std::ceil(a.lo), std::ceil(a.hi));
                    return Interval::range(std::floor(a.lo - 0.5),
                                           std::ceil(a.hi + 0.5));
                }
            }
            if ((name == "min" || name == "max") && call->args.size() == 2) {
                Interval a = argIv(0), b = argIv(1);
                if (a.known && b.known)
                    return name == "min"
                        ? Interval::range(std::min(a.lo, b.lo),
                                          std::min(a.hi, b.hi))
                        : Interval::range(std::max(a.lo, b.lo),
                                          std::max(a.hi, b.hi));
            }
            if (name == "sqrt" && call->args.size() == 1) {
                Interval a = argIv(0);
                if (a.known && a.lo >= 0)
                    return Interval::range(std::sqrt(a.lo), std::sqrt(a.hi));
            }
            // Interprocedural: a known function's promises narrow
            // its answer (named arguments included).
            if (g_contractFns) {
                auto fit = g_contractFns->find(name);
                if (fit != g_contractFns->end()) {
                    Interval iv = promisedAnswer(fit->second, call, env, cenv);
                    if (iv.known) return iv;
                }
            }
        }
        if (auto callee = dynamic_cast<FieldExpr*>(call->callee.get())) {
            // Method call on a variable of known record type: the
            // method's promises narrow the answer, with self.field
            // ranges from the receiver.
            if (g_contractRecords) {
                if (auto obj = dynamic_cast<VarExpr*>(callee->object.get())) {
                    auto rit = env.find(recKey(obj->name));
                    if (rit != env.end() && rit->second.known) {
                        for (auto& rk : *g_contractRecords) {
                            if (rk.second.id != (int)rit->second.lo) continue;
                            auto mit = rk.second.methods.find(callee->field);
                            if (mit == rk.second.methods.end()) break;
                            Env selfFields;
                            for (auto& f : rk.second.fields) {
                                auto fit2 = env.find(fieldKey(obj->name, f));
                                if (fit2 != env.end()) {
                                    selfFields[fieldKey("self", f)] = fit2->second;
                                    selfFields[f] = fit2->second;
                                }
                            }
                            Interval iv = promisedAnswer(mit->second, call,
                                                         env, cenv, &selfFields);
                            if (iv.known) return iv;
                            break;
                        }
                    }
                }
            }
        }
        return Interval{};
    }
    if (auto bin = dynamic_cast<BinaryExpr*>(e.get())) {
        Interval a = intervalOf(bin->left, env, cenv);
        Interval b = intervalOf(bin->right, env, cenv);
        if (!a.known || !b.known) return Interval{};
        const double INF = std::numeric_limits<double>::infinity();
        if (bin->op == "+")
            return Interval::range(a.lo + b.lo, a.hi + b.hi,
                                   a.loOpen || b.loOpen, a.hiOpen || b.hiOpen);
        if (bin->op == "-")
            return Interval::range(a.lo - b.hi, a.hi - b.lo,
                                   a.loOpen || b.hiOpen, a.hiOpen || b.loOpen);
        if (bin->op == "*") {
            double p[4] = {a.lo * b.lo, a.lo * b.hi, a.hi * b.lo, a.hi * b.hi};
            double lo = *std::min_element(p, p + 4), hi = *std::max_element(p, p + 4);
            if (!std::isfinite(lo) || !std::isfinite(hi)) return Interval{};
            return Interval::range(lo, hi);
        }
        if (bin->op == "/") {
            if (b.lo <= 0 && b.hi >= 0) return Interval{}; // may cross zero
            double p[4] = {a.lo / b.lo, a.lo / b.hi, a.hi / b.lo, a.hi / b.hi};
            double lo = *std::min_element(p, p + 4), hi = *std::max_element(p, p + 4);
            if (!std::isfinite(lo) || !std::isfinite(hi)) return Interval{};
            (void)INF;
            return Interval::range(lo, hi);
        }
        if (bin->op == "%" && b.lo == b.hi && b.lo != 0) {
            double m = std::fabs(b.lo);
            if (a.lo >= 0) return Interval::range(0, m, false, true);
            if (a.hi <= 0) return Interval::range(-m, 0, true, false);
            return Interval::range(-m, m, true, true);
        }
        if (bin->op == "**" && b.lo == b.hi && b.lo == std::floor(b.lo) &&
            std::fabs(b.lo) <= 8) {
            long long k = (long long)b.lo;
            if (k == 0) return Interval::point(1);
            if (k > 0) {
                double lo = std::pow(a.lo, (double)k);
                double hi = std::pow(a.hi, (double)k);
                if (!std::isfinite(lo) || !std::isfinite(hi))
                    return Interval{};
                if (k % 2 == 0 && a.lo < 0 && a.hi > 0)
                    return Interval::range(0, std::max(lo, hi));
                return Interval::range(std::min(lo, hi), std::max(lo, hi));
            }
        }
    }
    if (auto ter = dynamic_cast<TernaryExpr*>(e.get())) {
        Interval a = intervalOf(ter->thenE, env, cenv);
        Interval b = intervalOf(ter->elseE, env, cenv);
        if (a.known && b.known)
            return Interval::range(std::min(a.lo, b.lo), std::max(a.hi, b.hi));
    }
    return Interval{};
}

static int compareTruth(const std::string& op, const Interval& a, const Interval& b) {
    if (!a.known || !b.known) return 0;
    if (op == "<") {
        if (a.hi < b.lo || (a.hi == b.lo && (a.hiOpen || b.loOpen))) return 1;
        if (a.lo >= b.hi) return -1;
    } else if (op == "<=") {
        if (a.hi <= b.lo) return 1;
        if (a.lo > b.hi || (a.lo == b.hi && (a.loOpen || b.hiOpen))) return -1;
    } else if (op == ">") {
        if (a.lo > b.hi || (a.lo == b.hi && (a.loOpen || b.hiOpen))) return 1;
        if (a.hi <= b.lo) return -1;
    } else if (op == ">=") {
        if (a.lo >= b.hi) return 1;
        if (a.hi < b.lo || (a.hi == b.lo && (a.hiOpen || b.loOpen))) return -1;
    } else if (op == "==") {
        if (a.lo == a.hi && b.lo == b.hi && a.lo == b.lo && !a.loOpen && !b.loOpen) return 1;
        if (a.hi < b.lo || b.hi < a.lo ||
            (a.hi == b.lo && (a.hiOpen || b.loOpen)) ||
            (b.hi == a.lo && (b.hiOpen || a.loOpen))) return -1;
    } else if (op == "!=") {
        int eq = compareTruth("==", a, b);
        return eq == 0 ? 0 : -eq;
    }
    return 0;
}

static int clauseTruth(const ExprPtr& e, const Env& env, const ConstEnv& cenv,
                       const LinEnv* lenv) {
    if (!e) return 0;
    Const c = constOf(e, cenv);
    if (c.known && c.kind == 1) return c.boolean ? 1 : -1;
    if (auto un = dynamic_cast<UnaryExpr*>(e.get())) {
        if (un->op == "!" || un->op == "not") {
            int t = clauseTruth(un->operand, env, cenv, lenv);
            return t == 0 ? 0 : -t;
        }
    }
    if (auto bin = dynamic_cast<BinaryExpr*>(e.get())) {
        if (bin->op == "&&" || bin->op == "and") {
            int a = clauseTruth(bin->left, env, cenv, lenv);
            int b = clauseTruth(bin->right, env, cenv, lenv);
            if (a < 0 || b < 0) return -1;
            if (a > 0 && b > 0) return 1;
            return 0;
        }
        if (bin->op == "||" || bin->op == "or") {
            int a = clauseTruth(bin->left, env, cenv, lenv);
            int b = clauseTruth(bin->right, env, cenv, lenv);
            if (a > 0 || b > 0) return 1;
            if (a < 0 && b < 0) return -1;
            return 0;
        }
        if (bin->op == "in") {
            if (auto rng = dynamic_cast<RangeExpr*>(bin->right.get())) {
                Interval x = intervalOf(bin->left, env, cenv);
                Interval lo = intervalOf(rng->start, env, cenv);
                Interval hi = intervalOf(rng->end, env, cenv);
                if (x.known && lo.known && hi.known &&
                    lo.lo == lo.hi && hi.lo == hi.hi) {
                    double a = std::min(lo.lo, hi.lo);
                    double b = std::max(lo.lo, hi.lo);
                    if (x.lo >= a && (rng->inclusive ? x.hi <= b : x.hi < b))
                        return 1;
                    if (x.hi < a || x.lo > b ||
                        (!rng->inclusive && x.lo >= b))
                        return -1;
                }
            }
            return 0;
        }
        if (bin->op == "<" || bin->op == "<=" || bin->op == ">" ||
            bin->op == ">=" || bin->op == "==" || bin->op == "!=") {
            // Linear cancellation: x + 1 > x, answer == balance -
            // amount when answer is bound to that very form.
            LinForm la = linOf(bin->left, cenv, lenv);
            LinForm lb = linOf(bin->right, cenv, lenv);
            if (la.known && lb.known) {
                std::map<std::string, double> diff = la.coeff;
                for (const auto& kv : lb.coeff) {
                    double v = diff[kv.first] - kv.second;
                    if (v == 0) diff.erase(kv.first);
                    else diff[kv.first] = v;
                }
                double d = la.constant - lb.constant;
                if (diff.empty()) {
                    bool t = bin->op == "<" ? d < 0 : bin->op == "<=" ? d <= 0
                           : bin->op == ">" ? d > 0 : bin->op == ">=" ? d >= 0
                           : bin->op == "==" ? d == 0 : d != 0;
                    return t ? 1 : -1;
                }
                // One remaining variable with a known interval:
                // coeff*x + d compared against 0.
                if (diff.size() == 1) {
                    auto it = env.find(diff.begin()->first);
                    if (it != env.end() && it->second.known) {
                        double k = diff.begin()->second;
                        Interval x = it->second;
                        Interval v = k >= 0
                            ? Interval::range(k * x.lo + d, k * x.hi + d,
                                              x.loOpen, x.hiOpen)
                            : Interval::range(k * x.hi + d, k * x.lo + d,
                                              x.hiOpen, x.loOpen);
                        return compareTruth(bin->op, v, Interval::point(0));
                    }
                }
            }
            return compareTruth(bin->op, intervalOf(bin->left, env, cenv),
                                intervalOf(bin->right, env, cenv));
        }
    }
    return 0;
}

// Narrow env[var] from a clause like `x > 0`, `0 < x`, `x <= balance`
// (relational: the bound's interval narrows x), `x in 1 through 5`,
// `x != 3`, and negations (else branches). Returns false when the
// narrowed interval is empty (contradictory).
static bool narrowFromClause(const ExprPtr& e, Env& env,
                             const ConstEnv& cenv, bool polarity) {
    if (auto un = dynamic_cast<UnaryExpr*>(e.get())) {
        if (un->op == "!" || un->op == "not")
            return narrowFromClause(un->operand, env, cenv, !polarity);
        return true;
    }
    auto bin = dynamic_cast<BinaryExpr*>(e.get());
    if (!bin) return true;
    if (bin->op == "&&" || bin->op == "and") {
        if (!polarity) return true; // !(a && b) narrows neither side
        bool a = narrowFromClause(bin->left, env, cenv, true);
        bool b = narrowFromClause(bin->right, env, cenv, true);
        return a && b;
    }
    if (bin->op == "||" || bin->op == "or") {
        if (polarity) return true; // a || b narrows neither side
        bool a = narrowFromClause(bin->left, env, cenv, false);
        bool b = narrowFromClause(bin->right, env, cenv, false);
        return a && b;
    }
    if (bin->op == "in" && polarity) {
        std::string inKey;
        if (auto var = dynamic_cast<VarExpr*>(bin->left.get()))
            inKey = var->name;
        else if (auto fld = dynamic_cast<FieldExpr*>(bin->left.get()))
            if (auto obj = dynamic_cast<VarExpr*>(fld->object.get()))
                inKey = fieldKey(obj->name, fld->field);
        if (!inKey.empty()) {
            if (auto rng = dynamic_cast<RangeExpr*>(bin->right.get())) {
                Interval lo = intervalOf(rng->start, env, cenv);
                Interval hi = intervalOf(rng->end, env, cenv);
                if (lo.known && hi.known && lo.lo == lo.hi && hi.lo == hi.hi) {
                    double a = std::min(lo.lo, hi.lo);
                    double b = std::max(lo.lo, hi.lo);
                    Interval cur;
                    auto it = env.find(inKey);
                    cur = it != env.end() ? it->second
                        : Interval::range(-std::numeric_limits<double>::infinity(),
                                          std::numeric_limits<double>::infinity());
                    if (a > cur.lo) { cur.lo = a; cur.loOpen = false; }
                    if (b < cur.hi || (b == cur.hi && !rng->inclusive)) {
                        cur.hi = b; cur.hiOpen = !rng->inclusive;
                    }
                    env[inKey] = cur;
                    return !cur.empty();
                }
            }
        }
        return true;
    }
    std::string op = bin->op;
    if (!polarity) {
        if (op == "<") op = ">=";
        else if (op == "<=") op = ">";
        else if (op == ">") op = "<=";
        else if (op == ">=") op = "<";
        else if (op == "==") op = "!=";
        else if (op == "!=") op = "==";
        else return true;
    }
    ExprPtr varSide = bin->left, valSide = bin->right;
    auto flip = [](const std::string& o) {
        if (o == "<") return std::string(">");
        if (o == "<=") return std::string(">=");
        if (o == ">") return std::string("<");
        if (o == ">=") return std::string("<=");
        return o;
    };
    // A plain variable, or a record field read `a.balance` /
    // `self.balance`, narrows under its Env key.
    auto sideKey = [](const ExprPtr& e) -> std::string {
        if (auto v = dynamic_cast<VarExpr*>(e.get())) return v->name;
        if (auto f = dynamic_cast<FieldExpr*>(e.get()))
            if (auto o = dynamic_cast<VarExpr*>(f->object.get()))
                return fieldKey(o->name, f->field);
        return "";
    };
    if (sideKey(varSide).empty() && !sideKey(valSide).empty()) {
        std::swap(varSide, valSide);
        op = flip(op);
    }
    std::string varName = sideKey(varSide);
    if (varName.empty()) return true;
    // A variable compared with itself narrows nothing.
    if (sideKey(valSide) == varName) return true;
    Interval bound = intervalOf(valSide, env, cenv);
    if (!bound.known) return true;
    Interval cur;
    auto it = env.find(varName);
    cur = it != env.end() ? it->second
        : Interval::range(-std::numeric_limits<double>::infinity(),
                          std::numeric_limits<double>::infinity());
    // Relational bounds: x > y with y >= bound.lo gives x > bound.lo;
    // x <= y with y <= bound.hi gives x <= bound.hi; and so on.
    if (op == ">") {
        if (bound.lo > cur.lo || (bound.lo == cur.lo && !cur.loOpen)) {
            cur.lo = bound.lo; cur.loOpen = true;
        }
    } else if (op == ">=") {
        if (bound.lo > cur.lo) { cur.lo = bound.lo; cur.loOpen = bound.loOpen; }
    } else if (op == "<") {
        if (bound.hi < cur.hi || (bound.hi == cur.hi && !cur.hiOpen)) {
            cur.hi = bound.hi; cur.hiOpen = true;
        }
    } else if (op == "<=") {
        if (bound.hi < cur.hi) { cur.hi = bound.hi; cur.hiOpen = bound.hiOpen; }
    } else if (op == "==") {
        if (bound.lo > cur.lo) { cur.lo = bound.lo; cur.loOpen = bound.loOpen; }
        if (bound.hi < cur.hi) { cur.hi = bound.hi; cur.hiOpen = bound.hiOpen; }
    } else if (op == "!=") {
        if (bound.lo == bound.hi) {
            double v = bound.lo;
            if (cur.lo == v && cur.hi == v && !cur.loOpen && !cur.hiOpen)
                return false;
            if (cur.lo == v && !cur.loOpen) cur.loOpen = true;
            if (cur.hi == v && !cur.hiOpen) cur.hiOpen = true;
        }
    } else return true;
    env[varName] = cur;
    return !cur.empty();
}

struct Analyzer {
    std::vector<std::pair<int, std::string>> warnings;
    std::map<std::string, FnInfo> functions;
    // Names a lambda body assigns: a call may run such a lambda and
    // change the captured binding, so intervals for them expire at
    // any non-pure call inside a function.

    std::set<std::string> capturedAssigned;
    void warn(int line, const std::string& msg) { warnings.push_back({line, msg}); }

    // --- Records -------------------------------------------------
    std::map<std::string, RecordInfo> records;
    int nextRecordId = 1;
    // Effective needs cache: own needs plus needs clauses passed
    // on through unguarded straight-line calls (see effectiveNeeds).
    std::map<std::string, std::vector<std::pair<ContractClause, std::string>>>
        effCache;
    std::set<std::string> effVisiting;
    // Names any known function/method body assigns: a call can
    // only rebind a top-level name through such a body (or a
    // captured lambda), never through imported code.
    std::set<std::string> fnAssigned;

    static Interval intersectIv(const Interval& a, const Interval& b) {
        if (!a.known) return b;
        if (!b.known) return a;
        Interval r;
        r.known = true;
        if (a.lo > b.lo) { r.lo = a.lo; r.loOpen = a.loOpen; }
        else if (b.lo > a.lo) { r.lo = b.lo; r.loOpen = b.loOpen; }
        else { r.lo = a.lo; r.loOpen = a.loOpen || b.loOpen; }
        if (a.hi < b.hi) { r.hi = a.hi; r.hiOpen = a.hiOpen; }
        else if (b.hi < a.hi) { r.hi = b.hi; r.hiOpen = b.hiOpen; }
        else { r.hi = a.hi; r.hiOpen = a.hiOpen || b.hiOpen; }
        return r;
    }
    // Method parameter lists carry an implicit leading `self`
    // that call sites never pass.
    static std::vector<Param> methodParams(
            const std::vector<Param>& params) {
        if (!params.empty() && params[0].name == "self")
            return std::vector<Param>(params.begin() + 1, params.end());
        return params;
    }
    void registerRecord(RecordDeclStmt* decl) {
        auto existing = records.find(decl->name);
        // Same declaration seen in the first pass and again while
        // walking: keep the id variables already hold. A genuine
        // redeclaration is a different node and replaces the type.
        if (existing != records.end() &&
            existing->second.declPtr == decl)
            return;
        RecordInfo info;
        info.name = decl->name;
        info.id = nextRecordId++;
        for (auto& f : decl->fields) info.fields.push_back(f.first);
        for (auto& d : decl->defaults) info.defaults[d.first] = d.second;
        info.always = decl->always;
        info.declPtr = decl;
        for (auto& m : decl->methods) {
            if (!m) continue;
            FnInfo mi{decl->name + "." + m->name, methodParams(m->params), m->needs,
                      m->promises, m->body, decl->line, decl->name};
            info.methods[m->name] = mi;
        }
        // Impl methods registered before the declaration survive.
        if (existing != records.end())
            for (auto& kv : existing->second.methods)
                if (!info.methods.count(kv.first))
                    info.methods[kv.first] = kv.second;
        records[decl->name] = info;
    }
    void registerImpl(ImplStmt* impl) {
        auto it = records.find(impl->typeName);
        if (it == records.end()) {
            RecordInfo info;
            info.name = impl->typeName;
            info.id = nextRecordId++;
            records[impl->typeName] = info;
            it = records.find(impl->typeName);
        }
        for (auto& m : impl->methods) {
            if (!m) continue;
            FnInfo mi{impl->typeName + "." + m->name, methodParams(m->params), m->needs,
                      m->promises, m->body, impl->line, impl->typeName};
            it->second.methods[m->name] = mi;
        }
    }
    const RecordInfo* recordOfVar(const Env& env, const std::string& var) {
        auto it = env.find(recKey(var));
        if (it == env.end() || !it->second.known) return nullptr;
        for (auto& kv : records)
            if (kv.second.id == (int)it->second.lo) return &kv.second;
        return nullptr;
    }
    // Field ranges the `always` clauses alone guarantee, under both
    // bare (`balance`) and `self.balance` keys.
    Env alwaysFieldEnv(const RecordInfo& rec) {
        Env env;
        ConstEnv cenv;
        for (int pass = 0; pass < 2; pass++) {
            for (auto& cl : rec.always) narrowFromClause(cl.expr, env, cenv);
            for (auto& f : rec.fields) {
                auto bare = env.find(f);
                auto self = env.find(fieldKey("self", f));
                Interval iv;
                if (bare != env.end()) iv = bare->second;
                if (self != env.end()) iv = intersectIv(iv, self->second);
                if (iv.known && !iv.empty()) {
                    env[f] = iv;
                    env[fieldKey("self", f)] = iv;
                }
            }
        }
        return env;
    }
    static void eraseVarKeys(Env& env, ConstEnv& cenv,
                             const std::string& name) {
        env.erase(name);
        cenv.erase(name);
        env.erase(recKey(name));
        std::string prefix = name + ".";
        for (auto it = env.begin(); it != env.end();)
            if (it->first.rfind(prefix, 0) == 0) it = env.erase(it);
            else ++it;
        for (auto it = cenv.begin(); it != cenv.end();)
            if (it->first.rfind(prefix, 0) == 0) it = cenv.erase(it);
            else ++it;
    }
    // A call may mutate any reachable record's fields (through an
    // argument, a global, or a captured binding): field intervals
    // fall back to what `always` guarantees, constants expire.
    // The record type of a variable cannot change by mutation.
    void expireFieldIntervals(Env& env, ConstEnv& cenv) {
        std::vector<std::pair<std::string, const RecordInfo*>> recVars;
        for (auto& kv : env) {
            if (kv.first.rfind("\x01rec:", 0) == 0) {
                std::string var = kv.first.substr(5);
                if (const RecordInfo* rec = recordOfVar(env, var))
                    recVars.push_back({var, rec});
            }
        }
        for (auto it = env.begin(); it != env.end();)
            if (it->first.find('.') != std::string::npos)
                it = env.erase(it);
            else ++it;
        for (auto it = cenv.begin(); it != cenv.end();)
            if (it->first.find('.') != std::string::npos)
                it = cenv.erase(it);
            else ++it;
        for (auto& rv : recVars) {
            Env always = alwaysFieldEnv(*rv.second);
            for (auto& f : rv.second->fields) {
                auto it = always.find(f);
                if (it != always.end())
                    env[fieldKey(rv.first, f)] = it->second;
            }
        }
    }
    // Warn when known field values provably break an `always`
    // clause. fieldExprs holds the effective value expression per
    // field (explicit, default, or assignment); fields absent from
    // it are unknown and can only make the clause undecidable.
    void checkAlways(const RecordInfo& rec,
                     const std::map<std::string, ExprPtr>& fieldExprs,
                     const Env& env, const ConstEnv& cenv, int line,
                     const std::string& what) {
        if (rec.always.empty()) return;
        std::map<std::string, ExprPtr> subst;
        Env fenv;
        ConstEnv fcenv;
        LinEnv lenv;
        for (auto& kv : fieldExprs) {
            subst[kv.first] = kv.second;
            subst[fieldKey("self", kv.first)] = kv.second;
            Interval iv = intervalOf(kv.second, env, cenv);
            if (iv.known) fenv[kv.first] = iv;
            Const cv = constOf(kv.second, cenv);
            if (cv.known) fcenv[kv.first] = cv;
            LinForm lf = linOf(kv.second, cenv);
            if (lf.known) lenv[kv.first] = lf;
        }
        for (auto& cl : rec.always) {
            ExprPtr clause = substVars(cl.expr, subst);
            if (clauseTruth(clause, fenv, fcenv, &lenv) < 0)
                warn(line, "warning: " + what + " provably breaks record '" +
                           rec.name + "' always clause");
        }
    }

    // --- Needs propagation across calls --------------------------
    // Calls that definitely run when their statement runs: not in a
    // ternary/match/comprehension/lambda branch and not on the
    // guarded side of and/or.
    void collectUnguardedCalls(const ExprPtr& e,
                               std::vector<const CallExpr*>& out) {
        if (!e) return;
        if (auto call = dynamic_cast<CallExpr*>(e.get())) {
            out.push_back(call);
            collectUnguardedCalls(call->callee, out);
            for (auto& a : call->args) collectUnguardedCalls(a.expr, out);
        } else if (auto bin = dynamic_cast<BinaryExpr*>(e.get())) {
            collectUnguardedCalls(bin->left, out);
            if (bin->op != "&&" && bin->op != "and" &&
                bin->op != "||" && bin->op != "or")
                collectUnguardedCalls(bin->right, out);
        } else if (auto un = dynamic_cast<UnaryExpr*>(e.get()))
            collectUnguardedCalls(un->operand, out);
        else if (auto must = dynamic_cast<MustExpr*>(e.get()))
            collectUnguardedCalls(must->operand, out);
        else if (auto idx = dynamic_cast<IndexExpr*>(e.get())) {
            collectUnguardedCalls(idx->object, out);
            collectUnguardedCalls(idx->index, out);
        } else if (auto fld = dynamic_cast<FieldExpr*>(e.get()))
            collectUnguardedCalls(fld->object, out);
        else if (auto arr = dynamic_cast<ArrayExpr*>(e.get())) {
            for (auto& el : arr->elems) collectUnguardedCalls(el.expr, out);
        } else if (auto pipe = dynamic_cast<PipeExpr*>(e.get()))
            collectUnguardedCalls(pipe->left, out);
    }
    // Own needs plus needs passed on through unguarded
    // straight-line calls in the body: mid(x) ==> inner(x) where
    // inner needs y > 0 makes mid(-1) a provable break even though
    // mid declares no needs of its own. Only decidable shapes
    // propagate: the argument is a linear form over mid's own
    // parameters, none of them reassigned before the call, and the
    // scan stops at the first conditional/loop/try, where reaching
    // the call is no longer guaranteed.
    std::vector<std::pair<ContractClause, std::string>>
    effectiveNeeds(const std::string& name) {
        auto cached = effCache.find(name);
        if (cached != effCache.end()) return cached->second;
        auto fit = functions.find(name);
        if (fit == functions.end()) return {};
        std::vector<std::pair<ContractClause, std::string>> out;
        for (auto& cl : fit->second.needs) out.push_back({cl, ""});
        if (effVisiting.count(name) || !fit->second.body) return out;
        effVisiting.insert(name);
        std::set<std::string> paramNames, assignedParams;
        for (auto& p : fit->second.params) paramNames.insert(p.name);
        std::function<bool(const std::shared_ptr<BlockStmt>&)> scan =
            [&](const std::shared_ptr<BlockStmt>& block) -> bool {
            if (!block) return true;
            for (auto& st : block->stmts) {
                std::vector<const CallExpr*> calls;
                if (auto blk = dynamic_cast<BlockStmt*>(st.get())) {
                    if (!scan(std::shared_ptr<BlockStmt>(
                            blk, [](BlockStmt*) {})))
                        return false;
                    continue;
                } else if (auto expr = dynamic_cast<ExprStmt*>(st.get()))
                    collectUnguardedCalls(expr->expr, calls);
                else if (auto bind = dynamic_cast<BindStmt*>(st.get()))
                    collectUnguardedCalls(bind->value, calls);
                else if (auto ret = dynamic_cast<ReturnStmt*>(st.get()))
                    collectUnguardedCalls(ret->value, calls);
                else if (auto as = dynamic_cast<AssertStmt*>(st.get()))
                    collectUnguardedCalls(as->cond, calls);
                else if (auto gv = dynamic_cast<GiveStmt*>(st.get()))
                    collectUnguardedCalls(gv->value, calls);
                else return false; // conditional/loop/try/...: stop
                for (const CallExpr* call : calls) {
                    auto callee = dynamic_cast<VarExpr*>(call->callee.get());
                    if (!callee || !functions.count(callee->name)) continue;
                    const FnInfo& g = functions[callee->name];
                    bool ok = false;
                    auto bound = boundArgs(g.params, call, ok);
                    if (!ok) continue;
                    for (auto& eff : effectiveNeeds(callee->name)) {
                        std::set<std::string> vars;
                        collectVars(eff.first.expr, vars);
                        if (vars.empty()) continue;
                        std::map<std::string, ExprPtr> subst;
                        bool decidable = true;
                        for (auto& v : vars) {
                            auto bit = bound.find(v);
                            if (bit == bound.end()) { decidable = false; break; }
                            bool isDefault = false;
                            for (auto& p : g.params)
                                if (p.name == v &&
                                    p.defaultValue == bit->second)
                                    isDefault = true;
                            if (isDefault &&
                                !constOf(bit->second, ConstEnv{}).known) {
                                decidable = false; break;
                            }
                            LinForm lf = linOf(bit->second, ConstEnv{});
                            if (!lf.known) { decidable = false; break; }
                            for (auto& kv : lf.coeff)
                                if (!paramNames.count(kv.first) ||
                                    assignedParams.count(kv.first))
                                    decidable = false;
                            subst[v] = bit->second;
                        }
                        if (!decidable) continue;
                        ContractClause clause = eff.first;
                        clause.expr = substVars(eff.first.expr, subst);
                        out.push_back({clause, callee->name});
                    }
                }
                std::set<std::string> assigned;
                collectAssignedStmt(st, assigned);
                for (auto& a : assigned)
                    if (paramNames.count(a)) assignedParams.insert(a);
                if (dynamic_cast<ReturnStmt*>(st.get())) return false;
            }
            return true;
        };
        scan(fit->second.body);
        effVisiting.erase(name);
        effCache[name] = out;
        return out;
    }
    bool bodyAssigns(const FnInfo& fn, const std::string& var) {
        if (!fn.body) return false;
        std::set<std::string> assigned;
        collectAssignedStmt(fn.body, assigned);
        return assigned.count(var) > 0;
    }
    // After a statement-level call returns, its needs held for the
    // arguments as passed: guarded(v) needs v > 0 narrows v for
    // what follows. Skipped when the callee (or a lambda it may
    // run) could have reassigned the variable after checking.
    void narrowAfterCall(const FnInfo& fn, const CallExpr* call,
                         const std::string& plainName,
                         Env& env, ConstEnv& cenv,
                         const std::map<std::string, ExprPtr>& extraSubst =
                             {}) {
        bool ok = false;
        auto bound = boundArgs(fn.params, call, ok);
        if (!ok) return;
        std::vector<std::pair<ContractClause, std::string>> clauses;
        if (!plainName.empty()) clauses = effectiveNeeds(plainName);
        else for (auto& cl : fn.needs) clauses.push_back({cl, ""});
        for (auto& eff : clauses) {
            std::set<std::string> vars;
            collectVars(eff.first.expr, vars);
            std::map<std::string, ExprPtr> subst = extraSubst;
            bool decidable = true;
            for (auto& v : vars) {
                if (subst.count(v)) continue;
                auto bit = bound.find(v);
                if (bit == bound.end()) { decidable = false; break; }
                subst[v] = bit->second;
            }
            if (!decidable) continue;
            ExprPtr clause = substVars(eff.first.expr, subst);
            std::set<std::string> clauseVars;
            collectVars(clause, clauseVars);
            bool mayReassign = false;
            for (auto& v : clauseVars) {
                std::string base = v.substr(0, v.find('.'));
                if (capturedAssigned.count(base) ||
                    bodyAssigns(fn, base))
                    mayReassign = true;
                if (!eff.second.empty() && functions.count(eff.second) &&
                    bodyAssigns(functions[eff.second], base))
                    mayReassign = true;
            }
            if (!mayReassign) narrowFromClause(clause, env, cenv);
        }
    }

    // --- Loop invariants -----------------------------------------
    struct AssignSite {
        int kind = 2; // 0: x <- expr, 1: x op= expr, 2: other
        ExprPtr expr;
        std::string bop;
    };
    void collectSitesExpr(const ExprPtr& e, const std::string& var,
                          std::vector<AssignSite>& sites) {
        if (!e) return;
        if (auto asg = dynamic_cast<AssignExpr*>(e.get())) {
            if (auto t = dynamic_cast<VarExpr*>(asg->target.get()))
                if (t->name == var)
                    sites.push_back({1, asg->value, asg->bop});
            collectSitesExpr(asg->value, var, sites);
        } else if (auto bin = dynamic_cast<BinaryExpr*>(e.get())) {
            collectSitesExpr(bin->left, var, sites);
            collectSitesExpr(bin->right, var, sites);
        } else if (auto un = dynamic_cast<UnaryExpr*>(e.get()))
            collectSitesExpr(un->operand, var, sites);
        else if (auto call = dynamic_cast<CallExpr*>(e.get())) {
            collectSitesExpr(call->callee, var, sites);
            for (auto& a : call->args) collectSitesExpr(a.expr, var, sites);
        } else if (auto ter = dynamic_cast<TernaryExpr*>(e.get())) {
            collectSitesExpr(ter->cond, var, sites);
            collectSitesExpr(ter->thenE, var, sites);
            collectSitesExpr(ter->elseE, var, sites);
        } else if (auto lam = dynamic_cast<LambdaExpr*>(e.get())) {
            std::set<std::string> assigned;
            collectAssignedStmt(lam->body, assigned);
            if (assigned.count(var)) sites.push_back({2, nullptr, ""});
        } else if (auto arr = dynamic_cast<ArrayExpr*>(e.get())) {
            for (auto& el : arr->elems) collectSitesExpr(el.expr, var, sites);
        } else if (auto pipe = dynamic_cast<PipeExpr*>(e.get())) {
            collectSitesExpr(pipe->left, var, sites);
            collectSitesExpr(pipe->right, var, sites);
        } else if (auto idx = dynamic_cast<IndexExpr*>(e.get())) {
            collectSitesExpr(idx->object, var, sites);
            collectSitesExpr(idx->index, var, sites);
        } else if (auto fld = dynamic_cast<FieldExpr*>(e.get()))
            collectSitesExpr(fld->object, var, sites);
    }
    void collectSitesStmt(const StmtPtr& st, const std::string& var,
                          std::vector<AssignSite>& sites) {
        if (!st) return;
        if (auto blk = dynamic_cast<BlockStmt*>(st.get())) {
            for (auto& s : blk->stmts) collectSitesStmt(s, var, sites);
        } else if (auto bind = dynamic_cast<BindStmt*>(st.get())) {
            collectSitesExpr(bind->value, var, sites);
            if (auto t = dynamic_cast<VarExpr*>(bind->target.get())) {
                if (t->name == var && bind->op != ":=")
                    sites.push_back({0, bind->value, ""});
                // `:=` shadows in its block; the outer binding the
                // invariant describes is untouched.
            } else collectSitesExpr(bind->target, var, sites);
        } else if (auto expr = dynamic_cast<ExprStmt*>(st.get()))
            collectSitesExpr(expr->expr, var, sites);
        else if (auto ifs = dynamic_cast<IfStmt*>(st.get())) {
            collectSitesExpr(ifs->cond, var, sites);
            collectSitesStmt(ifs->thenB, var, sites);
            collectSitesStmt(ifs->elseB, var, sites);
        } else if (auto wh = dynamic_cast<WhileStmt*>(st.get())) {
            collectSitesExpr(wh->cond, var, sites);
            collectSitesStmt(wh->body, var, sites);
        } else if (auto fr = dynamic_cast<ForRangeStmt*>(st.get())) {
            if (fr->var == var) sites.push_back({2, nullptr, ""});
            collectSitesStmt(fr->body, var, sites);
        } else if (auto fe = dynamic_cast<ForEachStmt*>(st.get())) {
            if (fe->var == var) sites.push_back({2, nullptr, ""});
            for (auto& d : fe->destructure)
                if (d == var) sites.push_back({2, nullptr, ""});
            collectSitesStmt(fe->body, var, sites);
        } else if (auto tc = dynamic_cast<TryCatchStmt*>(st.get())) {
            collectSitesStmt(tc->tryBlock, var, sites);
            if (tc->catchVar == var) sites.push_back({2, nullptr, ""});
            collectSitesStmt(tc->catchBlock, var, sites);
        } else if (auto ret = dynamic_cast<ReturnStmt*>(st.get()))
            collectSitesExpr(ret->value, var, sites);
        else if (auto as = dynamic_cast<AssertStmt*>(st.get()))
            collectSitesExpr(as->cond, var, sites);
        else if (auto gv = dynamic_cast<GiveStmt*>(st.get()))
            collectSitesExpr(gv->value, var, sites);
        else if (auto th = dynamic_cast<ThrowStmt*>(st.get()))
            collectSitesExpr(th->value, var, sites);
        else if (auto def = dynamic_cast<DeferStmt*>(st.get())) {
            std::set<std::string> assigned;
            collectAssignedStmt(def->body, assigned);
            if (assigned.count(var)) sites.push_back({2, nullptr, ""});
        } else if (auto dr = dynamic_cast<DrawStmt*>(st.get()))
            collectSitesStmt(dr->body, var, sites);
        // Nested function/record declarations are a new scope; a
        // captured assignment there is capturedAssigned's concern.
    }
    bool containsRiskyCallExpr(const ExprPtr& e) {
        if (!e) return false;
        if (auto call = dynamic_cast<CallExpr*>(e.get())) {
            std::string name;
            if (auto callee = dynamic_cast<VarExpr*>(call->callee.get()))
                name = callee->name;
            static const std::set<std::string> callbackBuiltins = {
                "map", "filter", "reduce", "sorted", "any", "all"};
            if (!isPureBuiltin(name) || callbackBuiltins.count(name))
                return true;
            if (containsRiskyCallExpr(call->callee)) return true;
            for (auto& a : call->args)
                if (containsRiskyCallExpr(a.expr)) return true;
            return false;
        }
        if (auto bin = dynamic_cast<BinaryExpr*>(e.get()))
            return containsRiskyCallExpr(bin->left) ||
                   containsRiskyCallExpr(bin->right);
        if (auto un = dynamic_cast<UnaryExpr*>(e.get()))
            return containsRiskyCallExpr(un->operand);
        if (auto ter = dynamic_cast<TernaryExpr*>(e.get()))
            return containsRiskyCallExpr(ter->cond) ||
                   containsRiskyCallExpr(ter->thenE) ||
                   containsRiskyCallExpr(ter->elseE);
        if (auto arr = dynamic_cast<ArrayExpr*>(e.get())) {
            for (auto& el : arr->elems)
                if (containsRiskyCallExpr(el.expr)) return true;
        }
        if (auto pipe = dynamic_cast<PipeExpr*>(e.get()))
            return containsRiskyCallExpr(pipe->left) ||
                   containsRiskyCallExpr(pipe->right);
        return false;
    }
    bool containsRiskyCallStmt(const StmtPtr& st) {
        if (!st) return false;
        if (auto blk = dynamic_cast<BlockStmt*>(st.get())) {
            for (auto& s : blk->stmts)
                if (containsRiskyCallStmt(s)) return true;
            return false;
        }
        if (auto expr = dynamic_cast<ExprStmt*>(st.get()))
            return containsRiskyCallExpr(expr->expr);
        if (auto bind = dynamic_cast<BindStmt*>(st.get()))
            return containsRiskyCallExpr(bind->value);
        if (auto ifs = dynamic_cast<IfStmt*>(st.get()))
            return containsRiskyCallExpr(ifs->cond) ||
                   containsRiskyCallStmt(ifs->thenB) ||
                   containsRiskyCallStmt(ifs->elseB);
        if (auto wh = dynamic_cast<WhileStmt*>(st.get()))
            return containsRiskyCallExpr(wh->cond) ||
                   containsRiskyCallStmt(wh->body);
        if (auto fr = dynamic_cast<ForRangeStmt*>(st.get()))
            return containsRiskyCallStmt(fr->body);
        if (auto fe = dynamic_cast<ForEachStmt*>(st.get()))
            return containsRiskyCallExpr(fe->iterable) ||
                   containsRiskyCallStmt(fe->body);
        if (auto tc = dynamic_cast<TryCatchStmt*>(st.get()))
            return containsRiskyCallStmt(tc->tryBlock) ||
                   containsRiskyCallStmt(tc->catchBlock);
        if (auto ret = dynamic_cast<ReturnStmt*>(st.get()))
            return containsRiskyCallExpr(ret->value);
        return false;
    }
    // Environment inside a loop body: names the body assigns lose
    // their pre-loop values, except provable invariants — a
    // counter/accumulator that only moves one way keeps its
    // starting bound (i <- 0; loop i < 10 { ...; i += 1 } has
    // i >= 0 in the body), and a variable only ever assigned
    // values in a known range keeps the hull of start and range.
    Env loopBodyEnv(const Env& env, const ConstEnv& cenv,
                    const std::shared_ptr<BlockStmt>& body,
                    const std::set<std::string>& assigned,
                    const Env& extra) {
        Env e2 = env;
        ConstEnv c2 = cenv;
        eraseNames(e2, c2, assigned);
        for (auto& kv : extra) e2[kv.first] = kv.second;
        bool risky = containsRiskyCallStmt(body);
        for (int pass = 0; pass < 2; pass++) {
            for (auto& var : assigned) {
                if (extra.count(var)) continue;
                if (risky && capturedAssigned.count(var)) continue;
                auto preIt = env.find(var);
                if (preIt == env.end() || !preIt->second.known) continue;
                Interval pre = preIt->second;
                std::vector<AssignSite> sites;
                collectSitesStmt(body, var, sites);
                if (sites.empty()) continue;
                const double INF =
                    std::numeric_limits<double>::infinity();
                bool allInc = true, allDec = true, allHull = true;
                Interval hull = pre;
                for (auto& site : sites) {
                    Interval delta, value;
                    bool hasDelta = false;
                    if (site.kind == 1 && site.bop == "+") {
                        delta = intervalOf(site.expr, e2, c2);
                        hasDelta = delta.known;
                    } else if (site.kind == 1 && site.bop == "-") {
                        Interval d = intervalOf(site.expr, e2, c2);
                        if (d.known) {
                            delta = Interval::range(-d.hi, -d.lo,
                                                    d.hiOpen, d.loOpen);
                            hasDelta = true;
                        }
                    } else if (site.kind == 0) {
                        value = intervalOf(site.expr, e2, c2);
                        if (auto bin = dynamic_cast<BinaryExpr*>(
                                site.expr.get())) {
                            auto isVar = [&](const ExprPtr& x) {
                                auto v = dynamic_cast<VarExpr*>(x.get());
                                return v && v->name == var;
                            };
                            if (bin->op == "+" && isVar(bin->left)) {
                                delta = intervalOf(bin->right, e2, c2);
                                hasDelta = delta.known;
                            } else if (bin->op == "+" && isVar(bin->right)) {
                                delta = intervalOf(bin->left, e2, c2);
                                hasDelta = delta.known;
                            } else if (bin->op == "-" && isVar(bin->left)) {
                                Interval d = intervalOf(bin->right, e2, c2);
                                if (d.known) {
                                    delta = Interval::range(
                                        -d.hi, -d.lo, d.hiOpen, d.loOpen);
                                    hasDelta = true;
                                }
                            }
                        }
                    }
                    if (!hasDelta || delta.lo < 0) allInc = false;
                    if (!hasDelta || delta.hi > 0) allDec = false;
                    if (site.kind == 0 && value.known) {
                        hull.lo = std::min(hull.lo, value.lo);
                        hull.hi = std::max(hull.hi, value.hi);
                        hull.loOpen = hull.loOpen && value.loOpen;
                        hull.hiOpen = hull.hiOpen && value.hiOpen;
                    } else allHull = false;
                }
                Interval invariant;
                if (allInc && allDec) invariant = pre;
                else if (allInc && pre.lo > -INF)
                    invariant = Interval::range(pre.lo, INF, pre.loOpen);
                else if (allDec && pre.hi < INF)
                    invariant = Interval::range(-INF, pre.hi, false,
                                                pre.hiOpen);
                else if (allHull) invariant = hull;
                if (invariant.known) e2[var] = invariant;
            }
        }
        return e2;
    }
    bool hasOwnBreakExpr(const ExprPtr& e) {
        if (!e) return false;
        if (auto match = dynamic_cast<MatchExpr*>(e.get())) {
            for (auto& arm : match->arms)
                if (hasOwnBreakStmt(arm.blockBody)) return true;
        }
        return false;
    }


    void analyzeFunction(const FnInfo& fn) {
        Env env;
        ConstEnv cenv;
        // A method's self satisfies the record's `always` clauses:
        // seed self.field (and bare field, unless a parameter
        // shadows it) ranges so needs/promises/body reasoning can
        // use them.
        if (!fn.recordName.empty() && records.count(fn.recordName)) {
            const RecordInfo& rec = records[fn.recordName];
            Env always = alwaysFieldEnv(rec);
            std::set<std::string> paramNames;
            for (auto& prm : fn.params) paramNames.insert(prm.name);
            env[recKey("self")] = Interval::point(rec.id);
            for (auto& f : rec.fields) {
                auto it = always.find(f);
                if (it == always.end()) continue;
                env[fieldKey("self", f)] = it->second;
                if (!paramNames.count(f)) env[f] = it->second;
            }
        }
        bool contradictory = false;
        for (auto& cl : fn.needs) {
            // Judge each clause against the ones before it: a clause
            // the earlier ones already guarantee checks nothing.
            int t = clauseTruth(cl.expr, env, cenv);
            if (t < 0)
                warn(cl.line, "warning: '" + fn.name + "' can never be called — its needs clause is always false");
            else if (t > 0)
                warn(cl.line, "warning: '" + fn.name + "' needs clause is always true — it checks nothing");
            if (!narrowFromClause(cl.expr, env, cenv)) contradictory = true;
        }
        if (contradictory)
            warn(fn.line, "warning: '" + fn.name + "' needs clauses contradict each other — no argument can satisfy them all");
        for (auto& cl : fn.promises) {
            int t = clauseTruth(cl.expr, env, cenv);
            if (t < 0)
                warn(cl.line, "warning: '" + fn.name + "' promises clause is always false — every return breaks it");
            else if (t > 0 && !mentionsVar(cl.expr, "answer"))
                warn(cl.line, "warning: '" + fn.name + "' promises clause is always true — it checks nothing");
        }
        if (fn.body) {
            // Expression body: the single bare expression is the
            // answer (lambdas and methods included, not only
            // top-level functions).
            if (fn.body->stmts.size() == 1) {
                if (auto expr = dynamic_cast<ExprStmt*>(fn.body->stmts[0].get()))
                    checkReturn(fn, expr->expr, env, cenv, expr->line);
            }
            walkBlock(fn.body, env, cenv, &fn);
        }
    }
    bool mentionsVar(const ExprPtr& e, const std::string& name) {
        if (!e) return false;
        if (auto v = dynamic_cast<VarExpr*>(e.get())) return v->name == name;
        if (auto b = dynamic_cast<BinaryExpr*>(e.get()))
            return mentionsVar(b->left, name) || mentionsVar(b->right, name);
        if (auto u = dynamic_cast<UnaryExpr*>(e.get()))
            return mentionsVar(u->operand, name);
        if (auto c = dynamic_cast<CallExpr*>(e.get())) {
            if (mentionsVar(c->callee, name)) return true;
            for (auto& a : c->args) if (mentionsVar(a.expr, name)) return true;
        }
        return false;
    }
    // Check a return expression against promises, with answer bound
    // to the return value's interval, constant, and linear form.
    void checkReturn(const FnInfo& fn, const ExprPtr& value,
                     const Env& env, const ConstEnv& cenv, int line) {
        if (!value || fn.promises.empty()) return;
        Env renv = env;
        ConstEnv rcenv = cenv;
        Interval iv = intervalOf(value, env, cenv);
        if (iv.known) renv["answer"] = iv;
        Const cv = constOf(value, cenv);
        if (cv.known) rcenv["answer"] = cv;
        LinEnv lenv;
        LinForm lf = linOf(value, cenv);
        if (lf.known) lenv["answer"] = lf;
        // Promises propagation: returning a call whose own promises
        // contradict this function's promises relationally
        // (inc promises answer > x; this promises answer <= x) is
        // provable even when the intervals overlap.
        std::vector<ExprPtr> calleePromises;
        if (auto call = dynamic_cast<CallExpr*>(value.get())) {
            const FnInfo* calleeFn = nullptr;
            std::string plainName;
            if (auto callee = dynamic_cast<VarExpr*>(call->callee.get())) {
                auto it = functions.find(callee->name);
                if (it != functions.end()) {
                    calleeFn = &it->second;
                    plainName = callee->name;
                }
            } else if (auto callee =
                           dynamic_cast<FieldExpr*>(call->callee.get())) {
                if (auto obj = dynamic_cast<VarExpr*>(callee->object.get()))
                    if (const RecordInfo* rec = recordOfVar(env, obj->name)) {
                        auto mit = rec->methods.find(callee->field);
                        if (mit != rec->methods.end())
                            calleeFn = &mit->second;
                    }
            }
            if (calleeFn && !calleeFn->promises.empty()) {
                bool ok = false;
                auto bound = boundArgs(calleeFn->params, call, ok);
                if (ok) {
                    // Only parameters (and answer) may be
                    // substituted; a promise mentioning a closure
                    // global stays unsubstituted and undecidable.
                    std::set<std::string> paramNames;
                    for (auto& prm : calleeFn->params)
                        paramNames.insert(prm.name);
                    for (auto& cl : calleeFn->promises) {
                        std::set<std::string> vars;
                        collectVars(cl.expr, vars);
                        bool decidable = true;
                        std::map<std::string, ExprPtr> subst;
                        for (auto& v : vars) {
                            if (v == "answer") continue;
                            if (!paramNames.count(v) || !bound.count(v)) {
                                decidable = false; break;
                            }
                            subst[v] = bound[v];
                        }
                        if (decidable)
                            calleePromises.push_back(
                                substVars(cl.expr, subst));
                    }
                }
            }
            (void)plainName;
        }
        for (auto& cl : fn.promises) {
            bool bad = clauseTruth(cl.expr, renv, rcenv, &lenv) < 0;
            if (!bad)
                for (auto& cp : calleePromises)
                    if (promisesContradict(cp, cl.expr, cenv)) bad = true;
            if (bad)
                warn(line, "warning: this return in '" + fn.name +
                           "' cannot satisfy its promises clause");
        }
    }
    // Callee promise P (D opP 0) against caller promise Q
    // (E opQ 0), where E is a positive multiple of D plus a
    // constant: decide whether P true forces Q false.
    bool promisesContradict(const ExprPtr& p, const ExprPtr& q,
                            const ConstEnv& cenv) {
        auto pb = dynamic_cast<BinaryExpr*>(p.get());
        auto qb = dynamic_cast<BinaryExpr*>(q.get());
        if (!pb || !qb) return false;
        auto isCmp = [](const std::string& op) {
            return op == "<" || op == "<=" || op == ">" || op == ">=" ||
                   op == "==" || op == "!=";
        };
        if (!isCmp(pb->op) || !isCmp(qb->op)) return false;
        LinForm pl = linOf(pb->left, cenv), pr = linOf(pb->right, cenv);
        LinForm ql = linOf(qb->left, cenv), qr = linOf(qb->right, cenv);
        if (!pl.known || !pr.known || !ql.known || !qr.known) return false;
        auto diff = [](const LinForm& a, const LinForm& b) {
            LinForm d;
            d.known = true;
            d.coeff = a.coeff;
            for (auto& kv : b.coeff) {
                double v = d.coeff[kv.first] - kv.second;
                if (v == 0) d.coeff.erase(kv.first);
                else d.coeff[kv.first] = v;
            }
            d.constant = a.constant - b.constant;
            return d;
        };
        LinForm D = diff(pl, pr), E = diff(ql, qr);
        if (D.coeff.empty() || E.coeff.size() != D.coeff.size())
            return false;
        double k = 0;
        for (auto& kv : D.coeff) {
            auto it = E.coeff.find(kv.first);
            if (it == E.coeff.end()) return false;
            double ratio = it->second / kv.second;
            if (k == 0) k = ratio;
            else if (ratio != k) return false;
        }
        if (k <= 0) return false;
        // P bounds D' = D - D.constant... work with t = D (full
        // form): P is t opP 0, Q is k*(t - D.constant) + E.constant
        // opQ 0, i.e. t opQ' (D.constant - E.constant/k) for
        // order comparisons.
        double bound = D.constant - E.constant / k;
        // Q false region for t, and P true region: contradiction
        // when P's region lies inside Q's false region.
        // Represent regions as (lo, loOpen, hi, hiOpen).
        const double INF = std::numeric_limits<double>::infinity();
        auto region = [&](const std::string& op, double b,
                          double& lo, bool& loOpen,
                          double& hi, bool& hiOpen) {
            lo = -INF; hi = INF; loOpen = hiOpen = false;
            if (op == ">") { lo = b; loOpen = true; }
            else if (op == ">=") { lo = b; }
            else if (op == "<") { hi = b; hiOpen = true; }
            else if (op == "<=") { hi = b; }
            else if (op == "==") { lo = hi = b; }
            else return false; // != is not an interval
            return true;
        };
        double plo, phi, qlo, qhi;
        bool ploOpen, phiOpen, qloOpen, qhiOpen;
        if (!region(pb->op, 0, plo, ploOpen, phi, phiOpen)) return false;
        if (!region(qb->op, bound, qlo, qloOpen, qhi, qhiOpen))
            return false;
        // P region disjoint from Q region?
        if (phi < qlo || (phi == qlo && (phiOpen || qloOpen))) return true;
        if (qhi < plo || (qhi == plo && (qhiOpen || ploOpen))) return true;
        return false;
    }
    // Names assigned anywhere inside a statement/expression, not
    // crossing into a nested function body (its assignments are to
    // its own locals, except captured ones tracked separately).
    void collectAssignedStmt(const StmtPtr& st, std::set<std::string>& out) {
        if (!st) return;
        if (auto b = dynamic_cast<BlockStmt*>(st.get()))
            for (auto& s : b->stmts) collectAssignedStmt(s, out);
        else if (auto bind = dynamic_cast<BindStmt*>(st.get())) {
            if (auto var = dynamic_cast<VarExpr*>(bind->target.get()))
                out.insert(var->name);
            collectAssignedExpr(bind->value, out);
        } else if (auto expr = dynamic_cast<ExprStmt*>(st.get()))
            collectAssignedExpr(expr->expr, out);
        else if (auto ifs = dynamic_cast<IfStmt*>(st.get())) {
            collectAssignedExpr(ifs->cond, out);
            collectAssignedStmt(ifs->thenB, out);
            collectAssignedStmt(ifs->elseB, out);
        } else if (auto wh = dynamic_cast<WhileStmt*>(st.get())) {
            collectAssignedExpr(wh->cond, out);
            collectAssignedStmt(wh->body, out);
        } else if (auto fr = dynamic_cast<ForRangeStmt*>(st.get())) {
            out.insert(fr->var);
            collectAssignedStmt(fr->body, out);
        } else if (auto fe = dynamic_cast<ForEachStmt*>(st.get())) {
            out.insert(fe->var);
            for (auto& d : fe->destructure) out.insert(d);
            collectAssignedStmt(fe->body, out);
        } else if (auto tc = dynamic_cast<TryCatchStmt*>(st.get())) {
            collectAssignedStmt(tc->tryBlock, out);
            collectAssignedStmt(tc->catchBlock, out);
        } else if (auto chk = dynamic_cast<CheckStmt*>(st.get()))
            collectAssignedStmt(chk->body, out);
        else if (auto def = dynamic_cast<DeferStmt*>(st.get()))
            collectAssignedStmt(def->body, out);
        else if (auto dr = dynamic_cast<DrawStmt*>(st.get()))
            collectAssignedStmt(dr->body, out);
        else if (auto ret = dynamic_cast<ReturnStmt*>(st.get()))
            collectAssignedExpr(ret->value, out);
    }
    void collectAssignedExpr(const ExprPtr& e, std::set<std::string>& out) {
        if (!e) return;
        if (auto asg = dynamic_cast<AssignExpr*>(e.get())) {
            if (auto var = dynamic_cast<VarExpr*>(asg->target.get()))
                out.insert(var->name);
            collectAssignedExpr(asg->value, out);
        } else if (auto bin = dynamic_cast<BinaryExpr*>(e.get())) {
            collectAssignedExpr(bin->left, out);
            collectAssignedExpr(bin->right, out);
        } else if (auto un = dynamic_cast<UnaryExpr*>(e.get()))
            collectAssignedExpr(un->operand, out);
        else if (auto call = dynamic_cast<CallExpr*>(e.get())) {
            collectAssignedExpr(call->callee, out);
            for (auto& a : call->args) collectAssignedExpr(a.expr, out);
        } else if (auto ter = dynamic_cast<TernaryExpr*>(e.get())) {
            collectAssignedExpr(ter->cond, out);
            collectAssignedExpr(ter->thenE, out);
            collectAssignedExpr(ter->elseE, out);
        }
        // Lambda bodies are a new scope; capturedAssigned covers them.
    }
    static void eraseNames(Env& env, ConstEnv& cenv,
                           const std::set<std::string>& names) {
        for (const auto& n : names) eraseVarKeys(env, cenv, n);
    }
    static void eraseConsts(ConstEnv& cenv,
                            const std::set<std::string>& names) {
        Env dummy;
        for (const auto& n : names) eraseVarKeys(dummy, cenv, n);
    }
    // A break that exits THIS loop (not a nested loop's, and not
    // one inside a nested function/check/defer).
    bool hasOwnBreakStmt(const StmtPtr& st) {
        if (!st) return false;
        if (dynamic_cast<BreakStmt*>(st.get())) return true;
        if (auto blk = dynamic_cast<BlockStmt*>(st.get())) {
            for (auto& s : blk->stmts)
                if (hasOwnBreakStmt(s)) return true;
            return false;
        }
        if (auto ifs = dynamic_cast<IfStmt*>(st.get()))
            return hasOwnBreakStmt(ifs->thenB) ||
                   hasOwnBreakStmt(ifs->elseB);
        if (auto tc = dynamic_cast<TryCatchStmt*>(st.get()))
            return hasOwnBreakStmt(tc->tryBlock) ||
                   hasOwnBreakStmt(tc->catchBlock);
        if (auto expr = dynamic_cast<ExprStmt*>(st.get()))
            return hasOwnBreakExpr(expr->expr);
        if (auto bind = dynamic_cast<BindStmt*>(st.get()))
            return hasOwnBreakExpr(bind->value);
        if (auto dr = dynamic_cast<DrawStmt*>(st.get()))
            return hasOwnBreakStmt(dr->body);
        return false;
    }
    bool mayMutateFieldsExpr(const ExprPtr& e) {
        if (!e) return false;
        if (auto asg = dynamic_cast<AssignExpr*>(e.get())) {
            if (dynamic_cast<FieldExpr*>(asg->target.get())) return true;
            return mayMutateFieldsExpr(asg->value);
        }
        if (auto bin = dynamic_cast<BinaryExpr*>(e.get()))
            return mayMutateFieldsExpr(bin->left) ||
                   mayMutateFieldsExpr(bin->right);
        if (auto un = dynamic_cast<UnaryExpr*>(e.get()))
            return mayMutateFieldsExpr(un->operand);
        if (auto call = dynamic_cast<CallExpr*>(e.get())) {
            for (auto& a : call->args)
                if (mayMutateFieldsExpr(a.expr)) return true;
            return mayMutateFieldsExpr(call->callee);
        }
        if (auto ter = dynamic_cast<TernaryExpr*>(e.get()))
            return mayMutateFieldsExpr(ter->thenE) ||
                   mayMutateFieldsExpr(ter->elseE);
        if (auto arr = dynamic_cast<ArrayExpr*>(e.get())) {
            for (auto& el : arr->elems)
                if (mayMutateFieldsExpr(el.expr)) return true;
        }
        return false;
    }
    // Could executing this statement change a record field (direct
    // field assignment, or a call that may mutate through an
    // alias)? Then field intervals from before it expire after it,
    // even when it ran inside a branch/loop copy of the env.
    bool mayMutateFields(const StmtPtr& st) {
        if (!st) return false;
        if (containsRiskyCallStmt(st)) return true;
        if (auto blk = dynamic_cast<BlockStmt*>(st.get())) {
            for (auto& s2 : blk->stmts)
                if (mayMutateFields(s2)) return true;
            return false;
        }
        if (auto bind = dynamic_cast<BindStmt*>(st.get()))
            return dynamic_cast<FieldExpr*>(bind->target.get()) ||
                   mayMutateFieldsExpr(bind->value);
        if (auto expr = dynamic_cast<ExprStmt*>(st.get()))
            return mayMutateFieldsExpr(expr->expr);
        if (auto ifs = dynamic_cast<IfStmt*>(st.get()))
            return mayMutateFields(ifs->thenB) ||
                   mayMutateFields(ifs->elseB);
        if (auto wh = dynamic_cast<WhileStmt*>(st.get()))
            return mayMutateFields(wh->body);
        if (auto fr = dynamic_cast<ForRangeStmt*>(st.get()))
            return mayMutateFields(fr->body);
        if (auto fe = dynamic_cast<ForEachStmt*>(st.get()))
            return mayMutateFields(fe->body);
        if (auto tc = dynamic_cast<TryCatchStmt*>(st.get()))
            return mayMutateFields(tc->tryBlock) ||
                   mayMutateFields(tc->catchBlock);
        if (auto chk = dynamic_cast<CheckStmt*>(st.get()))
            return mayMutateFields(chk->body);
        if (auto dr = dynamic_cast<DrawStmt*>(st.get()))
            return mayMutateFields(dr->body);
        if (auto ret = dynamic_cast<ReturnStmt*>(st.get()))
            return mayMutateFieldsExpr(ret->value);
        return false;
    }
    // Effective field value expressions of a construction:
    // explicit fields win, then a same-record spread's fields,
    // then defaults (only when no spread could supply the field).
    std::map<std::string, ExprPtr> constructionFieldExprs(
            const RecordInfo& rec, const RecordConstructExpr* rc,
            const Env& env) {
        std::map<std::string, ExprPtr> out;
        for (auto& f : rec.fields) {
            bool found = false;
            for (auto& given : rc->fields)
                if (given.first == f) { out[f] = given.second; found = true; }
            if (found) continue;
            for (auto& sp : rc->spreads) {
                if (auto var = dynamic_cast<VarExpr*>(sp.get())) {
                    const RecordInfo* src = recordOfVar(env, var->name);
                    if (src && src->id == rec.id)
                        out[f] = std::make_shared<FieldExpr>(
                            sp, f, false, rc->line);
                }
            }
            if (out.count(f)) continue;
            if (rc->spreads.empty() && rec.defaults.count(f))
                out[f] = rec.defaults.at(f);
        }
        return out;
    }
    // Seed recKey + field intervals for a variable bound to a
    // record value; fieldExprs may be empty (unknown fields keep
    // only their `always` ranges, which construction guarantees).
    void seedRecordVar(Env& env, ConstEnv& cenv, const std::string& var,
                       const RecordInfo& rec,
                       const std::map<std::string, ExprPtr>& fieldExprs,
                       const Env& baseEnv, const ConstEnv& baseCenv) {
        env[recKey(var)] = Interval::point(rec.id);
        Env always = alwaysFieldEnv(rec);
        for (auto& f : rec.fields) {
            Interval iv;
            auto ait = always.find(f);
            if (ait != always.end()) iv = ait->second;
            auto eit = fieldExprs.find(f);
            if (eit != fieldExprs.end()) {
                Interval given = intervalOf(eit->second, baseEnv, baseCenv);
                if (given.known) iv = intersectIv(iv, given);
                // A constant that breaks `always` never lands in
                // the field (construction throws first).
                Const cv = constOf(eit->second, baseCenv);
                if (cv.known && !(iv.known && iv.empty()))
                    cenv[fieldKey(var, f)] = cv;
            }
            // An empty intersection means the given value breaks
            // `always` and construction throws; if construction
            // succeeded, the field still holds its always range.
            if (iv.known && iv.empty() && ait != always.end())
                iv = ait->second;
            if (iv.known && !iv.empty()) env[fieldKey(var, f)] = iv;
        }
    }

    void walkBlock(const std::shared_ptr<BlockStmt>& block, Env env,
                   ConstEnv cenv, const FnInfo* fn) {
        if (!block) return;
        for (auto& st : block->stmts) walkStmt(st, env, cenv, fn);
    }
    void walkStmt(const StmtPtr& st, Env& env, ConstEnv& cenv, const FnInfo* fn) {
        if (!st) return;
        if (auto b = dynamic_cast<BlockStmt*>(st.get())) {
            Env e2 = env; ConstEnv c2 = cenv;
            for (auto& s : b->stmts) walkStmt(s, e2, c2, fn);
            // Assignments inside may or may not be to outer names
            // (shadowing): afterwards those names are unknown.
            std::set<std::string> assigned;
            collectAssignedStmt(st, assigned);
            eraseNames(env, cenv, assigned);
            if (mayMutateFields(st)) expireFieldIntervals(env, cenv);
        } else if (auto bind = dynamic_cast<BindStmt*>(st.get())) {
            walkExpr(bind->value, env, cenv, fn);
            if (auto var = dynamic_cast<VarExpr*>(bind->target.get())) {
                Interval iv = intervalOf(bind->value, env, cenv);
                Const cv = constOf(bind->value, cenv);
                // Record value being bound: a construction, or an
                // alias of a variable of known record type.
                const RecordInfo* rec = nullptr;
                std::map<std::string, ExprPtr> fieldExprs;
                Env baseEnv = env;
                ConstEnv baseCenv = cenv;
                if (auto rc = dynamic_cast<RecordConstructExpr*>(
                        bind->value.get())) {
                    if (rc->qualifier.empty() && records.count(rc->typeName)) {
                        rec = &records[rc->typeName];
                        fieldExprs = constructionFieldExprs(*rec, rc, env);
                    }
                } else if (auto src = dynamic_cast<VarExpr*>(
                               bind->value.get())) {
                    rec = recordOfVar(env, src->name);
                    if (rec)
                        for (auto& f : rec->fields)
                            fieldExprs[f] = std::make_shared<FieldExpr>(
                                bind->value, f, false, bind->line);
                }
                // Statement-level call: its needs held for the
                // arguments as passed (before this binding lands).
                const FnInfo* calleeFn = nullptr;
                std::string plainName;
                std::map<std::string, ExprPtr> extraSubst;
                if (auto call = dynamic_cast<CallExpr*>(bind->value.get())) {
                    if (auto callee = dynamic_cast<VarExpr*>(
                            call->callee.get())) {
                        auto it = functions.find(callee->name);
                        if (it != functions.end()) {
                            calleeFn = &it->second;
                            plainName = callee->name;
                        }
                    } else if (auto callee = dynamic_cast<FieldExpr*>(
                                   call->callee.get())) {
                        if (auto obj = dynamic_cast<VarExpr*>(
                                callee->object.get()))
                            if (const RecordInfo* r =
                                    recordOfVar(env, obj->name)) {
                                auto mit = r->methods.find(callee->field);
                                if (mit != r->methods.end()) {
                                    calleeFn = &mit->second;
                                    for (auto& f : r->fields)
                                        extraSubst[fieldKey("self", f)] =
                                            std::make_shared<FieldExpr>(
                                                callee->object, f, false,
                                                bind->line);
                                }
                            }
                    }
                    if (calleeFn)
                        narrowAfterCall(*calleeFn, call, plainName,
                                        env, cenv, extraSubst);
                }
                eraseVarKeys(env, cenv, var->name);
                if (iv.known) env[var->name] = iv;
                if (cv.known) cenv[var->name] = cv;
                if (rec)
                    seedRecordVar(env, cenv, var->name, *rec, fieldExprs,
                                  baseEnv, baseCenv);
                // Promises narrow the bound result relationally:
                // y := inc(x) with promises answer > x.
                if (calleeFn && !calleeFn->promises.empty()) {
                    if (auto call = dynamic_cast<CallExpr*>(
                            bind->value.get())) {
                        bool ok = false;
                        auto bound = boundArgs(calleeFn->params, call, ok);
                        if (ok) {
                            std::set<std::string> paramNames;
                            for (auto& prm : calleeFn->params)
                                paramNames.insert(prm.name);
                            for (auto& cl : calleeFn->promises) {
                                std::set<std::string> vars;
                                collectVars(cl.expr, vars);
                                std::map<std::string, ExprPtr> subst =
                                    extraSubst;
                                subst["answer"] = bind->target;
                                bool decidable = true;
                                for (auto& v : vars) {
                                    if (v == "answer" ||
                                        subst.count(v)) continue;
                                    if (!paramNames.count(v) ||
                                        !bound.count(v)) {
                                        decidable = false; break;
                                    }
                                    subst[v] = bound[v];
                                }
                                if (decidable)
                                    narrowFromClause(
                                        substVars(cl.expr, subst),
                                        env, cenv);
                            }
                        }
                    }
                }
            } else if (auto fld = dynamic_cast<FieldExpr*>(
                           bind->target.get())) {
                // Field assignment: check `always` with the new
                // value and the other fields' known ranges.
                if (auto obj = dynamic_cast<VarExpr*>(fld->object.get())) {
                    if (const RecordInfo* rec =
                            recordOfVar(env, obj->name)) {
                        std::map<std::string, ExprPtr> fieldExprs;
                        fieldExprs[fld->field] = bind->value;
                        for (auto& f : rec->fields)
                            if (f != fld->field)
                                fieldExprs[f] =
                                    std::make_shared<FieldExpr>(
                                        fld->object, f, false, bind->line);
                        checkAlways(*rec, fieldExprs, env, cenv,
                                    bind->line,
                                    "this assignment to '" + obj->name +
                                    "." + fld->field + "'");
                        Interval iv = intervalOf(bind->value, env, cenv);
                        Const cv = constOf(bind->value, cenv);
                        // Aliases may hold the same record: other
                        // field intervals expire to `always` ranges.
                        expireFieldIntervals(env, cenv);
                        Env always = alwaysFieldEnv(*rec);
                        Interval merged;
                        auto ait = always.find(fld->field);
                        if (ait != always.end()) merged = ait->second;
                        if (iv.known) merged = intersectIv(merged, iv);
                        bool breaksAlways =
                            merged.known && merged.empty();
                        if (breaksAlways && ait != always.end())
                            merged = ait->second;
                        if (merged.known && !merged.empty())
                            env[fieldKey(obj->name, fld->field)] = merged;
                        if (cv.known && !breaksAlways)
                            cenv[fieldKey(obj->name, fld->field)] = cv;
                    } else expireFieldIntervals(env, cenv);
                } else expireFieldIntervals(env, cenv);
            } else {
                walkExpr(bind->target, env, cenv, fn);
            }
        } else if (auto decl = dynamic_cast<FuncDeclStmt*>(st.get())) {
            FnInfo info{decl->name, decl->params, decl->needs, decl->promises,
                        decl->body, decl->line, ""};
            functions[decl->name] = info;
            collectAssignedStmt(decl->body, fnAssigned);
            eraseVarKeys(env, cenv, decl->name);
            analyzeFunction(info);
        } else if (auto rec = dynamic_cast<RecordDeclStmt*>(st.get())) {
            registerRecord(rec);
            // always invariants: constant-false, redundant, or
            // contradictory clauses, judged against the field
            // ranges earlier clauses guarantee (bare and self.
            // spellings synced).
            Env renv; ConstEnv rcenv;
            bool contradictory = false;
            for (auto& cl : rec->always) {
                int t = clauseTruth(cl.expr, renv, rcenv);
                if (t < 0)
                    warn(cl.line, "warning: record '" + rec->name +
                         "' always clause is always false — no value can "
                         "ever satisfy it");
                else if (t > 0)
                    warn(cl.line, "warning: record '" + rec->name +
                         "' always clause is always true given the "
                         "clauses before it — it checks nothing");
                if (!narrowFromClause(cl.expr, renv, rcenv))
                    contradictory = true;
                for (auto& f : rec->fields) {
                    Interval iv;
                    auto bare = renv.find(f.first);
                    auto self = renv.find(fieldKey("self", f.first));
                    if (bare != renv.end()) iv = bare->second;
                    if (self != renv.end())
                        iv = intersectIv(iv, self->second);
                    if (iv.known) {
                        if (iv.empty()) contradictory = true;
                        renv[f.first] = iv;
                        renv[fieldKey("self", f.first)] = iv;
                    }
                }
            }
            if (contradictory)
                warn(rec->line, "warning: record '" + rec->name +
                     "' always clauses contradict each other — no value "
                     "can satisfy them all");
            // Field defaults that provably break `always`: any
            // construction omitting that field can never succeed.
            if (!rec->defaults.empty() && records.count(rec->name)) {
                std::map<std::string, ExprPtr> defaults;
                for (auto& d : rec->defaults) defaults[d.first] = d.second;
                checkAlways(records[rec->name], defaults, env, cenv,
                            rec->line,
                            "record '" + rec->name + "' field defaults");
            }
            eraseVarKeys(env, cenv, rec->name);
            for (auto& m : rec->methods) {
                if (!m) continue;
                collectAssignedStmt(m->body, fnAssigned);
                FnInfo info{rec->name + "." + m->name, methodParams(m->params), m->needs,
                            m->promises, m->body, rec->line, rec->name};
                analyzeFunction(info);
            }
        } else if (auto impl = dynamic_cast<ImplStmt*>(st.get())) {
            registerImpl(impl);
            for (auto& m : impl->methods) {
                if (!m) continue;
                collectAssignedStmt(m->body, fnAssigned);
                FnInfo info{impl->typeName + "." + m->name, methodParams(m->params), m->needs,
                            m->promises, m->body, impl->line, impl->typeName};
                analyzeFunction(info);
            }
        } else if (auto ret = dynamic_cast<ReturnStmt*>(st.get())) {
            walkExpr(ret->value, env, cenv, fn);
            if (fn) checkReturn(*fn, ret->value, env, cenv, ret->line);
        } else if (auto expr = dynamic_cast<ExprStmt*>(st.get())) {
            walkExpr(expr->expr, env, cenv, fn);
            // Statement-level call: its needs held for the
            // arguments as passed, narrowing what follows.
            if (auto call = dynamic_cast<CallExpr*>(expr->expr.get())) {
                if (auto callee = dynamic_cast<VarExpr*>(
                        call->callee.get())) {
                    auto it = functions.find(callee->name);
                    if (it != functions.end())
                        narrowAfterCall(it->second, call, callee->name,
                                        env, cenv);
                } else if (auto callee = dynamic_cast<FieldExpr*>(
                               call->callee.get())) {
                    if (auto obj = dynamic_cast<VarExpr*>(
                            callee->object.get()))
                        if (const RecordInfo* r =
                                recordOfVar(env, obj->name)) {
                            auto mit = r->methods.find(callee->field);
                            if (mit != r->methods.end()) {
                                std::map<std::string, ExprPtr> extra;
                                for (auto& f : r->fields)
                                    extra[fieldKey("self", f)] =
                                        std::make_shared<FieldExpr>(
                                            callee->object, f, false,
                                            expr->line);
                                narrowAfterCall(mit->second, call, "",
                                                env, cenv, extra);
                            }
                        }
                }
            }
        } else if (auto ifs = dynamic_cast<IfStmt*>(st.get())) {
            walkExpr(ifs->cond, env, cenv, fn);
            Env e2 = env; ConstEnv c2 = cenv;
            narrowFromClause(ifs->cond, e2, c2, true);
            walkBlock(ifs->thenB, e2, c2, fn);
            if (ifs->elseB) {
                Env e3 = env; ConstEnv c3 = cenv;
                narrowFromClause(ifs->cond, e3, c3, false);
                walkStmt(ifs->elseB, e3, c3, fn);
            }
            std::set<std::string> assigned;
            collectAssignedStmt(ifs->thenB, assigned);
            collectAssignedStmt(ifs->elseB, assigned);
            eraseNames(env, cenv, assigned);
            if (mayMutateFields(ifs->thenB) ||
                mayMutateFields(ifs->elseB))
                expireFieldIntervals(env, cenv);
        } else if (auto wh = dynamic_cast<WhileStmt*>(st.get())) {
            // On iteration two, names the body assigns no longer
            // hold their pre-loop values — except provable loop
            // invariants (a one-way counter/accumulator keeps its
            // starting bound). Judge condition and body under the
            // invariant env, narrowed by the condition.
            std::set<std::string> assigned, condAssigned;
            collectAssignedStmt(wh->body, assigned);
            collectAssignedExpr(wh->cond, condAssigned);
            Env e2 = loopBodyEnv(env, cenv, wh->body, assigned, {});
            ConstEnv c2 = cenv;
            eraseConsts(c2, assigned);
            eraseNames(e2, c2, condAssigned);
            walkExpr(wh->cond, e2, c2, fn);
            narrowFromClause(wh->cond, e2, c2, true);
            walkBlock(wh->body, e2, c2, fn);
            assigned.insert(condAssigned.begin(), condAssigned.end());
            eraseNames(env, cenv, assigned);
            if (mayMutateFields(wh->body))
                expireFieldIntervals(env, cenv);
            // Normal exit means the condition just answered false
            // (a break could leave it true, so it blocks this).
            if (!hasOwnBreakStmt(wh->body))
                narrowFromClause(wh->cond, env, cenv, false);
        } else if (auto fr = dynamic_cast<ForRangeStmt*>(st.get())) {
            walkExpr(fr->start, env, cenv, fn);
            walkExpr(fr->end, env, cenv, fn);
            if (fr->step) walkExpr(fr->step, env, cenv, fn);
            std::set<std::string> assigned;
            collectAssignedStmt(fr->body, assigned);
            // Loop variable range from bounds, step direction, and
            // inclusivity; a provably empty range leaves it unknown
            // rather than inventing warnings in dead code.
            Interval a = intervalOf(fr->start, env, cenv);
            Interval b = intervalOf(fr->end, env, cenv);
            Interval step = fr->step ? intervalOf(fr->step, env, cenv)
                                     : Interval::point(1);
            Interval varIv;
            if (a.known && b.known && step.known && step.lo > 0) {
                bool empty = fr->inclusive ? a.lo > b.hi : a.lo >= b.hi;
                if (!empty)
                    varIv = Interval::range(a.lo, b.hi, a.loOpen,
                                            !fr->inclusive || b.hiOpen);
            } else if (a.known && b.known && step.known && step.hi < 0) {
                bool empty = fr->inclusive ? a.hi < b.lo : a.hi <= b.lo;
                if (!empty)
                    varIv = Interval::range(b.lo, a.hi,
                                            !fr->inclusive || b.loOpen,
                                            a.hiOpen);
            } else if (a.known && b.known) {
                varIv = Interval::range(std::min(a.lo, b.lo),
                                        std::max(a.hi, b.hi));
            }
            Env extra;
            if (varIv.known) extra[fr->var] = varIv;
            Env e2 = loopBodyEnv(env, cenv, fr->body, assigned, extra);
            ConstEnv c2 = cenv;
            eraseConsts(c2, assigned);
            c2.erase(fr->var);
            if (!varIv.known) e2.erase(fr->var);
            walkBlock(fr->body, e2, c2, fn);
            assigned.insert(fr->var);
            eraseNames(env, cenv, assigned);
            if (mayMutateFields(fr->body))
                expireFieldIntervals(env, cenv);
        } else if (auto fe = dynamic_cast<ForEachStmt*>(st.get())) {
            walkExpr(fe->iterable, env, cenv, fn);
            std::set<std::string> assigned;
            collectAssignedStmt(fe->body, assigned);
            // Element range when the iterable is a literal range,
            // array, or set of known numbers.
            Interval varIv;
            if (auto rng = dynamic_cast<RangeExpr*>(fe->iterable.get())) {
                Interval a = intervalOf(rng->start, env, cenv);
                Interval b = intervalOf(rng->end, env, cenv);
                if (a.known && b.known && a.hi <= b.lo)
                    varIv = Interval::range(a.lo, b.hi, a.loOpen,
                                            !rng->inclusive || b.hiOpen);
                else if (a.known && b.known && b.hi <= a.lo)
                    varIv = Interval::range(b.lo, a.hi,
                                            !rng->inclusive || b.loOpen,
                                            a.hiOpen);
                else if (a.known && b.known)
                    varIv = Interval::range(std::min(a.lo, b.lo),
                                            std::max(a.hi, b.hi));
            } else if (auto arr = dynamic_cast<ArrayExpr*>(
                           fe->iterable.get())) {
                bool all = !arr->elems.empty();
                for (auto& el : arr->elems) {
                    Interval iv = el.spread ? Interval{}
                        : intervalOf(el.expr, env, cenv);
                    if (!iv.known) { all = false; break; }
                    if (!varIv.known) varIv = iv;
                    else {
                        varIv.lo = std::min(varIv.lo, iv.lo);
                        varIv.hi = std::max(varIv.hi, iv.hi);
                    }
                }
                if (!all) varIv = Interval{};
            } else if (auto set = dynamic_cast<SetLiteralExpr*>(
                           fe->iterable.get())) {
                bool all = !set->elems.empty();
                for (auto& el : set->elems) {
                    Interval iv = intervalOf(el, env, cenv);
                    if (!iv.known) { all = false; break; }
                    if (!varIv.known) varIv = iv;
                    else {
                        varIv.lo = std::min(varIv.lo, iv.lo);
                        varIv.hi = std::max(varIv.hi, iv.hi);
                    }
                }
                if (!all) varIv = Interval{};
            }
            Env extra;
            if (varIv.known && fe->destructure.empty())
                extra[fe->var] = varIv;
            Env e2 = loopBodyEnv(env, cenv, fe->body, assigned, extra);
            ConstEnv c2 = cenv;
            eraseConsts(c2, assigned);
            if (!varIv.known || !fe->destructure.empty())
                e2.erase(fe->var);
            c2.erase(fe->var);
            for (auto& d : fe->destructure) { e2.erase(d); c2.erase(d); }
            walkBlock(fe->body, e2, c2, fn);
            assigned.insert(fe->var);
            for (auto& d : fe->destructure) assigned.insert(d);
            eraseNames(env, cenv, assigned);
            if (mayMutateFields(fe->body))
                expireFieldIntervals(env, cenv);
        } else if (auto tc = dynamic_cast<TryCatchStmt*>(st.get())) {
            // The catch block runs when the try block may have
            // stopped anywhere: judge it from the pre-try env, not
            // from narrowings the try block earned along the way.
            Env preEnv = env; ConstEnv preCenv = cenv;
            walkBlock(tc->tryBlock, env, cenv, fn);
            Env e2 = preEnv; ConstEnv c2 = preCenv;
            std::set<std::string> tryAssigned;
            collectAssignedStmt(tc->tryBlock, tryAssigned);
            eraseNames(e2, c2, tryAssigned);
            if (mayMutateFields(tc->tryBlock))
                expireFieldIntervals(e2, c2);
            e2.erase(tc->catchVar); c2.erase(tc->catchVar);
            walkBlock(tc->catchBlock, e2, c2, fn);
            std::set<std::string> assigned;
            collectAssignedStmt(tc->tryBlock, assigned);
            collectAssignedStmt(tc->catchBlock, assigned);
            eraseNames(env, cenv, assigned);
            if (mayMutateFields(tc->tryBlock) ||
                mayMutateFields(tc->catchBlock))
                expireFieldIntervals(env, cenv);
        } else if (auto chk = dynamic_cast<CheckStmt*>(st.get())) {
            walkBlock(chk->body, env, cenv, fn);
            std::set<std::string> assigned;
            collectAssignedStmt(chk->body, assigned);
            eraseNames(env, cenv, assigned);
            if (mayMutateFields(chk->body))
                expireFieldIntervals(env, cenv);
        } else if (auto def = dynamic_cast<DeferStmt*>(st.get())) {
            // A defer runs at scope exit, when locals may hold
            // anything: judge it with no interval knowledge.
            Env e2; ConstEnv c2;
            walkStmt(def->body, e2, c2, fn);
        } else if (auto as = dynamic_cast<AssertStmt*>(st.get())) {
            walkExpr(as->cond, env, cenv, fn);
            narrowFromClause(as->cond, env, cenv, true);
        } else if (auto th = dynamic_cast<ThrowStmt*>(st.get())) {
            walkExpr(th->value, env, cenv, fn);
        } else if (auto gv = dynamic_cast<GiveStmt*>(st.get())) {
            walkExpr(gv->value, env, cenv, fn);
        } else if (auto dr = dynamic_cast<DrawStmt*>(st.get())) {
            if (dr->width) walkExpr(dr->width, env, cenv, fn);
            if (dr->height) walkExpr(dr->height, env, cenv, fn);
            // The draw body runs repeatedly: same invariant
            // reasoning as a loop body.
            std::set<std::string> assigned;
            collectAssignedStmt(dr->body, assigned);
            Env e2 = loopBodyEnv(env, cenv, dr->body, assigned, {});
            ConstEnv c2 = cenv;
            eraseConsts(c2, assigned);
            walkBlock(dr->body, e2, c2, fn);
            eraseNames(env, cenv, assigned);
            if (mayMutateFields(dr->body))
                expireFieldIntervals(env, cenv);
        } else if (dynamic_cast<ImportStmt*>(st.get())) {
            // An import may bind (or rebind) names in this scope.
            env.clear();
            cenv.clear();
        } else if (auto bo = dynamic_cast<BorrowStmt*>(st.get())) {
            eraseVarKeys(env, cenv, bo->asName);
        } else if (auto en = dynamic_cast<EnumDeclStmt*>(st.get())) {
            eraseVarKeys(env, cenv, en->name);
        } else if (auto tr = dynamic_cast<TraitDeclStmt*>(st.get())) {
            eraseVarKeys(env, cenv, tr->name);
            for (auto& m : tr->methods)
                if (m.defaultFn)
                    collectAssignedStmt(m.defaultFn->body, fnAssigned);
        }
    }
    static bool isPureBuiltin(const std::string& name) {
        static const std::set<std::string> pure = {
            "print", "len", "type", "str", "num", "bool", "abs", "floor",
            "ceil", "round", "sqrt", "min", "max", "pow", "sin", "cos",
            "tan", "log", "exp", "keys", "values", "has", "contains",
            "upper", "lower", "trim", "chars", "join", "split", "sorted",
            "reversed", "sum", "any", "all", "map", "filter", "reduce",
            "args", "peek", "int", "bigint", "decimal", "is_empty",
        };
        return pure.count(name) > 0;
    }
    void walkExpr(const ExprPtr& e, Env& env, ConstEnv& cenv,
                  const FnInfo* fn) {
        if (!e) return;
        if (auto call = dynamic_cast<CallExpr*>(e.get())) {
            // Call-site needs check for a known plain function or
            // record method, positional and named arguments,
            // defaults filling gaps, and needs clauses passed on
            // through the callee's own unguarded calls. Argument
            // ranges are captured in evaluation order, before each
            // argument is walked, so an earlier argument's call
            // cannot leave a stale range for a later one.
            std::string calleeName;
            const FnInfo* calleeFn = nullptr;
            std::string plainName;
            Env selfFields;
            if (auto callee = dynamic_cast<VarExpr*>(call->callee.get())) {
                calleeName = callee->name;
                auto it = functions.find(callee->name);
                if (it != functions.end()) {
                    calleeFn = &it->second;
                    plainName = callee->name;
                }
            } else if (auto callee = dynamic_cast<FieldExpr*>(
                           call->callee.get())) {
                if (auto obj = dynamic_cast<VarExpr*>(
                        callee->object.get()))
                    if (const RecordInfo* rec =
                            recordOfVar(env, obj->name)) {
                        auto mit = rec->methods.find(callee->field);
                        if (mit != rec->methods.end()) {
                            calleeFn = &mit->second;
                            Env always = alwaysFieldEnv(*rec);
                            for (auto& f : rec->fields) {
                                Interval iv;
                                auto ait = always.find(f);
                                if (ait != always.end()) iv = ait->second;
                                auto fit2 = env.find(
                                    fieldKey(obj->name, f));
                                if (fit2 != env.end())
                                    iv = intersectIv(iv, fit2->second);
                                if (iv.known && !iv.empty()) {
                                    selfFields[fieldKey("self", f)] = iv;
                                    selfFields[f] = iv;
                                }
                            }
                        }
                    }
            }
            struct ArgInfo {
                Interval iv;
                Const cv;
                LinForm lf;
            };
            std::map<std::string, ArgInfo> argInfos;
            bool spread = false;
            walkExpr(call->callee, env, cenv, fn);
            size_t positional = 0;
            for (auto& a : call->args) {
                if (a.spread) spread = true;
                if (calleeFn && !a.spread) {
                    std::string pname;
                    if (!a.name.empty()) pname = a.name;
                    else if (positional < calleeFn->params.size())
                        pname = calleeFn->params[positional].name;
                    if (!pname.empty()) {
                        ArgInfo info;
                        info.iv = intervalOf(a.expr, env, cenv);
                        info.cv = constOf(a.expr, cenv);
                        info.lf = linOf(a.expr, cenv);
                        argInfos[pname] = info;
                    }
                }
                if (a.name.empty()) positional++;
                walkExpr(a.expr, env, cenv, fn);
            }
            if (calleeFn && !spread) {
                Env penv = selfFields;
                ConstEnv pcenv;
                LinEnv lenv;
                for (auto& prm : calleeFn->params) {
                    auto ait = argInfos.find(prm.name);
                    if (ait != argInfos.end()) {
                        if (ait->second.iv.known)
                            penv[prm.name] = ait->second.iv;
                        else penv.erase(prm.name);
                        if (ait->second.cv.known)
                            pcenv[prm.name] = ait->second.cv;
                        if (ait->second.lf.known)
                            lenv[prm.name] = ait->second.lf;
                    } else if (prm.defaultValue) {
                        // Defaults evaluate in the callee's
                        // closure: only constants are known here.
                        Const cv = constOf(prm.defaultValue, ConstEnv{});
                        if (cv.known) {
                            pcenv[prm.name] = cv;
                            if (cv.kind == 0)
                                penv[prm.name] =
                                    Interval::point(cv.num);
                        }
                    }
                }
                std::vector<std::pair<ContractClause, std::string>>
                    clauses;
                if (!plainName.empty())
                    clauses = effectiveNeeds(plainName);
                else
                    for (auto& cl : calleeFn->needs)
                        clauses.push_back({cl, ""});
                std::string display = plainName.empty()
                    ? calleeFn->name : plainName;
                for (auto& eff : clauses) {
                    if (clauseTruth(eff.first.expr, penv, pcenv,
                                    &lenv) < 0) {
                        if (eff.second.empty())
                            warn(call->line, "warning: this call to '" +
                                 display + "' provably breaks its "
                                 "needs clause");
                        else
                            warn(call->line, "warning: this call to '" +
                                 display + "' provably breaks a needs "
                                 "clause it passes on to '" +
                                 eff.second + "'");
                    }
                }
            }
            // A call may change globals (top level: every tracked
            // name), captured bindings, or record fields through
            // an alias (inside a function). Pure builtins change
            // nothing; callback builtins may run a lambda that does.
            static const std::set<std::string> callbackBuiltins = {
                "map", "filter", "reduce", "sorted", "any", "all"};
            if (!isPureBuiltin(calleeName) ||
                callbackBuiltins.count(calleeName)) {
                if (!fn) {
                    // Top level: a call rebinds only names some
                    // known function/method/lambda assigns; other
                    // bindings (and record types) survive, though
                    // record fields may have mutated through an
                    // alias and fall back to their always ranges.
                    std::set<std::string> mayRebind = fnAssigned;
                    mayRebind.insert(capturedAssigned.begin(),
                                     capturedAssigned.end());
                    eraseNames(env, cenv, mayRebind);
                    expireFieldIntervals(env, cenv);
                } else {
                    eraseNames(env, cenv, capturedAssigned);
                    expireFieldIntervals(env, cenv);
                }
            }
        } else if (auto lam = dynamic_cast<LambdaExpr*>(e.get())) {
            std::set<std::string> assigned;
            collectAssignedStmt(lam->body, assigned);
            for (const auto& n : assigned) capturedAssigned.insert(n);
            FnInfo info{"<lambda>", lam->params, lam->needs, lam->promises,
                        lam->body, lam->line, ""};
            analyzeFunction(info);
        } else if (auto bin = dynamic_cast<BinaryExpr*>(e.get())) {
            walkExpr(bin->left, env, cenv, fn);
            walkExpr(bin->right, env, cenv, fn);
        } else if (auto un = dynamic_cast<UnaryExpr*>(e.get())) {
            walkExpr(un->operand, env, cenv, fn);
        } else if (auto idx = dynamic_cast<IndexExpr*>(e.get())) {
            walkExpr(idx->object, env, cenv, fn);
            walkExpr(idx->index, env, cenv, fn);
        } else if (auto fld = dynamic_cast<FieldExpr*>(e.get())) {
            walkExpr(fld->object, env, cenv, fn);
        } else if (auto sl = dynamic_cast<SliceExpr*>(e.get())) {
            walkExpr(sl->object, env, cenv, fn);
            walkExpr(sl->start, env, cenv, fn);
            walkExpr(sl->end, env, cenv, fn);
            walkExpr(sl->step, env, cenv, fn);
        } else if (auto arr = dynamic_cast<ArrayExpr*>(e.get())) {
            for (auto& el : arr->elems) walkExpr(el.expr, env, cenv, fn);
        } else if (auto map = dynamic_cast<MapExpr*>(e.get())) {
            for (auto& en : map->entries) {
                walkExpr(en.key, env, cenv, fn);
                walkExpr(en.value, env, cenv, fn);
            }
        } else if (auto ter = dynamic_cast<TernaryExpr*>(e.get())) {
            walkExpr(ter->cond, env, cenv, fn);
            Env e2 = env; ConstEnv c2 = cenv;
            narrowFromClause(ter->cond, e2, c2, true);
            walkExpr(ter->thenE, e2, c2, fn);
            Env e3 = env; ConstEnv c3 = cenv;
            narrowFromClause(ter->cond, e3, c3, false);
            walkExpr(ter->elseE, e3, c3, fn);
            std::set<std::string> assigned;
            collectAssignedExpr(ter->thenE, assigned);
            collectAssignedExpr(ter->elseE, assigned);
            eraseNames(env, cenv, assigned);
        } else if (auto pipe = dynamic_cast<PipeExpr*>(e.get())) {
            walkExpr(pipe->left, env, cenv, fn);
            walkExpr(pipe->right, env, cenv, fn);
        } else if (auto match = dynamic_cast<MatchExpr*>(e.get())) {
            walkExpr(match->subject, env, cenv, fn);
            for (auto& arm : match->arms) {
                Env e2 = env; ConstEnv c2 = cenv;
                walkExpr(arm.guard, e2, c2, fn);
                walkExpr(arm.body, e2, c2, fn);
                if (arm.blockBody) walkBlock(arm.blockBody, e2, c2, fn);
            }
            std::set<std::string> assigned;
            for (auto& arm : match->arms) {
                collectAssignedExpr(arm.body, assigned);
                collectAssignedStmt(arm.blockBody, assigned);
            }
            eraseNames(env, cenv, assigned);
        } else if (auto comp = dynamic_cast<CompExpr*>(e.get())) {
            for (auto& cl : comp->clauses) {
                walkExpr(cl.source, env, cenv, fn);
                walkExpr(cl.guard, env, cenv, fn);
            }
            walkExpr(comp->keyExpr, env, cenv, fn);
            walkExpr(comp->valueExpr, env, cenv, fn);
        } else if (auto interp = dynamic_cast<StringInterpExpr*>(e.get())) {
            for (auto& part : interp->parts) walkExpr(part.expr, env, cenv, fn);
        } else if (auto asg = dynamic_cast<AssignExpr*>(e.get())) {
            walkExpr(asg->value, env, cenv, fn);
            if (auto var = dynamic_cast<VarExpr*>(asg->target.get())) {
                // x += e / x -= e: interval of the combined value;
                // anything else expires the name.
                Interval cur;
                auto it = env.find(var->name);
                if (it != env.end()) cur = it->second;
                Interval rhs = intervalOf(asg->value, env, cenv);
                Interval next;
                if (cur.known && rhs.known) {
                    if (asg->bop == "+")
                        next = Interval::range(cur.lo + rhs.lo, cur.hi + rhs.hi);
                    else if (asg->bop == "-")
                        next = Interval::range(cur.lo - rhs.hi, cur.hi - rhs.lo);
                    else if (asg->bop == "*") {
                        double p[4] = {cur.lo * rhs.lo, cur.lo * rhs.hi,
                                       cur.hi * rhs.lo, cur.hi * rhs.hi};
                        next = Interval::range(
                            *std::min_element(p, p + 4),
                            *std::max_element(p, p + 4));
                    }
                }
                // The variable now holds a number, not a record.
                eraseVarKeys(env, cenv, var->name);
                if (next.known) env[var->name] = next;
            } else if (auto fld = dynamic_cast<FieldExpr*>(
                           asg->target.get())) {
                // a.balance += e / -= e: check `always` against
                // the combined value, then update the field range.
                if (auto obj = dynamic_cast<VarExpr*>(fld->object.get())) {
                    if (const RecordInfo* rec =
                            recordOfVar(env, obj->name)) {
                        Interval cur;
                        auto it = env.find(fieldKey(obj->name, fld->field));
                        if (it != env.end()) cur = it->second;
                        Interval rhs = intervalOf(asg->value, env, cenv);
                        Interval next;
                        if (cur.known && rhs.known) {
                            if (asg->bop == "+")
                                next = Interval::range(cur.lo + rhs.lo,
                                                       cur.hi + rhs.hi);
                            else if (asg->bop == "-")
                                next = Interval::range(cur.lo - rhs.hi,
                                                       cur.hi - rhs.lo);
                            else if (asg->bop == "*") {
                                double pp[4] = {cur.lo * rhs.lo,
                                                cur.lo * rhs.hi,
                                                cur.hi * rhs.lo,
                                                cur.hi * rhs.hi};
                                next = Interval::range(
                                    *std::min_element(pp, pp + 4),
                                    *std::max_element(pp, pp + 4));
                            }
                        }
                        if (next.known) {
                            // Synthetic value expression carrying
                            // the combined interval via a literal
                            // range check: judge clauses directly.
                            Env fenv;
                            fenv[fld->field] = next;
                            for (auto& f : rec->fields) {
                                if (f == fld->field) continue;
                                auto fit2 = env.find(
                                    fieldKey(obj->name, f));
                                if (fit2 != env.end())
                                    fenv[f] = fit2->second;
                            }
                            std::map<std::string, ExprPtr> subst;
                            for (auto& f : rec->fields)
                                subst[fieldKey("self", f)] =
                                    std::make_shared<VarExpr>(f, asg->line);
                            ConstEnv fcenv;
                            for (auto& cl : rec->always)
                                if (clauseTruth(
                                        substVars(cl.expr, subst),
                                        fenv, fcenv) < 0)
                                    warn(asg->line,
                                         "warning: this assignment to '" +
                                         obj->name + "." + fld->field +
                                         "' provably breaks record '" +
                                         rec->name + "' always clause");
                        }
                        expireFieldIntervals(env, cenv);
                        Env always = alwaysFieldEnv(*rec);
                        Interval merged;
                        auto ait = always.find(fld->field);
                        if (ait != always.end()) merged = ait->second;
                        if (next.known)
                            merged = intersectIv(merged, next);
                        if (merged.known && merged.empty() &&
                            ait != always.end())
                            merged = ait->second;
                        if (merged.known && !merged.empty())
                            env[fieldKey(obj->name, fld->field)] = merged;
                    } else expireFieldIntervals(env, cenv);
                } else expireFieldIntervals(env, cenv);
            }
        } else if (auto must = dynamic_cast<MustExpr*>(e.get())) {
            walkExpr(must->operand, env, cenv, fn);
        } else if (auto is = dynamic_cast<IsExpr*>(e.get())) {
            walkExpr(is->operand, env, cenv, fn);
        } else if (auto rng = dynamic_cast<RangeExpr*>(e.get())) {
            walkExpr(rng->start, env, cenv, fn);
            walkExpr(rng->end, env, cenv, fn);
            walkExpr(rng->step, env, cenv, fn);
        } else if (auto rec = dynamic_cast<RecordConstructExpr*>(e.get())) {
            // Capture field ranges before walking the field
            // expressions, in case one contains a call.
            const RecordInfo* info = nullptr;
            std::map<std::string, ExprPtr> fieldExprs;
            Env baseEnv = env;
            ConstEnv baseCenv = cenv;
            if (rec->qualifier.empty() && records.count(rec->typeName)) {
                info = &records[rec->typeName];
                fieldExprs = constructionFieldExprs(*info, rec, env);
            }
            for (auto& f : rec->fields) walkExpr(f.second, env, cenv, fn);
            for (auto& sp : rec->spreads) walkExpr(sp, env, cenv, fn);
            if (info)
                checkAlways(*info, fieldExprs, baseEnv, baseCenv,
                            rec->line,
                            "this new " + rec->typeName + "{...}");
        } else if (auto set = dynamic_cast<SetLiteralExpr*>(e.get())) {
            for (auto& el : set->elems) walkExpr(el, env, cenv, fn);
        }
    }
};
static std::vector<std::pair<int, std::string>>
checkContracts(const std::vector<StmtPtr>& program) {
    Analyzer a;
    // First pass: register top-level functions and records so call
    // sites and constructions above a definition still resolve
    // (Vela allows forward references).
    for (auto& st : program) {
        if (auto decl = dynamic_cast<FuncDeclStmt*>(st.get())) {
            a.functions[decl->name] = FnInfo{decl->name, decl->params,
                decl->needs, decl->promises, decl->body, decl->line, ""};
            a.collectAssignedStmt(decl->body, a.fnAssigned);
        } else if (auto rec = dynamic_cast<RecordDeclStmt*>(st.get())) {
            a.registerRecord(rec);
            for (auto& m : rec->methods)
                if (m) a.collectAssignedStmt(m->body, a.fnAssigned);
        } else if (auto impl = dynamic_cast<ImplStmt*>(st.get())) {
            a.registerImpl(impl);
            for (auto& m : impl->methods)
                if (m) a.collectAssignedStmt(m->body, a.fnAssigned);
        }
    }
    g_contractFns = &a.functions;
    g_contractRecords = &a.records;
    Env env; ConstEnv cenv;
    for (auto& st : program) a.walkStmt(st, env, cenv, nullptr);
    g_contractFns = nullptr;
    g_contractRecords = nullptr;
    std::sort(a.warnings.begin(), a.warnings.end());
    a.warnings.erase(std::unique(a.warnings.begin(), a.warnings.end()),
                     a.warnings.end());
    return a.warnings;
}
} // namespace vela_contracts

