// ---------------------------------------------------------------------------
// Forward declarations
// ---------------------------------------------------------------------------
struct Expr;
struct Stmt;
struct BlockStmt;
struct Function;
struct NativeFunction;
struct FlowState; // a running `flow` instance (defined after Interpreter)
struct Interpreter;
struct Env;

using ExprPtr = std::shared_ptr<Expr>;
using StmtPtr = std::shared_ptr<Stmt>;
using EnvPtr  = std::shared_ptr<Env>;

struct Param {
    std::string name;
    std::string type = "any";
    ExprPtr defaultValue; // nullptr if required
    bool variadic = false; // ...rest — collects remaining args into an array
};

// One contract clause: a `needs` / `promises` condition on a function,
// or an `always` invariant inside a record. The words needs, promises,
// always, answer, check, failed and done are contextual identifiers,
// never reserved keywords, so old programs using them as names keep
// working (see Parser).
struct ContractClause {
    ExprPtr expr;
    int line = 1;
};

// ---------------------------------------------------------------------------
// Errors
// ---------------------------------------------------------------------------
// Position of the innermost expression/statement/token currently
// being evaluated or parsed (1-based byte column; 0 = unknown).
// Expr::eval / Stmt::exec wrappers and the lexer/parser keep this
// current, so an error thrown deep in a helper or builtin — which
// only knows its line, or no line at all — still carries the column
// of the failing expression for the caret in the error report.
// An explicit column always wins; the context is only borrowed when
// the error's line matches the context line.
inline thread_local int g_errLine = 0;
inline thread_local int g_errCol = 0;
struct ErrPosGuard {
    int line, col;
    bool active;
    ErrPosGuard(int l, int c)
        : line(g_errLine), col(g_errCol), active(c > 0) {
        if (active) { g_errLine = l; g_errCol = c; }
    }
    ~ErrPosGuard() {
        if (active) { g_errLine = line; g_errCol = col; }
    }
};
inline int errColFor(int line, int col) {
    return col > 0 ? col : (line > 0 && line == g_errLine ? g_errCol : 0);
}

struct ParseError : std::runtime_error {
    int line;
    int col;
    ParseError(int line, const std::string& msg, int col = 0)
        : std::runtime_error(msg), line(line), col(errColFor(line, col)) {}
};

struct RuntimeError : std::runtime_error {
    int line;
    int col;
    RuntimeError(int line, const std::string& msg, int col = 0)
        : std::runtime_error(msg), line(line), col(errColFor(line, col)) {}
};
// '<-' / '+=' on a pre-bound builtin name (log, exp, INF, rgb, ...):
// the name was not created by the user's :=, so say what it is and
// what actually works instead of blaming a := they never wrote.
inline std::string builtinNameError(const std::string& name) {
    return "cannot change '" + name + "' — it is a built-in name "
           "(pre-bound and fixed). Inside a function, '" + name +
           " <- ...' creates a changeable local that shadows it; "
           "at top level rename yours (e.g. '" + name +
           "_value'), shadow it fixed in a block with '" + name +
           " := ...;', or take it as a parameter name";
}
// >0 while evaluating a match guard directly (reset inside user
// function bodies): only a type mismatch raised by the guard's own
// expression means "arm does not match" (LANG-02).
inline thread_local int g_guardDirect = 0;
struct TypeMismatchError : RuntimeError {
    bool direct;
    TypeMismatchError(int line, const std::string& msg)
        : RuntimeError(line, msg), direct(g_guardDirect > 0) {}
};

// ---------------------------------------------------------------------------
// Tokens
// ---------------------------------------------------------------------------
enum class Tok {
    Number, String, Ident,
    When, Else, Loop, Repeat, From, To, Through, In, Bail, Skip,
    Assert, Is, Throw, Try, Catch, Record, New, Match, Import, As, Enum, Defer, By, Until, Unless, Trait, Impl, For, Draw,
    True, False, Nil,
    Plus, Minus, Star, Slash, Percent, StarStar, At,
    Amp, Pipe, Caret, Tilde, Shl, Shr,
    Bang, EqEq, BangEq, Lt, LtEq, Gt, GtEq,
    AndAnd, OrOr, NullCoal,
    PlusEq, MinusEq, StarEq, SlashEq, PercentEq,
    Define,       // :=
    Bind,         // <-
    ReturnArrow,  // ->
    DefineFunc,   // ==>
    FatArrow,     // =>
    PipeOp,       // |>
    Question, Colon, Dot, OptDot, DotDotDot,
    LParen, RParen, LBrace, RBrace, LBracket, RBracket,
    MapOpen,      // %{
    SetOpen,      // #{
    Comma, Semi,
    Eof
};

struct Token {
    Tok type = Tok::Eof;
    std::string lexeme;
    double num = 0.0;
    bool big = false; // 123n arbitrary-precision literal
    bool dec = false; // 12.30d exact decimal literal
    bool bytes = false; // bytes"..." raw-byte literal
    bool raw = false;   // raw"..." literal: no escapes, NO interpolation
    std::string str;
    int line = 1;
    int col = 0; // 1-based byte column of the token's first character
};

// The reserved word a token spells, or "" if it is not one. and/or/not
// lex to operator tokens but keep their word as the lexeme, so this
// tells 'and' the keyword apart from '&&' the symbol.
inline std::string reservedWord(const Token& t) {
    switch (t.type) {
        case Tok::When: case Tok::Else: case Tok::Loop: case Tok::Repeat:
        case Tok::From: case Tok::To: case Tok::Through: case Tok::In:
        case Tok::Bail: case Tok::Skip: case Tok::Assert: case Tok::Is:
        case Tok::Throw: case Tok::Try: case Tok::Catch: case Tok::Record:
        case Tok::New: case Tok::Match: case Tok::Import: case Tok::As:
        case Tok::Enum: case Tok::Defer: case Tok::By: case Tok::Until:
        case Tok::Unless: case Tok::Trait: case Tok::Impl: case Tok::For:
        case Tok::Draw: case Tok::True: case Tok::False: case Tok::Nil:
            return t.lexeme;
        case Tok::AndAnd: case Tok::OrOr: case Tok::Bang:
            return (t.lexeme == "and" || t.lexeme == "or" ||
                    t.lexeme == "not") ? t.lexeme : "";
        default: return "";
    }
}
inline std::string reservedNameError(const std::string& word) {
    return "'" + word + "' is a reserved word in Vela and cannot be "
           "used as a name — rename it, e.g. '" + word + "_value' "
           "(for a map key write it as text: %{\"" + word + "\": ...} "
           "and read it with m[\"" + word + "\"])";
}

// ---------------------------------------------------------------------------
// Lexer
// ---------------------------------------------------------------------------
class Lexer {
public:
    explicit Lexer(std::string src) : src(std::move(src)) {}

    std::vector<Token> scan() {
        // Source is UTF-8 text. An invalid byte inside a string
        // literal (or anywhere else) used to pass through silently
        // and print as garbage; reject it cleanly, naming the line
        // and byte. Raw bytes belong in a bytes"\\xff" literal.
        {
            int vline = 1;
            for (size_t i = 0; i < src.size();) {
                unsigned char c = (unsigned char)src[i];
                if (c == '\n') { vline++; i++; continue; }
                if (c < 0x80) { i++; continue; }
                size_t len = 0; uint32_t cp = 0, minCp = 0;
                if ((c & 0xE0) == 0xC0) { len = 2; cp = c & 0x1F; minCp = 0x80; }
                else if ((c & 0xF0) == 0xE0) { len = 3; cp = c & 0x0F; minCp = 0x800; }
                else if ((c & 0xF8) == 0xF0) { len = 4; cp = c & 0x07; minCp = 0x10000; }
                bool ok = len > 0 && i + len <= src.size();
                if (ok) for (size_t k = 1; k < len; k++) {
                    unsigned char d = (unsigned char)src[i + k];
                    if ((d & 0xC0) != 0x80) { ok = false; break; }
                    cp = (cp << 6) | (d & 0x3F);
                }
                if (ok && (cp < minCp || cp > 0x10FFFF ||
                           (cp >= 0xD800 && cp <= 0xDFFF))) ok = false;
                if (!ok) {
                    char hex[8];
                    std::snprintf(hex, sizeof(hex), "0x%02X", c);
                    throw ParseError(vline,
                        std::string("source is not valid UTF-8 (byte ") + hex +
                        " on this line) — save the file as UTF-8; for a raw "
                        "byte value write bytes\"\\xff\" instead of putting "
                        "the byte itself in a string");
                }
                i += len;
            }
        }
        // UTF-8 BOM (some Windows editors): not code, skip it (LANG-05).
        if (src.compare(0, 3, "\xEF\xBB\xBF") == 0) { pos = 3; lineStart = 3; }
        std::vector<Token> out;
        while (true) {
            skipWhitespaceAndComments();
            if (pos >= src.size()) break;

            int l = line;
            char c = src[pos];
            size_t tokStart = pos;
            int tokCol = static_cast<int>(pos - lineStart) + 1;
            // A lexer error inside this token points at its start.
            g_errLine = l; g_errCol = tokCol;
            auto finish = [&](Token t) {
                t.col = tokCol;
                for (size_t i = tokStart; i < pos; i++)
                    if (src[i] == '\n') lineStart = i + 1;
                out.push_back(std::move(t));
            };

            if (std::isdigit(static_cast<unsigned char>(c))) { finish(number()); continue; }
            if (c == 'r' && src.compare(pos, 4, "raw\"") == 0) { finish(rawString()); continue; }
            if (c == 'b' && src.compare(pos, 6, "bytes\"") == 0) { finish(bytesString()); continue; }
            if (std::isalpha(static_cast<unsigned char>(c)) || c == '_') { finish(identifier()); continue; }
            if (c == '"') { finish(string()); continue; }

            pos++;
            auto emit = [&](Tok t, const std::string& lex) {
                Token tok; tok.type = t; tok.lexeme = lex; tok.line = l; tok.col = tokCol; out.push_back(tok);
            };

            switch (c) {
                case '+':
                    if (pos < src.size() && src[pos] == '=') { pos++; emit(Tok::PlusEq, "+="); }
                    else emit(Tok::Plus, "+");
                    break;
                case '-':
                    if (pos < src.size() && src[pos] == '>') { pos++; emit(Tok::ReturnArrow, "->"); }
                    else if (pos < src.size() && src[pos] == '=') { pos++; emit(Tok::MinusEq, "-="); }
                    else emit(Tok::Minus, "-");
                    break;
                case '*':
                    if (pos < src.size() && src[pos] == '*') { pos++; emit(Tok::StarStar, "**"); }
                    else if (pos < src.size() && src[pos] == '=') { pos++; emit(Tok::StarEq, "*="); }
                    else emit(Tok::Star, "*");
                    break;
                case '/':
                    if (pos < src.size() && src[pos] == '=') { pos++; emit(Tok::SlashEq, "/="); }
                    else emit(Tok::Slash, "/");
                    break;
                case '%':
                    if (pos < src.size() && src[pos] == '{') { pos++; emit(Tok::MapOpen, "%{"); }
                    else if (pos < src.size() && src[pos] == '=') { pos++; emit(Tok::PercentEq, "%="); }
                    else emit(Tok::Percent, "%");
                    break;
                case '#':
                    if (pos < src.size() && src[pos] == '{') { pos++; emit(Tok::SetOpen, "#{"); }
                    else throw ParseError(l, "unexpected '#' (did you mean '#{'?)");
                    break;
                case '!':
                    if (pos < src.size() && src[pos] == '=') { pos++; emit(Tok::BangEq, "!="); }
                    else emit(Tok::Bang, "!");
                    break;
                case '=':
                    if (pos < src.size() && src[pos] == '=' && pos + 1 < src.size() && src[pos + 1] == '>') {
                        pos += 2; emit(Tok::DefineFunc, "==>");
                    } else if (pos < src.size() && src[pos] == '=') {
                        pos++; emit(Tok::EqEq, "==");
                    } else if (pos < src.size() && src[pos] == '>') {
                        pos++; emit(Tok::FatArrow, "=>");
                    } else {
                        throw ParseError(l, "unexpected '=' (expected '==', '==>', '=>', ':=' or '<-')");
                    }
                    break;
                case '<':
                    if (pos < src.size() && src[pos] == '<') { pos++; emit(Tok::Shl, "<<"); }
                    else if (pos < src.size() && src[pos] == '-') { pos++; emit(Tok::Bind, "<-"); }
                    else if (pos < src.size() && src[pos] == '=') { pos++; emit(Tok::LtEq, "<="); }
                    else emit(Tok::Lt, "<");
                    break;
                case '>':
                    if (pos < src.size() && src[pos] == '>') { pos++; emit(Tok::Shr, ">>"); }
                    else if (pos < src.size() && src[pos] == '=') { pos++; emit(Tok::GtEq, ">="); }
                    else emit(Tok::Gt, ">");
                    break;
                case '&':
                    if (pos < src.size() && src[pos] == '&') { pos++; emit(Tok::AndAnd, "&&"); }
                    else emit(Tok::Amp, "&");
                    break;
                case '|':
                    if (pos < src.size() && src[pos] == '|') { pos++; emit(Tok::OrOr, "||"); }
                    else if (pos < src.size() && src[pos] == '>') { pos++; emit(Tok::PipeOp, "|>"); }
                    else emit(Tok::Pipe, "|");
                    break;
                case '^': emit(Tok::Caret, "^"); break;
                case '@': emit(Tok::At, "@"); break;
                case '~': emit(Tok::Tilde, "~"); break;
                case ':':
                    if (pos < src.size() && src[pos] == '=') { pos++; emit(Tok::Define, ":="); }
                    else emit(Tok::Colon, ":");
                    break;
                case '?':
                    if (pos < src.size() && src[pos] == '?') { pos++; emit(Tok::NullCoal, "??"); }
                    else if (pos < src.size() && src[pos] == '.') { pos++; emit(Tok::OptDot, "?."); }
                    else emit(Tok::Question, "?");
                    break;
                case '.':
                    if (pos < src.size() && src[pos] == '.' && pos + 1 < src.size() && src[pos + 1] == '.') {
                        pos += 2; emit(Tok::DotDotDot, "...");
                    } else {
                        emit(Tok::Dot, ".");
                    }
                    break;
                case '(': emit(Tok::LParen, "("); break;
                case ')': emit(Tok::RParen, ")"); break;
                case '{': emit(Tok::LBrace, "{"); break;
                case '}': emit(Tok::RBrace, "}"); break;
                case '[': emit(Tok::LBracket, "["); break;
                case ']': emit(Tok::RBracket, "]"); break;
                case ',': emit(Tok::Comma, ","); break;
                case ';': emit(Tok::Semi, ";"); break;
                default: {
                    // Report the whole UTF-8 character, never a raw byte
                    // (a lone continuation byte is invalid UTF-8 output).
                    size_t start = pos - 1;
                    size_t len = 1;
                    unsigned char lead = static_cast<unsigned char>(c);
                    if ((lead & 0xE0) == 0xC0) len = 2;
                    else if ((lead & 0xF0) == 0xE0) len = 3;
                    else if ((lead & 0xF8) == 0xF0) len = 4;
                    if (start + len > src.size()) len = src.size() - start;
                    throw ParseError(l, "unexpected character '" + src.substr(start, len) + "'");
                }
            }
        }
        Token eof; eof.type = Tok::Eof; eof.line = line;
        eof.col = static_cast<int>(pos - lineStart) + 1;
        g_errLine = 0; g_errCol = 0; // parse/runtime set their own
        out.push_back(eof);
        return out;
    }

private:
    std::string src;
    size_t pos = 0;
    int line = 1;
    size_t lineStart = 0; // byte offset of the current line's first char

    char peek(size_t off = 0) const {
        size_t p = pos + off;
        return p < src.size() ? src[p] : '\0';
    }

    void skipWhitespaceAndComments() {
        while (pos < src.size()) {
            char c = src[pos];
            if (c == ' ' || c == '\t' || c == '\r') { pos++; }
            else if (c == '\n') { line++; pos++; lineStart = pos; }
            else if (c == '/' && peek(1) == '/') {
                while (pos < src.size() && src[pos] != '\n') pos++;
            }
            else if (c == '/' && peek(1) == '*') {
                pos += 2;
                while (pos < src.size() && !(src[pos] == '*' && pos + 1 < src.size() && src[pos + 1] == '/')) {
                    if (src[pos] == '\n') line++;
                    pos++;
                }
                if (pos < src.size()) pos += 2;
                else throw ParseError(line, "unterminated block comment");
            }
            else break;
        }
    }

    Token rawString() {
        // raw"C:\path\file" — backslashes are literal, no escapes and
        // no interpolation. The string ends at the next quote.
        int l = line;
        pos += 4; // raw"
        size_t start = pos;
        while (pos < src.size() && src[pos] != '"') {
            if (src[pos] == '\n') line++;
            pos++;
        }
        if (pos >= src.size()) throw ParseError(l, "unterminated raw string literal");
        Token t; t.type = Tok::String; t.raw = true;
        t.str = src.substr(start, pos - start);
        t.lexeme = t.str; t.line = l;
        pos++; // closing quote
        return t;
    }

    Token bytesString() {
        // bytes"hi\x00\xff" — raw bytes, no interpolation. Escapes are
        // the string escapes plus \xNN for any byte value; other
        // characters contribute their UTF-8 bytes.
        int l = line;
        pos += 6; // bytes"
        std::string out;
        while (pos < src.size()) {
            char c = src[pos++];
            if (c == '"') {
                Token t; t.type = Tok::String; t.bytes = true;
                t.str = out; t.lexeme = out; t.line = l;
                return t;
            }
            if (c == '\\') {
                if (pos >= src.size()) break;
                char e = src[pos++];
                switch (e) {
                    case 'n':  out += '\n'; break;
                    case 't':  out += '\t'; break;
                    case 'r':  out += '\r'; break;
                    case 'b':  out += '\b'; break;
                    case 'f':  out += '\f'; break;
                    case '\\': out += '\\'; break;
                    case '"':  out += '"';  break;
                    case '0':  out += '\0'; break;
                    case 'x': {
                        auto hex1 = [&]() -> int {
                            if (pos >= src.size()) return -1;
                            char h = src[pos++];
                            if (h >= '0' && h <= '9') return h - '0';
                            if (h >= 'a' && h <= 'f') return h - 'a' + 10;
                            if (h >= 'A' && h <= 'F') return h - 'A' + 10;
                            return -1;
                        };
                        int hi = hex1(), lo = hex1();
                        if (hi < 0 || lo < 0)
                            throw ParseError(l, "bad \\x escape in bytes literal — write \\x followed by 2 hex digits, e.g. bytes\"\\xff\"");
                        out += static_cast<char>(hi * 16 + lo);
                        break;
                    }
                    default:
                        throw ParseError(l, std::string("unknown escape '\\") + e +
                            "' in bytes literal — valid escapes are \\n \\t \\r \\b \\f \\\\ \\\" \\0 and \\xNN");
                }
            } else {
                if (c == '\n') line++;
                out += c;
            }
        }
        throw ParseError(l, "unterminated bytes literal — example: bytes\"hi\"");
    }

    Token number() {
        int l = line;
        size_t start = pos;
        // 0xFF hex and 0b1010 binary literals (underscores allowed
        // between digits, like 0xFF_FF). Value is a plain number;
        // a trailing n makes it an exact bigint (0xFFn).
        if (src[pos] == '0' && pos + 1 < src.size() &&
            (src[pos + 1] == 'x' || src[pos + 1] == 'X' ||
             src[pos + 1] == 'b' || src[pos + 1] == 'B')) {
            bool hex = src[pos + 1] == 'x' || src[pos + 1] == 'X';
            pos += 2;
            size_t digitsStart = pos;
            std::string digits;
            while (pos < src.size()) {
                char c = src[pos];
                bool ok = hex ? std::isxdigit(static_cast<unsigned char>(c))
                              : (c == '0' || c == '1');
                if (ok) { digits += c; pos++; }
                else if (c == '_' && !digits.empty() && pos + 1 < src.size() &&
                         (hex ? std::isxdigit(static_cast<unsigned char>(src[pos + 1]))
                              : (src[pos + 1] == '0' || src[pos + 1] == '1'))) pos++;
                else break;
            }
            if (digits.empty())
                throw ParseError(l, std::string("expected ") + (hex ? "hex" : "binary") +
                    " digits after '0" + (hex ? "x" : "b") + "', e.g. " + (hex ? "0xFF" : "0b1010"));
            if (pos < src.size() && (std::isalnum(static_cast<unsigned char>(src[pos])) && src[pos] != 'n'))
                throw ParseError(l, std::string("bad digit '") + src[pos] + "' in " +
                    (hex ? "hex" : "binary") + " literal");
            Token t; t.type = Tok::Number; t.line = l;
            // Convert through the decimal text so bigint stays exact.
            std::string dec = "0";
            for (char c : digits) {
                int d = std::isdigit(static_cast<unsigned char>(c)) ? c - '0'
                        : std::tolower(static_cast<unsigned char>(c)) - 'a' + 10;
                int carry = d;
                for (size_t i = dec.size(); i-- > 0;) {
                    int v = (dec[i] - '0') * (hex ? 16 : 2) + carry;
                    dec[i] = static_cast<char>('0' + v % 10);
                    carry = v / 10;
                }
                while (carry) { dec.insert(dec.begin(), static_cast<char>('0' + carry % 10)); carry /= 10; }
            }
            (void)digitsStart;
            t.lexeme = dec;
            // An integer literal past 2^53 cannot be held exactly by a
            // double, so it is an exact bigint even without the n
            // suffix (9007199254740993 means itself, never ...992).
            if (dec.size() > 16 ||
                (dec.size() == 16 && dec > "9007199254740992")) {
                if (pos < src.size() && src[pos] == 'n' &&
                    !(pos + 1 < src.size() &&
                      (std::isalnum((unsigned char)src[pos + 1]) || src[pos + 1] == '_')))
                    pos++;
                t.big = true; return t;
            }
            if (pos < src.size() && src[pos] == 'n' &&
                !(pos + 1 < src.size() &&
                  (std::isalnum((unsigned char)src[pos + 1]) || src[pos + 1] == '_'))) {
                pos++; t.big = true; return t;
            }
            t.num = std::strtod(dec.c_str(), nullptr);
            if (std::isinf(t.num))
                throw ParseError(l, "number literal out of range: " + src.substr(start, pos - start) +
                    " — add n for an exact bigint");
            return t;
        }
        auto digitsWithUnderscores = [&]() {
            while (pos < src.size()) {
                if (std::isdigit(static_cast<unsigned char>(src[pos]))) pos++;
                else if (src[pos] == '_' && pos + 1 < src.size() &&
                         std::isdigit(static_cast<unsigned char>(src[pos + 1]))) pos++;
                else break;
            }
        };
        digitsWithUnderscores();
        if (pos < src.size() && src[pos] == '.' && pos + 1 < src.size() &&
            std::isdigit(static_cast<unsigned char>(src[pos + 1]))) {
            pos++;
            digitsWithUnderscores();
        }
        if (pos < src.size() && (src[pos] == 'e' || src[pos] == 'E')) {
            size_t save = pos;
            pos++;
            if (pos < src.size() && (src[pos] == '+' || src[pos] == '-')) pos++;
            if (pos < src.size() && std::isdigit(static_cast<unsigned char>(src[pos]))) {
                while (pos < src.size() && std::isdigit(static_cast<unsigned char>(src[pos]))) pos++;
            } else {
                pos = save;
            }
        }
        std::string text;
        for (size_t i = start; i < pos; i++) if (src[i] != '_') text += src[i];
        Token t;
        t.type = Tok::Number;
        t.lexeme = text;
        // 123n: arbitrary-precision integer literal (digits only).
        if (pos < src.size() && src[pos] == 'n' &&
            text.find_first_not_of("0123456789") == std::string::npos &&
            !(pos + 1 < src.size() &&
              (std::isalnum((unsigned char)src[pos + 1]) || src[pos + 1] == '_'))) {
            pos++;
            t.big = true;
            t.line = l;
            return t;
        }
        // 12.30d: exact decimal literal (money-safe, scale preserved).
        if (pos < src.size() && src[pos] == 'd' &&
            !(pos + 1 < src.size() &&
              (std::isalnum((unsigned char)src[pos + 1]) || src[pos + 1] == '_'))) {
            pos++;
            t.dec = true;
            t.line = l;
            return t;
        }
        // Same exactness rule for decimal integer literals: past
        // 2^53 a plain double would silently round the digits the
        // programmer wrote, so the literal is an exact bigint
        // (like JSON parsing already does for big ids). A decimal
        // point or exponent still means a plain double.
        if (text.find_first_not_of("0123456789") == std::string::npos) {
            std::string digits = text;
            size_t first = digits.find_first_not_of('0');
            digits = first == std::string::npos ? "0" : digits.substr(first);
            if (digits.size() > 16 ||
                (digits.size() == 16 && digits > "9007199254740992")) {
                t.lexeme = digits;
                t.big = true;
                t.line = l;
                return t;
            }
        }
        // strtod, not stod: stod throws for subnormals (1e-320 is a
        // valid double). Only overflow to inf is out of range.
        t.num = std::strtod(text.c_str(), nullptr);
        if (std::isinf(t.num))
            throw ParseError(l, "number literal out of range: " + text);
        t.line = l;
        return t;
    }

    Token identifier() {
        int l = line;
        size_t start = pos;
        while (pos < src.size() &&
               (std::isalnum(static_cast<unsigned char>(src[pos])) || src[pos] == '_')) pos++;
        std::string text = src.substr(start, pos - start);

        Tok type = Tok::Ident;
        if      (text == "when")    type = Tok::When;
        else if (text == "else")    type = Tok::Else;
        else if (text == "loop")    type = Tok::Loop;
        else if (text == "repeat")  type = Tok::Repeat;
        else if (text == "from")    type = Tok::From;
        else if (text == "to")      type = Tok::To;
        else if (text == "through") type = Tok::Through;
        else if (text == "in")      type = Tok::In;
        else if (text == "bail")    type = Tok::Bail;
        else if (text == "stop")    type = Tok::Bail;   // readable alias
        else if (text == "skip")    type = Tok::Skip;
        else if (text == "next")    type = Tok::Skip;   // readable alias
        else if (text == "and")     type = Tok::AndAnd; // readable &&
        else if (text == "or")      type = Tok::OrOr;   // readable ||
        else if (text == "not")     type = Tok::Bang;   // readable !
        else if (text == "assert")  type = Tok::Assert;
        else if (text == "is")      type = Tok::Is;
        else if (text == "throw")   type = Tok::Throw;
        else if (text == "try")     type = Tok::Try;
        else if (text == "catch")   type = Tok::Catch;
        else if (text == "record")  type = Tok::Record;
        else if (text == "new")     type = Tok::New;
        else if (text == "match")   type = Tok::Match;
        else if (text == "import")  type = Tok::Import;
        else if (text == "as")      type = Tok::As;
        else if (text == "enum")    type = Tok::Enum;
        else if (text == "trait")   type = Tok::Trait;
        else if (text == "impl")    type = Tok::Impl;
        else if (text == "for")     type = Tok::For;
        else if (text == "defer")   type = Tok::Defer;
        else if (text == "by")      type = Tok::By;
        else if (text == "until")   type = Tok::Until;
        else if (text == "unless")  type = Tok::Unless;
        else if (text == "draw")    type = Tok::Draw;
        else if (text == "true")    type = Tok::True;
        else if (text == "false")   type = Tok::False;
        else if (text == "nil")     type = Tok::Nil;

        Token t; t.type = type; t.lexeme = text; t.line = l;
        // and/or/not keep their word as lexeme: reservedWord() needs
        // it to tell the keyword from the && / || / ! symbol.
        return t;
    }

    Token string() {
        int l = line;
        pos++; // opening quote
        std::string out;
        // Inside ${ ... } the text is code, copied verbatim for the
        // parser to re-lex: quotes there start a nested string instead
        // of ending this one, so "${"in"}" and "${upper("a")}" work.
        // Brace depth ignores braces inside nested strings.
        int interpDepth = 0;
        while (pos < src.size()) {
            if (interpDepth > 0) {
                char c = src[pos++];
                out += c;
                if (c == '\n') line++;
                else if (c == '"') {
                    // Nested string: copy raw (escapes included) to its
                    // closing quote; the inner lexer interprets them.
                    while (pos < src.size()) {
                        char d = src[pos++];
                        out += d;
                        if (d == '\n') line++;
                        else if (d == '\\' && pos < src.size()) {
                            if (src[pos] == '\n') line++;
                            out += src[pos++];
                        }
                        else if (d == '"') break;
                    }
                }
                else if (c == '{') interpDepth++;
                else if (c == '}') interpDepth--;
                continue;
            }
            char c = src[pos++];
            if (c == '$' && pos < src.size() && src[pos] == '{') {
                out += c;
                out += src[pos++];
                interpDepth = 1;
                continue;
            }
            if (c == '"') {
                Token t; t.type = Tok::String; t.str = out; t.lexeme = out; t.line = l;
                return t;
            }
            if (c == '\\') {
                if (pos >= src.size()) break;
                char e = src[pos++];
                switch (e) {
                    case 'n':  out += '\n'; break;
                    case 't':  out += '\t'; break;
                    case 'r':  out += '\r'; break;
                    case 'b':  out += '\b'; break;
                    case 'f':  out += '\f'; break;
                    case '\\': out += '\\'; break;
                    case '"':  out += '"';  break;
                    case '0':  out += '\0'; break;
                    case 'u': {
                        // \uXXXX (with surrogate pairs), like JSON. This used
                        // to silently drop the backslash: "\u00e9" became the
                        // literal text u00e9 instead of é.
                        auto hex4 = [&]() -> unsigned {
                            if (pos + 4 > src.size())
                                throw ParseError(l, "bad \\u escape in string — write \\u followed by 4 hex digits, e.g. \\u00e9");
                            unsigned v = 0;
                            for (int k = 0; k < 4; k++) {
                                char h = src[pos++];
                                v <<= 4;
                                if (h >= '0' && h <= '9') v += static_cast<unsigned>(h - '0');
                                else if (h >= 'a' && h <= 'f') v += static_cast<unsigned>(h - 'a' + 10);
                                else if (h >= 'A' && h <= 'F') v += static_cast<unsigned>(h - 'A' + 10);
                                else throw ParseError(l, "bad \\u escape in string — write \\u followed by 4 hex digits, e.g. \\u00e9");
                            }
                            return v;
                        };
                        unsigned cp = hex4();
                        if (cp >= 0xD800 && cp <= 0xDBFF) {
                            if (pos + 2 <= src.size() && src[pos] == '\\' && src[pos + 1] == 'u') {
                                pos += 2;
                                unsigned lo = hex4();
                                if (lo < 0xDC00 || lo > 0xDFFF)
                                    throw ParseError(l, "bad \\u escape in string — high surrogate must be followed by a low surrogate \\uDC00-\\uDFFF");
                                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                            } else {
                                throw ParseError(l, "bad \\u escape in string — lone high surrogate; write the character directly or use a surrogate pair");
                            }
                        } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                            throw ParseError(l, "bad \\u escape in string — lone low surrogate; write the character directly or use a surrogate pair");
                        }
                        if (cp < 0x80) out += static_cast<char>(cp);
                        else if (cp < 0x800) {
                            out += static_cast<char>(0xC0 | (cp >> 6));
                            out += static_cast<char>(0x80 | (cp & 0x3F));
                        } else if (cp < 0x10000) {
                            out += static_cast<char>(0xE0 | (cp >> 12));
                            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
                            out += static_cast<char>(0x80 | (cp & 0x3F));
                        } else {
                            out += static_cast<char>(0xF0 | (cp >> 18));
                            out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
                            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
                            out += static_cast<char>(0x80 | (cp & 0x3F));
                        }
                        break;
                    }
                    default:
                        // Unknown escapes used to silently drop the backslash
                        // ("\d" became "d", breaking regex patterns quietly).
                        throw ParseError(l, std::string("unknown escape '\\") + e +
                                            "' in string — valid escapes are \\n \\t \\r \\b \\f \\\\ \\\" \\0 and \\uXXXX; for a literal backslash write \\\\");
                }
            } else {
                if (c == '\n') line++;
                out += c;
            }
        }
        throw ParseError(l, "unterminated string literal");
    }
};

