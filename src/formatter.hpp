// ---------------------------------------------------------------------------
// Formatter: reindents by block depth and normalizes spacing around
// operators/commas (token-aware: strings and comments are untouched),
// trims trailing space, collapses blank-line runs, ensures a final
// newline. Spacing-only changes preserve semantics by construction
// and formatting twice gives the same text (idempotent).
static std::string formatLineSpacing(const std::string& t) {
    // Split off a trailing // comment (outside strings).
    std::string code = t, comment;
    size_t commentGap = 2; // aligned trailing comments keep their gap
    bool inStr = false;
    for (size_t i = 0; i + 1 < t.size(); i++) {
        if (inStr) { if (t[i] == '\\') i++; else if (t[i] == '"') inStr = false; continue; }
        if (t[i] == '"') inStr = true;
        else if (t[i] == '/' && t[i + 1] == '/') {
            code = t.substr(0, i); comment = t.substr(i);
            size_t gap = 0;
            while (gap < i && (t[i - 1 - gap] == ' ' || t[i - 1 - gap] == '\t')) gap++;
            if (gap > commentGap) commentGap = gap;
            break;
        }
    }
    // TOOL-01: trailing space inside an unterminated (multi-line)
    // string is content — never trim it.
    bool endsInStr = false, endsInBlock = false;
    for (size_t i = 0; i < code.size(); i++) {
        if (endsInBlock) {
            if (code[i] == '*' && i + 1 < code.size() && code[i + 1] == '/') { endsInBlock = false; i++; }
        } else if (endsInStr) {
            if (code[i] == '\\') i++;
            else if (code[i] == '"') endsInStr = false;
        } else if (code[i] == '"') endsInStr = true;
        else if (code[i] == '/' && i + 1 < code.size() && code[i + 1] == '*') { endsInBlock = true; i++; }
    }
    endsInStr = endsInStr || endsInBlock;
    if (!endsInStr)
        while (!code.empty() && (code.back() == ' ' || code.back() == '\t')) code.pop_back();
    static const char* ops[] = {":=", "<-", "==>", "=>", "->", "==", "!=", "<=", ">=",
                                "&&", "||", "|>", "+=", "-=", "*=", "/=", "%=",
                                "??", "**", "<<", ">>", "..=", ".."};
    std::string out;
    auto lastNonSpace = [&]() -> char {
        for (size_t i = out.size(); i-- > 0;) if (out[i] != ' ') return out[i];
        return 0;
    };
    auto needSpaceBefore = [&](char prev) {
        // '{' is not excluded: "{ -> x; }" keeps its space (TOOL-06).
        return prev && prev != '(' && prev != '[' && prev != ' ';
    };
    auto lastWord = [&]() -> std::string {
        size_t end = out.size();
        while (end > 0 && out[end - 1] == ' ') end--;
        size_t begin = end;
        while (begin > 0 &&
               (std::isalnum((unsigned char)out[begin - 1]) || out[begin - 1] == '_'))
            begin--;
        return out.substr(begin, end - begin);
    };
    std::vector<char> braceKinds; // 'B' block/record/match, 'L' map/set literal
    for (size_t i = 0; i < code.size();) {
        char c = code[i];
        if (c == '/' && i + 1 < code.size() && code[i + 1] == '*') {
            size_t j = code.find("*/", i + 2);
            j = j == std::string::npos ? code.size() : j + 2;
            out += code.substr(i, j - i); i = j; continue;
        }
        if ((c == '%' || c == '#') && i + 1 < code.size() && code[i + 1] == '{') {
            { char prev = lastNonSpace();
              while (!out.empty() && out.back() == ' ') out.pop_back();
              if (needSpaceBefore(prev)) out += ' '; }
            braceKinds.push_back('L');
            out += c; out += '{'; i += 2; continue;
        }
        if (std::isdigit((unsigned char)c)) { // number token verbatim
            size_t j = i;
            while (j < code.size() && std::isdigit((unsigned char)code[j])) j++;
            if (j + 1 < code.size() && code[j] == '.' &&
                std::isdigit((unsigned char)code[j + 1])) {
                j++;
                while (j < code.size() && std::isdigit((unsigned char)code[j])) j++;
            }
            if (j < code.size() && (code[j] == 'e' || code[j] == 'E')) {
                size_t k = j + 1;
                if (k < code.size() && (code[k] == '+' || code[k] == '-')) k++;
                if (k < code.size() && std::isdigit((unsigned char)code[k])) {
                    while (k < code.size() && std::isdigit((unsigned char)code[k])) k++;
                    j = k;
                }
            }
            if (j < code.size() && (code[j] == 'n' || code[j] == 'd')) j++;
            out += code.substr(i, j - i); i = j; continue;
        }
        if (c == '"') { // string literal: copy verbatim
            size_t j = i + 1;
            while (j < code.size()) { if (code[j] == '\\') j += 2; else if (code[j] == '"') { j++; break; } else j++; }
            out += code.substr(i, j - i); i = j; continue;
        }
        if (c == ' ' || c == '\t') {
            if (!out.empty() && out.back() != ' ' && out.back() != '(' && out.back() != '[')
                out += ' ';
            i++; continue;
        }
        if (code.compare(i, 3, "...") == 0) { out += "..."; i += 3; continue; }
        // Richer type annotations keep their tight spelling:
        // arr<num>, map<str, num>, arr<arr<num>>, num | str. Without
        // this, '<' / '>' read as comparison operators and fmt would
        // space them out. Only after an annotation ':' on this line,
        // only for arr/array/map/set, and only when the <...> really
        // holds types and ends where an annotation can end — a real
        // comparison (arr < num > other) is left alone.
        auto annotationColon = [&]() {
            size_t colon = out.rfind(':');
            if (colon == std::string::npos) return false;
            if (colon + 1 < out.size() && out[colon + 1] == '=') return false; // :=
            return out.find(';', colon) == std::string::npos;
        };
        if (c == '<' && annotationColon() &&
            (lastWord() == "arr" || lastWord() == "array" ||
             lastWord() == "map" || lastWord() == "set")) {
            int depth = 0;
            size_t j = i;
            bool typeChars = true, sawIdent = false;
            for (; j < code.size(); j++) {
                char d = code[j];
                if (std::isalnum((unsigned char)d) || d == '_') { sawIdent = true; continue; }
                if (d == ' ' || d == '\t' || d == ',' || d == '?' || d == '|' || d == '.') continue;
                if (d == '<') { depth++; continue; }
                if (d == '>') { if (--depth == 0) { j++; break; } continue; }
                typeChars = false; break;
            }
            bool endsWell = false;
            if (typeChars && sawIdent && depth == 0) {
                size_t k = j;
                while (k < code.size() && (code[k] == ' ' || code[k] == '\t')) k++;
                if (k >= code.size()) endsWell = true;
                else if (code[k] == ',' || code[k] == ')' || code[k] == ']' ||
                         code[k] == '}' || code[k] == '?' || code[k] == '|')
                    endsWell = true;
                else if (code.compare(k, 2, ":=") == 0 ||
                         code.compare(k, 3, "==>") == 0)
                    endsWell = true;
                else if (code.compare(k, 6, "needs ") == 0 ||
                         code.compare(k, 9, "promises ") == 0 ||
                         code.compare(k, 7, "always ") == 0)
                    endsWell = true;
            }
            if (endsWell) {
                while (!out.empty() && out.back() == ' ') out.pop_back();
                for (size_t m = i; m < j; m++) {
                    char d = code[m];
                    if (d == ' ' || d == '\t') continue;
                    if (d == ',') { out += ", "; continue; }
                    if (d == '|') { out += " | "; continue; }
                    out += d;
                }
                i = j;
                continue;
            }
        }
        // Union annotations space their single '|': num | str.
        if (c == '|' && i + 1 < code.size() && code[i + 1] != '|' &&
            code[i + 1] != '>' && annotationColon() &&
            (std::isalnum((unsigned char)lastNonSpace()) ||
             lastNonSpace() == '?' || lastNonSpace() == '>')) {
            size_t k = i + 1;
            while (k < code.size() && (code[k] == ' ' || code[k] == '\t')) k++;
            if (k < code.size() &&
                (std::isalpha((unsigned char)code[k]) || code[k] == '_')) {
                while (!out.empty() && out.back() == ' ') out.pop_back();
                out += " | ";
                i = k;
                continue;
            }
        }
        bool matched = false;
        for (const char* op : ops) {
            size_t n = std::strlen(op);
            if (code.compare(i, n, op) == 0) {
                while (!out.empty() && out.back() == ' ') out.pop_back();
                if (needSpaceBefore(lastNonSpace())) out += ' ';
                out += op; out += ' ';
                i += n; matched = true; break;
            }
        }
        if (matched) continue;
        if (c == ',' ) { while (!out.empty() && out.back() == ' ') out.pop_back(); out += ", "; i++; continue; }
        if (c == ';') {
            // Canonical: no space before ';', one space after it when
            // more code follows on the line (S10: `x := 1 ;` is not
            // already formatted). A bare return keeps its space:
            // `-> ;` reads as returning nothing.
            while (!out.empty() && out.back() == ' ') out.pop_back();
            if (out.size() >= 2 && out.compare(out.size() - 2, 2, "->") == 0)
                out += ' ';
            out += ';';
            size_t k = i + 1;
            while (k < code.size() && (code[k] == ' ' || code[k] == '\t')) k++;
            if (k < code.size() && code[k] != '}' && code[k] != ';') out += ' ';
            i = k < code.size() && code[k] != '}' && code[k] != ';' ? k : i + 1;
            continue;
        }
        bool unaryAfterKeyword = (c == '+' || c == '-') &&
            (lastWord() == "to" || lastWord() == "through" ||
             lastWord() == "by" || lastWord() == "in" ||
             lastWord() == "from" || lastWord() == "when" ||
             lastWord() == "unless" || lastWord() == "until" ||
             lastWord() == "else" || lastWord() == "repeat" ||
             lastWord() == "and" || lastWord() == "or" ||
             lastWord() == "not" || lastWord() == "is" ||
             lastWord() == "return");
        if (!unaryAfterKeyword &&
            (c == '+' || c == '-' || c == '*' || c == '/' || c == '%' ||
             c == '<' || c == '>' || c == '=') &&
            (std::isalnum((unsigned char)lastNonSpace()) || lastNonSpace() == ')' ||
             lastNonSpace() == ']' || lastNonSpace() == '"' || lastNonSpace() == '}')) {
            // binary operator (unary +/- after '(' ',' '=' etc. stays tight)
            while (!out.empty() && out.back() == ' ') out.pop_back();
            out += ' ';
            out += c; out += ' '; i++; continue;
        }
        if (c == ')' || c == ']' || c == '}') {
            char prev = lastNonSpace();
            while (!out.empty() && out.back() == ' ') out.pop_back();
            char kind = 0;
            if (c == '}' && !braceKinds.empty()) {
                kind = braceKinds.back(); braceKinds.pop_back();
            }
            // Space before a block/record/match '}' ("{ x: num }"),
            // never before a map/set literal's (" %{"a": 1}").
            if (c == '}' &&
                ((kind == 'B' &&
                  (prev == ';' || prev == ',' || prev == '{' || prev == '"' ||
                   prev == '}' || prev == '?' || prev == '>' ||
                   std::isalnum((unsigned char)prev) || prev == '_')) ||
                 (kind == 0 && (prev == ';' || prev == ','))))
                out += ' ';
            out += c; i++; continue;
        }
        if (c == '{') {
            // "new Point{...}" hugs the name: a construction literal,
            // formatted like a map literal. "record Point { ... }"
            // and blocks have a space before the brace.
            bool hugsName = i > 0 &&
                (std::isalnum((unsigned char)code[i - 1]) || code[i - 1] == '_');
            braceKinds.push_back(hugsName ? 'L' : 'B');
        }
        out += c; i++;
    }
    if (!endsInStr)
        while (!out.empty() && out.back() == ' ') out.pop_back();
    if (!comment.empty()) {
        if (!out.empty()) out += std::string(commentGap, ' ');
        out += comment;
    }
    return out;
}
// Replace a #! first line with a blank line (line numbers preserved),
// so lexer-based tools accept shebang scripts like the runner does.
static std::string stripShebangLine(const std::string& src) {
    if (src.rfind("#!", 0) != 0) return src;
    size_t nl = src.find('\n');
    return nl == std::string::npos ? std::string() : "\n" + src.substr(nl + 1);
}
static std::string formatSourceUnchecked(const std::string& src) {
    std::vector<std::string> lines;
    std::string cur;
    for (char c : src) {
        if (c == '\n') { lines.push_back(cur); cur.clear(); }
        else if (c != '\r') cur += c;
    }
    if (!cur.empty()) lines.push_back(cur);
    std::string out;
    int brace = 0, paren = 0, bracket = 0;
    bool inString = false, inBlockComment = false;
    int blankRun = 0;
    bool prevContinues = false; // previous line ended mid-expression
    bool prevStatementEnd = true;
    for (std::string raw : lines) {
        // TOOL-01: never trim trailing space that is inside a string
        // or block comment (at line start, or opened on this line and
        // not closed) — that space is literal content, not layout.
        bool endInString = inString, endInBlock = inBlockComment;
        for (size_t i = 0; i < raw.size(); i++) {
            char c = raw[i];
            if (endInBlock) {
                if (c == '*' && i + 1 < raw.size() && raw[i + 1] == '/') { endInBlock = false; i++; }
                continue;
            }
            if (endInString) {
                if (c == '\\') { i++; continue; }
                if (c == '"') endInString = false;
                continue;
            }
            if (c == '/' && i + 1 < raw.size() && raw[i + 1] == '/') break;
            if (c == '/' && i + 1 < raw.size() && raw[i + 1] == '*') { endInBlock = true; i++; continue; }
            if (c == '"') endInString = true;
        }
        if (!inString && !inBlockComment && !endInString && !endInBlock)
            while (!raw.empty() && (raw.back() == ' ' || raw.back() == '\t')) raw.pop_back();
        size_t a = raw.find_first_not_of(" \t");
        std::string t = a == std::string::npos ? "" : raw.substr(a);
        if (t.empty() && !inString && !inBlockComment) {
            if (++blankRun <= 1 && !out.empty()) out += "\n";
            continue;
        }
        blankRun = 0;
        if (t.rfind("#!", 0) == 0 && out.empty()) {
            out += t + "\n";
        } else if (inString || inBlockComment) {
            out += raw + "\n"; // inside a literal/comment: untouched
        } else if (((paren > 0 || bracket > 0 || prevContinues) &&
                    !t.empty() && t[0] != '}' && t[0] != ')' && t[0] != ']') ||
                   (!t.empty() && (t[0] == '?' || t[0] == ':' || t[0] == '[') &&
                    !prevStatementEnd) ||
                   // Contract clauses continue a function header:
                   //   withdraw(balance, amount)
                   //       needs amount > 0
                   //       promises answer == balance - amount
                   //       ==> balance - amount;
                   t.rfind("==> ", 0) == 0 || t == "==>" ||
                   ((t.rfind("needs ", 0) == 0 || t.rfind("promises ", 0) == 0 ||
                     t.rfind("touches ", 0) == 0) &&
                    t.find(":=") == std::string::npos &&
                    t.find("<-") == std::string::npos)) {
            // Continuation line: the author's alignment is kept
            // (spacing inside the line is still normalized). A
            // conservative formatter does not fight hand alignment.
            out += raw.substr(0, a) + formatLineSpacing(t) + "\n";
        } else {
            int indent = brace;
            // '}' closes a block (one level out); ')' / ']' close a
            // continuation back at the statement's own level.
            if (!t.empty() && t[0] == '}') indent--;
            if (indent < 0) indent = 0;
            out += std::string((size_t)indent * 4, ' ') + formatLineSpacing(t) + "\n";
        }
        {
            // Does this line end mid-expression (operator/comma)?
            std::string codeOnly = t;
            size_t cm = codeOnly.find("//");
            if (cm != std::string::npos) codeOnly = codeOnly.substr(0, cm);
            while (!codeOnly.empty() &&
                   (codeOnly.back() == ' ' || codeOnly.back() == '\t'))
                codeOnly.pop_back();
            prevContinues = false;
            if (!inString && !codeOnly.empty()) {
                char last = codeOnly.back();
                prevContinues = last == ',' || last == '+' || last == '-' ||
                                last == '*' || last == '/' || last == '%' ||
                                last == '=' || last == '<' || last == '>' ||
                                last == '|' || last == '&' || last == '?' ||
                                last == ':' || last == '(' || last == '[';
                // keyword continuations: "... or" / "... and"
                auto endsWord = [&](const char* w) {
                    size_t n = std::strlen(w);
                    return codeOnly.size() > n &&
                           codeOnly.compare(codeOnly.size() - n, n, w) == 0 &&
                           codeOnly[codeOnly.size() - n - 1] == ' ';
                };
                if (endsWord("or") || endsWord("and")) prevContinues = true;
                // A needs/promises clause line continues onto the
                // next clause or the ==> line.
                if ((codeOnly.rfind("needs ", 0) == 0 ||
                     codeOnly.rfind("promises ", 0) == 0 ||
                     codeOnly.rfind("touches ", 0) == 0) &&
                    codeOnly.find(":=") == std::string::npos &&
                    codeOnly.find("<-") == std::string::npos)
                    prevContinues = true;
            }
            prevStatementEnd = !codeOnly.empty() &&
                (codeOnly.back() == ';' || codeOnly.back() == '{' ||
                 codeOnly.back() == '}');
        }
        // update depth/state scanning this line
        for (size_t i = 0; i < raw.size(); i++) {
            char c = raw[i];
            if (inBlockComment) {
                if (c == '*' && i + 1 < raw.size() && raw[i + 1] == '/') { inBlockComment = false; i++; }
                continue;
            }
            if (inString) {
                if (c == '\\') { i++; continue; }
                if (c == '"') inString = false;
                continue;
            }
            if (c == '/' && i + 1 < raw.size() && raw[i + 1] == '/') break;
            if (c == '/' && i + 1 < raw.size() && raw[i + 1] == '*') { inBlockComment = true; i++; continue; }
            if (c == '"') { inString = true; continue; }
            if (c == '{') brace++;
            else if (c == '}') brace--;
            else if (c == '(') paren++;
            else if (c == ')') paren--;
            else if (c == '[') bracket++;
            else if (c == ']') bracket--;
        }
        if (brace < 0) brace = 0;
        if (paren < 0) paren = 0;
        if (bracket < 0) bracket = 0;
    }
    while (!out.empty() && out.back() == '\n' &&
           out.size() >= 2 && out[out.size() - 2] == '\n')
        out.pop_back();
    if (out.empty() || out.back() != '\n') out += "\n";
    return out;
}

// TOOL-01 safety net: formatting is spacing-only, so the token
// stream (types, lexemes, string contents, number values) must be
// identical before and after. If it is not — or either side fails
// to lex — return the source untouched rather than corrupt it.
static std::string formatSource(const std::string& src) {
    std::string formatted = formatSourceUnchecked(src);
    if (formatted == src) return src;
    try {
        Lexer beforeLex(stripShebangLine(src));
        Lexer afterLex(stripShebangLine(formatted));
        auto before = beforeLex.scan();
        auto after = afterLex.scan();
        if (before.size() != after.size()) return src;
        for (size_t i = 0; i < before.size(); i++) {
            const Token& a = before[i];
            const Token& b = after[i];
            if (a.type != b.type || a.lexeme != b.lexeme || a.str != b.str ||
                a.num != b.num || a.big != b.big || a.dec != b.dec)
                return src;
        }
    } catch (const ParseError&) {
        return src;
    }
    return formatted;
}

