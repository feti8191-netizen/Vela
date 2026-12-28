// ---------------------------------------------------------------------------
// Parser
// ---------------------------------------------------------------------------
class Parser {
public:
    explicit Parser(std::vector<Token> t) : toks(std::move(t)) {
        if (!toks.empty()) { g_errLine = toks[0].line; g_errCol = toks[0].col; }
    }
    // Static match diagnostics for `vela check`: (line, message).
    // Collected while parsing; running a program ignores them.
    std::vector<std::pair<int, std::string>> checkDiagnostics;

    std::vector<StmtPtr> parseProgram() {
        std::vector<StmtPtr> prog;
        while (!check(Tok::Eof)) {
            if (check(Tok::Semi)) { advance(); continue; }
            prog.push_back(statement());
        }
        return prog;
    }

    ExprPtr parseExpression() { return expression(); }

private:
    std::vector<Token> toks;
    size_t pos = 0;
    int desCounter = 0;
    int pendingTypeGt = 0; // extra '>' owed by a '>>' in arr<arr<num>>
    // Enums declared earlier in this file: name -> (variant, arity) in
    // declaration order. Lets `vela check` judge exhaustiveness without
    // running the program. Sequential and scope-naive by design: a
    // match before its enum declaration is judged at run time instead.
    std::vector<std::pair<std::string, std::vector<std::pair<std::string, size_t>>>> knownEnums;
    // Recursion guards: deeply nested code (thousands of '(' or blocks)
    // must be a clean parse error, never a stack-overflow crash.
    int exprDepth = 0;
    int stmtDepth = 0;
    struct DepthGuard {
        int& depth;
        DepthGuard(int& d, int limit, int line) : depth(d) {
            if (++depth > limit) {
                --depth;
                throw ParseError(line, "code is nested too deeply — split it into smaller pieces with names, example: part := (...); then use part");
            }
        }
        ~DepthGuard() { --depth; }
    };
    // Left-associative chains (1+1+1+... x20000) build a deep left
    // tree without recursing in the parser, then overflow the stack
    // in evaluation/destruction. Cap chain length cleanly.
    void checkChain(int& n, int line) {
        if (++n > 1000)
            throw ParseError(line, "expression chain is too long — split it into smaller pieces with names, example: part := a + b + c; then use part");
    }

    const Token& peek(size_t off = 0) const {
        size_t p = pos + off;
        if (p >= toks.size()) return toks.back();
        return toks[p];
    }

    bool check(Tok t) const { return peek().type == t; }
    // Keep the error context on the current token, so a ParseError
    // thrown with only a line still gets this token's column.
    void syncErrPos() { g_errLine = peek().line; g_errCol = peek().col; }
    bool match(Tok t) {
        if (check(t)) { pos++; syncErrPos(); return true; }
        return false;
    }

    Token advance() {
        Token t = peek();
        if (pos < toks.size()) pos++;
        syncErrPos();
        return t;
    }

    int prevLine() const { return pos > 0 ? toks[pos - 1].line : 1; }
    int prevCol() const { return pos > 0 ? toks[pos - 1].col : 0; }
    // Stamp a freshly built node with its starting column.
    template <typename T>
    std::shared_ptr<T> at(std::shared_ptr<T> node, int col) {
        if (node && col > 0) node->col = col;
        return node;
    }

    // Rebuild readable source text for a token range — peek(expr)
    // prints the expression as written (spacing normalized).
    std::string tokenText(size_t begin, size_t end) const {
        std::string out;
        for (size_t i = begin; i < end && i < toks.size(); i++) {
            const Token& t = toks[i];
            std::string text;
            if (t.type == Tok::String)
                text = t.bytes ? quoteBytes(t.str)
                       : t.raw ? "raw\"" + t.str + "\""
                               : quoteString(t.str);
            else if (t.type == Tok::Number) text = t.lexeme + (t.big ? "n" : t.dec ? "d" : "");
            else if (t.lexeme == "and") text = "&&";
            else if (t.lexeme == "or") text = "||";
            else if (t.lexeme == "not") text = "!";
            else text = t.lexeme;
            if (!out.empty()) {
                const Token& prev = toks[i - 1];
                bool space = true;
                if (t.type == Tok::Dot || t.type == Tok::OptDot ||
                    t.type == Tok::Comma || t.type == Tok::Semi ||
                    t.type == Tok::RParen || t.type == Tok::RBracket ||
                    t.type == Tok::Colon)
                    space = false;
                if (prev.type == Tok::Dot || prev.type == Tok::OptDot ||
                    prev.type == Tok::LParen || prev.type == Tok::LBracket ||
                    prev.type == Tok::MapOpen || prev.type == Tok::SetOpen ||
                    prev.type == Tok::DotDotDot)
                    space = false;
                // Calls and indexing hug their target: f(x), xs[0].
                if ((t.type == Tok::LParen || t.type == Tok::LBracket) &&
                    (prev.type == Tok::Ident || prev.type == Tok::RParen ||
                     prev.type == Tok::RBracket || prev.type == Tok::String))
                    space = false;
                // Unary - / ! / ~ hug their operand: peek(-x).
                if ((prev.type == Tok::Minus || prev.type == Tok::Bang ||
                     prev.type == Tok::Tilde) && i >= begin + 2) {
                    Tok before = toks[i - 2].type;
                    if (before != Tok::Ident && before != Tok::Number &&
                        before != Tok::String && before != Tok::RParen &&
                        before != Tok::RBracket)
                        space = false;
                }
                if (i == begin + 1 && (prev.type == Tok::Minus ||
                                       prev.type == Tok::Bang ||
                                       prev.type == Tok::Tilde))
                    space = false;
                if (space) out += ' ';
            }
            out += text;
        }
        return out;
    }

    Token expect(Tok t, const std::string& msg) {
        if (!check(t)) {
            // A reserved word where a name belongs gets the real
            // reason, not a generic "expected a name".
            if (t == Tok::Ident) {
                std::string word = reservedWord(peek());
                if (!word.empty())
                    throw ParseError(peek().line, reservedNameError(word),
                                     peek().col);
            }
            throw ParseError(peek().line, msg, peek().col);
        }
        return advance();
    }

    // Type annotations, stored as one canonical string:
    //   num  str  Point  Shape.Circle        plain names
    //   arr<num>  map<str, num>  set<str>    element / value / member type
    //   num?                                 num or nil
    //   num | str                            either one
    // Nesting composes: map<str, arr<num?>>, arr<num | str>,
    // arr<arr<num>>. checkType (above) is the matching half; it parses
    // this same grammar back out of the stored string.
    bool matchTypeGt() {
        if (pendingTypeGt > 0) { pendingTypeGt--; return true; }
        if (match(Tok::Gt)) return true;
        // arr<arr<num>> lexes the closing pair as one '>>' shift token:
        // spend half now, owe the other half to the outer <...>.
        if (match(Tok::Shr)) { pendingTypeGt++; return true; }
        return false;
    }
    std::string parseTypeAnnotation(const std::string& what) {
        std::string first = parseTypePostfix(what);
        if (check(Tok::PipeOp))
            throw ParseError(peek().line,
                "in a type annotation write a single '|' for either-or "
                "(num | str), not '|>' — |> is the pipe operator");
        if (!check(Tok::Pipe)) return first;
        std::string out = first;
        while (match(Tok::Pipe)) out += " | " + parseTypePostfix(what);
        return out;
    }
    std::string parseTypePostfix(const std::string& what) {
        std::string base = parseTypePrimary(what);
        bool optional = false;
        while (match(Tok::Question)) optional = true; // num?? means num?
        return optional ? base + "?" : base;
    }
    std::string parseTypePrimary(const std::string& what) {
        DepthGuard guard(exprDepth, 2048, peek().line);
        if (match(Tok::Nil)) return "nil";
        Token name = expect(Tok::Ident, what +
            " — examples: num, str, arr<num>, map<str, num>, num?, num | str");
        std::string base = name.lexeme;
        if (match(Tok::Dot)) { // qualified enum variant: Shape.Circle
            base += "." + expect(Tok::Ident,
                "expected variant name after '.' in type — example: Shape.Circle").lexeme;
            if (check(Tok::Lt))
                throw ParseError(peek().line,
                    "bad type annotation: only arr, map and set take "
                    "<...> after the name, not '" + base + "'");
            return base;
        }
        if (!match(Tok::Lt)) return base;
        if (base != "arr" && base != "array" && base != "map" && base != "set")
            throw ParseError(name.line,
                "bad type annotation: only arr, map and set take <...> "
                "after the name, not '" + base +
                "' — examples: arr<num>, map<str, num>, set<str>");
        std::vector<std::string> args;
        args.push_back(parseTypeAnnotation("expected a type inside <...>"));
        while (match(Tok::Comma))
            args.push_back(parseTypeAnnotation("expected a type inside <...>"));
        if (!matchTypeGt())
            throw ParseError(peek().line,
                "expected '>' to close the type annotation — example: arr<num>");
        size_t want = base == "map" ? 2 : 1;
        if (args.size() != want)
            throw ParseError(name.line,
                base == "map"
                    ? "bad type annotation: map takes two types, key and "
                      "value — write map<str, num>"
                    : "bad type annotation: '" + base + "' takes one type "
                      "inside <...> — write " + base + "<num>");
        if (base == "map" && args[0] != "str" && args[0] != "any")
            throw ParseError(name.line,
                "bad type annotation: map keys are always str in Vela — "
                "write map<str, " + args[1] + ">");
        std::string out = base + "<";
        for (size_t i = 0; i < args.size(); i++) {
            if (i) out += ", ";
            out += args[i];
        }
        return out + ">";
    }

    // Contextual keywords: needs / promises / always / check / failed /
    // done / answer / flow / give are ordinary identifiers everywhere
    // except the one
    // place each is expected, so existing programs may use them as
    // variable, parameter, and field names.
    bool peekIdent(const char* word, size_t off = 0) const {
        return peek(off).type == Tok::Ident && peek(off).lexeme == word;
    }

    // Contract clauses between a function's parameters (and return
    // type) and its ==>:  withdraw(balance, amount)
    //     needs amount > 0
    //     promises answer == balance - amount
    //     ==> balance - amount;
    // Clauses may repeat, and one clause may list several conditions
    // separated by commas: needs amount > 0, amount <= balance
    // Also parses the effects clause in the same position:
    //     save(path, text) touches files ==> write_file(path, text);
    //     fetch(url) touches net needs url != "" ==> ...;
    //     pure(x) touches nothing ==> x * 2;
    // `touches` is contextual like needs/promises: a variable or
    // function named touches keeps working everywhere else. The only
    // capabilities are files and net (1 and 2 in the mask).
    void parseContracts(std::vector<ContractClause>& needs,
                        std::vector<ContractClause>& promises,
                        bool& touchesDeclared, int& touchesMask) {
        bool sawNothing = false;
        while (peekIdent("needs") || peekIdent("promises") ||
               peekIdent("touches")) {
            if (peekIdent("touches")) {
                int l = advance().line;
                touchesDeclared = true;
                if (peekIdent("nothing")) {
                    advance();
                    if (touchesMask != 0)
                        throw ParseError(l,
                            "'touches nothing' cannot be combined with "
                            "'touches files' / 'touches net' — write only "
                            "the capabilities the function really uses");
                    sawNothing = true;
                } else {
                    while (true) {
                        if (!check(Tok::Ident))
                            throw ParseError(peek().line,
                                "touches needs a capability — write "
                                "'touches files', 'touches net', "
                                "'touches files, net', or 'touches nothing'");
                        Token cap = advance();
                        int bit = cap.lexeme == "files" ? 1
                                : cap.lexeme == "net" ? 2 : 0;
                        if (!bit)
                            throw ParseError(cap.line,
                                "unknown capability '" + cap.lexeme +
                                "' after touches — the capabilities are "
                                "files and net (example: touches files, net)");
                        if (sawNothing)
                            throw ParseError(l,
                                "'touches nothing' cannot be combined with "
                                "'touches " + cap.lexeme + "' — write only "
                                "the capabilities the function really uses");
                        touchesMask |= bit;
                        if (!check(Tok::Comma)) break;
                        // A comma before the next clause word, ==>, or
                        // a flow body is punctuation; before another
                        // capability it continues this list.
                        if (peekIdent("needs", 1) || peekIdent("promises", 1) ||
                            peekIdent("touches", 1) ||
                            peek(1).type == Tok::DefineFunc ||
                            peek(1).type == Tok::LBrace ||
                            peek(1).type == Tok::RBrace) {
                            advance();
                            break;
                        }
                        advance();
                    }
                }
                match(Tok::Comma);
                continue;
            }
            bool isNeeds = peekIdent("needs");
            int l = advance().line;
            while (true) {
                ContractClause clause;
                clause.expr = expression();
                clause.line = l;
                (isNeeds ? needs : promises).push_back(std::move(clause));
                if (!check(Tok::Comma)) break;
                // A comma before the next clause word (or ==>) is just
                // punctuation; a comma before anything else continues
                // this clause's list of conditions.
                if (peekIdent("needs", 1) || peekIdent("promises", 1) ||
                    peekIdent("touches", 1) ||
                    peek(1).type == Tok::DefineFunc) {
                    advance();
                    break;
                }
                advance();
            }
        }
    }

    std::shared_ptr<BlockStmt> block() {
        int l = peek().line;
        int lc = peek().col;
        expect(Tok::LBrace, "expected '{' to start a block — example: when cond { ... }");
        std::vector<StmtPtr> stmts;
        while (!check(Tok::RBrace) && !check(Tok::Eof)) {
            if (check(Tok::Semi)) { advance(); continue; }
            stmts.push_back(statement());
        }
        expect(Tok::RBrace, "expected '}' to close the block — every { needs a matching }");
        auto blk = std::make_shared<BlockStmt>(std::move(stmts), l);
        blk->col = lc;
        return blk;
    }

    StmtPtr statement() {
        DepthGuard guard(stmtDepth, 512, peek().line);
        Token start = peek();
        // `from := 1;` / `match <- x;`: a reserved word being bound
        // as a name — say so, instead of parsing it as its keyword
        // form and failing somewhere confusing.
        std::string word = reservedWord(start);
        if (!word.empty() &&
            (peek(1).type == Tok::Define || peek(1).type == Tok::Bind))
            throw ParseError(start.line, reservedNameError(word), start.col);
        StmtPtr stmt = statementInner();
        if (stmt && stmt->col == 0) stmt->col = start.col;
        return stmt;
    }

    StmtPtr statementInner() {
        if (check(Tok::Draw)) {
            int l = advance().line;
            if (check(Tok::LBrace))
                throw ParseError(l, "draw needs sizes: draw WIDTH by HEIGHT { ... }");
            ExprPtr w = expression();
            if (!match(Tok::By))
                throw ParseError(peek().line, "expected 'by' in: draw WIDTH by HEIGHT { ... }");
            ExprPtr h = expression();
            auto body = block();
            return std::make_shared<DrawStmt>(w, h, body, l);
        }
        if (check(Tok::When))    { advance(); return whenStmt(); }
        if (check(Tok::Unless)) {
            int l = advance().line;
            ExprPtr cond = expression();
            auto body = block();
            // unless cond { body }  =>  when !cond { body }
            auto notCond = std::make_shared<UnaryExpr>("!", cond, l);
            return std::make_shared<IfStmt>(notCond, body, nullptr, l);
        }
        if (check(Tok::Until)) {
            int l = advance().line;
            ExprPtr cond = expression();
            auto body = block();
            // until cond { body }  =>  loop !cond { body }
            auto notCond = std::make_shared<UnaryExpr>("!", cond, l);
            return std::make_shared<WhileStmt>(notCond, body, l);
        }
        if (check(Tok::Loop))    { advance(); return loopStmt(); }
        if (check(Tok::Repeat))  { advance(); return repeatStmt(); }
        if (check(Tok::ReturnArrow)) { advance(); return returnStmt(); }
        if (check(Tok::Bail)) {
            int l = advance().line;
            expect(Tok::Semi, "expected ';' after stop/bail");
            return std::make_shared<BreakStmt>(l);
        }
        if (check(Tok::Skip)) {
            int l = advance().line;
            expect(Tok::Semi, "expected ';' after next/skip");
            return std::make_shared<ContinueStmt>(l);
        }
        if (check(Tok::Assert)) {
            int l = advance().line;
            ExprPtr cond;
            ExprPtr msg = nullptr;
            // assert(cond, "msg"); is the parenthesised form people
            // naturally write — without it, that parsed as asserting a
            // tuple (cond, "msg"), which is always truthy, so the
            // assert silently never failed. But assert (x) == 6; is a
            // grouped condition: only treat '(' as the call form when
            // its matching ')' is followed by ';' or ','.
            bool parenForm = false;
            if (check(Tok::LParen)) {
                int depth = 0;
                for (size_t i = pos; i < toks.size(); i++) {
                    if (toks[i].type == Tok::LParen) depth++;
                    else if (toks[i].type == Tok::RParen && --depth == 0) {
                        Tok after = (i + 1 < toks.size()) ? toks[i + 1].type : Tok::Eof;
                        parenForm = (after == Tok::Semi || after == Tok::Comma);
                        break;
                    }
                }
            }
            if (parenForm && match(Tok::LParen)) {
                cond = expression();
                if (match(Tok::Comma)) msg = expression();
                expect(Tok::RParen, "expected ')' after assert(...)");
                if (!msg && match(Tok::Comma)) msg = expression();
            } else {
                cond = expression();
                if (match(Tok::Comma)) msg = expression();
            }
            expect(Tok::Semi, "expected ';' after assert");
            return std::make_shared<AssertStmt>(cond, msg, l);
        }
        if (check(Tok::Defer)) {
            int l = advance().line;
            // defer when done ... / defer when failed ... — `when` here
            // is part of defer, not a conditional statement.
            int kind = 0;
            if (check(Tok::When)) {
                if (peekIdent("done", 1)) { advance(); advance(); kind = 1; }
                else if (peekIdent("failed", 1)) { advance(); advance(); kind = 2; }
                else throw ParseError(peek().line,
                    "defer when needs 'done' or 'failed' — example: defer when failed print(\"it broke\");");
            }
            // defer accepts a block, a binding, or an expression
            StmtPtr body;
            if (check(Tok::LBrace)) {
                body = block();
            } else if (auto bd = tryBind()) {
                body = bd;
            } else {
                ExprPtr e = expression();
                expect(Tok::Semi, "expected ';' after defer");
                body = std::make_shared<ExprStmt>(e, l);
            }
            return std::make_shared<DeferStmt>(body, l, kind);
        }
        // flow name(params) [: type] [needs ...] { body } — a lazy
        // generator. Only this exact shape is a flow declaration, so
        // `flow := 1;`, `flow()` calls, and a variable named flow keep
        // working. The type, when written, checks every given value.
        if (peekIdent("flow") && peek(1).type == Tok::Ident &&
            peek(2).type == Tok::LParen) {
            int l = advance().line; // flow
            Token name = advance();
            advance(); // (
            std::vector<Param> params;
            if (!check(Tok::RParen)) {
                do {
                    Param prm;
                    if (match(Tok::DotDotDot)) prm.variadic = true;
                    prm.name = expect(Tok::Ident, "expected parameter name in flow").lexeme;
                    if (match(Tok::Colon))
                        prm.type = parseTypeAnnotation("expected parameter type in flow");
                    if (match(Tok::Define)) prm.defaultValue = expression();
                    params.push_back(std::move(prm));
                } while (match(Tok::Comma) && !check(Tok::RParen));
            }
            expect(Tok::RParen, "expected ')' after flow parameters — example: flow count(n) { give n; }");
            std::string rt = "any";
            if (match(Tok::Colon))
                rt = parseTypeAnnotation("expected the type every give must match, e.g. flow count(n) : num { give n; }");
            std::vector<ContractClause> needs, promises;
            bool touchesDeclared = false; int touchesMask = 0;
            parseContracts(needs, promises, touchesDeclared, touchesMask);
            if (!promises.empty())
                throw ParseError(l,
                    "a flow cannot have promises — it gives many values, "
                    "not one answer; use needs for the caller's side, or a "
                    ": type after the parameters to check every give");
            if (!check(Tok::LBrace))
                throw ParseError(peek().line,
                    "expected '{' to start the flow body — example: "
                    "flow count(n) { repeat i from 1 through n { give i; } }");
            auto body = block();
            match(Tok::Semi);
            auto decl = std::make_shared<FuncDeclStmt>(
                name.lexeme, std::move(params), std::move(rt), body, l);
            decl->isFlow = true;
            decl->needs = std::move(needs);
            decl->touchesDeclared = touchesDeclared;
            decl->touchesMask = touchesMask;
            return decl;
        }
        // give expr; — only when a value follows. `give := 1;`,
        // `give <- 2;`, `give()`, `give.x`, and `give[0]` stay
        // ordinary uses of a variable named give.
        if (peekIdent("give")) {
            Tok after = peek(1).type;
            bool startsValue =
                after == Tok::Number || after == Tok::String ||
                after == Tok::Ident || after == Tok::True ||
                after == Tok::False || after == Tok::Nil ||
                after == Tok::Minus || after == Tok::Bang ||
                after == Tok::Tilde || after == Tok::LBracket ||
                after == Tok::MapOpen || after == Tok::SetOpen ||
                after == Tok::New || after == Tok::Match;
            if (startsValue) {
                int l = advance().line;
                ExprPtr v = expression();
                expect(Tok::Semi, "expected ';' after give value — example: give i;");
                return std::make_shared<GiveStmt>(v, l);
            }
            if (after == Tok::Semi)
                throw ParseError(peek().line,
                    "give needs a value — example: give i; (give nil; to hand out nil)");
        }
        // check "name" { ... } — only this exact shape is a check
        // block; check(...) calls and a variable named check are
        // untouched.
        if (peekIdent("check") && peek(1).type == Tok::String &&
            peek(2).type == Tok::LBrace) {
            int l = advance().line;
            Token name = advance();
            if (name.str.empty())
                throw ParseError(l, "check needs a name — example: check \"withdraw works\" { assert withdraw(10, 3) == 7; }");
            auto body = block();
            match(Tok::Semi);
            return std::make_shared<CheckStmt>(name.str, body, l);
        }
        if (check(Tok::Throw)) {
            int l = advance().line;
            ExprPtr v = expression();
            expect(Tok::Semi, "expected ';' after throw");
            return std::make_shared<ThrowStmt>(v, l);
        }
        if (check(Tok::Try)) {
            int l = advance().line;
            auto tb = block();
            expect(Tok::Catch, "expected 'catch' after try block");
            std::string errVar;
            if (check(Tok::Ident)) errVar = advance().lexeme;
            else if (!reservedWord(peek()).empty())
                throw ParseError(peek().line,
                                 reservedNameError(reservedWord(peek())),
                                 peek().col);
            auto cb = block();
            return std::make_shared<TryCatchStmt>(tb, errVar, cb, l);
        }
        if (check(Tok::Record)) {
            int l = advance().line;
            Token name = expect(Tok::Ident, "expected record name");
            expect(Tok::LBrace, "expected '{' after record name");
            std::vector<std::pair<std::string, std::string>> fields;
            std::vector<std::pair<std::string, ExprPtr>> defaults;
            std::vector<ContractClause> always;
            std::vector<std::shared_ptr<Function>> methods;
            while (!check(Tok::RBrace) && !check(Tok::Eof)) {
                // always <condition> — an invariant. A field or method
                // actually named `always` (always: num, always := 1,
                // always() ==> ...) still parses as a field/method.
                if (peekIdent("always") &&
                    peek(1).type != Tok::Colon && peek(1).type != Tok::Define &&
                    peek(1).type != Tok::LParen && peek(1).type != Tok::Comma &&
                    peek(1).type != Tok::RBrace) {
                    int al = advance().line;
                    ContractClause clause;
                    clause.expr = expression();
                    clause.line = al;
                    always.push_back(std::move(clause));
                    match(Tok::Comma);
                    continue;
                }
                Token fname = expect(Tok::Ident, "expected field or method name");
                if (check(Tok::Colon) || check(Tok::Define)) {
                    std::string ftype = "any";
                    if (match(Tok::Colon))
                        ftype = parseTypeAnnotation("expected field type");
                    fields.push_back({fname.lexeme, ftype});
                    if (match(Tok::Define))
                        defaults.push_back({fname.lexeme, expression()});
                    if (match(Tok::Comma)) continue;
                    if (peekIdent("always")) continue; // always may follow without a comma
                    break;
                }
                // method: name(params) ==> body
                expect(Tok::LParen, "expected ':' for field or '(' for method");
                std::vector<Param> params;
                // implicit self
                Param selfP; selfP.name = "self"; params.push_back(selfP);
                if (!check(Tok::RParen)) {
                    do {
                        Param p;
                        if (match(Tok::DotDotDot)) p.variadic = true;
                        p.name = expect(Tok::Ident, "expected param").lexeme;
                        if (match(Tok::Colon)) p.type = parseTypeAnnotation("expected parameter type");
                        if (match(Tok::Define)) p.defaultValue = expression();
                        params.push_back(std::move(p));
                    } while (match(Tok::Comma) && !check(Tok::RParen));
                }
                expect(Tok::RParen, "expected ')' after method params");
                std::string retType = "any";
                if (match(Tok::Colon)) retType = parseTypeAnnotation("expected return type");
                std::vector<ContractClause> mNeeds, mPromises;
                bool mTouchesDeclared = false; int mTouchesMask = 0;
                parseContracts(mNeeds, mPromises, mTouchesDeclared, mTouchesMask);
                expect(Tok::DefineFunc, "expected '==>' after method params");
                std::shared_ptr<BlockStmt> body;
                if (check(Tok::LBrace)) body = block();
                else {
                    ExprPtr e = expression();
                    std::vector<StmtPtr> ss;
                    ss.push_back(std::make_shared<ReturnStmt>(e, fname.line));
                    body = std::make_shared<BlockStmt>(std::move(ss), fname.line);
                }
                auto fn = gcMake<Function>(GcKind::Func);
                fn->name = fname.lexeme;
                fn->touchesDeclared = mTouchesDeclared;
                fn->touchesMask = mTouchesMask;
                fn->touchesLine = fname.line;
                fn->params = std::move(params);
                fn->returnType = retType;
                fn->needs = std::move(mNeeds);
                fn->promises = std::move(mPromises);
                fn->body = body;
                methods.push_back(fn);
                if (match(Tok::Comma)) continue;
                if (peekIdent("always")) continue;
                break;
            }
            expect(Tok::RBrace, "expected '}' after record body");
            auto stmt = std::make_shared<RecordDeclStmt>(name.lexeme, std::move(fields), l);
            stmt->methods = std::move(methods);
            stmt->defaults = std::move(defaults);
            stmt->always = std::move(always);
            return stmt;
        }

        if (check(Tok::Trait)) {
            int l = advance().line;
            Token name = expect(Tok::Ident, "expected trait name");
            expect(Tok::LBrace, "expected '{' after trait name");
            std::vector<TraitMethodSig> methods;
            while (!check(Tok::RBrace) && !check(Tok::Eof)) {
                TraitMethodSig sig;
                Token mname = expect(Tok::Ident, "expected method name in trait");
                sig.name = mname.lexeme;
                sig.line = mname.line;
                expect(Tok::LParen, "expected '(' after trait method name");
                if (!check(Tok::RParen)) {
                    do {
                        Param prm;
                        if (match(Tok::DotDotDot)) prm.variadic = true;
                        prm.name = expect(Tok::Ident, "expected param name").lexeme;
                        if (match(Tok::Colon)) prm.type = parseTypeAnnotation("expected parameter type");
                        if (match(Tok::Define)) prm.defaultValue = expression();
                        sig.params.push_back(std::move(prm));
                    } while (match(Tok::Comma) && !check(Tok::RParen));
                }
                expect(Tok::RParen, "expected ')' after trait method params");
                if (match(Tok::Colon)) sig.returnType = parseTypeAnnotation("expected return type");
                std::vector<ContractClause> tNeeds, tPromises;
                bool tTouchesDeclared = false; int tTouchesMask = 0;
                parseContracts(tNeeds, tPromises, tTouchesDeclared, tTouchesMask);
                sig.touchesDeclared = tTouchesDeclared;
                sig.touchesMask = tTouchesMask;
                if ((!tNeeds.empty() || !tPromises.empty()) && !check(Tok::DefineFunc))
                    throw ParseError(peek().line,
                        "needs/promises in a trait need a default body (==> ...) — "
                        "otherwise put the contract on the impl method that does the work");
                // Default method: `greet() : str ==> "hi " + self.name()`
                // An impl may omit it and inherits this body.
                if (match(Tok::DefineFunc)) {
                    std::shared_ptr<BlockStmt> body;
                    if (check(Tok::LBrace)) body = block();
                    else {
                        ExprPtr e = expression();
                        std::vector<StmtPtr> ss;
                        ss.push_back(std::make_shared<ReturnStmt>(e, mname.line));
                        body = std::make_shared<BlockStmt>(std::move(ss), mname.line);
                    }
                    auto fn = gcMake<Function>(GcKind::Func);
                    fn->name = sig.name;
                    Param selfP; selfP.name = "self";
                    fn->params.push_back(selfP);
                    for (const auto& prm : sig.params) fn->params.push_back(prm);
                    fn->returnType = sig.returnType;
                    fn->needs = std::move(tNeeds);
                    fn->promises = std::move(tPromises);
                    fn->touchesDeclared = tTouchesDeclared;
                    fn->touchesMask = tTouchesMask;
                    fn->touchesLine = mname.line;
                    fn->body = body;
                    sig.defaultFn = fn;
                }
                methods.push_back(std::move(sig));
                if (!match(Tok::Comma)) break;
            }
            expect(Tok::RBrace, "expected '}' after trait body");
            match(Tok::Semi);
            return std::make_shared<TraitDeclStmt>(name.lexeme, std::move(methods), l);
        }
        if (check(Tok::Impl)) {
            int l = advance().line;
            std::string traitName, typeName;
            Token first = expect(Tok::Ident, "expected type or trait name after impl");
            if (match(Tok::For)) {
                traitName = first.lexeme;
                typeName = expect(Tok::Ident, "expected type name after 'for'").lexeme;
            } else {
                typeName = first.lexeme;
            }
            expect(Tok::LBrace, "expected '{' after impl header");
            std::vector<std::shared_ptr<Function>> methods;
            while (!check(Tok::RBrace) && !check(Tok::Eof)) {
                Token mname = expect(Tok::Ident, "expected method name");
                expect(Tok::LParen, "expected '(' after method name");
                std::vector<Param> params;
                Param selfP; selfP.name = "self"; params.push_back(selfP);
                if (!check(Tok::RParen)) {
                    do {
                        Param p;
                        if (match(Tok::DotDotDot)) p.variadic = true;
                        p.name = expect(Tok::Ident, "expected param").lexeme;
                        if (match(Tok::Colon)) p.type = parseTypeAnnotation("expected parameter type");
                        if (match(Tok::Define)) p.defaultValue = expression();
                        params.push_back(std::move(p));
                    } while (match(Tok::Comma) && !check(Tok::RParen));
                }
                expect(Tok::RParen, "expected ')'");
                std::string retType = "any";
                if (match(Tok::Colon)) retType = parseTypeAnnotation("expected return type");
                std::vector<ContractClause> mNeeds, mPromises;
                bool mTouchesDeclared = false; int mTouchesMask = 0;
                parseContracts(mNeeds, mPromises, mTouchesDeclared, mTouchesMask);
                expect(Tok::DefineFunc, "expected '==>' after method params");
                std::shared_ptr<BlockStmt> body;
                if (check(Tok::LBrace)) body = block();
                else {
                    ExprPtr e = expression();
                    std::vector<StmtPtr> ss;
                    ss.push_back(std::make_shared<ReturnStmt>(e, mname.line));
                    body = std::make_shared<BlockStmt>(std::move(ss), mname.line);
                }
                auto fn = gcMake<Function>(GcKind::Func);
                fn->name = mname.lexeme;
                fn->params = std::move(params);
                fn->returnType = retType;
                fn->needs = std::move(mNeeds);
                fn->promises = std::move(mPromises);
                fn->touchesDeclared = mTouchesDeclared;
                fn->touchesMask = mTouchesMask;
                fn->touchesLine = mname.line;
                fn->body = body;
                methods.push_back(fn);
                if (!match(Tok::Comma)) break;
            }
            expect(Tok::RBrace, "expected '}' after impl body");
            return std::make_shared<ImplStmt>(traitName, typeName, std::move(methods), l);
        }
        if (check(Tok::Enum)) {
            int l = advance().line;
            Token name = expect(Tok::Ident, "expected enum name");
            expect(Tok::LBrace, "expected '{' after enum name");
            std::vector<EnumVariantDecl> variants;
            while (!check(Tok::RBrace) && !check(Tok::Eof)) {
                EnumVariantDecl vd;
                vd.name = expect(Tok::Ident, "expected variant name").lexeme;
                if (match(Tok::LParen)) {
                    if (!check(Tok::RParen)) {
                        do {
                            vd.fields.push_back(expect(Tok::Ident, "expected field name").lexeme);
                        } while (match(Tok::Comma) && !check(Tok::RParen));
                    }
                    expect(Tok::RParen, "expected ')' after variant fields");
                }
                variants.push_back(std::move(vd));
                if (!match(Tok::Comma)) break;
            }
            expect(Tok::RBrace, "expected '}' after enum body");
            {
                std::vector<std::pair<std::string, size_t>> shape;
                for (const auto& vd : variants) shape.push_back({vd.name, vd.fields.size()});
                bool replaced = false;
                for (auto& ke : knownEnums)
                    if (ke.first == name.lexeme) { ke.second = shape; replaced = true; }
                if (!replaced) knownEnums.push_back({name.lexeme, std::move(shape)});
            }
            return std::make_shared<EnumDeclStmt>(name.lexeme, std::move(variants), l);
        }
        // borrow "m" as M { sqrt(x: num): num; } — FFI signatures.
        // Only this exact shape is a borrow, so a variable or function
        // named borrow keeps working everywhere else.
        if (peekIdent("borrow") && peek(1).type == Tok::String &&
            !peek(1).bytes && peek(2).type == Tok::As) {
            int l = advance().line; // borrow
            Token lib = advance();
            if (lib.str.empty())
                throw ParseError(l, "borrow needs a library name — example: borrow \"m\" as M { sqrt(x: num): num; }");
            advance(); // as
            Token asName = expect(Tok::Ident,
                "expected a name after 'as' in borrow — example: borrow \"m\" as M { sqrt(x: num): num; }");
            expect(Tok::LBrace,
                "expected '{' after borrow name — example: borrow \"m\" as M { sqrt(x: num): num; }");
            // Borrow types: num/int/int32/str/bytes/void scalars,
            // arr<int> (copied in and back out), shape { ... } (a C
            // struct by value, as a Vela map), and fn(...) callbacks
            // (a Vela function the C side calls back). Encoded as
            // one string for FfiSig; BorrowStmt::exec parses it.
            std::function<std::string(bool)> ffiType =
                [&](bool isReturn) -> std::string {
                Token t = expect(Tok::Ident,
                    "expected a type in borrow signature — types are num, int, int32, str, bytes, arr<int>, shape { ... }, fn(...) for a callback" +
                    std::string(isReturn ? ", or void" : ""));
                if (t.lexeme == "num" || t.lexeme == "int" ||
                    t.lexeme == "int32" || t.lexeme == "str" ||
                    t.lexeme == "bytes")
                    return t.lexeme;
                if (t.lexeme == "void") {
                    if (isReturn) return t.lexeme;
                    throw ParseError(t.line,
                        "void cannot be a borrow parameter type — parameters are num, int, int32, str, bytes, arr<int>, shape { ... } or fn(...); void is only for a function that returns nothing");
                }
                if (t.lexeme == "arr") {
                    if (isReturn)
                        throw ParseError(t.line,
                            "arr<...> cannot be a borrow return type — a C function cannot hand back a Vela list; return shape { ... } or a scalar, or pass arr<int> as a parameter (it is copied in and back out)");
                    expect(Tok::Lt,
                        "expected '<' after arr in borrow signature — example: values: arr<int>");
                    Token elem = expect(Tok::Ident,
                        "expected an element type inside arr<...> — arr<int>, arr<int32> or arr<num>");
                    if (elem.lexeme != "int" && elem.lexeme != "int32" &&
                        elem.lexeme != "num")
                        throw ParseError(elem.line,
                            "arr<" + elem.lexeme + "> is not a borrow type — the element type is int, int32 or num (a C array of numbers, copied in and back out)");
                    expect(Tok::Gt,
                        "expected '>' to close arr<...> in borrow signature — example: values: arr<int>");
                    return "arr<" + elem.lexeme + ">";
                }
                if (t.lexeme == "shape") {
                    expect(Tok::LBrace,
                        "expected '{' after shape in borrow signature — example: shape { quot: int32, rem: int32 }");
                    std::string out = "shape{";
                    std::vector<std::string> seen;
                    if (check(Tok::RBrace))
                        throw ParseError(t.line,
                            "shape { } is empty — name at least one field, example: shape { quot: int32, rem: int32 }");
                    while (true) {
                        Token fname = expect(Tok::Ident,
                            "expected a field name in shape — example: shape { quot: int32, rem: int32 }");
                        for (const auto& prev : seen)
                            if (prev == fname.lexeme)
                                throw ParseError(fname.line,
                                    "duplicate field '" + fname.lexeme + "' in shape — each field appears once");
                        seen.push_back(fname.lexeme);
                        expect(Tok::Colon,
                            "expected ':' and a type after shape field '" + fname.lexeme +
                            "' — example: shape { quot: int32, rem: int32 }");
                        Token ftype = expect(Tok::Ident,
                            "expected a field type in shape — fields are num, int or int32");
                        if (ftype.lexeme != "num" && ftype.lexeme != "int" &&
                            ftype.lexeme != "int32")
                            throw ParseError(ftype.line,
                                "shape field '" + fname.lexeme + "' cannot be " + ftype.lexeme +
                                " — shape fields are num, int or int32 (no text, bytes, lists, callbacks or nested shapes; a shape is a small C struct by value)");
                        if (seen.size() > 1) out += ",";
                        out += fname.lexeme + ":" + ftype.lexeme;
                        if (!match(Tok::Comma)) break;
                        if (check(Tok::RBrace)) break;
                    }
                    expect(Tok::RBrace,
                        "expected '}' to close shape — example: shape { quot: int32, rem: int32 }");
                    return out + "}";
                }
                if (t.lexeme == "fn") {
                    if (isReturn)
                        throw ParseError(t.line,
                            "fn(...) cannot be a borrow return type — a C function cannot hand back a Vela function; callbacks are parameters the C side calls during the borrowed call");
                    expect(Tok::LParen,
                        "expected '(' after fn in borrow signature — example: compare: fn(*int, *int): int32");
                    std::string out = "fn(";
                    int cbParams = 0;
                    if (!check(Tok::RParen)) {
                        while (true) {
                            if (++cbParams > 4)
                                throw ParseError(t.line,
                                    "a borrow callback takes at most 4 parameters — wrap the C function in a smaller helper library function");
                            bool star = match(Tok::Star);
                            Token pt = expect(Tok::Ident,
                                "expected a callback parameter type — num, int, int32, str, bytes, or *int / *int32 / *num for a value the C side points at (qsort's compare gets *int, *int)");
                            if (pt.lexeme == "str" || pt.lexeme == "bytes") {
                                if (star)
                                    throw ParseError(pt.line,
                                        "write fn(" + pt.lexeme + "), not fn(*" + pt.lexeme +
                                        ") — " + pt.lexeme + " already means the C side hands over text/bytes, copied into a Vela value");
                            } else if (pt.lexeme != "num" && pt.lexeme != "int" &&
                                       pt.lexeme != "int32") {
                                throw ParseError(pt.line,
                                    "callback parameter cannot be " + pt.lexeme +
                                    " — callback parameters are num, int, int32, str, bytes, or *int / *int32 / *num (the * means C passes the address and your function receives the value)");
                            }
                            if (cbParams > 1) out += ",";
                            out += (star ? "*" : "") + pt.lexeme;
                            if (!match(Tok::Comma)) break;
                        }
                    }
                    expect(Tok::RParen,
                        "expected ')' after callback parameters — example: compare: fn(*int, *int): int32");
                    expect(Tok::Colon,
                        "expected ':' and the callback return type — example: compare: fn(*int, *int): int32");
                    Token rt = expect(Tok::Ident,
                        "expected the callback return type — num, int, int32 or void");
                    if (rt.lexeme != "num" && rt.lexeme != "int" &&
                        rt.lexeme != "int32" && rt.lexeme != "void")
                        throw ParseError(rt.line,
                            "a callback cannot return " + rt.lexeme +
                            " — callback returns are num, int, int32 or void (text/bytes would need C to own the buffer, which Vela cannot promise)");
                    return out + "):" + rt.lexeme;
                }
                throw ParseError(t.line,
                    "unknown type '" + t.lexeme + "' in borrow signature — types are num (C double), int (C 64-bit integer), int32 (C int), str (C char*), bytes (C unsigned char*), arr<int> (copied in and back out), shape { quot: int32, rem: int32 } (C struct by value, as a map), fn(*int, *int): int32 (callback)" +
                    std::string(isReturn ? ", and void" : ""));
            };
            std::vector<FfiSig> sigs;
            while (!check(Tok::RBrace) && !check(Tok::Eof)) {
                FfiSig sig;
                Token fname = expect(Tok::Ident,
                    "expected a function name in borrow block — example: sqrt(x: num): num;");
                sig.name = fname.lexeme;
                sig.line = fname.line;
                for (const auto& prev : sigs)
                    if (prev.name == sig.name)
                        throw ParseError(fname.line,
                            "duplicate borrow signature '" + sig.name + "' — keep one signature per function");
                expect(Tok::LParen,
                    "expected '(' after borrow function name — example: sqrt(x: num): num;");
                if (!check(Tok::RParen)) {
                    do {
                        Token pname = expect(Tok::Ident,
                            "expected a parameter name in borrow signature — example: sqrt(x: num): num;");
                        expect(Tok::Colon,
                            "expected ':' and a type after borrow parameter '" + pname.lexeme +
                            "' — every borrow parameter needs an explicit type, example: sqrt(x: num): num;");
                        std::string ptype = ffiType(false);
                        for (const auto& prev : sig.params)
                            if (prev.first == pname.lexeme)
                                throw ParseError(pname.line,
                                    "duplicate parameter name '" + pname.lexeme + "' in borrow signature '" + sig.name + "'");
                        sig.params.push_back({pname.lexeme, ptype});
                        if (sig.params.size() > 8)
                            throw ParseError(fname.line,
                                "borrow signature '" + sig.name + "' has more than 8 parameters — Vela borrow supports at most 8; wrap the C function in a smaller helper library function");
                    } while (match(Tok::Comma) && !check(Tok::RParen));
                }
                expect(Tok::RParen,
                    "expected ')' after borrow parameters — example: sqrt(x: num): num;");
                if (match(Tok::Colon)) sig.returnType = ffiType(true);
                expect(Tok::Semi,
                    "expected ';' after borrow signature — example: sqrt(x: num): num;");
                sigs.push_back(std::move(sig));
            }
            expect(Tok::RBrace, "expected '}' to close the borrow block");
            if (sigs.empty())
                throw ParseError(l,
                    "borrow block is empty — name at least one function, example: borrow \"m\" as M { sqrt(x: num): num; }");
            match(Tok::Semi);
            return std::make_shared<BorrowStmt>(lib.str, asName.lexeme,
                                                std::move(sigs), l);
        }
        if (check(Tok::Import)) {
            int l = advance().line;
            // import { a, b } from "path";
            if (check(Tok::LBrace)) {
                advance();
                std::vector<std::string> names;
                if (!check(Tok::RBrace)) {
                    do {
                        names.push_back(expect(Tok::Ident, "expected name in import list").lexeme);
                    } while (match(Tok::Comma) && !check(Tok::RBrace));
                }
                expect(Tok::RBrace, "expected '}' after import list");
                expect(Tok::From, "expected 'from' after import list");
                Token pathTok = expect(Tok::String, "expected string path after 'from'");
                expect(Tok::Semi, "expected ';' after import");
                return std::make_shared<ImportStmt>(pathTok.str, std::move(names), l);
            }
            Token pathTok = expect(Tok::String, "expected string path after 'import'");
            std::string asName;
            if (match(Tok::As)) asName = expect(Tok::Ident, "expected identifier after 'as'").lexeme;
            expect(Tok::Semi, "expected ';' after import");
            return std::make_shared<ImportStmt>(pathTok.str, asName, l);
        }
        if (check(Tok::LBrace)) return block();

        if (auto fd = tryFuncDecl()) return fd;
        if (auto bd = tryBind()) return bd;

        int l = peek().line;
        ExprPtr e = expression();
        expect(Tok::Semi, "expected ';' after expression");
        return std::make_shared<ExprStmt>(e, l);
    }

    StmtPtr tryFuncDecl() {
        size_t save = pos;
        if (!check(Tok::Ident)) return nullptr;
        Token name = advance();
        if (!check(Tok::LParen)) { pos = save; return nullptr; }
        advance();

        std::vector<Param> params;
        bool ok = true;
        if (!check(Tok::RParen)) {
            while (true) {
                bool variadic = false;
                if (check(Tok::DotDotDot)) { advance(); variadic = true; }
                if (!check(Tok::Ident)) { ok = false; break; }
                Token pn = advance();
                Param p;
                p.name = pn.lexeme;
                p.variadic = variadic;
                if (check(Tok::Colon)) {
                    advance();
                    p.type = parseTypeAnnotation("expected parameter type");
                }
                if (check(Tok::Define)) {
                    advance();
                    p.defaultValue = expression();
                }
                params.push_back(std::move(p));
                if (check(Tok::Comma)) { advance(); continue; }
                break;
            }
        }
        if (!ok || !check(Tok::RParen)) { pos = save; return nullptr; }
        advance();

        std::string rt = "any";
        if (check(Tok::Colon)) {
            advance();
            rt = parseTypeAnnotation("expected return type");
        }
        std::vector<ContractClause> needs, promises;
        bool touchesDeclared = false; int touchesMask = 0;
        parseContracts(needs, promises, touchesDeclared, touchesMask);
        if (!check(Tok::DefineFunc)) {
            if (!needs.empty() || !promises.empty() || touchesDeclared)
                throw ParseError(peek().line,
                    "expected '==>' after needs/promises/touches — example: withdraw(balance, amount) needs amount > 0 promises answer == balance - amount ==> balance - amount;");
            pos = save; return nullptr;
        }
        advance();

        std::shared_ptr<BlockStmt> blk;
        if (check(Tok::LBrace)) {
            blk = block();
        } else {
            ExprPtr expr = expression();
            expect(Tok::Semi, "expected ';' after function body");
            std::vector<StmtPtr> stmts;
            stmts.push_back(std::make_shared<ReturnStmt>(expr, name.line));
            blk = std::make_shared<BlockStmt>(std::move(stmts), name.line);
        }
        auto decl = std::make_shared<FuncDeclStmt>(name.lexeme, std::move(params), std::move(rt), blk, name.line);
        decl->needs = std::move(needs);
        decl->promises = std::move(promises);
        decl->touchesDeclared = touchesDeclared;
        decl->touchesMask = touchesMask;
        return decl;
    }

    StmtPtr tryBind() {
        size_t save = pos;

        // Array destructuring: [a, b] := arr;  [first, ...rest] := arr;
        // A slot may carry a default for when the array is short:
        // [a, b := 0, ...rest] := [1] binds b to 0 and rest to [].
        if (check(Tok::LBracket)) {
            int l = peek().line;
            advance();
            std::vector<std::pair<std::string, ExprPtr>> names;
            std::string restName;
            if (!check(Tok::RBracket)) {
                do {
                    if (check(Tok::DotDotDot)) {
                        advance();
                        restName = expect(Tok::Ident, "expected name after '...'").lexeme;
                        match(Tok::Comma);
                        break;
                    }
                    std::string nm = expect(Tok::Ident, "expected name in destructure").lexeme;
                    ExprPtr fallback = nullptr;
                    if (match(Tok::Define)) fallback = expression();
                    names.push_back({nm, fallback});
                } while (match(Tok::Comma) && !check(Tok::RBracket));
            }
            expect(Tok::RBracket, "expected ']'");
            if (!check(Tok::Define) && !check(Tok::Bind)) { pos = save; return nullptr; }
            Token op = advance();
            ExprPtr val = expression();
            expect(Tok::Semi, "expected ';' after binding");
            // Expand into multiple binds via a small block
            std::vector<StmtPtr> stmts;
            // tmp := val
            std::string tmp = "__des" + std::to_string(l) + "_" + std::to_string(desCounter++);
            stmts.push_back(std::make_shared<BindStmt>(
                std::make_shared<VarExpr>(tmp, l), "any", op.lexeme, val, l));
            for (size_t i = 0; i < names.size(); i++) {
                ExprPtr access;
                if (names[i].second) {
                    access = std::make_shared<DestructureGetExpr>(
                        std::make_shared<VarExpr>(tmp, l), (long long)i,
                        names[i].second, l);
                } else {
                    auto idx = std::make_shared<LiteralExpr>(Value::Num(static_cast<double>(i)), l);
                    access = std::make_shared<IndexExpr>(
                        std::make_shared<VarExpr>(tmp, l), idx, l);
                }
                stmts.push_back(std::make_shared<BindStmt>(
                    std::make_shared<VarExpr>(names[i].first, l), "any", op.lexeme, access, l));
            }
            if (!restName.empty()) {
                auto start = std::make_shared<LiteralExpr>(Value::Num(static_cast<double>(names.size())), l);
                auto slice = std::make_shared<SliceExpr>(
                    std::make_shared<VarExpr>(tmp, l), start, nullptr, nullptr, l);
                stmts.push_back(std::make_shared<BindStmt>(
                    std::make_shared<VarExpr>(restName, l), "any", op.lexeme, slice, l));
            }
            return std::make_shared<BlockStmt>(std::move(stmts), -1);
        }

        // Map destructuring: %{"name": name, "age": age} := person;
        // A slot may carry a default for an absent key (a present nil
        // stays nil): %{name: n := "anon"} := user;  %{name := "anon"}
        // is the shorthand when the variable takes the key's name.
        if (check(Tok::MapOpen)) {
            int l = peek().line;
            advance();
            struct MapBind { std::string key; std::string var; ExprPtr fallback; };
            std::vector<MapBind> bindings;
            if (!check(Tok::RBrace)) {
                do {
                    std::string key;
                    bool bareKey = false;
                    if (check(Tok::String)) {
                        key = advance().str;
                    } else if (check(Tok::Ident)) {
                        key = advance().lexeme;
                        bareKey = true;
                    } else { pos = save; return nullptr; }
                    std::string var;
                    if (match(Tok::Colon)) {
                        var = expect(Tok::Ident, "expected variable name").lexeme;
                    } else if (bareKey) {
                        var = key; // shorthand: %{name} / %{name := "anon"}
                    } else {
                        expect(Tok::Colon, "expected ':' in map destructure");
                    }
                    ExprPtr fallback = nullptr;
                    if (match(Tok::Define)) fallback = expression();
                    bindings.push_back({key, var, fallback});
                } while (match(Tok::Comma) && !check(Tok::RBrace));
            }
            expect(Tok::RBrace, "expected '}' to close the block — every { needs a matching }");
            if (!check(Tok::Define) && !check(Tok::Bind)) { pos = save; return nullptr; }
            Token op = advance();
            ExprPtr val = expression();
            expect(Tok::Semi, "expected ';' after binding");
            std::vector<StmtPtr> stmts;
            std::string tmp = "__desm" + std::to_string(l) + "_" + std::to_string(desCounter++);
            stmts.push_back(std::make_shared<BindStmt>(
                std::make_shared<VarExpr>(tmp, l), "any", op.lexeme, val, l));
            for (const auto& b : bindings) {
                ExprPtr access;
                if (b.fallback) {
                    access = std::make_shared<DestructureGetExpr>(
                        std::make_shared<VarExpr>(tmp, l), b.key, b.fallback, l);
                } else {
                    auto keyLit = std::make_shared<LiteralExpr>(Value::Str(b.key), l);
                    access = std::make_shared<IndexExpr>(
                        std::make_shared<VarExpr>(tmp, l), keyLit, l);
                }
                stmts.push_back(std::make_shared<BindStmt>(
                    std::make_shared<VarExpr>(b.var, l), "any", op.lexeme, access, l));
            }
            return std::make_shared<BlockStmt>(std::move(stmts), -1);
        }

        if (!check(Tok::Ident)) return nullptr;
        Token name = advance();
        ExprPtr target = std::make_shared<VarExpr>(name.lexeme, name.line);
        bool hasIndex = false;
        while (true) {
            if (check(Tok::LBracket)) {
                int bl = advance().line;
                if (check(Tok::Colon)) {
                    advance();
                    ExprPtr endE = nullptr;
                    ExprPtr stepE = nullptr;
                    if (!check(Tok::RBracket) && !check(Tok::Colon)) endE = expression();
                    if (match(Tok::Colon)) {
                        if (!check(Tok::RBracket)) stepE = expression();
                    }
                    expect(Tok::RBracket, "expected ']'");
                    target = std::make_shared<SliceExpr>(target, nullptr, endE, stepE, bl);
                } else {
                    ExprPtr idx = expression();
                    if (match(Tok::Colon)) {
                        ExprPtr endE = nullptr;
                        ExprPtr stepE = nullptr;
                        if (!check(Tok::RBracket) && !check(Tok::Colon)) endE = expression();
                        if (match(Tok::Colon)) {
                            if (!check(Tok::RBracket)) stepE = expression();
                        }
                        expect(Tok::RBracket, "expected ']'");
                        target = std::make_shared<SliceExpr>(target, idx, endE, stepE, bl);
                    } else {
                        expect(Tok::RBracket, "expected ']'");
                        target = std::make_shared<IndexExpr>(target, idx, bl);
                    }
                }
                hasIndex = true;
            } else if (check(Tok::Dot)) {
                advance();
                // flow.next() at statement start reaches here first.
                std::string fname;
                if (check(Tok::Skip) && peek().lexeme == "next") {
                    advance();
                    fname = "next";
                } else {
                    fname = expect(Tok::Ident, "expected field name").lexeme;
                }
                target = std::make_shared<FieldExpr>(target, fname, false, name.line);
                hasIndex = true;
            } else break;
        }

        std::string type = "any";
        if (!hasIndex && check(Tok::Colon)) {
            advance();
            type = parseTypeAnnotation("expected type after ':'");
        }

        if (check(Tok::Define) || check(Tok::Bind)) {
            Token op = advance();
            if (check(Tok::Semi) || check(Tok::Eof) || check(Tok::RBrace))
                throw ParseError(op.line,
                    std::string("expected a value after '") + op.lexeme +
                    "' — example: x " + op.lexeme + " 10;");
            ExprPtr val = expression();
            expect(Tok::Semi, "expected ';' after binding");
            return std::make_shared<BindStmt>(target, std::move(type), op.lexeme, val, name.line);
        }

        pos = save;
        return nullptr;
    }

    StmtPtr whenStmt() {
        DepthGuard guard(stmtDepth, 512, peek().line);
        int l = prevLine();
        if (check(Tok::LBrace))
            throw ParseError(peek().line,
                "when needs a condition before '{' — example: when msg == \"hi\" { print(msg); }");
        ExprPtr cond = expression();
        auto thenB = block();
        StmtPtr elseB = nullptr;
        if (match(Tok::Else)) {
            if (check(Tok::When)) { advance(); elseB = whenStmt(); }
            else elseB = block();
        }
        return std::make_shared<IfStmt>(cond, thenB, elseB, l);
    }

    StmtPtr loopStmt() {
        int l = prevLine();
        ExprPtr cond;
        if (check(Tok::LBrace)) {
            // infinite loop: loop { ... }
            cond = std::make_shared<LiteralExpr>(Value::Bool(true), l);
        } else {
            cond = expression();
        }
        auto body = block();
        return std::make_shared<WhileStmt>(cond, body, l);
    }

    StmtPtr repeatStmt() {
        int l = prevLine();
        // Destructure form: repeat [a, b] in items { }
        if (check(Tok::LBracket)) {
            advance();
            std::vector<std::string> names;
            if (!check(Tok::RBracket)) {
                do {
                    names.push_back(expect(Tok::Ident, "expected name in repeat destructure").lexeme);
                } while (match(Tok::Comma) && !check(Tok::RBracket));
            }
            expect(Tok::RBracket, "expected ']'");
            expect(Tok::In, "expected 'in' after repeat destructure");
            ExprPtr iterable = expression();
            auto body = block();
            return std::make_shared<ForEachStmt>(std::move(names), iterable, body, l);
        }
        // repeat (expr) times { ... } — count from any expression, read once
        // example: repeat (len(items)) times { ... }
        if (check(Tok::LParen)) {
            advance();
            ExprPtr count = expression();
            expect(Tok::RParen, "expected ')' after repeat count — example: repeat (len(items)) times { ... }");
            if (!(check(Tok::Ident) && peek().lexeme == "times"))
                throw ParseError(peek().line, "expected 'times' after repeat count — example: repeat (len(items)) times { ... }");
            advance(); // times
            auto body = block();
            auto start = std::make_shared<LiteralExpr>(Value::Num(0), l);
            return std::make_shared<ForRangeStmt>("__times", start, count, false, body, l, nullptr);
        }
        if (check(Tok::Minus))
            throw ParseError(peek().line, "repeat N times needs a whole number of times, not a negative count — example: repeat 5 times { ... }");
        // repeat 5 times { ... }  — no variable needed
        if (check(Tok::Ident) && peek(1).type == Tok::Ident && peek(1).lexeme == "times") {
            Token varTok = advance(); advance(); // name, times
            auto body = block();
            auto start = std::make_shared<LiteralExpr>(Value::Num(0), l);
            auto end = std::make_shared<VarExpr>(varTok.lexeme, l);
            return std::make_shared<ForRangeStmt>("__times", start, end, false, body, l, nullptr);
        }
        if (check(Tok::Number)) {
            Token numTok = advance();
            // Suffixed literals (2n / 2d) carry num == 0 in the token;
            // reading num here made `repeat 2n times` silently run
            // zero times. Build the real literal value instead.
            Value countVal;
            if (numTok.dec) {
                bool ok = false;
                DecVal dv = decParse(numTok.lexeme, ok);
                if (!ok) throw ParseError(numTok.line, "decimal literal is too large");
                if (decCmp(dv, decToWhole(dv, "floor")) != 0)
                    throw ParseError(numTok.line, "repeat N times needs a whole number of times — example: repeat 5 times { ... }");
                countVal = Value::Dec(dv);
            } else if (numTok.big) {
                bool ok = false;
                BigInt bv = bigFromString(numTok.lexeme, ok);
                if (!ok) throw ParseError(numTok.line, "bigint literal is too large (over 100000 digits)");
                countVal = Value::Big(std::move(bv));
            } else {
                if (numTok.num < 0 || numTok.num != std::floor(numTok.num))
                    throw ParseError(numTok.line, "repeat N times needs a whole number of times — example: repeat 5 times { ... }");
                countVal = Value::Num(numTok.num);
            }
            if (!(check(Tok::Ident) && peek().lexeme == "times"))
                throw ParseError(peek().line, "expected 'times' after number — example: repeat 5 times { ... }");
            advance(); // times
            auto body = block();
            auto start = std::make_shared<LiteralExpr>(Value::Num(0), l);
            auto end = std::make_shared<LiteralExpr>(countVal, l);
            return std::make_shared<ForRangeStmt>("__times", start, end, false, body, l, nullptr);
        }

        Token var = expect(Tok::Ident, "expected loop variable");

        if (match(Tok::From)) {
            // Use logicOr to avoid rangeOp consuming 'to'/'through'
            ExprPtr start = logicOr();
            bool inclusive = false;
            if (match(Tok::To)) inclusive = false;
            else if (match(Tok::Through)) inclusive = true;
            else throw ParseError(peek().line, "expected 'to' or 'through'");
            ExprPtr end = logicOr();
            ExprPtr stepExpr = nullptr;
            if (match(Tok::By)) stepExpr = logicOr();
            auto body = block();
            return std::make_shared<ForRangeStmt>(var.lexeme, start, end, inclusive, body, l, stepExpr);
        }
        if (match(Tok::In)) {
            ExprPtr iterable = expression();
            auto body = block();
            return std::make_shared<ForEachStmt>(var.lexeme, iterable, body, l);
        }
        throw ParseError(peek().line, "expected 'from' or 'in' after 'repeat'");
    }

    StmtPtr returnStmt() {
        int l = prevLine();
        ExprPtr v = nullptr;
        if (!check(Tok::Semi)) v = expression();
        expect(Tok::Semi, "expected ';' after '->'");
        return std::make_shared<ReturnStmt>(v, l);
    }

    ExprPtr expression() {
        DepthGuard guard(exprDepth, 1024, peek().line);
        return assignment();
    }

    ExprPtr assignment() {
        DepthGuard guard(exprDepth, 2048, peek().line);
        ExprPtr e = ternary();
        if (check(Tok::PlusEq) || check(Tok::MinusEq) || check(Tok::StarEq) ||
            check(Tok::SlashEq) || check(Tok::PercentEq)) {
            Token op = advance();
            ExprPtr v = assignment();
            if (!dynamic_cast<VarExpr*>(e.get()) && !dynamic_cast<IndexExpr*>(e.get())) {
                throw ParseError(op.line, "invalid assignment target", op.col);
            }
            return at(std::make_shared<AssignExpr>(e, op.lexeme, v, e->line), e->col);
        }
        return e;
    }

    ExprPtr ternary() {
        DepthGuard guard(exprDepth, 2048, peek().line);
        ExprPtr c = nullCoal();
        if (match(Tok::Question)) {
            ExprPtr t = expression();
            expect(Tok::Colon, "expected ':' in ternary expression");
            ExprPtr e = ternary();
            return at(std::make_shared<TernaryExpr>(c, t, e, c->line), c->col);
        }
        return c;
    }

    ExprPtr nullCoal() {
        ExprPtr e = rangeOp();
        int chain = 0;
        while (match(Tok::NullCoal)) {
            checkChain(chain, peek().line);
            int l = prevLine();
            int lc = prevCol();
            ExprPtr r = rangeOp();
            e = at(std::make_shared<BinaryExpr>("??", e, r, l), lc);
        }
        return e;
    }

    ExprPtr rangeOp() {
        ExprPtr e = logicOr();
        if (check(Tok::To) || check(Tok::Through)) {
            bool inc = check(Tok::Through);
            advance();
            ExprPtr r = logicOr();
            ExprPtr st = nullptr;
            if (match(Tok::By)) st = logicOr();
            return at(std::make_shared<RangeExpr>(e, r, inc, st, e->line), e->col);
        }
        return e;
    }

    ExprPtr logicOr() {
        ExprPtr e = logicAnd();
        int chain = 0;
        while (match(Tok::OrOr)) {
            checkChain(chain, peek().line);
            int l = prevLine();
            int lc = prevCol();
            ExprPtr r = logicAnd();
            e = at(std::make_shared<BinaryExpr>("||", e, r, l), lc);
        }
        return e;
    }

    ExprPtr logicAnd() {
        ExprPtr e = bitOr();
        int chain = 0;
        while (match(Tok::AndAnd)) {
            checkChain(chain, peek().line);
            int l = prevLine();
            int lc = prevCol();
            ExprPtr r = bitOr();
            e = at(std::make_shared<BinaryExpr>("&&", e, r, l), lc);
        }
        return e;
    }

    ExprPtr bitOr() {
        ExprPtr e = bitXor();
        int chain = 0;
        while (match(Tok::Pipe)) {
            checkChain(chain, peek().line);
            int l = prevLine();
            int lc = prevCol();
            ExprPtr r = bitXor();
            e = at(std::make_shared<BinaryExpr>("|", e, r, l), lc);
        }
        return e;
    }

    ExprPtr bitXor() {
        ExprPtr e = bitAnd();
        int chain = 0;
        while (match(Tok::Caret)) {
            checkChain(chain, peek().line);
            int l = prevLine();
            int lc = prevCol();
            ExprPtr r = bitAnd();
            e = at(std::make_shared<BinaryExpr>("^", e, r, l), lc);
        }
        return e;
    }

    ExprPtr bitAnd() {
        ExprPtr e = equality();
        int chain = 0;
        while (match(Tok::Amp)) {
            checkChain(chain, peek().line);
            int l = prevLine();
            int lc = prevCol();
            ExprPtr r = equality();
            e = at(std::make_shared<BinaryExpr>("&", e, r, l), lc);
        }
        return e;
    }

    ExprPtr equality() {
        ExprPtr e = pipeOp();
        int chain = 0;
        while (check(Tok::EqEq) || check(Tok::BangEq)) {
            checkChain(chain, peek().line);
            Token op = advance();
            ExprPtr r = pipeOp();
            e = at(std::make_shared<BinaryExpr>(op.lexeme, e, r, op.line), op.col);
        }
        return e;
    }

    // Pipe binds tighter than == so:  x |> f == y  =>  (x |> f) == y
    ExprPtr pipeOp() {
        size_t leftStart = pos;
        ExprPtr e = comparison();
        int chain = 0;
        while (check(Tok::PipeOp)) {
            size_t leftEnd = pos;
            advance();
            checkChain(chain, peek().line);
            int l = prevLine();
            int lc = prevCol();
            ExprPtr r = comparison();
            // x |> peek and x |> peek("label") are the debug form:
            // the piped value is peeked, then flows on unchanged.
            if (auto ve = dynamic_cast<VarExpr*>(r.get()); ve && ve->name == "peek") {
                auto pk = std::make_shared<PeekExpr>(
                    std::vector<CallArg>{}, tokenText(leftStart, leftEnd), l);
                pk->pipeValue = e;
                pk->col = lc;
                e = pk;
            } else if (auto pk = dynamic_cast<PeekExpr*>(r.get())) {
                pk->pipeValue = e;
                pk->text = tokenText(leftStart, leftEnd);
                pk->line = l;
                e = r;
            } else {
                e = at(std::make_shared<PipeExpr>(e, r, l), lc);
            }
        }
        return e;
    }

    ExprPtr comparison() {
        ExprPtr e = isLevel();
        int chain = 0;
        while (check(Tok::Lt) || check(Tok::LtEq) || check(Tok::Gt) || check(Tok::GtEq)) {
            checkChain(chain, peek().line);
            Token op = advance();
            ExprPtr r = isLevel();
            e = at(std::make_shared<BinaryExpr>(op.lexeme, e, r, op.line), op.col);
        }
        // membership: 3 in nums, "a" in "cat", 3 in 1 through 5.
        // The right side may be a range written without parentheses
        // (S10: `1 in 1 through 5` used to parse as (1 in 1) and then
        // error while claiming ranges were allowed).
        if (match(Tok::In)) {
            int ln = prevLine();
            int lnc = prevCol();
            ExprPtr r = isLevel();
            if (check(Tok::To) || check(Tok::Through)) {
                bool inc = check(Tok::Through);
                advance();
                ExprPtr hi = isLevel();
                ExprPtr st = nullptr;
                if (match(Tok::By)) st = isLevel();
                r = at(std::make_shared<RangeExpr>(r, hi, inc, st, r->line), r->col);
            }
            e = at(std::make_shared<BinaryExpr>("in", e, r, ln), lnc);
        }
        return e;
    }

    ExprPtr isLevel() {
        ExprPtr e = shift();
        while (match(Tok::Is)) {
            std::string tn;
            int ln = peek().line;
            int lnc = peek().col;
            if (check(Tok::Ident)) {
                tn = advance().lexeme;
                if (tn == "empty") {
                    tn = "empty";
                } else if (match(Tok::Dot)) {
                    // Allow qualified: Shape.Circle
                    tn += ".";
                    tn += expect(Tok::Ident, "expected name after '.' in type").lexeme;
                }
            }
            // "is not empty" — 'not' lexes as Bang ("!")
            else if (check(Tok::Bang)) {
                advance();
                if (!(check(Tok::Ident) && peek().lexeme == "empty"))
                    throw ParseError(peek().line, "expected 'empty' after 'is not'");
                advance();
                tn = "not_empty";
            }
            else if (check(Tok::Nil)) { advance(); tn = "nil"; }
            else {
                throw ParseError(peek().line,
                    "expected type or 'empty' after 'is' — example: x is num, x is empty, x is not empty");
            }
            e = at(std::make_shared<IsExpr>(e, tn, ln), lnc);
        }
        return e;
    }

    ExprPtr shift() {
        ExprPtr e = additive();
        int chain = 0;
        while (check(Tok::Shl) || check(Tok::Shr)) {
            checkChain(chain, peek().line);
            Token op = advance();
            ExprPtr r = additive();
            e = at(std::make_shared<BinaryExpr>(op.lexeme, e, r, op.line), op.col);
        }
        return e;
    }

    ExprPtr additive() {
        ExprPtr e = multiplicative();
        int chain = 0;
        while (check(Tok::Plus) || check(Tok::Minus)) {
            checkChain(chain, peek().line);
            Token op = advance();
            ExprPtr r = multiplicative();
            e = at(std::make_shared<BinaryExpr>(op.lexeme, e, r, op.line), op.col);
        }
        return e;
    }

    ExprPtr multiplicative() {
        ExprPtr e = unary();
        int chain = 0;
        while (check(Tok::Star) || check(Tok::Slash) || check(Tok::Percent) || check(Tok::At)) {
            checkChain(chain, peek().line);
            Token op = advance();
            ExprPtr r = unary();
            e = at(std::make_shared<BinaryExpr>(op.lexeme, e, r, op.line), op.col);
        }
        return e;
    }

    ExprPtr unary() {
        DepthGuard guard(exprDepth, 2048, peek().line);
        if (check(Tok::Minus) || check(Tok::Bang) || check(Tok::Tilde)) {
            Token op = advance();
            ExprPtr e = unary();
            // 'not' lexes as Bang but keeps its word as lexeme
            // (reservedWord); the operator itself is '!'.
            return at(std::make_shared<UnaryExpr>(
                          op.type == Tok::Bang ? "!" : op.lexeme, e, op.line),
                      op.col);
        }
        // must expr — Result propagation. Contextual, like needs /
        // always: only `must` directly before a value-starting token
        // is the operator, so must := 5, must(x), must[0], must + 1 and
        // print(must) all keep meaning the user's own must. The operand
        // is a postfix chain (must f(), must r, must results[0],
        // must must f()); operators after it stay outside:
        // must f() + 1 is (must f()) + 1.
        if (peekIdent("must")) {
            Tok next = peek(1).type;
            if (next == Tok::Ident || next == Tok::New || next == Tok::Match ||
                next == Tok::MapOpen || next == Tok::SetOpen ||
                next == Tok::String || next == Tok::Number ||
                next == Tok::True || next == Tok::False || next == Tok::Nil) {
                Token mustTok = advance();
                int l = mustTok.line;
                // must must f() unwraps a double-wrapped result.
                ExprPtr operand = peekIdent("must") ? unary() : postfix();
                return at(std::make_shared<MustExpr>(operand, l), mustTok.col);
            }
        }
        return power();
    }

    ExprPtr power() {
        ExprPtr e = postfix();
        if (match(Tok::StarStar)) {
            int l = prevLine();
            int lc = prevCol();
            ExprPtr r = unary();
            return at(std::make_shared<BinaryExpr>("**", e, r, l), lc);
        }
        return e;
    }

    ExprPtr postfix() {
        ExprPtr e = primary();
        while (true) {
            if (check(Tok::LBracket)) {
                advance();
                if (check(Tok::Colon)) {
                    // [:end] or [:end:step] or [::step]
                    advance();
                    ExprPtr endE = nullptr;
                    ExprPtr stepE = nullptr;
                    if (!check(Tok::RBracket) && !check(Tok::Colon)) endE = expression();
                    if (match(Tok::Colon)) {
                        if (!check(Tok::RBracket)) stepE = expression();
                    }
                    expect(Tok::RBracket, "expected ']' after slice");
                    e = at(std::make_shared<SliceExpr>(e, nullptr, endE, stepE, e->line), e->col);
                } else {
                    ExprPtr idx = expression();
                    if (match(Tok::Colon)) {
                        ExprPtr endE = nullptr;
                        ExprPtr stepE = nullptr;
                        if (!check(Tok::RBracket) && !check(Tok::Colon)) endE = expression();
                        if (match(Tok::Colon)) {
                            if (!check(Tok::RBracket)) stepE = expression();
                        }
                        expect(Tok::RBracket, "expected ']' after slice");
                        e = at(std::make_shared<SliceExpr>(e, idx, endE, stepE, e->line), e->col);
                    } else {
                        expect(Tok::RBracket, "expected ']' after index");
                        e = at(std::make_shared<IndexExpr>(e, idx, e->line), e->col);
                    }
                }
            } else if (check(Tok::Dot)) {
                advance();
                // `next` is the skip keyword, but after a dot it is a
                // field name: flow.next() pulls one value.
                if (check(Tok::Skip) && peek().lexeme == "next") {
                    advance();
                    e = at(std::make_shared<FieldExpr>(e, "next", false, e->line), e->col);
                } else {
                    Token name = expect(Tok::Ident, "expected field name after '.'");
                    e = at(std::make_shared<FieldExpr>(e, name.lexeme, false, e->line), e->col);
                }
            } else if (check(Tok::OptDot)) {
                advance();
                if (check(Tok::Skip) && peek().lexeme == "next") {
                    advance();
                    e = at(std::make_shared<FieldExpr>(e, "next", true, e->line), e->col);
                } else {
                    Token name = expect(Tok::Ident, "expected field name after '?.'");
                    e = at(std::make_shared<FieldExpr>(e, name.lexeme, true, e->line), e->col);
                }
            } else if (check(Tok::LParen)) {
                advance();
                std::vector<CallArg> args;
                std::vector<std::string> argTexts;
                if (!check(Tok::RParen)) {
                    do {
                        CallArg arg;
                        if (check(Tok::DotDotDot)) {
                            advance();
                            arg.spread = true;
                            size_t argStart = pos;
                            arg.expr = expression();
                            argTexts.push_back("..." + tokenText(argStart, pos));
                        // named: ident := expr
                        } else if (check(Tok::Ident) && pos + 1 < toks.size() && toks[pos + 1].type == Tok::Define) {
                            arg.name = advance().lexeme;
                            advance(); // :=
                            size_t argStart = pos;
                            arg.expr = expression();
                            argTexts.push_back(tokenText(argStart, pos));
                        } else {
                            size_t argStart = pos;
                            arg.expr = expression();
                            argTexts.push_back(tokenText(argStart, pos));
                        }
                        args.push_back(std::move(arg));
                    } while (match(Tok::Comma));
                }
                expect(Tok::RParen, "expected ')' after arguments");
                if (auto ve = dynamic_cast<VarExpr*>(e.get()); ve && ve->name == "peek") {
                    e = at(std::make_shared<PeekExpr>(
                        std::move(args), argTexts.empty() ? "" : argTexts[0],
                        e->line), e->col);
                } else {
                    e = at(std::make_shared<CallExpr>(e, std::move(args), e->line), e->col);
                }
            } else {
                break;
            }
        }
        return e;
    }

    ExprPtr primary() {
        if (check(Tok::Number)) {
            Token t = advance();
            if (t.dec) {
                bool ok = false;
                DecVal dv = decParse(t.lexeme, ok);
                if (!ok) throw ParseError(t.line, "decimal literal is too large");
                return at(std::make_shared<LiteralExpr>(Value::Dec(dv), t.line), t.col);
            }
            if (t.big) {
                bool ok = false;
                BigInt bv = bigFromString(t.lexeme, ok);
                if (!ok) throw ParseError(t.line, "bigint literal is too large (over 100000 digits)");
                return at(std::make_shared<LiteralExpr>(Value::Big(std::move(bv)), t.line), t.col);
            }
            return at(std::make_shared<LiteralExpr>(Value::Num(t.num), t.line), t.col);
        }
        if (check(Tok::String)) {
            Token t = advance();
            if (t.bytes)
                return at(std::make_shared<LiteralExpr>(Value::Bytes(t.str), t.line), t.col);
            // raw"..." is literal text: "${...}" inside it is just
            // characters, never interpolation (SPEC section 14A).
            if (t.raw || t.str.find("${") == std::string::npos) {
                return at(std::make_shared<LiteralExpr>(Value::Str(t.str), t.line), t.col);
            }
            // String interpolation: "text ${expr} more"
            std::vector<InterpPart> parts;
            std::string current;
            size_t i = 0;
            while (i < t.str.size()) {
                if (t.str[i] == '$' && i + 1 < t.str.size() && t.str[i + 1] == '{') {
                    size_t j = i + 2;
                    int depth = 1;
                    bool inStr = false, esc = false;
                    while (j < t.str.size()) {
                        char c = t.str[j];
                        if (inStr) {
                            if (esc) esc = false;
                            else if (c == '\\') esc = true;
                            else if (c == '"') inStr = false;
                        } else if (c == '/' && j + 1 < t.str.size() && t.str[j + 1] == '/') {
                            // Braces inside comments do not count.
                            while (j < t.str.size() && t.str[j] != '\n') j++;
                            continue;
                        } else if (c == '/' && j + 1 < t.str.size() && t.str[j + 1] == '*') {
                            j += 2;
                            while (j + 1 < t.str.size() && !(t.str[j] == '*' && t.str[j + 1] == '/')) j++;
                            j = std::min(j + 2, t.str.size());
                            continue;
                        } else {
                            if (c == '"') inStr = true;
                            else if (c == '{') depth++;
                            else if (c == '}') { depth--; if (depth == 0) break; }
                        }
                        j++;
                    }
                    if (j >= t.str.size()) throw ParseError(t.line, "unterminated interpolation");
                    if (!current.empty()) {
                        parts.push_back({true, current, nullptr, ""});
                        current.clear();
                    }
                    std::string inner = t.str.substr(i + 2, j - i - 2);
                    if (inner.find_first_not_of(" \t\r\n") == std::string::npos)
                        throw ParseError(t.line, "empty interpolation — put a value inside the braces, e.g. \"hi ${name}\"");
                    // Format spec: ${expr:.2f}. Split at a top-level
                    // ':' that is not a ternary/slice/map colon —
                    // bracket depth and pending '?' tell them apart,
                    // so ${cond ? a : b:.2f} and ${xs[1:2]} both work.
                    std::string spec;
                    {
                        int depth = 0, ternary = 0;
                        bool inStr2 = false, esc2 = false;
                        for (size_t k = 0; k < inner.size(); k++) {
                            char c = inner[k];
                            if (inStr2) {
                                if (esc2) esc2 = false;
                                else if (c == '\\') esc2 = true;
                                else if (c == '"') inStr2 = false;
                                continue;
                            }
                            if (c == '/' && k + 1 < inner.size() && inner[k + 1] == '/') {
                                while (k < inner.size() && inner[k] != '\n') k++;
                                continue;
                            }
                            if (c == '/' && k + 1 < inner.size() && inner[k + 1] == '*') {
                                k += 2;
                                while (k + 1 < inner.size() &&
                                       !(inner[k] == '*' && inner[k + 1] == '/')) k++;
                                k = std::min(k + 1, inner.size());
                                continue;
                            }
                            if (c == '"') { inStr2 = true; continue; }
                            if (c == '(' || c == '[' || c == '{') { depth++; continue; }
                            if (c == ')' || c == ']' || c == '}') { depth--; continue; }
                            if (depth != 0) continue;
                            if (c == '?') {
                                // ?? and ?. are not ternary '?'.
                                if (k + 1 < inner.size() &&
                                    (inner[k + 1] == '?' || inner[k + 1] == '.')) k++;
                                else ternary++;
                                continue;
                            }
                            if (c == ':') {
                                if (k + 1 < inner.size() && inner[k + 1] == '=') { k++; continue; }
                                if (ternary > 0) { ternary--; continue; }
                                std::string cand = inner.substr(k + 1);
                                size_t a = cand.find_first_not_of(" \t\r\n");
                                size_t b = cand.find_last_not_of(" \t\r\n");
                                cand = a == std::string::npos ? "" : cand.substr(a, b - a + 1);
                                std::string specErr;
                                if (!validFormatSpec(cand, specErr))
                                    throw ParseError(t.line, "bad format spec ':" + cand +
                                        "' in interpolation — " + specErr +
                                        ". Examples: ${total:.2f} ${share:.1%} ${n:,} ${name:<12} ${id:hex}");
                                spec = cand;
                                inner = inner.substr(0, k);
                                break;
                            }
                        }
                    }
                    if (inner.find_first_not_of(" \t\r\n") == std::string::npos)
                        throw ParseError(t.line, "empty interpolation — put a value inside the braces, e.g. \"hi ${name}\"");
                    Lexer innerLex(inner);
                    ExprPtr expr;
                    try {
                        auto innerToks = innerLex.scan();
                        Parser innerParser(innerToks);
                        innerParser.exprDepth = exprDepth + 1;
                        innerParser.stmtDepth = stmtDepth;
                        expr = innerParser.parseExpression();
                        if (!innerParser.check(Tok::Eof))
                            throw ParseError(t.line, "unexpected text inside ${...} — one expression only, example: \"hi ${name}\"");
                    } catch (const ParseError& e) {
                        // Inner errors count lines from the interpolation,
                        // not the file: blame the string's own line.
                        throw ParseError(t.line, std::string("bad interpolation: ") + e.what());
                    }
                    parts.push_back({false, "", expr, spec});
                    i = j + 1;
                } else {
                    current += t.str[i];
                    i++;
                }
            }
            if (!current.empty()) parts.push_back({true, current, nullptr, ""});
            return at(std::make_shared<StringInterpExpr>(std::move(parts), t.line), t.col);
        }
        if (check(Tok::True)) {
            Token t = advance();
            return at(std::make_shared<LiteralExpr>(Value::Bool(true), t.line), t.col);
        }
        if (check(Tok::False)) {
            Token t = advance();
            return at(std::make_shared<LiteralExpr>(Value::Bool(false), t.line), t.col);
        }
        if (check(Tok::Nil)) {
            Token t = advance();
            return at(std::make_shared<LiteralExpr>(Value::Nil(), t.line), t.col);
        }
        if (check(Tok::Match)) {
            Token mt = advance();
            ExprPtr m = matchExpr();
            if (m->col == 0) m->col = mt.col;
            return m;
        }
        if (check(Tok::New)) {
            Token newTok = advance();
            int l = newTok.line;
            Token tname = expect(Tok::Ident, "expected type name after 'new'");
            std::string qualifier;
            if (match(Tok::Dot)) {
                qualifier = tname.lexeme;
                tname = expect(Tok::Ident, "expected record name after '.' in new Namespace.Record{...}");
            }
            expect(Tok::LBrace, "expected '{' in record construction");
            std::vector<std::pair<std::string, ExprPtr>> fields;
            std::vector<ExprPtr> spreads;
            while (!check(Tok::RBrace) && !check(Tok::Eof)) {
                if (match(Tok::DotDotDot)) {
                    spreads.push_back(expression());
                } else {
                    Token fname = expect(Tok::Ident, "expected field name");
                    if (match(Tok::Colon)) {
                        ExprPtr v = expression();
                        fields.push_back({fname.lexeme, v});
                    } else {
                        // Shorthand: new Point{x, y} takes x and y from scope.
                        fields.push_back({fname.lexeme,
                            at(std::make_shared<VarExpr>(fname.lexeme, fname.line), fname.col)});
                    }
                }
                if (!match(Tok::Comma)) break;
            }
            expect(Tok::RBrace, "expected '}' after record fields");
            auto rc = std::make_shared<RecordConstructExpr>(tname.lexeme, std::move(fields), l);
            rc->spreads = std::move(spreads);
            rc->qualifier = qualifier;
            rc->col = newTok.col;
            return rc;
        }
        if (check(Tok::Ident)) {
            Token t = advance();
            return at(std::make_shared<VarExpr>(t.lexeme, t.line), t.col);
        }
        if (check(Tok::LParen)) return parenOrLambda();
        if (check(Tok::LBracket)) return arrayLiteral();
        if (check(Tok::MapOpen)) return mapLiteral();
        if (check(Tok::SetOpen)) return setLiteral();
        {
            std::string word = reservedWord(peek());
            if (!word.empty())
                throw ParseError(peek().line, reservedNameError(word),
                                 peek().col);
            std::string got = "end of input";
            if (!check(Tok::Eof)) got = "'" + peek().lexeme + "'";
            throw ParseError(peek().line,
                "expected a value here (number, string, name, call, [...], %{...}) but got " + got,
                peek().col);
        }
    }

    // repeat x in source when guard, repeat y in other ...
    std::vector<CompClause> compClauses() {
        std::vector<CompClause> clauses;
        while (match(Tok::Repeat)) {
            CompClause cl;
            cl.var = expect(Tok::Ident, "expected a name after 'repeat' in a comprehension").lexeme;
            expect(Tok::In, "expected 'in' after the name in a comprehension, e.g. [x repeat x in xs]");
            cl.source = expression();
            if (match(Tok::When)) cl.guard = expression();
            clauses.push_back(std::move(cl));
        }
        return clauses;
    }

    ExprPtr setLiteral() {
        int l = peek().line;
        int lc = peek().col;
        expect(Tok::SetOpen, "expected '#{'");
        std::vector<ArrayExpr::Elem> elems;
        if (!check(Tok::RBrace)) {
            ExprPtr first = expression();
            if (check(Tok::Repeat)) {
                auto clauses = compClauses();
                expect(Tok::RBrace, "expected '}' after set comprehension");
                return at(std::make_shared<CompExpr>(2, nullptr, first, std::move(clauses), l), lc);
            }
            elems.push_back({first, false});
            while (match(Tok::Comma) && !check(Tok::RBrace))
                elems.push_back({expression(), false});
        }
        expect(Tok::RBrace, "expected '}' to close the block — every { needs a matching }");
        std::vector<ExprPtr> args;
        for (auto& e : elems) args.push_back(e.expr);
        return at(std::make_shared<SetLiteralExpr>(std::move(args), l), lc);
    }

    ExprPtr parenOrLambda() {
        size_t save = pos;
        int l = peek().line;
        int lc = peek().col;

        if (check(Tok::LParen)) {
            advance();
            std::vector<Param> ps;
            bool ok = true;
            if (!check(Tok::RParen)) {
                while (true) {
                    bool variadic = false;
                    if (check(Tok::DotDotDot)) { advance(); variadic = true; }
                    if (!check(Tok::Ident)) { ok = false; break; }
                    Token name = advance();
                    Param p;
                    p.name = name.lexeme;
                    p.variadic = variadic;
                    if (check(Tok::Colon)) {
                        advance();
                        p.type = parseTypeAnnotation("expected parameter type");
                    }
                    if (check(Tok::Define)) {
                        advance();
                        p.defaultValue = expression();
                    }
                    ps.push_back(std::move(p));
                    if (check(Tok::Comma)) { advance(); continue; }
                    break;
                }
            }
            if (ok && check(Tok::RParen)) {
                advance();
                std::string rt = "any";
                bool hasRt = false;
                if (check(Tok::Colon)) {
                    size_t rtSave = pos;
                    int gtSave = pendingTypeGt;
                    try {
                        advance(); // ':'
                        std::string cand = parseTypeAnnotation("expected return type");
                        if (check(Tok::DefineFunc) || peekIdent("needs") ||
                            peekIdent("promises") || peekIdent("touches")) {
                            rt = cand;
                            hasRt = true;
                        } else {
                            pos = rtSave;
                            pendingTypeGt = gtSave;
                        }
                    } catch (const ParseError&) {
                        // Not a lambda annotation after all (a ternary
                        // branch, a comparison) — unless a ==> ahead
                        // says this really was a lambda with a bad type.
                        bool arrowAhead = false;
                        for (size_t i = rtSave; i < toks.size(); i++) {
                            if (toks[i].type == Tok::DefineFunc) { arrowAhead = true; break; }
                            if (toks[i].type == Tok::Semi || toks[i].type == Tok::RBrace ||
                                toks[i].type == Tok::Eof) break;
                        }
                        if (arrowAhead) throw;
                        pos = rtSave;
                        pendingTypeGt = gtSave;
                    }
                }
                std::vector<ContractClause> needs, promises;
                bool touchesDeclared = false; int touchesMask = 0;
                if (check(Tok::DefineFunc) || peekIdent("needs") ||
                    peekIdent("promises") || peekIdent("touches"))
                    parseContracts(needs, promises, touchesDeclared, touchesMask);
                if (check(Tok::DefineFunc)) {
                    advance();
                    std::shared_ptr<BlockStmt> blk;
                    if (check(Tok::LBrace)) {
                        blk = block();
                    } else {
                        ExprPtr exprBody = expression();
                        std::vector<StmtPtr> stmts;
                        stmts.push_back(std::make_shared<ReturnStmt>(exprBody, l));
                        blk = std::make_shared<BlockStmt>(std::move(stmts), l);
                    }
                    auto lam = at(std::make_shared<LambdaExpr>(std::move(ps), blk, rt, l), lc);
                    lam->needs = std::move(needs);
                    lam->promises = std::move(promises);
                    lam->touchesDeclared = touchesDeclared;
                    lam->touchesMask = touchesMask;
                    return lam;
                }
                if (hasRt || !needs.empty() || !promises.empty() || touchesDeclared)
                    throw ParseError(peek().line,
                        "expected '==>' after lambda needs/promises/touches — example: (x) needs x > 0 ==> x * 2");
            }
        }

        pos = save;
        advance(); // (
        if (check(Tok::RParen)) {
            advance();
            // empty tuple ()
            return at(std::make_shared<ArrayExpr>(std::vector<ArrayExpr::Elem>{}, l, true), lc);
        }
        ExprPtr e = expression();
        if (match(Tok::Comma)) {
            // tuple: (a, b, c)
            std::vector<ArrayExpr::Elem> elems;
            elems.push_back({e, false});
            if (!check(Tok::RParen)) {
                do {
                    elems.push_back({expression(), false});
                } while (match(Tok::Comma) && !check(Tok::RParen));
            }
            expect(Tok::RParen, "expected ')' after tuple");
            return at(std::make_shared<ArrayExpr>(std::move(elems), l, true), lc);
        }
        expect(Tok::RParen, "expected ')'");
        return e;
    }

    ExprPtr arrayLiteral() {
        int l = peek().line;
        int lc = peek().col;
        expect(Tok::LBracket, "expected '['");
        std::vector<ArrayExpr::Elem> elems;
        if (!check(Tok::RBracket)) {
            bool spread = false;
            if (check(Tok::DotDotDot)) { advance(); spread = true; }
            ExprPtr first = expression();
            if (!spread && check(Tok::Repeat)) {
                auto clauses = compClauses();
                expect(Tok::RBracket, "expected ']' after list comprehension");
                return at(std::make_shared<CompExpr>(0, nullptr, first, std::move(clauses), l), lc);
            }
            elems.push_back({first, spread});
            while (match(Tok::Comma) && !check(Tok::RBracket)) {
                bool sp = false;
                if (check(Tok::DotDotDot)) { advance(); sp = true; }
                elems.push_back({expression(), sp});
            }
        }
        expect(Tok::RBracket, "expected ']'");
        return at(std::make_shared<ArrayExpr>(std::move(elems), l), lc);
    }

    ExprPtr mapLiteral() {
        int l = peek().line;
        int lc = peek().col;
        expect(Tok::MapOpen, "expected '%{'");
        std::vector<MapExpr::Entry> entries;
        if (!check(Tok::RBrace)) {
            auto parsePair = [&]() -> MapExpr::Entry {
                // Spread: %{...defaults, size: 14} copies defaults in,
                // then later entries win on shared keys.
                if (match(Tok::DotDotDot))
                    return MapExpr::Entry{nullptr, expression(), true};
                ExprPtr key;
                // Shorthand: bare ident followed by ':' becomes string key,
                // unless this is a comprehension key like u.id (field access
                // is parsed by expression()).
                if (check(Tok::Ident) && pos + 1 < toks.size() &&
                    (toks[pos + 1].type == Tok::Comma || toks[pos + 1].type == Tok::RBrace)) {
                    // Shorthand: %{x, y} means %{x: x, y: y}.
                    Token id = advance();
                    key = at(std::make_shared<LiteralExpr>(Value::Str(id.lexeme), id.line), id.col);
                    return MapExpr::Entry{key,
                        at(std::make_shared<VarExpr>(id.lexeme, id.line), id.col), false};
                }
                if (check(Tok::Ident) && pos + 1 < toks.size() && toks[pos + 1].type == Tok::Colon) {
                    Token id = advance();
                    key = at(std::make_shared<LiteralExpr>(Value::Str(id.lexeme), id.line), id.col);
                } else {
                    key = expression();
                }
                expect(Tok::Colon, "expected ':' in map literal");
                ExprPtr val = expression();
                return MapExpr::Entry{key, val, false};
            };
            auto first = parsePair();
            if (!first.spread && check(Tok::Repeat)) {
                auto clauses = compClauses();
                expect(Tok::RBrace, "expected '}' after map comprehension");
                return at(std::make_shared<CompExpr>(1, first.key, first.value,
                                                  std::move(clauses), l), lc);
            }
            entries.push_back(first);
            while (match(Tok::Comma) && !check(Tok::RBrace))
                entries.push_back(parsePair());
            // Two written-out keys with the same name are an error;
            // a spread between them does not excuse it, and a spread
            // key overridden later is not a duplicate.
            for (size_t a = 0; a < entries.size(); a++) {
                if (entries[a].spread) continue;
                auto ka = dynamic_cast<LiteralExpr*>(entries[a].key.get());
                if (!ka || ka->value.kind != Value::Kind::Str) continue;
                for (size_t b = a + 1; b < entries.size(); b++) {
                    if (entries[b].spread) continue;
                    auto kb = dynamic_cast<LiteralExpr*>(entries[b].key.get());
                    if (kb && kb->value.kind == Value::Kind::Str &&
                        kb->value.s == ka->value.s)
                        throw ParseError(l, "duplicate key '" + ka->value.s +
                            "' in map literal — keep one of them");
                }
            }
        }
        expect(Tok::RBrace, "expected '}' to close the block — every { needs a matching }");
        return at(std::make_shared<MapExpr>(std::move(entries), l), lc);
    }

    ExprPtr matchExpr() {
        int l = prevLine();
        int lc = prevCol();
        ExprPtr subject;
        bool condStyle = false;
        // Subjectless match { cond => ..., _ => ... }  (like Lisp cond)
        if (check(Tok::LBrace)) {
            condStyle = true;
            subject = std::make_shared<LiteralExpr>(Value::Bool(true), l);
        } else {
            subject = expression();
        }
        expect(Tok::LBrace, "expected '{' after match subject");
        std::vector<MatchArm> arms;
        while (!check(Tok::RBrace) && !check(Tok::Eof)) {
            MatchArm arm;
            arm.line = peek().line;
            if (condStyle) {
                // arm is: _ => body   OR   expr => body
                if (check(Tok::Ident) && peek().lexeme == "_" &&
                    pos + 1 < toks.size() && toks[pos + 1].type == Tok::FatArrow) {
                    advance(); // _
                    arm.pat.kind = Pattern::PKind::Wildcard;
                } else {
                    arm.pat.kind = Pattern::PKind::Wildcard;
                    arm.guard = expression();
                }
            } else {
                arm.pat = parsePattern();
                if (match(Tok::When)) arm.guard = expression();
            }
            expect(Tok::FatArrow, "expected '=>' in match arm");
            if (check(Tok::LBrace)) {
                arm.blockBody = block();
            } else {
                arm.body = expression();
            }
            arms.push_back(std::move(arm));
            if (!match(Tok::Comma)) break;
        }
        expect(Tok::RBrace, "expected '}' after match arms");
        analyzeMatchArms(arms, l, condStyle);
        return at(std::make_shared<MatchExpr>(subject, std::move(arms), l, condStyle), lc);
    }

    // Static match diagnostics for `vela check`: unreachable arms and,
    // when the enum/bool shape is known from this file, non-exhaustive
    // matches naming the missing variants. Conservative: anything we
    // cannot prove covered is treated as reachable.
    void analyzeMatchArms(const std::vector<MatchArm>& arms, int matchLine, bool condStyle) {
        if (!condStyle) {
            auto env = makeEnv();
            for (const auto& ke : knownEnums) {
                auto info = std::make_shared<EnumDeclInfo>();
                for (const auto& v : ke.second) {
                    info->variants[v.first] = std::vector<std::string>(v.second, "_");
                    info->variantOrder.push_back(v.first);
                }
                env->enumDecls.push_back({ke.first, info});
            }
            // Unknown variant of an enum declared earlier in this
            // file: always a typo, so `vela check` reports it (the
            // runtime validates every pattern, including enums this
            // file cannot see: imported or declared later).
            std::function<void(const Pattern&)> checkVariant =
                [&](const Pattern& p) {
                    if (!p.enumTag.empty()) {
                        size_t dot = p.enumTag.find('.');
                        std::string ename = p.enumTag.substr(0, dot);
                        std::string vname = dot == std::string::npos
                            ? "" : p.enumTag.substr(dot + 1);
                        for (const auto& ke : knownEnums) {
                            if (ke.first != ename) continue;
                            bool known = false;
                            std::string variants;
                            for (const auto& v : ke.second) {
                                if (v.first == vname) known = true;
                                if (!variants.empty()) variants += ", ";
                                variants += v.first;
                            }
                            if (!known)
                                checkDiagnostics.push_back({p.line,
                                    "error: enum '" + ename +
                                    "' has no variant '" + vname +
                                    "' in match pattern (variants: " +
                                    variants + ")"});
                            break;
                        }
                    }
                    for (const auto& e : p.elems) checkVariant(e);
                    for (const auto& me : p.mapEntries) checkVariant(me.second);
                };
            for (const auto& arm : arms) checkVariant(arm.pat);
            std::string missing = matchExhaustivenessError(arms, env, nullptr, false);
            if (!missing.empty())
                checkDiagnostics.push_back({matchLine, "error: " + missing});
        }
        using Interval = std::pair<double, double>; // inclusive both ends
        std::vector<Interval> intervals;
        std::vector<Pattern> earlier; // unguarded arm patterns
        bool catchAllSeen = false;
        auto intervalOf = [](const Pattern& p, Interval& out) -> bool {
            if (p.kind == Pattern::PKind::Range) {
                out = {p.rangeLo, p.rangeInclusive ? p.rangeHi
                                                   : std::nextafter(p.rangeHi, -1e300)};
                return true;
            }
            if (p.kind == Pattern::PKind::Literal && isNumeric(p.literal)) {
                double x = numericToDouble(p.literal);
                out = {x, x};
                return true;
            }
            return false;
        };
        std::function<bool(const Interval&)> intervalCovered = [&](const Interval& want) {
            auto sorted = intervals;
            std::sort(sorted.begin(), sorted.end());
            double reach = want.first;
            bool started = false;
            for (const auto& iv : sorted) {
                if (iv.second < reach) continue;
                if (iv.first > reach && !(started && iv.first <= reach + 1e-12)) {
                    if (!started && iv.first <= want.first) { /* fallthrough */ }
                    else return false;
                }
                if (iv.first <= reach || (started && iv.first <= reach + 1e-12)) {
                    started = true;
                    reach = std::max(reach, iv.second);
                    if (reach >= want.second) return true;
                }
            }
            return started && reach >= want.second;
        };
        std::function<bool(const Pattern&)> altCovered = [&](const Pattern& alt) -> bool {
            Interval iv;
            if (intervalOf(alt, iv) && intervalCovered(iv)) return true;
            for (const auto& prev : earlier) {
                if (alt.kind == Pattern::PKind::Literal &&
                    prev.kind == Pattern::PKind::Literal &&
                    valuesEqual(alt.literal, prev.literal)) return true;
                if (alt.kind == Pattern::PKind::Literal &&
                    alt.literal.kind == Value::Kind::Str &&
                    patternCoversVariant(prev, alt.literal.s, 0)) return true;
                if (alt.kind == Pattern::PKind::EnumData &&
                    patternCoversVariant(prev, alt.enumTag, alt.elems.size())) return true;
                if ((alt.kind == Pattern::PKind::Array || alt.kind == Pattern::PKind::Map) &&
                    describePattern(alt) == describePattern(prev)) return true;
            }
            return false;
        };
        for (const auto& arm : arms) {
            std::string shown = condStyle && arm.guard ? std::string("condition arm")
                                                       : describePattern(arm.pat);
            if (catchAllSeen) {
                checkDiagnostics.push_back({arm.line,
                    "warning: unreachable match arm '" + shown +
                    "' — an earlier _ arm already covers every value; remove this arm"});
            } else if (!condStyle) {
                std::vector<Pattern> alts;
                if (arm.pat.kind == Pattern::PKind::Or) alts = arm.pat.elems;
                else alts.push_back(arm.pat);
                size_t coveredCount = 0;
                for (const auto& alt : alts) if (altCovered(alt)) coveredCount++;
                if (!alts.empty() && coveredCount == alts.size() &&
                    !patternIsCatchAll(arm.pat)) {
                    checkDiagnostics.push_back({arm.line,
                        "warning: unreachable match arm '" + shown +
                        "' — earlier arms already cover it; remove this arm"});
                } else if (coveredCount > 0 && alts.size() > 1) {
                    for (const auto& alt : alts)
                        if (altCovered(alt))
                            checkDiagnostics.push_back({arm.line,
                                "warning: unreachable alternative '" + describePattern(alt) +
                                "' in or-pattern '" + shown +
                                "' — earlier arms already cover it"});
                }
            }
            if (!arm.guard) {
                if (patternIsCatchAll(arm.pat)) catchAllSeen = true;
                earlier.push_back(arm.pat);
                std::vector<Pattern> alts;
                if (arm.pat.kind == Pattern::PKind::Or) alts = arm.pat.elems;
                else alts.push_back(arm.pat);
                for (const auto& alt : alts) {
                    Interval iv;
                    if (intervalOf(alt, iv)) intervals.push_back(iv);
                }
            }
        }
    }

    // Or-patterns: `Status.Ok | Status.Warn => ...`, `1 | 2 | 3 => ...`.
    // Alternatives may appear wherever a pattern may (nested too).
    Pattern parsePattern() {
        Pattern first = parsePatternSingle();
        if (!check(Tok::Pipe)) return first;
        Pattern p;
        p.kind = Pattern::PKind::Or;
        p.line = first.line;
        p.elems.push_back(std::move(first));
        while (match(Tok::Pipe)) p.elems.push_back(parsePatternSingle());
        return p;
    }

    double patternNumberValue(const Token& t, Value& literalOut) {
        // Suffixed literals carry num == 0; `match x { 2n => ... }`
        // must match 2, not 0.
        if (t.dec) {
            bool ok = false;
            DecVal dv = decParse(t.lexeme, ok);
            if (!ok) throw ParseError(t.line, "decimal literal is too large");
            literalOut = Value::Dec(dv);
        } else if (t.big) {
            bool ok = false;
            BigInt bv = bigFromString(t.lexeme, ok);
            if (!ok) throw ParseError(t.line, "bigint literal is too large (over 100000 digits)");
            literalOut = Value::Big(std::move(bv));
        } else {
            literalOut = Value::Num(t.num);
        }
        return numericToDouble(literalOut);
    }

    Pattern parsePatternSingle() {
        DepthGuard guard(exprDepth, 2048, peek().line);
        Pattern p;
        p.line = peek().line;
        if (check(Tok::Number) ||
            (check(Tok::Minus) && peek(1).type == Tok::Number)) {
            bool neg = match(Tok::Minus);
            Token t = advance(); // number
            Value lit;
            double lo = patternNumberValue(t, lit);
            if (neg) {
                lo = -lo;
                if (lit.kind == Value::Kind::Num) lit = Value::Num(-lit.n);
                else if (lit.kind == Value::Kind::Big) lit = Value::Big(bigNeg(*lit.big));
                else if (lit.kind == Value::Kind::Dec) lit = Value::Dec(DecVal{bigNeg(*lit.big), lit.decScale});
            }
            // Range pattern in Vela words: `0 through 89` includes 89,
            // `0 to 90` stops before 90 — same words as range values.
            if (check(Tok::Through) || check(Tok::To)) {
                bool incl = check(Tok::Through);
                advance();
                bool hiNeg = match(Tok::Minus);
                if (!check(Tok::Number))
                    throw ParseError(peek().line,
                        "range pattern needs a number after '" +
                        std::string(incl ? "through" : "to") +
                        "' — example: 0 through 89 => ...");
                Token ht = advance();
                Value hiLit;
                double hi = patternNumberValue(ht, hiLit);
                if (hiNeg) hi = -hi;
                if (lo > hi)
                    throw ParseError(p.line,
                        "range pattern starts above where it ends — write the "
                        "smaller number first, example: 0 through 89");
                p.kind = Pattern::PKind::Range;
                p.rangeLo = lo;
                p.rangeHi = hi;
                p.rangeInclusive = incl;
                return p;
            }
            p.kind = Pattern::PKind::Literal;
            p.literal = lit;
            return p;
        }
        if (check(Tok::String)) {
            Token t = advance();
            p.kind = Pattern::PKind::Literal;
            p.literal = t.bytes ? Value::Bytes(t.str) : Value::Str(t.str);
            return p;
        }
        if (check(Tok::True))  { advance(); p.kind = Pattern::PKind::Literal; p.literal = Value::Bool(true); return p; }
        if (check(Tok::False)) { advance(); p.kind = Pattern::PKind::Literal; p.literal = Value::Bool(false); return p; }
        if (check(Tok::Nil))   { advance(); p.kind = Pattern::PKind::Literal; p.literal = Value::Nil(); return p; }
        if (check(Tok::Ident)) {
            Token t = advance();
            // Enum variant: Color.Red or Shape.Circle(r, g)
            if (check(Tok::Dot)) {
                advance();
                Token var = expect(Tok::Ident, "expected variant after '.'");
                std::string tag = t.lexeme + "." + var.lexeme;
                if (match(Tok::LParen)) {
                    p.kind = Pattern::PKind::EnumData;
                    p.enumTag = tag;
                    p.line = t.line;
                    if (!check(Tok::RParen)) {
                        do {
                            p.elems.push_back(parsePattern());
                        } while (match(Tok::Comma) && !check(Tok::RParen));
                    }
                    expect(Tok::RParen, "expected ')' after enum pattern fields");
                    return p;
                }
                p.kind = Pattern::PKind::Literal;
                p.literal = Value::Str(tag);
                // Remember this was written Color.Red, not the quoted
                // string "Color.Red": only the unquoted form names an
                // enum variant, so only it is validated (a typo'd
                // variant must error, a plain string must not).
                p.enumTag = tag;
                return p;
            }
            if (t.lexeme == "_") { p.kind = Pattern::PKind::Wildcard; return p; }
            p.kind = Pattern::PKind::Binding;
            p.bind = t.lexeme;
            return p;
        }
        if (check(Tok::LBracket)) {
            advance();
            p.kind = Pattern::PKind::Array;
            while (!check(Tok::RBracket) && !check(Tok::Eof)) {
                if (check(Tok::DotDotDot)) {
                    advance();
                    Token name = expect(Tok::Ident, "expected identifier after '...'");
                    p.rest = name.lexeme;
                    match(Tok::Comma);
                    break;
                }
                p.elems.push_back(parsePattern());
                if (!match(Tok::Comma)) break;
            }
            expect(Tok::RBracket, "expected ']' in array pattern");
            return p;
        }
        if (check(Tok::MapOpen)) {
            advance();
            p.kind = Pattern::PKind::Map;
            while (!check(Tok::RBrace) && !check(Tok::Eof)) {
                std::string key;
                if (check(Tok::String)) key = advance().str;
                else if (check(Tok::Ident)) key = advance().lexeme;
                else if (!reservedWord(peek()).empty())
                    throw ParseError(peek().line,
                                     reservedNameError(reservedWord(peek())),
                                     peek().col);
                else throw ParseError(peek().line, "map pattern key must be string or ident", peek().col);
                expect(Tok::Colon, "expected ':' in map pattern");
                p.mapEntries.push_back({key, parsePattern()});
                if (!match(Tok::Comma)) break;
            }
            expect(Tok::RBrace, "expected '}' in map pattern");
            return p;
        }
        if (!reservedWord(peek()).empty())
            throw ParseError(peek().line,
                             reservedNameError(reservedWord(peek())),
                             peek().col);
        throw ParseError(peek().line, "expected pattern", peek().col);
    }
};

