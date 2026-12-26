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
};
// Functions known to the analyzer, for interprocedural answer
// intervals from promises clauses. Set during checkContracts.
static const std::map<std::string, FnInfo>* g_contractFns = nullptr;
static int g_contractCallDepth = 0;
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

static LinForm linOf(const ExprPtr& e, const ConstEnv& cenv,
                     const LinEnv* lenv) {
    LinForm out;
    if (!e) return out;
    Const c = constOf(e, cenv);
    if (c.known && c.kind == 0) {
        out.known = true; out.constant = c.num; return out;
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

static Interval intervalOf(const ExprPtr& e, const Env& env, const ConstEnv& cenv) {
    if (!e) return Interval{};
    Const c = constOf(e, cenv);
    if (c.known && c.kind == 0) return Interval::point(c.num);
    if (auto var = dynamic_cast<VarExpr*>(e.get())) {
        auto it = env.find(var->name);
        return it == env.end() ? Interval{} : it->second;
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
            // its answer. Reaching code after the call means the
            // call returned, so promises held.
            if (g_contractFns && g_contractCallDepth < 4) {
                auto fit = g_contractFns->find(name);
                if (fit != g_contractFns->end() &&
                    !fit->second.promises.empty()) {
                    Env penv;
                    ConstEnv pcenv;
                    bool positional = true;
                    for (auto& a : call->args)
                        if (!a.name.empty() || a.spread) positional = false;
                    if (positional) {
                        size_t n = std::min(call->args.size(),
                                            fit->second.params.size());
                        for (size_t i = 0; i < n; i++) {
                            Interval iv = intervalOf(call->args[i].expr, env, cenv);
                            if (iv.known) penv[fit->second.params[i].name] = iv;
                            Const cv = constOf(call->args[i].expr, cenv);
                            if (cv.known) pcenv[fit->second.params[i].name] = cv;
                        }
                        for (auto& cl : fit->second.needs) {
                            g_contractCallDepth++;
                            narrowFromClause(cl.expr, penv, pcenv);
                            g_contractCallDepth--;
                        }
                        Env answerEnv = penv;
                        answerEnv["answer"] = Interval::range(-INF, INF);
                        bool any = false;
                        for (auto& cl : fit->second.promises) {
                            g_contractCallDepth++;
                            narrowFromClause(cl.expr, answerEnv, pcenv);
                            g_contractCallDepth--;
                            any = true;
                        }
                        if (any && answerEnv["answer"].known &&
                            (answerEnv["answer"].lo > -INF ||
                             answerEnv["answer"].hi < INF))
                            return answerEnv["answer"];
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
        if (auto var = dynamic_cast<VarExpr*>(bin->left.get())) {
            if (auto rng = dynamic_cast<RangeExpr*>(bin->right.get())) {
                Interval lo = intervalOf(rng->start, env, cenv);
                Interval hi = intervalOf(rng->end, env, cenv);
                if (lo.known && hi.known && lo.lo == lo.hi && hi.lo == hi.hi) {
                    double a = std::min(lo.lo, hi.lo);
                    double b = std::max(lo.lo, hi.lo);
                    Interval cur;
                    auto it = env.find(var->name);
                    cur = it != env.end() ? it->second
                        : Interval::range(-std::numeric_limits<double>::infinity(),
                                          std::numeric_limits<double>::infinity());
                    if (a > cur.lo) { cur.lo = a; cur.loOpen = false; }
                    if (b < cur.hi || (b == cur.hi && !rng->inclusive)) {
                        cur.hi = b; cur.hiOpen = !rng->inclusive;
                    }
                    env[var->name] = cur;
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
    if (!dynamic_cast<VarExpr*>(varSide.get()) &&
        dynamic_cast<VarExpr*>(valSide.get())) {
        std::swap(varSide, valSide);
        op = flip(op);
    }
    auto var = dynamic_cast<VarExpr*>(varSide.get());
    if (!var) return true;
    // A variable compared with itself narrows nothing.
    if (auto other = dynamic_cast<VarExpr*>(valSide.get()))
        if (other->name == var->name) return true;
    Interval bound = intervalOf(valSide, env, cenv);
    if (!bound.known) return true;
    Interval cur;
    auto it = env.find(var->name);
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
    env[var->name] = cur;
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

    void analyzeFunction(const FnInfo& fn) {
        Env env;
        ConstEnv cenv;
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
        for (auto& cl : fn.promises) {
            if (clauseTruth(cl.expr, renv, rcenv, &lenv) < 0)
                warn(line, "warning: this return in '" + fn.name +
                           "' cannot satisfy its promises clause");
        }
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
        for (const auto& n : names) { env.erase(n); cenv.erase(n); }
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
        } else if (auto bind = dynamic_cast<BindStmt*>(st.get())) {
            walkExpr(bind->value, env, cenv, fn);
            if (auto var = dynamic_cast<VarExpr*>(bind->target.get())) {
                Interval iv = intervalOf(bind->value, env, cenv);
                if (iv.known) env[var->name] = iv; else env.erase(var->name);
                Const cv = constOf(bind->value, cenv);
                if (cv.known) cenv[var->name] = cv; else cenv.erase(var->name);
            }
        } else if (auto decl = dynamic_cast<FuncDeclStmt*>(st.get())) {
            FnInfo info{decl->name, decl->params, decl->needs, decl->promises,
                        decl->body, decl->line};
            functions[decl->name] = info;
            analyzeFunction(info);
        } else if (auto rec = dynamic_cast<RecordDeclStmt*>(st.get())) {
            // always invariants: constant-false or contradictory
            // clauses can never hold for any record value.
            Env renv; ConstEnv rcenv;
            bool contradictory = false;
            for (auto& cl : rec->always) {
                if (clauseTruth(cl.expr, renv, rcenv) < 0)
                    warn(cl.line, "warning: record '" + rec->name +
                         "' always clause is always false — no value can "
                         "ever satisfy it");
                if (!narrowFromClause(cl.expr, renv, rcenv))
                    contradictory = true;
            }
            if (contradictory)
                warn(rec->line, "warning: record '" + rec->name +
                     "' always clauses contradict each other — no value "
                     "can satisfy them all");
            for (auto& m : rec->methods) {
                if (!m) continue;
                FnInfo info{rec->name + "." + m->name, m->params, m->needs,
                            m->promises, m->body, rec->line};
                analyzeFunction(info);
            }
        } else if (auto impl = dynamic_cast<ImplStmt*>(st.get())) {
            for (auto& m : impl->methods) {
                if (!m) continue;
                FnInfo info{impl->typeName + "." + m->name, m->params, m->needs,
                            m->promises, m->body, impl->line};
                analyzeFunction(info);
            }
        } else if (auto ret = dynamic_cast<ReturnStmt*>(st.get())) {
            walkExpr(ret->value, env, cenv, fn);
            if (fn) checkReturn(*fn, ret->value, env, cenv, ret->line);
        } else if (auto expr = dynamic_cast<ExprStmt*>(st.get())) {
            walkExpr(expr->expr, env, cenv, fn);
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
        } else if (auto wh = dynamic_cast<WhileStmt*>(st.get())) {
            // On iteration two, names the body assigns no longer
            // hold their pre-loop values: erase them before judging
            // the condition and body, then narrow by the condition.
            std::set<std::string> assigned;
            collectAssignedStmt(wh->body, assigned);
            collectAssignedExpr(wh->cond, assigned);
            Env e2 = env; ConstEnv c2 = cenv;
            eraseNames(e2, c2, assigned);
            walkExpr(wh->cond, e2, c2, fn);
            narrowFromClause(wh->cond, e2, c2, true);
            walkBlock(wh->body, e2, c2, fn);
            eraseNames(env, cenv, assigned);
        } else if (auto fr = dynamic_cast<ForRangeStmt*>(st.get())) {
            walkExpr(fr->start, env, cenv, fn);
            walkExpr(fr->end, env, cenv, fn);
            if (fr->step) walkExpr(fr->step, env, cenv, fn);
            std::set<std::string> assigned;
            collectAssignedStmt(fr->body, assigned);
            Env e2 = env; ConstEnv c2 = cenv;
            eraseNames(e2, c2, assigned);
            Interval a = intervalOf(fr->start, env, cenv);
            Interval b = intervalOf(fr->end, env, cenv);
            if (a.known && b.known)
                e2[fr->var] = Interval::range(std::min(a.lo, b.lo),
                                              std::max(a.hi, b.hi));
            else e2.erase(fr->var);
            c2.erase(fr->var);
            walkBlock(fr->body, e2, c2, fn);
            assigned.insert(fr->var);
            eraseNames(env, cenv, assigned);
        } else if (auto fe = dynamic_cast<ForEachStmt*>(st.get())) {
            walkExpr(fe->iterable, env, cenv, fn);
            std::set<std::string> assigned;
            collectAssignedStmt(fe->body, assigned);
            Env e2 = env; ConstEnv c2 = cenv;
            eraseNames(e2, c2, assigned);
            e2.erase(fe->var); c2.erase(fe->var);
            for (auto& d : fe->destructure) { e2.erase(d); c2.erase(d); }
            walkBlock(fe->body, e2, c2, fn);
            assigned.insert(fe->var);
            for (auto& d : fe->destructure) assigned.insert(d);
            eraseNames(env, cenv, assigned);
        } else if (auto tc = dynamic_cast<TryCatchStmt*>(st.get())) {
            walkBlock(tc->tryBlock, env, cenv, fn);
            Env e2 = env; ConstEnv c2 = cenv;
            e2.erase(tc->catchVar); c2.erase(tc->catchVar);
            walkBlock(tc->catchBlock, e2, c2, fn);
            std::set<std::string> assigned;
            collectAssignedStmt(tc->tryBlock, assigned);
            collectAssignedStmt(tc->catchBlock, assigned);
            eraseNames(env, cenv, assigned);
        } else if (auto chk = dynamic_cast<CheckStmt*>(st.get())) {
            walkBlock(chk->body, env, cenv, fn);
            std::set<std::string> assigned;
            collectAssignedStmt(chk->body, assigned);
            eraseNames(env, cenv, assigned);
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
            walkBlock(dr->body, env, cenv, fn);
            std::set<std::string> assigned;
            collectAssignedStmt(dr->body, assigned);
            eraseNames(env, cenv, assigned);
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
            // Call-site needs check for a known plain function,
            // positional and named arguments, defaults filling gaps.
            std::string calleeName;
            if (auto callee = dynamic_cast<VarExpr*>(call->callee.get())) {
                calleeName = callee->name;
                auto it = functions.find(callee->name);
                if (it != functions.end() && !it->second.needs.empty()) {
                    bool spread = false;
                    for (auto& a : call->args) if (a.spread) spread = true;
                    if (!spread) {
                        Env penv;
                        ConstEnv pcenv;
                        LinEnv lenv;
                        size_t positional = 0;
                        std::set<std::string> bound;
                        for (auto& a : call->args) {
                            std::string pname;
                            if (!a.name.empty()) pname = a.name;
                            else if (positional < it->second.params.size())
                                pname = it->second.params[positional++].name;
                            else continue;
                            bound.insert(pname);
                            Interval iv = intervalOf(a.expr, env, cenv);
                            if (iv.known) penv[pname] = iv;
                            Const cv = constOf(a.expr, cenv);
                            if (cv.known) pcenv[pname] = cv;
                            LinForm lf = linOf(a.expr, cenv);
                            if (lf.known) lenv[pname] = lf;
                        }
                        for (auto& prm : it->second.params) {
                            if (bound.count(prm.name) || !prm.defaultValue)
                                continue;
                            Interval iv = intervalOf(prm.defaultValue, env, cenv);
                            if (iv.known) penv[prm.name] = iv;
                            Const cv = constOf(prm.defaultValue, cenv);
                            if (cv.known) pcenv[prm.name] = cv;
                        }
                        for (auto& cl : it->second.needs) {
                            if (clauseTruth(cl.expr, penv, pcenv, &lenv) < 0)
                                warn(call->line, "warning: this call to '" + callee->name +
                                     "' provably breaks its needs clause");
                        }
                    }
                }
            }
            walkExpr(call->callee, env, cenv, fn);
            for (auto& a : call->args) walkExpr(a.expr, env, cenv, fn);
            // A call may change globals (top level: every tracked
            // name) or captured bindings (inside a function).
            // Pure builtins change nothing.
            if (!isPureBuiltin(calleeName)) {
                if (!fn) { env.clear(); cenv.clear(); }
                else eraseNames(env, cenv, capturedAssigned);
            }
        } else if (auto lam = dynamic_cast<LambdaExpr*>(e.get())) {
            std::set<std::string> assigned;
            collectAssignedStmt(lam->body, assigned);
            for (const auto& n : assigned) capturedAssigned.insert(n);
            FnInfo info{"<lambda>", lam->params, lam->needs, lam->promises,
                        lam->body, lam->line};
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
                if (next.known) env[var->name] = next;
                else env.erase(var->name);
                cenv.erase(var->name);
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
            for (auto& f : rec->fields) walkExpr(f.second, env, cenv, fn);
            for (auto& s : rec->spreads) walkExpr(s, env, cenv, fn);
        } else if (auto set = dynamic_cast<SetLiteralExpr*>(e.get())) {
            for (auto& el : set->elems) walkExpr(el, env, cenv, fn);
        }
    }
};
static std::vector<std::pair<int, std::string>>
checkContracts(const std::vector<StmtPtr>& program) {
    Analyzer a;
    // First pass: register top-level functions so call sites above a
    // definition still resolve (Vela allows forward references).
    for (auto& st : program)
        if (auto decl = dynamic_cast<FuncDeclStmt*>(st.get()))
            a.functions[decl->name] = FnInfo{decl->name, decl->params,
                decl->needs, decl->promises, decl->body, decl->line};
    g_contractFns = &a.functions;
    Env env; ConstEnv cenv;
    for (auto& st : program) a.walkStmt(st, env, cenv, nullptr);
    g_contractFns = nullptr;
    std::sort(a.warnings.begin(), a.warnings.end());
    a.warnings.erase(std::unique(a.warnings.begin(), a.warnings.end()),
                     a.warnings.end());
    return a.warnings;
}
} // namespace vela_contracts

