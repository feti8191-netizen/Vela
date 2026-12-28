// ---------------------------------------------------------------------------
// CLI
// ---------------------------------------------------------------------------
static std::vector<std::string> g_sourceLines;

// Plain-language "how to fix" hints for the most common errors, so the
// output teaches instead of just failing.
std::string hintFor(const std::string& msg) {
    auto has = [&](const char* needle) { return msg.find(needle) != std::string::npos; };
    if (has("cannot open module"))
        return "Check the path spelling. Vela looks beside the importing file, then in the current folder, then in each VELA_PATH folder, then beside the vela program itself (that is how std/... is found from anywhere). The message lists every place searched.";
    if (has("circular import"))
        return "Two modules import each other in a circle. Move the shared code into a third module that both import, or import only in one direction.";
    if (has("undefined variable"))
        return "Check the spelling, or create the name first:  x := value;  (fixed)  or  x <- value;  (changeable).";
    if (has("division by zero") || has("modulo by zero"))
        return "The right side of / or % became 0. Guard it first, e.g.  when b != 0 { ... }";
    if (has("index out of bounds"))
        return "Indexes start at 0, so the last item is at len(xs) - 1. Negative indexes count from the end: xs[-1] is last.";
    if (has("expects numbers") || has("expects two numbers")) {
        if (has("got arr") || has("and arr"))
            return "Lists do not do math directly. Work on one item (xs[0]) or build a new list with map/filter; join lists with concat(a, b).";
        if (has("got map") || has("and map") || has("got set") || has("and set"))
            return "Maps and sets do not do math directly. Use a value inside it, e.g. m[\"count\"] or len(s).";
        if (has("got bool") || has("and bool"))
            return "true/false are not numbers in Vela. Decide with when first, e.g.  when flag { x <- 1; }";
        if (has("got str") || has("and str"))
            return "One side is text. Convert it with num(...) or try_num(...) and check for nil before math; text joins with + only.";
        return "Check both sides of the operator: math needs numbers, comparisons need two numbers or two strings. type(x) tells you what a value is.";
    }
    if (has("needs whole numbers") || has("shift amount") || has("bitwise"))
        return "Bitwise operators (& | ^ << >> ~) work on whole numbers only. Round first with floor(...)/round(...); shifts go from 0 to 62.";
    if (has("cannot index") || has("cannot index-assign"))
        return "Only lists, strings and maps can be indexed with [ ]. Check type(x); records use dot access (p.x).";
    if (has("'in' expects"))
        return "Put the collection on the right:  3 in nums,  \"a\" in word,  \"key\" in m. The right side must be a list, string, map, set or range.";
    if (has("a set has no field") || has("cannot be changed") || has("cannot be index-assigned") || has("a set cannot be indexed"))
        return "Sets and enum values have a fixed shape. Change a set with set_add(s, x) / set_remove(s, x); make a new enum value instead of editing one.";
    if (has("has no member") || has("no public member"))
        return "Check the spelling against the module — the message suggests the closest real name. For a maybe-missing member use ?. which gives nil.";
    if (has("not valid UTF-8"))
        return "The file contains a byte that is not UTF-8 text. Save it as UTF-8 in your editor; a raw byte value is written bytes\"\\xff\".";
    if (has("has no field") || has("has no variant"))
        return "Check the spelling against the record/enum definition — the message lists the real fields/variants. For a maybe-missing value use ?. which gives nil.";
    if (has("fields use dot access"))
        return "Records and enum values use dot access for their fixed fields:  p.x  and  p.x <- 5;  (maps use m[\"key\"]).";
    if (has("unknown type") && has("'is' check"))
        return "Vela types are num, str, bool, arr, map, set, range, fn, nil — or a record/enum name you declared. type(x) shows a value's type.";
    if (has("json_stringify:") || has("json:"))
        return "JSON can hold nil, bool, finite numbers, strings, arrays and maps. Convert sets/records are handled; functions, ranges, enum values, nan and inf must be replaced with plain data first.";
    if (has("is a reserved word"))
        return "Reserved words (when, from, to, by, match, ...) name Vela's own syntax, so they cannot name your values. Add a suffix: from_value, match_count.";
    if (has("built-in name (pre-bound"))
        return "Built-in names are fixed at top level. Rename yours, shadow it with :=, take it as a parameter, or create it inside a function, where <- makes a changeable local with that name.";
    if (has("min expects") || has("max expects") || has("of an empty list"))
        return "min/max take numbers: max(a, b), max(a, b, c), or one list max([a, b, c]). For text or an empty-list nil, use std/stats min_of/max_of.";
    if (has("sorted cannot order nan"))
        return "Filter nan out first (x == x is false only for nan), or pass a compare function that decides where nan goes.";
    if (has("sorted compare function"))
        return "The compare function must return a number (negative = a first, positive = b first) or bool for every pair, e.g.  sorted(xs, (a, b) ==> a - b);";
    if (has("expects") && has("argument(s)"))
        return "Count the values inside the ( ) and compare with the definition; enum payloads take exactly their declared fields.";
    if (has("uses parameter name") && has("more than once"))
        return "Each parameter needs its own name, e.g.  add(a, b) ==> a + b;  — a repeated name would hide the first value.";
    if (has("unknown record type") || has("unknown trait") || has("impl for unknown"))
        return "Declare the record/trait before using it, and check the spelling — names are case-sensitive.";
    if (has("cannot access field on type"))
        return "Only maps, records and enum values have fields with . — check type(x); lists/strings use [index] and len(x).";
    if (has("slice"))
        return "Slices look like xs[1:3] or xs[::2] on a list or string, with whole-number bounds; step cannot be 0.";
    if (has("caller broke") && has("needs"))
        return "The call broke the function's needs clause: check the arguments at this call site against the needs written on the function.";
    if (has("broke its promises"))
        return "The function returned an answer its promises clause forbids: fix the function body (or the promises clause if the clause is wrong), not the caller.";
    if (has("always broken"))
        return "That value would break the record's always invariant, so it was refused and the old value kept. Keep every field assignment inside what always allows.";
    if (has("assertion failed"))
        return "An assert(...) check was false. Print the values involved just before it to see which side is wrong.";
    if (has("unknown escape") || has("bad \\u escape"))
        return "Valid string escapes: \\n \\t \\r \\b \\f \\\\ \\\" \\0 and \\uXXXX (e.g. \\u00e9 is é). For a regex pattern write the backslash twice: \"\\\\d+\".";
    if (has("with nil"))
        return "A value here is nil (nothing). Find where it should have been set, or guard with  when x != nil { ... }  or  x ?? fallback.";
    if (has("immutable") || has("cannot change"))
        return "Names made with := never change. Create it with <- instead if it needs to change:  score <- 0;";
    if (has("already exists"))
        return ":= creates a name only once. To change an existing value use  name <- new_value;";
    if (has("expects") && has("arguments, got"))
        return "Count the values inside the ( ) and compare with the function's parameters; defaults (name := value) may be skipped.";
    if (has("defaults must come last"))
        return "Put parameters with defaults at the end, e.g.  f(b, a := 1) ==> ...;  or give the later parameter a default too.";
    if (has("missing argument"))
        return "This parameter has no default, so every call must pass it.";
    if (has("unknown argument name"))
        return "Named arguments use :=, like  greet(who := \"Ada\");  — check the parameter name spelling.";
    if (has("cannot call a value"))
        return "Only functions can be called with ( ). Check that this name still holds a function.";
    if (has("cannot access field on nil"))
        return "The value before the . is nil. Guard it:  when x != nil { print(x.field); }";
    if (has("has no variant"))
        return "Check the variant spelling against the enum definition.";
    if (has("map key must be a string"))
        return "Map keys are text:  m[\"name\"]  not  m[1].";
    if (has("no matching arm"))
        return "Add a final catch-all arm:  _ => ...";
    if (has("maximum call depth"))
        return "A function is calling itself too deeply — check the stopping condition (the base case).";
    if (has("unterminated string"))
        return "A \" is missing its closing \". Check the line for an odd number of quotes; use \\n for a new line inside text.";
    if (has("unexpected character"))
        return "Vela does not use this character here. Names use letters, digits and _; check for a stray symbol.";
    if (has("expected ';'"))
        return "Every statement ends with ; — add it at the end of the line above if it is missing.";
    if (has("expected '}'") || has("expected '{'"))
        return "Braces come in pairs { }. Count them in this block; each { needs its own }.";
    if (has("expected ')'") || has("expected '('"))
        return "Parentheses come in pairs ( ). Count them on this line.";
    if (has("expected ']'") || has("expected '['"))
        return "Brackets come in pairs [ ]. Count them on this line.";
    if (has("sorted cannot mix") || has("sorted expects"))
        return "Sort one kind at a time, or pass a compare function:  sorted(xs, (a, b) ==> a - b);";
    if (has("pop from empty"))
        return "The list is empty. Check  when len(xs) > 0 { ... }  before pop.";
    if (has("only works inside a loop"))
        return "stop/next only make sense inside repeat/until/loop.";
    return "";
}

static void reportError(const std::string& kind, int line, const std::string& msg, int col = 0) {
    bool isParse = kind.find("parse") != std::string::npos;
    std::cerr << "\n  " << (isParse ? "Syntax error" : (kind == "thrown error" ? "Your program threw an error" : "Runtime error"));
    bool lineInFile = line > 0 && line <= static_cast<int>(g_sourceLines.size());
    if (lineInFile) std::cerr << " on line " << line;
    else if (line > 0) std::cerr << " (inside a library function)";
    std::cerr << "\n\n";
    if (line > 0 && line <= static_cast<int>(g_sourceLines.size())) {
        const std::string& srcLine = g_sourceLines[static_cast<size_t>(line - 1)];
        // A generated/minified line can be tens of thousands of
        // characters (deep-nesting errors especially): show the
        // head and tail, never the whole line.
        std::string shown = srcLine;
        {
            // Never echo invalid UTF-8 back at the terminal (the
            // not-valid-UTF-8 error itself shows its own line).
            std::string clean;
            for (size_t i = 0; i < shown.size();) {
                unsigned char c = (unsigned char)shown[i];
                size_t len = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2
                             : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 0;
                bool ok = len > 0 && i + len <= shown.size();
                if (ok) for (size_t k = 1; k < len; k++)
                    if (((unsigned char)shown[i + k] & 0xC0) != 0x80) ok = false;
                if (ok) { clean += shown.substr(i, len); i += len; }
                else { clean += "\xEF\xBF\xBD"; i++; }
            }
            shown = clean;
        }
        // Caret column: the failing expression's byte column when
        // known, else the first non-whitespace character. Tabs in
        // the shown line expand to spaces so the caret lines up.
        auto displayWidth = [](const std::string& t, size_t bytes) {
            size_t w = 0;
            for (size_t i = 0; i < bytes && i < t.size();) {
                unsigned char c = (unsigned char)t[i];
                if (c == '\t') { w += 8 - (w % 8); i++; }
                else if (c < 0x80) { w++; i++; }
                else { // one column per code point (wide glyphs aside)
                    size_t len = (c & 0xE0) == 0xC0 ? 2
                                 : (c & 0xF0) == 0xE0 ? 3
                                 : (c & 0xF8) == 0xF0 ? 4 : 1;
                    w++; i += len;
                }
            }
            return w;
        };
        auto expandTabs = [&](const std::string& t) {
            std::string out;
            size_t w = 0;
            for (size_t i = 0; i < t.size();) {
                if (t[i] == '\t') {
                    size_t n = 8 - (w % 8);
                    out += std::string(n, ' '); w += n; i++;
                } else {
                    size_t before = w;
                    w = displayWidth(t.substr(0, i + 1), i + 1);
                    if (w == before) w = before + 1;
                    out += t[i]; i++;
                }
            }
            return out;
        };
        size_t caretByte = 0;
        bool haveCaret = true;
        if (col > 0) caretByte = std::min<size_t>(
            static_cast<size_t>(col - 1), shown.size());
        else {
            while (caretByte < srcLine.size() &&
                   (srcLine[caretByte] == ' ' || srcLine[caretByte] == '\t'))
                caretByte++;
            if (caretByte > shown.size()) caretByte = shown.size();
        }
        size_t windowStart = 0;
        std::string prefix;
        if (shown.size() > 160) {
            if (col > 0) {
                // Window around the failing spot, caret included.
                windowStart = caretByte > 60 ? caretByte - 60 : 0;
                while (windowStart > 0 &&
                       ((unsigned char)shown[windowStart] & 0xC0) == 0x80)
                    windowStart--;
                size_t windowEnd = std::min(shown.size(), windowStart + 140);
                while (windowEnd < shown.size() &&
                       ((unsigned char)shown[windowEnd] & 0xC0) == 0x80)
                    windowEnd++;
                if (windowStart > 0) prefix = "... ";
                shown = prefix + shown.substr(windowStart,
                                              windowEnd - windowStart) +
                        (windowEnd < shown.size() ? " ..." : "");
            } else {
                auto cut = [](const std::string& t, size_t n, bool fromEnd) {
                    if (!fromEnd) {
                        size_t k = n;
                        while (k > 0 && ((unsigned char)t[k] & 0xC0) == 0x80) k--;
                        return t.substr(0, k);
                    }
                    size_t k = t.size() - n;
                    while (k < t.size() && ((unsigned char)t[k] & 0xC0) == 0x80) k++;
                    return t.substr(k);
                };
                shown = cut(shown, 100, false) + " ... " + cut(shown, 40, true);
                haveCaret = false;
            }
        }
        std::cerr << "    " << line << " | " << expandTabs(shown) << "\n";
        if (haveCaret) {
            size_t caretCol = displayWidth(
                shown, prefix.size() + caretByte - windowStart);
            std::cerr << "    " << std::string(std::to_string(line).size(), ' ')
                      << " | " << std::string(caretCol, ' ') << "^";
        }
        std::cerr << "\n\n";
    }
    std::cerr << "  What happened: " << msg << "\n";
    std::string hint = hintFor(msg);
    if (!hint.empty()) std::cerr << "  How to fix:    " << hint << "\n";
    if (g_activeInterp) {
        const auto& frames = g_activeInterp->errorStackLive
                                 ? g_activeInterp->errorStack
                                 : g_activeInterp->callStack;
        if (!frames.empty()) {
            std::cerr << "\n  Called from (oldest first):\n";
            size_t show = frames.size();
            for (size_t i = 0; i < show; i++) {
                if (show > 12 && i == 5) {
                    std::cerr << "    ... (" << (show - 10) << " more calls) ...\n";
                    i = show - 6;
                    continue;
                }
                std::cerr << "    in " << frames[i].format() << "\n";
            }
        }
        g_activeInterp->errorStack.clear();
        g_activeInterp->callStack.clear();
    }
    std::cerr << "\n";
}
static void setSource(const std::string& src) {
    g_sourceLines.clear();
    std::string cur;
    for (char c : src) {
        if (c == '\n') { g_sourceLines.push_back(cur); cur.clear(); }
        else cur += c;
    }
    if (!cur.empty() || src.empty() || src.back() == '\n') g_sourceLines.push_back(cur);
}

int runSource(const std::string& src, bool replMode, const std::string& baseDir,
              const std::string& mainPath, const std::string& displayPath) {
    std::string srcClean = src;
    if (srcClean.rfind("#!", 0) == 0) { // shebang line: keep line numbers
        size_t nl = srcClean.find('\n');
        srcClean = nl == std::string::npos ? std::string() : srcClean.substr(nl);
        srcClean = "\n" + srcClean.substr(1);
    }
    setSource(srcClean);
    {
        char resolved[PATH_MAX];
        if (!baseDir.empty() && realpath(baseDir.c_str(), resolved))
            g_scriptDir = resolved;
        else if (!baseDir.empty())
            g_scriptDir = baseDir;
    }
    Interpreter I;
    I.mainFile = !displayPath.empty() ? displayPath
                 : !mainPath.empty() ? mainPath : "<input>";
    I.profiling = g_profile;
    if (g_vmMode >= 0) I.vmOn = g_vmMode != 0;
    if (g_debug) I.vmOn = false; // the debugger tree-walks
    I.runChecks = g_runChecks;
    if (g_debug) {
        I.debugOn = true;
        I.debugBreaks = g_debugBreaks;
        std::string cur;
        for (char c : srcClean) {
            if (c == '\n') { I.debugLines.push_back(cur); cur.clear(); }
            else cur += c;
        }
        I.debugLines.push_back(cur);
        std::cout << "Vela debugger — " << I.debugBreaks.size()
                  << " breakpoint(s). Commands: break <line>, step, next, "
                     "continue, locals, print <name>, stack, quit\n";
    }
    if (!mainPath.empty()) I.loadingModules.insert(mainPath);
    g_activeInterp = &I;
    auto printVmStats = [&]() {
        bool want = g_vmStats;
        if (!want) {
            const char* e = std::getenv("VELA_VM_STATS");
            want = e && std::string(e) != "0";
        }
        if (!want) return;
        std::cerr << "vm: " << (I.vmOn ? "on" : "off")
                  << " functions compiled " << I.vmFnCompiled
                  << " (with tree subtrees " << I.vmFnTree << ")"
                  << " fallback " << I.vmFnFallback
                  << " top-level compiled " << I.vmTopCompiled
                  << " fallback " << I.vmTopFallback << "\n";
    };
    auto printProfile = [&]() {
        printVmStats();
        if (!g_profile) return;
        std::vector<std::pair<std::string, std::pair<long long, double>>> rows(I.profile.begin(), I.profile.end());
        std::sort(rows.begin(), rows.end(), [](auto& a, auto& b) { return a.second.second > b.second.second; });
        std::cerr << "\nprofile (function, calls, seconds):\n";
        for (auto& r : rows)
            std::cerr << "  " << r.first << "  " << r.second.first << "  " << r.second.second << "\n";
    };
    try {
        Lexer lex(srcClean);
        std::vector<Token> toks = lex.scan();
        Parser parser(std::move(toks));
        std::vector<StmtPtr> prog = parser.parseProgram();

        I.dirStack.push_back(baseDir);
        if (replMode) {
            for (const auto& s : prog) {
                Value v = s->exec(I.global, I);
                if (!v.isNil()) std::cout << v.toString(false) << '\n';
            }
        } else {
            I.run(prog);
        }
        printProfile();
        g_activeInterp = nullptr;
        // A failed check block is a failed run, even though the
        // program itself finished cleanly.
        return I.checksFailed > 0 ? 1 : 0;
    } catch (const DebugQuit&) {
        std::cout << "debugger stopped the program\n";
        g_activeInterp = nullptr;
        return 0;
    } catch (const ParseError& e) {
        reportError("parse error", e.line, e.what(), e.col);
    } catch (const RuntimeError& e) {
        reportError("runtime error", e.line, e.what(), e.col);
        printProfile();
    } catch (const ErrorSignal& e) {
        reportError("thrown error", e.line, e.value.toString(false), e.col);
        printProfile();
    } catch (const std::exception& e) {
        reportError("error", 0, e.what());
        printProfile();
    }
    g_activeInterp = nullptr;
    return 1;
}

static int runSourceOn(Interpreter& I, const std::string& src) {
    setSource(src);
    g_activeInterp = &I;
    try {
        Lexer lex(src);
        Parser parser(lex.scan());
        auto prog = parser.parseProgram();
        for (const auto& s : prog) {
            Value v = s->exec(I.global, I);
            if (!v.isNil()) std::cout << v.toString(false) << '\n';
        }
        return 0;
    } catch (const ParseError& e) {
        reportError("parse error", e.line, e.what(), e.col);
    } catch (const RuntimeError& e) {
        reportError("runtime error", e.line, e.what(), e.col);
    } catch (const ErrorSignal& e) {
        reportError("thrown error", e.line, e.value.toString(false), e.col);
    } catch (const std::exception& e) {
        reportError("error", 0, e.what());
    }
    return 1;
}


// Is this REPL input unfinished — an open bracket of any kind, an
// unterminated string/comment, or a trailing operator still waiting
// for its right-hand side? Decided by the real lexer, so brackets
// inside strings and comments never count (the old hand-rolled scan
// only counted braces, so a list or call split across lines was run
// half-typed and errored). Any other lex error is NOT incomplete:
// the input runs and the parser reports it properly.
static bool replIncomplete(const std::string& pending) {
    std::vector<Token> toks;
    try {
        toks = Lexer(pending).scan();
    } catch (const ParseError& e) {
        return std::string(e.what()).find("unterminated") != std::string::npos;
    }
    int depth = 0;
    const Token* last = nullptr;
    for (const Token& t : toks) {
        switch (t.type) {
            case Tok::LParen: case Tok::LBracket: case Tok::LBrace:
            case Tok::MapOpen: case Tok::SetOpen:
                depth++;
                break;
            case Tok::RParen: case Tok::RBracket: case Tok::RBrace:
                depth--;
                break;
            default:
                break;
        }
        if (t.type != Tok::Eof) last = &t;
    }
    if (depth > 0) return true;
    if (!last) return false;
    switch (last->type) {
        case Tok::Plus: case Tok::Minus: case Tok::Star: case Tok::Slash:
        case Tok::Percent: case Tok::StarStar: case Tok::At:
        case Tok::Amp: case Tok::Pipe: case Tok::Caret:
        case Tok::Shl: case Tok::Shr: case Tok::EqEq: case Tok::BangEq:
        case Tok::Lt: case Tok::LtEq: case Tok::Gt: case Tok::GtEq:
        case Tok::AndAnd: case Tok::OrOr: case Tok::NullCoal:
        case Tok::PlusEq: case Tok::MinusEq: case Tok::StarEq:
        case Tok::SlashEq: case Tok::PercentEq:
        case Tok::Define: case Tok::Bind: case Tok::ReturnArrow:
        case Tok::DefineFunc: case Tok::FatArrow: case Tok::PipeOp:
        case Tok::Question: case Tok::Dot: case Tok::OptDot:
        case Tok::Comma:
            return true;
        default:
            return false;
    }
}

static void repl() {
    std::cout << "Vela REPL. Type .help for commands, 'exit' to leave.\n";
    Interpreter I;
    I.mainFile = "<repl>";
    I.dirStack.push_back(".");
    std::string pending;
    std::string line;
    while (true) {
        std::cout << (pending.empty() ? "vela> " : "...> ") << std::flush;
        if (!std::getline(std::cin, line)) {
            // Input ended mid-entry: run what is pending so the
            // unfinished construct errors visibly instead of vanishing.
            if (pending.find_first_not_of(" \t\r\n") != std::string::npos)
                runSourceOn(I, pending);
            break;
        }
        if (pending.empty()) {
            if (line == "exit" || line == "quit") break;
            if (line == ".help" || line == ":help") {
                std::cout << "  .help          this help\n"
                          << "  .vars          list user bindings\n"
                          << "  .type <expr>   show type of expression\n"
                          << "  .load <file>   run a .vel file in this session\n"
                          << "  .clear         reset interpreter state\n"
                          << "  exit           leave REPL\n";
                continue;
            }
            if (line.rfind(".type ", 0) == 0) {
                std::string expr = line.substr(6);
                while (!expr.empty() && expr[0] == ' ') expr.erase(0, 1);
                runSourceOn(I, std::string("print(type((") + expr + ")));");
                continue;
            }
            if (line.rfind(".load ", 0) == 0) {
                std::string path = line.substr(6);
                while (!path.empty() && path[0] == ' ') path.erase(0, 1);
                std::ifstream in(path);
                if (!in) { std::cout << "cannot open " << path << "\n"; continue; }
                std::stringstream ss; ss << in.rdbuf();
                runSourceOn(I, ss.str());
                continue;
            }
            if (line == ".vars") {
                for (const auto& kv : I.global->vars) {
                    if (kv.first.size() >= 2 && kv.first[0] == '_' && kv.first[1] == '_') continue;
                    if (kv.second.kind == Value::Kind::Native) continue;
                    if (kv.first == "PI" || kv.first == "E" || kv.first == "TAU" || kv.first == "INF") continue;
                    std::cout << "  " << kv.first << " = " << kv.second.toString(true) << '\n';
                }
                continue;
            }
            if (line == ".clear") {
                I = Interpreter();
                I.dirStack.push_back(".");
                std::cout << "state cleared\n";
                continue;
            }
        }

        pending += line;
        pending += '\n';

        if (replIncomplete(pending)) continue;

        {
            std::string src = pending;
            size_t last = src.find_last_not_of(" \t\r\n");
            if (last != std::string::npos && src[last] != ';' && src[last] != '}')
                src += ";\n";
            runSourceOn(I, src);
        }
        pending.clear();
    }
    std::cout << '\n';
}

std::string dirOf(const std::string& path) {
    size_t p = path.find_last_of('/');
    return p == std::string::npos ? "." : path.substr(0, p);
}

int runSource(const std::string& src, bool replMode, const std::string& baseDir,
              const std::string& mainPath = "", const std::string& displayPath = "");

// =============================================================================


