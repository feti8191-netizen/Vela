// Vela Programming Language — syntax revision
// A modern, custom, general-purpose language with first-class math support.
// Implemented from scratch in C++17.
//
// Build:  g++ -std=c++17 -O2 -Wall -Wextra -pedantic -o vela vela.cpp
// Run:    ./vela program.vel
// REPL:   ./vela

#include <algorithm>
#include <cctype>
#include <csignal>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <ctime>
#include <unistd.h>
#include <sys/wait.h>
#include <cstdio>
#include <limits.h>
#include <dirent.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <poll.h>
#include <termios.h>
#include <sys/ioctl.h>
#include <signal.h>
#include <cerrno>
#include <bitset>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <deque>
#include <sys/socket.h>
#include <netdb.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <random>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <utility>
#if !defined(_WIN32) && !defined(VELA_NO_GPU)
#include <dlfcn.h>
#endif
#include <vector>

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
struct ParseError : std::runtime_error {
    int line;
    ParseError(int line, const std::string& msg) : std::runtime_error(msg), line(line) {}
};

struct RuntimeError : std::runtime_error {
    int line;
    RuntimeError(int line, const std::string& msg) : std::runtime_error(msg), line(line) {}
};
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
    std::string str;
    int line = 1;
};

// ---------------------------------------------------------------------------
// Lexer
// ---------------------------------------------------------------------------
class Lexer {
public:
    explicit Lexer(std::string src) : src(std::move(src)) {}

    std::vector<Token> scan() {
        // UTF-8 BOM (some Windows editors): not code, skip it (LANG-05).
        if (src.compare(0, 3, "\xEF\xBB\xBF") == 0) pos = 3;
        std::vector<Token> out;
        while (true) {
            skipWhitespaceAndComments();
            if (pos >= src.size()) break;

            int l = line;
            char c = src[pos];

            if (std::isdigit(static_cast<unsigned char>(c))) { out.push_back(number()); continue; }
            if (c == 'r' && src.compare(pos, 4, "raw\"") == 0) { out.push_back(rawString()); continue; }
            if (std::isalpha(static_cast<unsigned char>(c)) || c == '_') { out.push_back(identifier()); continue; }
            if (c == '"') { out.push_back(string()); continue; }

            pos++;
            auto emit = [&](Tok t, const std::string& lex) {
                Token tok; tok.type = t; tok.lexeme = lex; tok.line = l; out.push_back(tok);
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
        out.push_back(eof);
        return out;
    }

private:
    std::string src;
    size_t pos = 0;
    int line = 1;

    char peek(size_t off = 0) const {
        size_t p = pos + off;
        return p < src.size() ? src[p] : '\0';
    }

    void skipWhitespaceAndComments() {
        while (pos < src.size()) {
            char c = src[pos];
            if (c == ' ' || c == '\t' || c == '\r') { pos++; }
            else if (c == '\n') { line++; pos++; }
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
        Token t; t.type = Tok::String; t.str = src.substr(start, pos - start);
        t.lexeme = t.str; t.line = l;
        pos++; // closing quote
        return t;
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
        if (type == Tok::Bang && text == "not") t.lexeme = "!";
        if (type == Tok::AndAnd && text == "and") t.lexeme = "&&";
        if (type == Tok::OrOr && text == "or") t.lexeme = "||";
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

// ---------------------------------------------------------------------------
// Values
// ---------------------------------------------------------------------------
// A tensor is Vela's AI number block: a shape (for example [32, 784]
// for 32 rows of 784 numbers) plus every number stored flat, row by
// row, in one contiguous block of doubles. That flat block is what
// makes matmul and training fast, and what a GPU backend can copy
// in one piece. Tensors are values: operations make new tensors and
// never change their inputs (index assignment t[i] <- ... is the one
// explicit exception, like arrays). device is "cpu" or "gpu"; a gpu
// tensor only exists when a real GPU backend answered (see the
// OpenCL section below) — Vela never fakes a device.
struct TensorData {
    std::vector<long long> shape;
    std::vector<double> data;
    std::string device = "cpu";
};


// Arbitrary-precision integer: sign + little-endian base-2^32 limbs.
// Exact at any size (factorials, cryptography-sized numbers, money in
// minor units) where a double silently rounds past 2^53. Written as
// 123n or bigint("123..."); plain numbers stay doubles, and mixing a
// bigint with a whole number stays exact, while mixing with a
// fractional number falls back to double math (documented in SPEC).
struct BigInt {
    int sign = 0; // -1, 0, +1
    std::vector<uint32_t> mag; // little-endian, no trailing zero limbs
};
static void bigNormalize(BigInt& b) {
    while (!b.mag.empty() && b.mag.back() == 0) b.mag.pop_back();
    if (b.mag.empty()) b.sign = 0;
}
static int bigCmpMag(const BigInt& a, const BigInt& b) {
    if (a.mag.size() != b.mag.size()) return a.mag.size() < b.mag.size() ? -1 : 1;
    for (size_t i = a.mag.size(); i-- > 0;)
        if (a.mag[i] != b.mag[i]) return a.mag[i] < b.mag[i] ? -1 : 1;
    return 0;
}
static int bigCmp(const BigInt& a, const BigInt& b) {
    if (a.sign != b.sign) return a.sign < b.sign ? -1 : 1;
    if (a.sign == 0) return 0;
    int c = bigCmpMag(a, b);
    return a.sign > 0 ? c : -c;
}
static BigInt bigAddMag(const BigInt& a, const BigInt& b, int sign) {
    BigInt r; r.sign = sign;
    size_t n = std::max(a.mag.size(), b.mag.size());
    r.mag.assign(n + 1, 0);
    uint64_t carry = 0;
    for (size_t i = 0; i < n; i++) {
        uint64_t cur = carry + (i < a.mag.size() ? a.mag[i] : 0) +
                       (i < b.mag.size() ? b.mag[i] : 0);
        r.mag[i] = (uint32_t)cur; carry = cur >> 32;
    }
    r.mag[n] = (uint32_t)carry;
    bigNormalize(r);
    return r;
}
// requires |a| >= |b|
static BigInt bigSubMag(const BigInt& a, const BigInt& b, int sign) {
    BigInt r; r.sign = sign; r.mag.assign(a.mag.size(), 0);
    int64_t borrow = 0;
    for (size_t i = 0; i < a.mag.size(); i++) {
        int64_t cur = (int64_t)a.mag[i] - borrow -
                      (i < b.mag.size() ? (int64_t)b.mag[i] : 0);
        if (cur < 0) { cur += (int64_t)1 << 32; borrow = 1; } else borrow = 0;
        r.mag[i] = (uint32_t)cur;
    }
    bigNormalize(r);
    return r;
}
static BigInt bigAdd(const BigInt& a, const BigInt& b) {
    if (a.sign == 0) return b;
    if (b.sign == 0) return a;
    if (a.sign == b.sign) return bigAddMag(a, b, a.sign);
    int c = bigCmpMag(a, b);
    if (c == 0) return BigInt{};
    return c > 0 ? bigSubMag(a, b, a.sign) : bigSubMag(b, a, b.sign);
}
static BigInt bigNeg(BigInt a) { a.sign = -a.sign; return a; }
static BigInt bigSub(const BigInt& a, const BigInt& b) { return bigAdd(a, bigNeg(b)); }
static BigInt bigMul(const BigInt& a, const BigInt& b) {
    if (a.sign == 0 || b.sign == 0) return BigInt{};
    BigInt r; r.sign = a.sign * b.sign;
    r.mag.assign(a.mag.size() + b.mag.size(), 0);
    for (size_t i = 0; i < a.mag.size(); i++) {
        uint64_t carry = 0;
        for (size_t j = 0; j < b.mag.size(); j++) {
            uint64_t cur = r.mag[i + j] + (uint64_t)a.mag[i] * b.mag[j] + carry;
            r.mag[i + j] = (uint32_t)cur; carry = cur >> 32;
        }
        r.mag[i + b.mag.size()] = (uint32_t)carry;
    }
    bigNormalize(r);
    return r;
}
static size_t bigBitLen(const BigInt& a) {
    if (a.mag.empty()) return 0;
    size_t bits = (a.mag.size() - 1) * 32;
    uint32_t top = a.mag.back();
    while (top) { bits++; top >>= 1; }
    return bits;
}
static bool bigBit(const BigInt& a, size_t i) {
    size_t limb = i / 32;
    return limb < a.mag.size() && ((a.mag[limb] >> (i % 32)) & 1u);
}
static void bigSetBit(BigInt& a, size_t i) {
    size_t limb = i / 32;
    if (a.mag.size() <= limb) a.mag.resize(limb + 1, 0);
    a.mag[limb] |= (1u << (i % 32));
    if (a.sign == 0) a.sign = 1;
}
// Quotient/remainder on magnitudes; signs applied by caller
// (truncation toward zero, remainder takes the dividend's sign).
static void bigDivModMag(const BigInt& a, const BigInt& b, BigInt& q, BigInt& r) {
    q = BigInt{}; r = BigInt{};
    if (bigCmpMag(a, b) < 0) { r = a; r.sign = r.mag.empty() ? 0 : 1; return; }
    BigInt rem; rem.sign = 1;
    for (size_t i = bigBitLen(a); i-- > 0;) {
        // rem = rem*2 + bit i of a
        uint32_t carry = bigBit(a, i) ? 1 : 0;
        for (size_t k = 0; k < rem.mag.size(); k++) {
            uint32_t next = rem.mag[k] >> 31;
            rem.mag[k] = (rem.mag[k] << 1) | carry;
            carry = next;
        }
        if (carry) rem.mag.push_back(carry);
        bigNormalize(rem);
        if (rem.sign == 0) rem.sign = 1;
        BigInt bb = b; bb.sign = 1;
        if (bigCmpMag(rem, bb) >= 0) {
            rem = bigSubMag(rem, bb, 1);
            bigSetBit(q, i);
        }
    }
    if (q.mag.empty()) q.sign = 0; else q.sign = 1;
    r = rem; bigNormalize(r);
}
static BigInt bigFromString(const std::string& text, bool& ok) {
    ok = false;
    size_t i = 0;
    int sign = 1;
    if (i < text.size() && (text[i] == '-' || text[i] == '+')) {
        if (text[i] == '-') sign = -1;
        i++;
    }
    if (i >= text.size() || text.size() - i > 100000) return BigInt{};
    BigInt r; r.sign = sign;
    for (; i < text.size(); i++) {
        if (!std::isdigit((unsigned char)text[i])) return BigInt{};
        uint64_t carry = (uint64_t)(text[i] - '0');
        for (size_t k = 0; k < r.mag.size(); k++) {
            uint64_t cur = (uint64_t)r.mag[k] * 10 + carry;
            r.mag[k] = (uint32_t)cur; carry = cur >> 32;
        }
        while (carry) { r.mag.push_back((uint32_t)carry); carry >>= 32; }
    }
    bigNormalize(r);
    ok = true;
    return r;
}
static std::string bigToString(const BigInt& a) {
    if (a.sign == 0) return "0";
    BigInt cur = a; cur.sign = 1;
    std::string out;
    while (!cur.mag.empty()) {
        uint64_t rem = 0;
        for (size_t i = cur.mag.size(); i-- > 0;) {
            uint64_t v = (rem << 32) | cur.mag[i];
            cur.mag[i] = (uint32_t)(v / 1000000000ULL);
            rem = v % 1000000000ULL;
        }
        bigNormalize(cur);
        char buf[16];
        if (cur.mag.empty()) std::snprintf(buf, sizeof(buf), "%llu", (unsigned long long)rem);
        else std::snprintf(buf, sizeof(buf), "%09llu", (unsigned long long)rem);
        out = std::string(buf) + out;
    }
    return a.sign < 0 ? "-" + out : out;
}
static BigInt bigFromDouble(double d, bool& ok) {
    ok = false;
    if (!std::isfinite(d) || d != std::floor(d)) return BigInt{};
    if (d == 0) { ok = true; return BigInt{}; }
    BigInt r; r.sign = d < 0 ? -1 : 1;
    double v = std::abs(d);
    while (v >= 1.0) {
        double q = std::floor(v / 4294967296.0);
        double rem = v - q * 4294967296.0;
        r.mag.push_back((uint32_t)rem);
        v = q;
    }
    bigNormalize(r);
    ok = true;
    return r;
}
static double bigToDouble(const BigInt& a) {
    double v = 0;
    for (size_t i = a.mag.size(); i-- > 0;) v = v * 4294967296.0 + a.mag[i];
    return a.sign * v;
}
static BigInt bigPow(const BigInt& base, long long exp, bool& ok) {
    ok = false;
    if (exp < 0) return BigInt{};
    if (exp > 0 && bigBitLen(base) > 1 &&
        (double)exp * (double)bigBitLen(base) > 1000000.0) return BigInt{};
    BigInt r; r.sign = 1; r.mag = {1};
    BigInt b = base;
    long long e = exp;
    while (e > 0) {
        if (e & 1) r = bigMul(r, b);
        e >>= 1;
        if (e) b = bigMul(b, b);
    }
    ok = true;
    return r;
}
// Two's-complement bitwise ops at a width wide enough for both signs.
static BigInt bigBitwise(const BigInt& a, const BigInt& b, char op) {
    size_t width = std::max(bigBitLen(a), bigBitLen(b)) + 2;
    auto toTwos = [&](const BigInt& x) {
        std::vector<uint32_t> w((width + 31) / 32, 0);
        for (size_t i = 0; i < x.mag.size() && i < w.size(); i++) w[i] = x.mag[i];
        if (x.sign < 0) {
            for (auto& limb : w) limb = ~limb;
            uint64_t carry = 1;
            for (size_t i = 0; i < w.size() && carry; i++) {
                uint64_t cur = (uint64_t)w[i] + carry;
                w[i] = (uint32_t)cur; carry = cur >> 32;
            }
        }
        return w;
    };
    auto wa = toTwos(a), wb = toTwos(b);
    std::vector<uint32_t> wr(wa.size());
    for (size_t i = 0; i < wa.size(); i++)
        wr[i] = op == '&' ? (wa[i] & wb[i]) : op == '|' ? (wa[i] | wb[i]) : (wa[i] ^ wb[i]);
    bool negative = (wr[(width - 1) / 32] >> ((width - 1) % 32)) & 1u;
    BigInt r;
    if (!negative) {
        r.sign = 1; r.mag = wr;
    } else {
        for (auto& limb : wr) limb = ~limb;
        uint64_t carry = 1;
        for (size_t i = 0; i < wr.size() && carry; i++) {
            uint64_t cur = (uint64_t)wr[i] + carry;
            wr[i] = (uint32_t)cur; carry = cur >> 32;
        }
        r.sign = -1; r.mag = wr;
    }
    bigNormalize(r);
    return r;
}
static BigInt bigShiftLeft(const BigInt& a, long long n) {
    if (a.sign == 0 || n == 0) return a;
    BigInt r; r.sign = a.sign;
    size_t limbs = (size_t)(n / 32);
    int bits = (int)(n % 32);
    r.mag.assign(a.mag.size() + limbs + 1, 0);
    for (size_t i = 0; i < a.mag.size(); i++) {
        uint64_t v = (uint64_t)a.mag[i] << bits;
        r.mag[i + limbs] |= (uint32_t)v;
        r.mag[i + limbs + 1] |= (uint32_t)(v >> 32);
    }
    bigNormalize(r);
    return r;
}
static BigInt bigShiftRight(const BigInt& a, long long n) {
    // Arithmetic shift (floor for negatives, like Python/Rust >>).
    if (a.sign >= 0) {
        BigInt r; r.sign = a.sign;
        size_t limbs = (size_t)(n / 32);
        int bits = (int)(n % 32);
        if (limbs >= a.mag.size()) return BigInt{};
        r.mag.assign(a.mag.size() - limbs, 0);
        for (size_t i = limbs; i < a.mag.size(); i++) {
            uint32_t lo = a.mag[i] >> bits;
            uint32_t hi = (bits && i + 1 < a.mag.size()) ? (a.mag[i + 1] << (32 - bits)) : 0;
            r.mag[i - limbs] = lo | hi;
        }
        bigNormalize(r);
        return r;
    }
    // -x >> n == -((x - 1) >> n) - 1
    BigInt one; one.sign = 1; one.mag = {1};
    BigInt mag = a; mag.sign = 1;
    BigInt shifted = bigShiftRight(bigSub(mag, one), n);
    return bigNeg(bigAdd(shifted, one));
}


// Exact decimal: coefficient (bigint) + scale (digits after point).
// 0.1d + 0.2d == 0.3d exactly; scale is preserved for money (1.20d
// prints 1.20). Division rounds half-even to 12 places past the
// larger operand scale; decimal_round(x, places) rounds explicitly.
struct DecVal { BigInt coeff; int scale = 0; };
static BigInt bigPow10(int n) {
    bool ok = false;
    BigInt ten; ten.sign = 1; ten.mag = {10};
    return bigPow(ten, n, ok);
}
static DecVal decParse(const std::string& text, bool& ok) {
    ok = false;
    std::string t = text;
    size_t b0 = t.find_first_not_of(" \t\r\n");
    size_t e0 = t.find_last_not_of(" \t\r\n");
    if (b0 == std::string::npos) return DecVal{};
    t = t.substr(b0, e0 - b0 + 1);
    long long exp10 = 0;
    size_t epos = t.find_first_of("eE");
    if (epos != std::string::npos) {
        std::string ex = t.substr(epos + 1);
        t = t.substr(0, epos);
        try { size_t used = 0; exp10 = std::stoll(ex, &used); if (used != ex.size()) return DecVal{}; }
        catch (...) { return DecVal{}; }
        if (exp10 > 100000 || exp10 < -100000) return DecVal{};
    }
    int sign = 1; size_t i = 0;
    if (i < t.size() && (t[i] == '-' || t[i] == '+')) { if (t[i] == '-') sign = -1; i++; }
    std::string digits; int scale = 0; bool dot = false, any = false;
    for (; i < t.size(); i++) {
        if (t[i] == '.' && !dot) { dot = true; continue; }
        if (!std::isdigit((unsigned char)t[i])) return DecVal{};
        digits += t[i]; any = true;
        if (dot) scale++;
    }
    if (!any || digits.size() > 100000) return DecVal{};
    scale -= (int)exp10;
    bool bok = false;
    BigInt coeff = bigFromString(digits, bok);
    if (!bok) return DecVal{};
    if (coeff.sign != 0) coeff.sign = sign;
    if (scale < 0) { coeff = bigMul(coeff, bigPow10(-scale)); scale = 0; }
    ok = true;
    return DecVal{coeff, scale};
}
static std::string decToString(const DecVal& d) {
    std::string digits = bigToString(d.coeff);
    bool neg = !digits.empty() && digits[0] == '-';
    if (neg) digits = digits.substr(1);
    if (d.scale == 0) return (neg ? "-" : "") + digits;
    if ((int)digits.size() <= d.scale)
        digits = std::string((size_t)(d.scale - (int)digits.size() + 1), '0') + digits;
    std::string out = digits.substr(0, digits.size() - (size_t)d.scale) + "." +
                      digits.substr(digits.size() - (size_t)d.scale);
    return (neg ? "-" : "") + out;
}
static DecVal decAlign(const DecVal& d, int scale) {
    if (d.scale >= scale) return d;
    return DecVal{bigMul(d.coeff, bigPow10(scale - d.scale)), scale};
}
static int decCmp(const DecVal& a, const DecVal& b) {
    int sc = std::max(a.scale, b.scale);
    return bigCmp(decAlign(a, sc).coeff, decAlign(b, sc).coeff);
}
static DecVal decRound(const DecVal& d, int places) {
    if (places < 0) places = 0;
    if (d.scale <= places) return decAlign(d, places);
    int drop = d.scale - places;
    BigInt divisor = bigPow10(drop);
    BigInt mag = d.coeff; int sign = mag.sign; mag.sign = mag.sign ? 1 : 0;
    BigInt q, r;
    bigDivModMag(mag, divisor, q, r);
    // half-even: compare 2r with divisor
    BigInt twoR = bigAdd(r, r);
    int c = bigCmpMag(twoR, divisor);
    bool up = c > 0 || (c == 0 && !q.mag.empty() && (q.mag[0] & 1u));
    if (up) { BigInt one; one.sign = 1; one.mag = {1}; q = bigAdd(q, one); }
    q.sign = q.mag.empty() ? 0 : sign;
    return DecVal{q, places};
}
static DecVal decDiv(const DecVal& a, const DecVal& b, bool& ok) {
    ok = false;
    if (b.coeff.sign == 0) return DecVal{};
    int places = std::max(a.scale, b.scale) + 12;
    // coeff = a.coeff * 10^(b.scale+places) / (b.coeff * 10^a.scale)
    DecVal num{bigMul(a.coeff, bigPow10(b.scale + places)), 0};
    DecVal den{bigMul(b.coeff, bigPow10(a.scale)), 0};
    BigInt q, r;
    BigInt nm = num.coeff, dm = den.coeff;
    int sign = nm.sign * dm.sign;
    nm.sign = nm.sign ? 1 : 0; dm.sign = 1;
    bigDivModMag(nm, dm, q, r);
    BigInt twoR = bigAdd(r, r);
    int c = bigCmpMag(twoR, dm);
    bool up = c > 0 || (c == 0 && !q.mag.empty() && (q.mag[0] & 1u));
    if (up) { BigInt one; one.sign = 1; one.mag = {1}; q = bigAdd(q, one); }
    q.sign = q.mag.empty() ? 0 : sign;
    ok = true;
    // trim trailing zeros beyond the operands' own scale
    DecVal out{q, places};
    int keep = std::max(a.scale, b.scale);
    if (out.coeff.sign == 0) out.scale = keep;
    while (out.scale > keep && out.coeff.sign != 0) {
        BigInt qq, rr; BigInt ten; ten.sign = 1; ten.mag = {10};
        BigInt m = out.coeff; int sg = m.sign; m.sign = 1;
        bigDivModMag(m, ten, qq, rr);
        if (rr.sign != 0) break;
        qq.sign = qq.mag.empty() ? 0 : sg;
        out.coeff = qq; out.scale--;
    }
    return out;
}

struct Value {
    enum class Kind { Nil, Num, Str, Bool, Arr, Map, Range, Func, Native, Tensor, Big, Dec, Flow };

    Kind kind = Kind::Nil;
    double n = 0.0;
    bool b = false;
    std::string s;
    // Only one heap payload is ever live, chosen by kind. Overlaying
    // them halves Value's size (it was ~160 bytes with six separate
    // shared_ptrs, copied on every eval/return/argument).
    union {
        std::shared_ptr<std::vector<Value>> arr;
        std::shared_ptr<std::map<std::string, Value>> map;
        std::shared_ptr<Function> func;
        std::shared_ptr<NativeFunction> native;
        std::shared_ptr<TensorData> tensor;
        std::shared_ptr<BigInt> big;
        std::shared_ptr<FlowState> flow;
    };
    double rangeStart = 0.0, rangeEnd = 0.0, rangeStep = 1.0;
    bool rangeIncl = false;
    int decScale = 0; // Kind::Dec: digits after the point

    Value() {}
    ~Value() { destroyPayload(); }
    Value(const Value& o) { copyFrom(o); }
    Value(Value&& o) noexcept { moveFrom(o); }
    Value& operator=(const Value& o) {
        if (this != &o) { destroyPayload(); copyFrom(o); }
        return *this;
    }
    Value& operator=(Value&& o) noexcept {
        if (this != &o) { destroyPayload(); moveFrom(o); }
        return *this;
    }
private:
    void destroyPayload() {
        switch (kind) {
            case Kind::Arr: arr.~shared_ptr(); break;
            case Kind::Map: map.~shared_ptr(); break;
            case Kind::Func: func.~shared_ptr(); break;
            case Kind::Native: native.~shared_ptr(); break;
            case Kind::Tensor: tensor.~shared_ptr(); break;
            case Kind::Big: case Kind::Dec: big.~shared_ptr(); break;
            case Kind::Flow: flow.~shared_ptr(); break;
            default: break;
        }
        kind = Kind::Nil;
    }
    void copyScalars(const Value& o) {
        kind = o.kind; n = o.n; b = o.b; s = o.s;
        rangeStart = o.rangeStart; rangeEnd = o.rangeEnd;
        rangeStep = o.rangeStep; rangeIncl = o.rangeIncl;
        decScale = o.decScale;
    }
    void copyFrom(const Value& o) {
        copyScalars(o);
        switch (kind) {
            case Kind::Arr: new (&arr) auto(o.arr); break;
            case Kind::Map: new (&map) auto(o.map); break;
            case Kind::Func: new (&func) auto(o.func); break;
            case Kind::Native: new (&native) auto(o.native); break;
            case Kind::Tensor: new (&tensor) auto(o.tensor); break;
            case Kind::Big: case Kind::Dec: new (&big) auto(o.big); break;
            case Kind::Flow: new (&flow) auto(o.flow); break;
            default: break;
        }
    }
    void moveFrom(Value& o) {
        kind = o.kind; n = o.n; b = o.b; s = std::move(o.s);
        rangeStart = o.rangeStart; rangeEnd = o.rangeEnd;
        rangeStep = o.rangeStep; rangeIncl = o.rangeIncl;
        decScale = o.decScale;
        switch (kind) {
            case Kind::Arr: new (&arr) auto(std::move(o.arr)); break;
            case Kind::Map: new (&map) auto(std::move(o.map)); break;
            case Kind::Func: new (&func) auto(std::move(o.func)); break;
            case Kind::Native: new (&native) auto(std::move(o.native)); break;
            case Kind::Tensor: new (&tensor) auto(std::move(o.tensor)); break;
            case Kind::Big: case Kind::Dec: new (&big) auto(std::move(o.big)); break;
            case Kind::Flow: new (&flow) auto(std::move(o.flow)); break;
            default: break;
        }
        o.kind = Kind::Nil;
    }
public:

    static Value Nil();
    static Value Num(double v);
    static Value Str(std::string v);
    static Value Bool(bool v);
    static Value Arr(std::shared_ptr<std::vector<Value>> v);
    static Value Map(std::shared_ptr<std::map<std::string, Value>> v);
    static Value Range(double a, double b, bool inc, double step = 1.0);
    static Value Func(std::shared_ptr<Function> f);
    static Value Native(std::shared_ptr<NativeFunction> f);
    static Value Tensor(std::shared_ptr<TensorData> t);
    static Value Big(BigInt v);
    static Value Dec(DecVal v);
    static Value Flow(std::shared_ptr<FlowState> f);

    bool isNil() const { return kind == Kind::Nil; }
    std::string toString(bool nested = false) const;
};

Value Value::Nil() { return Value(); }
Value Value::Num(double v) { Value x; x.kind = Kind::Num; x.n = v; return x; }
Value Value::Str(std::string v) { Value x; x.kind = Kind::Str; x.s = std::move(v); return x; }
Value Value::Bool(bool v) { Value x; x.kind = Kind::Bool; x.b = v; return x; }
Value Value::Arr(std::shared_ptr<std::vector<Value>> v) {
    Value x; x.kind = Kind::Arr; new (&x.arr) auto(std::move(v)); return x;
}
Value Value::Map(std::shared_ptr<std::map<std::string, Value>> v) {
    Value x; x.kind = Kind::Map; new (&x.map) auto(std::move(v)); return x;
}
Value Value::Range(double a, double b, bool inc, double step) {
    Value x; x.kind = Kind::Range; x.rangeStart = a; x.rangeEnd = b; x.rangeIncl = inc; x.rangeStep = step == 0 ? 1.0 : step; return x;
}
Value Value::Func(std::shared_ptr<Function> f) {
    Value x; x.kind = Kind::Func; new (&x.func) auto(std::move(f)); return x;
}
Value Value::Native(std::shared_ptr<NativeFunction> f) {
    Value x; x.kind = Kind::Native; new (&x.native) auto(std::move(f)); return x;
}
Value Value::Tensor(std::shared_ptr<TensorData> t) {
    Value x; x.kind = Kind::Tensor; new (&x.tensor) auto(std::move(t)); return x;
}
Value Value::Big(BigInt v) {
    Value x; x.kind = Kind::Big;
    new (&x.big) auto(std::make_shared<BigInt>(std::move(v)));
    return x;
}
Value Value::Dec(DecVal v) {
    Value x; x.kind = Kind::Dec;
    x.decScale = v.scale;
    new (&x.big) auto(std::make_shared<BigInt>(std::move(v.coeff)));
    return x;
}
Value Value::Flow(std::shared_ptr<FlowState> f) {
    Value x; x.kind = Kind::Flow; new (&x.flow) auto(std::move(f)); return x;
}
static DecVal decOf(const Value& v) { return DecVal{*v.big, v.decScale}; }
static bool toDecimal(const Value& v, DecVal& out); // defined after numToString

// Unguessable per-process proof that a set was really constructed as a
// set: a user map %{"__set": true} must not spoof the set type.
static const std::string& setToken() {
    static std::string tok = [] {
        std::random_device rd;
        uint64_t h = ((uint64_t)rd() << 32) ^ rd();
        char buf[40];
        std::snprintf(buf, sizeof(buf), "\x1fvela-set-%016llx", (unsigned long long)h);
        return std::string(buf);
    }();
    return tok;
}
static bool isSetMap(const Value& v) {
    if (v.kind != Value::Kind::Map) return false;
    auto it = v.map->find("__set");
    return it != v.map->end() && it->second.kind == Value::Kind::Str &&
           it->second.s == setToken();
}

// Tensor helpers are defined after numToString (printing) below.
static std::string tensorShapeText(const std::vector<long long>& shape);
static std::string tensorToString(const TensorData& t);

struct NativeFunction {
    std::function<Value(std::vector<Value>&)> fn;
    // When set (enum variant constructors), named arguments bind by
    // these names instead of being silently treated as positional.
    std::vector<std::string> paramNames;
    std::string displayName;
};

// ---------------------------------------------------------------------------
// Environment
// ---------------------------------------------------------------------------
// Variable storage: most scopes hold a handful of names, so a small
// vector with linear search beats a hash map (which allocates a bucket
// array plus a node per name on every function call). Past 32 names an
// index map is built so module/global scopes stay fast.
// Bumped by every define()/defineAlias() (not defineFast params):
// invalidates VarExpr slot caches when scope shape may have changed.
static long long envDefineGen = 0;
struct Vars {
    std::vector<std::pair<std::string, Value>> entries;
    std::unordered_map<std::string, size_t> index;
    using iterator = std::vector<std::pair<std::string, Value>>::iterator;
    using const_iterator = std::vector<std::pair<std::string, Value>>::const_iterator;
    iterator begin() { return entries.begin(); }
    iterator end() { return entries.end(); }
    const_iterator begin() const { return entries.begin(); }
    const_iterator end() const { return entries.end(); }
    size_t size() const { return entries.size(); }
    bool empty() const { return entries.empty(); }
    iterator find(const std::string& name) {
        if (!index.empty()) {
            auto it = index.find(name);
            return it == index.end() ? entries.end() : entries.begin() + (long)it->second;
        }
        for (auto it = entries.begin(); it != entries.end(); ++it)
            if (it->first == name) return it;
        return entries.end();
    }
    const_iterator find(const std::string& name) const {
        if (!index.empty()) {
            auto it = index.find(name);
            return it == index.end() ? entries.end() : entries.begin() + (long)it->second;
        }
        for (auto it = entries.begin(); it != entries.end(); ++it)
            if (it->first == name) return it;
        return entries.end();
    }
    size_t count(const std::string& name) const {
        return find(name) == entries.end() ? 0 : 1;
    }
    Value& at(const std::string& name) { return find(name)->second; }
    Value& operator[](const std::string& name) {
        auto it = find(name);
        if (it != entries.end()) return it->second;
        entries.push_back({name, Value::Nil()});
        if (entries.size() == 33) {
            for (size_t i = 0; i < entries.size(); i++) index[entries[i].first] = i;
        } else if (!index.empty()) {
            index[name] = entries.size() - 1;
        }
        return entries.back().second;
    }
};

struct TraitMethodSig {
    std::string name;
    std::vector<Param> params; // excluding implicit self; types/defaults kept
    std::string returnType = "any";
    // Default body (`greet() ==> "hi"` in the trait): an impl that omits
    // the method inherits this function (params include implicit self).
    std::shared_ptr<Function> defaultFn;
    int line = 1;
};

struct RecordType {
    std::string name;
    long long id = 0; // unique per declaration; old instances keep theirs
    std::string token; // unguessable per-declaration proof of construction
    std::vector<std::pair<std::string, std::string>> fields; // name, type
    // field name -> default expression (record User{role: str := "member"});
    // evaluated fresh at each construction in the declaring scope.
    std::vector<std::pair<std::string, ExprPtr>> defaults;
    EnvPtr declEnv;
    // `always` invariants: checked at construction and after every
    // field assignment (a failed assignment is rolled back).
    std::vector<ContractClause> always;
    // method name -> function value template (closure filled at construct)
    std::vector<std::pair<std::string, std::shared_ptr<Function>>> methods;
};

struct TraitDecl {
    long long id = 0;
    std::vector<TraitMethodSig> methods;
};

struct EnumDeclInfo {
    std::unordered_map<std::string, std::vector<std::string>> variants;
    std::vector<std::string> variantOrder; // declaration order, for diagnostics
    std::string token;
};

struct Env {
    EnvPtr parent;
    Vars vars;
    struct NameSet {
        std::vector<std::string> names;
        size_t count(const std::string& n) const {
            for (auto& x : names) if (x == n) return 1;
            return 0;
        }
        void insert(const std::string& n) { if (!count(n)) names.push_back(n); }
        void erase(const std::string& n) {
            for (size_t i = 0; i < names.size(); i++)
                if (names[i] == n) { names.erase(names.begin() + (long)i); return; }
        }
    };
    struct DeclKinds {
        std::vector<std::pair<std::string, std::string>> entries;
        using iterator = std::vector<std::pair<std::string, std::string>>::iterator;
        iterator begin() { return entries.begin(); }
        iterator end() { return entries.end(); }
        iterator find(const std::string& n) {
            for (auto it = entries.begin(); it != entries.end(); ++it)
                if (it->first == n) return it;
            return entries.end();
        }
        void erase(const std::string& n) {
            auto it = find(n);
            if (it != entries.end()) entries.erase(it);
        }
        std::string& operator[](const std::string& n) {
            auto it = find(n);
            if (it != entries.end()) return it->second;
            entries.push_back({n, ""});
            return entries.back().second;
        }
    };
    NameSet consts;
    // Live import bindings: local name -> (module env, exported name).
    // Reading the local name reads the module's current value, so a
    // module variable changed by a module function is seen by importers
    // (the old snapshot copy went stale forever).
    std::vector<std::pair<std::string, std::pair<EnvPtr, std::string>>> aliases;
    // name -> "function"/"record"/"enum"/"trait" for declarations made
    // in this scope, so a declaration can replace an earlier declaration
    // of the same kind but never silently overwrite a := / <- variable.
    DeclKinds declKinds;
    // Record/trait declarations made in THIS scope. Lookup walks the
    // parent chain (and import aliases), so a declaration inside a
    // block or function never leaks out or clobbers an outer type.
    std::vector<std::pair<std::string, std::shared_ptr<RecordType>>> recordDecls;
    std::vector<std::pair<std::string, std::shared_ptr<TraitDecl>>> traitDecls;
    std::vector<std::pair<std::string, std::shared_ptr<EnumDeclInfo>>> enumDecls;
    std::shared_ptr<RecordType> findRecord(const std::string& name) {
        Env* e = this;
        while (e) {
            for (auto& d : e->recordDecls) if (d.first == name) return d.second;
            for (auto& al : e->aliases)
                if (al.first == name) return al.second.first->findRecord(al.second.second);
            e = e->parent.get();
        }
        return nullptr;
    }
    std::shared_ptr<TraitDecl> findTrait(const std::string& name) {
        Env* e = this;
        while (e) {
            for (auto& d : e->traitDecls) if (d.first == name) return d.second;
            for (auto& al : e->aliases)
                if (al.first == name) return al.second.first->findTrait(al.second.second);
            e = e->parent.get();
        }
        return nullptr;
    }

    std::shared_ptr<EnumDeclInfo> findEnum(const std::string& name) {
        Env* e = this;
        while (e) {
            for (auto& d : e->enumDecls) if (d.first == name) return d.second;
            for (auto& al : e->aliases)
                if (al.first == name) return al.second.first->findEnum(al.second.second);
            e = e->parent.get();
        }
        return nullptr;
    }

    bool gcRegistered = false;
    explicit Env(EnvPtr p = nullptr) : parent(std::move(p)) {}

    // Parameter binding: name is known absent and unique, so skip the
    // alias/decl/const bookkeeping define() does for declarations.
    void defineFast(const std::string& name, const Value& v) {
        vars.entries.push_back({name, v});
    }

    void define(const std::string& name, const Value& v, bool isConst) {
        envDefineGen++;
        for (size_t i = 0; i < aliases.size(); i++)
            if (aliases[i].first == name) { aliases.erase(aliases.begin() + (long)i); break; }
        vars[name] = v;
        declKinds.erase(name);
        if (isConst) consts.insert(name);
        else         consts.erase(name);
    }

    Value* lookup(const std::string& name) {
        Env* e = this;
        while (e) {
            auto it = e->vars.find(name);
            if (it != e->vars.end()) return &it->second;
            for (auto& al : e->aliases) {
                if (al.first == name) {
                    auto mit = al.second.first->vars.find(al.second.second);
                    if (mit != al.second.first->vars.end()) return &mit->second;
                    return nullptr;
                }
            }
            e = e->parent.get();
        }
        return nullptr;
    }
    bool isAlias(const std::string& name) {
        Env* e = this;
        while (e) {
            if (e->vars.find(name) != e->vars.end()) return false;
            for (auto& al : e->aliases) if (al.first == name) return true;
            e = e->parent.get();
        }
        return false;
    }
    void defineAlias(const std::string& name, const EnvPtr& mod, const std::string& exported) {
        envDefineGen++;
        for (size_t i = 0; i < aliases.size(); i++)
            if (aliases[i].first == name) { aliases.erase(aliases.begin() + (long)i); break; }
        aliases.push_back({name, {mod, exported}});
        consts.insert(name);
    }

    Env* owner(const std::string& name) {
        Env* e = this;
        while (e) {
            if (e->vars.find(name) != e->vars.end()) return e;
            e = e->parent.get();
        }
        return nullptr;
    }
};

// Plain env allocation, NOT registered with the cycle collector:
// most envs (call frames, blocks, loop iterations) never take part in
// a cycle. When a function captures an env chain, the chain is
// registered then (gcRegisterEnvChain) — that is the only way an env
// becomes reachable from a heap object.
static EnvPtr makeEnv(EnvPtr p = nullptr) {
    return std::make_shared<Env>(std::move(p));
}
static void gcRegisterEnvChain(const EnvPtr& env);

// Reusable env slot for a block / function frame. Allocation was the
// single biggest cost in loops and recursion. The cached env is only
// recycled when nothing else holds it (use_count == cache + guard):
// if a closure/defer/task captured it, the cache drops it and the
// next entry allocates fresh, so capture semantics are unchanged.
// Re-entrant execution of the same block/frame falls back to a fresh
// env via inUse.
struct CachedEnv {
    std::vector<EnvPtr> freeEnvs; // pool: recursion re-enters the same frame
    EnvPtr acquire(const EnvPtr& parent) {
        if (freeEnvs.empty()) return makeEnv(parent);
        EnvPtr e = std::move(freeEnvs.back());
        freeEnvs.pop_back();
        e->parent = parent;
        return e;
    }
    void release(const EnvPtr& local) {
        if (local.use_count() > 1) return; // captured: never recycle
        if (freeEnvs.size() >= 128) return;
        local->vars.entries.clear();
        local->vars.index.clear();
        local->consts.names.clear();
        local->aliases.clear();
        local->declKinds.entries.clear();
        local->recordDecls.clear();
        local->traitDecls.clear();
        local->enumDecls.clear();
        local->parent.reset();
        freeEnvs.push_back(local);
    }
    struct Guard {
        CachedEnv& cache;
        EnvPtr local;
        Guard(CachedEnv& c, const EnvPtr& parent) : cache(c), local(c.acquire(parent)) {}
        ~Guard() { cache.release(local); }
    };
};

// ---------------------------------------------------------------------------
// Control-flow signals
// ---------------------------------------------------------------------------
struct ReturnSignal   { Value value; };
// A tail-calling function's `promises` still bind the final answer:
// they travel with the tail call and are checked by Interpreter::call
// once the trampoline produces the result. env holds the snapshot of
// the parameters as passed; `answer` is bound there at check time.
struct PendingPromise {
    std::string fnName;
    std::vector<ContractClause> clauses;
    EnvPtr env;
    int callLine = 0;
};
struct TailCallSignal { Value callee; std::vector<Value> args; int line = 0; std::vector<std::pair<std::string, EnvPtr>> returnTypes; std::vector<PendingPromise> promises; };
struct BreakSignal    {};
struct ContinueSignal {};
struct ErrorSignal    { Value value; int line = 0; };
// Closing a suspended flow unwinds its body with this signal: blocks
// run their plain + when-done defers (a clean early end), and user
// try/catch cannot catch it, so cleanup cannot be skipped or a value
// given while closing.
struct FlowCloseSignal {};

// ---------------------------------------------------------------------------
// Expression AST
// ---------------------------------------------------------------------------
struct Expr {
    int line = 1;
    virtual ~Expr() = default;
    virtual Value eval(const EnvPtr& env, Interpreter& I) = 0;
};

struct LiteralExpr : Expr {
    Value value;
    LiteralExpr(Value v, int l) : value(std::move(v)) { line = l; }
    Value eval(const EnvPtr& env, Interpreter& I) override;
};

// Binary operator codes: comparing op strings on every eval was a
// measurable slice of arithmetic-heavy code.
enum OpCode { OP_OTHER=0, OP_ADD, OP_SUB, OP_MUL, OP_DIV, OP_MOD, OP_POW,
              OP_LT, OP_LE, OP_GT, OP_GE, OP_EQ, OP_NE, OP_AND, OP_OR,
              OP_COALESCE, OP_AT, OP_IN };
static int opCodeOf(const std::string& op) {
    if (op.size() == 1) {
        switch (op[0]) {
            case '+': return OP_ADD; case '-': return OP_SUB;
            case '*': return OP_MUL; case '/': return OP_DIV;
            case '%': return OP_MOD; case '<': return OP_LT;
            case '>': return OP_GT; case '@': return OP_AT;
            default: return OP_OTHER;
        }
    }
    if (op == "**") return OP_POW;
    if (op == "<=") return OP_LE;
    if (op == ">=") return OP_GE;
    if (op == "==") return OP_EQ;
    if (op == "!=") return OP_NE;
    if (op == "&&") return OP_AND;
    if (op == "||") return OP_OR;
    if (op == "??") return OP_COALESCE;
    if (op == "in") return OP_IN;
    return OP_OTHER;
}

struct VarExpr : Expr {
    std::string name;
    // Slot cache: last starting env + owner env + entry index.
    // Valid only while envDefineGen is unchanged (no define/alias
    // anywhere since), and the slot still holds this name.
    EnvPtr cacheEnv, cacheOwner;
    size_t cacheIdx = 0;
    long long cacheGen = -1;
    VarExpr(std::string n, int l) : name(std::move(n)) { line = l; }
    Value eval(const EnvPtr& env, Interpreter& I) override;
};

struct AssignExpr : Expr {
    ExprPtr target;
    std::string op;
    std::string bop; // op without trailing '=', computed once
    int bopCode;
    int targetKind = -1; // 0 var, 1 index, 2 other (resolved once)
    EnvPtr cacheEnv, cacheOwner;
    size_t cacheIdx = 0;
    long long cacheGen = -1;
    ExprPtr value;
    AssignExpr(ExprPtr t, std::string o, ExprPtr v, int l)
        : target(std::move(t)), op(std::move(o)),
          bop(op.substr(0, op.size() - 1)), bopCode(opCodeOf(bop)),
          value(std::move(v)) { line = l; }
    Value eval(const EnvPtr& env, Interpreter& I) override;
};

struct BinaryExpr : Expr {
    std::string op;
    int opCode;
    ExprPtr left, right;
    BinaryExpr(std::string o, ExprPtr l, ExprPtr r, int ln)
        : op(std::move(o)), opCode(opCodeOf(op)), left(std::move(l)), right(std::move(r)) { line = ln; }
    Value eval(const EnvPtr& env, Interpreter& I) override;
};

struct UnaryExpr : Expr {
    std::string op;
    ExprPtr operand;
    UnaryExpr(std::string o, ExprPtr e, int l)
        : op(std::move(o)), operand(std::move(e)) { line = l; }
    Value eval(const EnvPtr& env, Interpreter& I) override;
};

// must expr — Result propagation: unwrap an ok result, or return the
// err result from the enclosing function at once (see MustExpr::eval).
// `must` is a contextual word, never a reserved keyword: a variable or
// function actually named must keeps working (see Parser::unary).
struct MustExpr : Expr {
    ExprPtr operand;
    MustExpr(ExprPtr e, int l) : operand(std::move(e)) { line = l; }
    Value eval(const EnvPtr& env, Interpreter& I) override;
};

struct CallArg {
    std::string name; // empty if positional
    ExprPtr expr;
    bool spread = false; // f(...xs) expands an array into arguments
};

struct CallExpr : Expr {
    ExprPtr callee;
    std::vector<CallArg> args;
    CallExpr(ExprPtr c, std::vector<CallArg> a, int l)
        : callee(std::move(c)), args(std::move(a)) { line = l; }
    // convenience for positional-only construction
    CallExpr(ExprPtr c, std::vector<ExprPtr> a, int l) : callee(std::move(c)) {
        line = l;
        for (auto& e : a) args.push_back({"", std::move(e), false});
    }
    Value eval(const EnvPtr& env, Interpreter& I) override;
    bool simpleCall = false; // no named args, no spreads (set in eval once)
    bool simpleChecked = false;
    void prepare(const EnvPtr& env, Interpreter& I, Value& calleeOut, std::vector<Value>& argsOut,
                 const Value* pipeValue = nullptr);
};

struct IndexExpr : Expr {
    ExprPtr object, index;
    IndexExpr(ExprPtr o, ExprPtr i, int l)
        : object(std::move(o)), index(std::move(i)) { line = l; }
    Value eval(const EnvPtr& env, Interpreter& I) override;
};

struct FieldExpr : Expr {
    ExprPtr object;
    std::string field;
    bool optional;
    FieldExpr(ExprPtr o, std::string f, bool opt, int l)
        : object(std::move(o)), field(std::move(f)), optional(opt) { line = l; }
    Value eval(const EnvPtr& env, Interpreter& I) override;
};

struct SliceExpr : Expr {
    ExprPtr object, start, end, step;
    SliceExpr(ExprPtr o, ExprPtr s, ExprPtr e, ExprPtr st, int l)
        : object(std::move(o)), start(std::move(s)), end(std::move(e)), step(std::move(st)) { line = l; }
    Value eval(const EnvPtr& env, Interpreter& I) override;
};

struct InterpPart {
    bool isLiteral;
    std::string text;
    ExprPtr expr;
    std::string spec; // format spec after ':' in ${expr:.2f}, empty if none
};

// Validates an interpolation format spec (defined with the formatter
// below); the parser uses it to split ${expr:spec} and to reject a
// bad spec at parse time with a helpful message.
static bool validFormatSpec(const std::string& spec, std::string& err);

struct StringInterpExpr : Expr {
    std::vector<InterpPart> parts;
    StringInterpExpr(std::vector<InterpPart> p, int l) : parts(std::move(p)) { line = l; }
    Value eval(const EnvPtr& env, Interpreter& I) override;
};

struct RangeExpr : Expr {
    ExprPtr start, end, step;
    bool inclusive;
    RangeExpr(ExprPtr s, ExprPtr e, bool inc, ExprPtr st, int l)
        : start(std::move(s)), end(std::move(e)), step(std::move(st)), inclusive(inc) { line = l; }
    Value eval(const EnvPtr& env, Interpreter& I) override;
};

struct PipeExpr : Expr {
    ExprPtr left, right;
    PipeExpr(ExprPtr l, ExprPtr r, int ln) : left(std::move(l)), right(std::move(r)) { line = ln; }
    Value eval(const EnvPtr& env, Interpreter& I) override;
};

// Pattern matching
struct Pattern {
    // Or: alternatives in elems (`Status.Ok | Status.Warn`).
    // Range: `0 through 89` (inclusive) or `0 to 90` (exclusive end).
    enum class PKind { Wildcard, Binding, Literal, Array, Map, EnumData, Or, Range };
    PKind kind = PKind::Wildcard;
    std::string bind;
    Value literal;
    std::vector<Pattern> elems;
    std::string rest; // for [x, ...rest]
    std::vector<std::pair<std::string, Pattern>> mapEntries;
    std::string enumTag; // "Shape.Circle" for EnumData
    double rangeLo = 0, rangeHi = 0;
    bool rangeInclusive = true;
    int line = 1;

    bool match(const Value& v, const EnvPtr& binds) const;
};

struct MatchArm {
    Pattern pat;
    ExprPtr guard;
    ExprPtr body;
    std::shared_ptr<BlockStmt> blockBody;
    int line = 1;
};

struct MatchExpr : Expr {
    ExprPtr subject;
    std::vector<MatchArm> arms;
    bool condStyle = false; // subjectless match { cond => ... }
    MatchExpr(ExprPtr s, std::vector<MatchArm> a, int l, bool cond = false)
        : subject(std::move(s)), arms(std::move(a)), condStyle(cond) { line = l; }
    Value eval(const EnvPtr& env, Interpreter& I) override;
};

struct IsExpr : Expr {
    ExprPtr operand;
    std::string typeName;
    IsExpr(ExprPtr o, std::string t, int l)
        : operand(std::move(o)), typeName(std::move(t)) { line = l; }
    Value eval(const EnvPtr& env, Interpreter& I) override;
};

struct ArrayExpr : Expr {
    struct Elem { ExprPtr expr; bool spread; };
    std::vector<Elem> elems;
    bool isTuple = false;
    ArrayExpr(std::vector<Elem> e, int l, bool tup = false)
        : elems(std::move(e)), isTuple(tup) { line = l; }
    Value eval(const EnvPtr& env, Interpreter& I) override;
};

struct MapExpr : Expr {
    struct Entry {
        ExprPtr key;   // null when spread
        ExprPtr value; // the spread source when spread
        bool spread = false;
    };
    std::vector<Entry> entries;
    MapExpr(std::vector<Entry> e, int l) : entries(std::move(e)) { line = l; }
    Value eval(const EnvPtr& env, Interpreter& I) override;
};

// One destructured slot with a default: [a, b := 0] := xs and
// %{name: n := "anon"} := user. The default fires only when the slot
// is ABSENT (index past the end / key not in the map); a present nil
// stays nil. The default expression is evaluated lazily, only then.
struct DestructureGetExpr : Expr {
    ExprPtr object;
    bool isMap;
    long long index = 0; // array/string/tensor position when !isMap
    std::string key;     // map key when isMap
    ExprPtr fallback;
    DestructureGetExpr(ExprPtr o, long long i, ExprPtr f, int l)
        : object(std::move(o)), isMap(false), index(i), fallback(std::move(f)) { line = l; }
    DestructureGetExpr(ExprPtr o, std::string k, ExprPtr f, int l)
        : object(std::move(o)), isMap(true), key(std::move(k)), fallback(std::move(f)) { line = l; }
    Value eval(const EnvPtr& env, Interpreter& I) override;
};

// peek(expr) / peek(expr, "label") / expr |> peek / expr |> peek("label").
// A special form only while the name `peek` still resolves to the
// built-in: a user function/variable/import named peek shadows it and
// is called normally, so existing code with its own peek keeps working.
struct PeekExpr : Expr {
    std::vector<CallArg> args; // direct form: (value[, label])
    ExprPtr pipeValue;         // pipe form: value comes from the left
    std::string text;          // source text of the value expression
    PeekExpr(std::vector<CallArg> a, std::string t, int l)
        : args(std::move(a)), text(std::move(t)) { line = l; }
    Value eval(const EnvPtr& env, Interpreter& I) override;
};

// #{1, 2} is its own node, not a call to the name `set` — a user
// variable named set must not break set literals (LANG-04).
struct SetLiteralExpr : Expr {
    std::vector<ExprPtr> elems;
    SetLiteralExpr(std::vector<ExprPtr> e, int l) : elems(std::move(e)) { line = l; }
    Value eval(const EnvPtr& env, Interpreter& I) override;
};

// Comprehension in Vela words:
//   [x * x repeat x in 1 through 10 when x % 2 == 0]
//   %{u.id: u repeat u in users}
//   #{t repeat u in users repeat t in u.tags}
// kind: 0 list, 1 map (keyExpr set), 2 set.
struct CompClause {
    std::string var;
    ExprPtr source;
    ExprPtr guard; // optional when-guard for this clause
};
struct CompExpr : Expr {
    int kind;
    ExprPtr keyExpr; // map only
    ExprPtr valueExpr;
    std::vector<CompClause> clauses;
    CompExpr(int k, ExprPtr key, ExprPtr val, std::vector<CompClause> cl, int l)
        : kind(k), keyExpr(std::move(key)), valueExpr(std::move(val)),
          clauses(std::move(cl)) { line = l; }
    Value eval(const EnvPtr& env, Interpreter& I) override;
};

struct LambdaExpr : Expr {
    std::vector<Param> params;
    std::shared_ptr<BlockStmt> body;
    std::string returnType;
    std::vector<ContractClause> needs;
    std::vector<ContractClause> promises;
    LambdaExpr(std::vector<Param> p,
               std::shared_ptr<BlockStmt> b, std::string rt, int l)
        : params(std::move(p)), body(std::move(b)), returnType(std::move(rt)) { line = l; }
    Value eval(const EnvPtr& env, Interpreter& I) override;
};

struct TernaryExpr : Expr {
    ExprPtr cond, thenE, elseE;
    TernaryExpr(ExprPtr c, ExprPtr t, ExprPtr e, int l)
        : cond(std::move(c)), thenE(std::move(t)), elseE(std::move(e)) { line = l; }
    Value eval(const EnvPtr& env, Interpreter& I) override;
};

// ---------------------------------------------------------------------------
// Statement AST
// ---------------------------------------------------------------------------
struct Stmt {
    int line = 1;
    virtual ~Stmt() = default;
    virtual Value exec(const EnvPtr& env, Interpreter& I) = 0;
};

struct BlockStmt : Stmt {
    std::vector<StmtPtr> stmts;
    CachedEnv envCache;
    BlockStmt(std::vector<StmtPtr> s, int l) : stmts(std::move(s)) { line = l; }
    Value exec(const EnvPtr& env, Interpreter& I) override;
};

struct ExprStmt : Stmt {
    ExprPtr expr;
    ExprStmt(ExprPtr e, int l) : expr(std::move(e)) { line = l; }
    Value exec(const EnvPtr& env, Interpreter& I) override;
};

struct BindStmt : Stmt {
    ExprPtr target;
    std::string type;
    std::string op;
    ExprPtr value;
    BindStmt(ExprPtr t, std::string ty, std::string o, ExprPtr v, int l)
        : target(std::move(t)), type(std::move(ty)), op(std::move(o)), value(std::move(v)) { line = l; }
    Value exec(const EnvPtr& env, Interpreter& I) override;
};

struct IfStmt : Stmt {
    ExprPtr cond;
    std::shared_ptr<BlockStmt> thenB;
    StmtPtr elseB;
    IfStmt(ExprPtr c, std::shared_ptr<BlockStmt> t, StmtPtr e, int l)
        : cond(std::move(c)), thenB(std::move(t)), elseB(std::move(e)) { line = l; }
    Value exec(const EnvPtr& env, Interpreter& I) override;
};

struct WhileStmt : Stmt {
    ExprPtr cond;
    std::shared_ptr<BlockStmt> body;
    WhileStmt(ExprPtr c, std::shared_ptr<BlockStmt> b, int l)
        : cond(std::move(c)), body(std::move(b)) { line = l; }
    Value exec(const EnvPtr& env, Interpreter& I) override;
};

struct DrawStmt : Stmt {
    ExprPtr width;
    ExprPtr height;
    std::shared_ptr<BlockStmt> body;
    DrawStmt(ExprPtr w, ExprPtr h, std::shared_ptr<BlockStmt> b, int l)
        : width(std::move(w)), height(std::move(h)), body(std::move(b)) { line = l; }
    Value exec(const EnvPtr& env, Interpreter& I) override;
};

struct ForRangeStmt : Stmt {
    std::string var;
    ExprPtr start, end, step;
    bool inclusive;
    std::shared_ptr<BlockStmt> body;
    ForRangeStmt(std::string v, ExprPtr s, ExprPtr e, bool inc,
                 std::shared_ptr<BlockStmt> b, int l, ExprPtr st = nullptr)
        : var(std::move(v)), start(std::move(s)), end(std::move(e)),
          step(std::move(st)), inclusive(inc), body(std::move(b)) { line = l; }
    Value exec(const EnvPtr& env, Interpreter& I) override;
};

struct ForEachStmt : Stmt {
    std::string var;
    std::vector<std::string> destructure; // if non-empty, bind elements of each item
    ExprPtr iterable;
    std::shared_ptr<BlockStmt> body;
    ForEachStmt(std::string v, ExprPtr it, std::shared_ptr<BlockStmt> b, int l)
        : var(std::move(v)), iterable(std::move(it)), body(std::move(b)) { line = l; }
    ForEachStmt(std::vector<std::string> d, ExprPtr it, std::shared_ptr<BlockStmt> b, int l)
        : destructure(std::move(d)), iterable(std::move(it)), body(std::move(b)) { line = l; }
    Value exec(const EnvPtr& env, Interpreter& I) override;
};

struct FuncDeclStmt : Stmt {
    bool isFlow = false; // `flow name(params) { give ...; }`
    std::string name;
    std::vector<Param> params;
    std::string returnType;
    std::vector<ContractClause> needs;
    std::vector<ContractClause> promises;
    std::shared_ptr<BlockStmt> body;
    FuncDeclStmt(std::string n, std::vector<Param> p,
                 std::string rt, std::shared_ptr<BlockStmt> b, int l)
        : name(std::move(n)), params(std::move(p)),
          returnType(std::move(rt)), body(std::move(b)) { line = l; }
    Value exec(const EnvPtr& env, Interpreter& I) override;
};

// give expr; — hand one value to whoever is pulling this flow and
// pause here until they ask for the next one. Only directly inside a
// flow body (see GiveStmt::exec for the honest errors elsewhere).
struct GiveStmt : Stmt {
    ExprPtr value;
    GiveStmt(ExprPtr v, int l) : value(std::move(v)) { line = l; }
    Value exec(const EnvPtr& env, Interpreter& I) override;
};

struct ReturnStmt : Stmt {
    ExprPtr value;
    ReturnStmt(ExprPtr v, int l) : value(std::move(v)) { line = l; }
    Value exec(const EnvPtr& env, Interpreter& I) override;
};

struct BreakStmt : Stmt {
    explicit BreakStmt(int l) { line = l; }
    Value exec(const EnvPtr&, Interpreter&) override;
};

struct ContinueStmt : Stmt {
    explicit ContinueStmt(int l) { line = l; }
    Value exec(const EnvPtr&, Interpreter&) override;
};

struct AssertStmt : Stmt {
    ExprPtr cond;
    ExprPtr message;
    AssertStmt(ExprPtr c, ExprPtr m, int l) : cond(std::move(c)), message(std::move(m)) { line = l; }
    Value exec(const EnvPtr& env, Interpreter& I) override;
};

struct DeferStmt : Stmt {
    StmtPtr body;
    int kind = 0; // 0 = always, 1 = when done, 2 = when failed
    DeferStmt(StmtPtr b, int l, int k = 0) : body(std::move(b)), kind(k) { line = l; }
    Value exec(const EnvPtr& env, Interpreter& I) override;
};

// check "name" { ... } — a test block living beside the code it
// checks. Skipped on a normal run; collected and run after the
// program by `vela test` / `vela check --checks` (Interpreter::run).
struct CheckStmt : Stmt {
    std::string name;
    std::shared_ptr<BlockStmt> body;
    CheckStmt(std::string n, std::shared_ptr<BlockStmt> b, int l)
        : name(std::move(n)), body(std::move(b)) { line = l; }
    Value exec(const EnvPtr& env, Interpreter& I) override;
};

struct ThrowStmt : Stmt {
    ExprPtr value;
    ThrowStmt(ExprPtr v, int l) : value(std::move(v)) { line = l; }
    Value exec(const EnvPtr& env, Interpreter& I) override;
};

struct TryCatchStmt : Stmt {
    std::shared_ptr<BlockStmt> tryBlock;
    std::string catchVar;
    std::shared_ptr<BlockStmt> catchBlock;
    TryCatchStmt(std::shared_ptr<BlockStmt> tb, std::string cv, std::shared_ptr<BlockStmt> cb, int l)
        : tryBlock(std::move(tb)), catchVar(std::move(cv)), catchBlock(std::move(cb)) { line = l; }
    Value exec(const EnvPtr& env, Interpreter& I) override;
};

struct RecordDeclStmt : Stmt {
    std::string name;
    std::vector<std::pair<std::string, std::string>> fields;
    std::vector<std::pair<std::string, ExprPtr>> defaults;
    std::vector<ContractClause> always;
    // methods: name + function (params include optional self)
    std::vector<std::shared_ptr<Function>> methods;
    RecordDeclStmt(std::string n, std::vector<std::pair<std::string, std::string>> f, int l)
        : name(std::move(n)), fields(std::move(f)) { line = l; }
    Value exec(const EnvPtr& env, Interpreter& I) override;
};

struct EnumVariantDecl {
    std::string name;
    std::vector<std::string> fields; // empty => unit variant
};

struct EnumDeclStmt : Stmt {
    std::string name;
    std::vector<EnumVariantDecl> variants;
    EnumDeclStmt(std::string n, std::vector<EnumVariantDecl> v, int l)
        : name(std::move(n)), variants(std::move(v)) { line = l; }
    Value exec(const EnvPtr& env, Interpreter& I) override;
};

struct TraitDeclStmt : Stmt {
    std::string name;
    std::vector<TraitMethodSig> methods;
    TraitDeclStmt(std::string n, std::vector<TraitMethodSig> m, int l)
        : name(std::move(n)), methods(std::move(m)) { line = l; }
    Value exec(const EnvPtr& env, Interpreter& I) override;
};

struct ImplStmt : Stmt {
    std::string traitName; // empty => inherent impl
    std::string typeName;
    std::vector<std::shared_ptr<Function>> methods;
    ImplStmt(std::string tr, std::string ty, std::vector<std::shared_ptr<Function>> m, int l)
        : traitName(std::move(tr)), typeName(std::move(ty)), methods(std::move(m)) { line = l; }
    Value exec(const EnvPtr& env, Interpreter& I) override;
};


struct ImportStmt : Stmt {
    std::string path;
    std::string asName;
    std::vector<std::string> names; // selective: import { a, b } from "path"
    ImportStmt(std::string p, std::string a, int l) : path(std::move(p)), asName(std::move(a)) { line = l; }
    ImportStmt(std::string p, std::vector<std::string> n, int l)
        : path(std::move(p)), names(std::move(n)) { line = l; }
    Value exec(const EnvPtr& env, Interpreter& I) override;
};

struct RecordConstructExpr : Expr {
    std::string typeName;
    std::string qualifier; // namespace for new T.Point{...}, empty if plain
    std::vector<std::pair<std::string, ExprPtr>> fields;
    std::vector<ExprPtr> spreads; // new User{...ada, role: "admin"}
    RecordConstructExpr(std::string t, std::vector<std::pair<std::string, ExprPtr>> f, int l)
        : typeName(std::move(t)), fields(std::move(f)) { line = l; }
    Value eval(const EnvPtr& env, Interpreter& I) override;
};

// ---------------------------------------------------------------------------
// Function object
// ---------------------------------------------------------------------------
struct Function {
    std::string name;
    std::string sourceFile; // module file it was declared in, if any
    std::vector<Param> params;
    std::string returnType = "any";
    std::shared_ptr<BlockStmt> body;
    EnvPtr closure;
    CachedEnv frameCache;
    bool checked = false; // param-shape validation done once, not per call
    // Contracts: `needs` blames the caller, `promises` blames this
    // function and may use `answer` for the value it returns.
    std::vector<ContractClause> needs;
    std::vector<ContractClause> promises;
    // A flow function: calling it answers a lazy flow value instead of
    // running the body; the body runs one `give` at a time as the
    // consumer pulls. returnType (when written) checks every given
    // value; promises are rejected at parse time (no single answer).
    bool isFlow = false;
};

// ---------------------------------------------------------------------------
// Cycle collector (trial deletion)
// ---------------------------------------------------------------------------
// Values are shared_ptr-managed, which reclaims acyclic garbage the
// moment it is dropped — but cycles never reach zero: a closure stored
// in the very scope it captures (every named function!), a self-
// referencing array a[0] <- a, mutually recursive records. Left alone,
// a loop making counters leaked ~1 KB per iteration forever.
//
// Every heap object that can take part in a cycle (Env, Function,
// array, map) is registered here as a weak_ptr at birth via gcMake.
// Periodically the collector runs trial deletion, the same family of
// algorithm CPython's gc uses:
//   1. Count, for each registered object, how many of its references
//      come from other registered objects (internal edges).
//   2. An object whose use_count exceeds its internal edges is held
//      from outside the graph — a C++ local, the interpreter, a task
//      queue, a native capture — so it is a root and stays.
//   3. Everything reachable from a root stays. The rest is a cycle
//      nobody outside can reach: break its outgoing edges and let
//      shared_ptr finish the job.
// Because outside references are counted rather than enumerated, no
// root set has to be maintained by hand and temporaries mid-expression
// are always safe.
enum class GcKind { Env, Func, Arr, Map };
struct GcEntry {
    std::weak_ptr<void> weak;
    GcKind kind;
};
static std::vector<GcEntry>& gcRegistry() {
    static std::vector<GcEntry> reg;
    return reg;
}
static long long gcAllocTotal = 0;
static long long gcNextCollectAt = 8192;
static long long gcCollections = 0;
static long long gcCollectedTotal = 0;
static bool gcRunning = false;

static long long gcCollect(); // defined below, after gcMake

// Iteratively dismantle deep containers: shared_ptr destruction of a
// 150k-deep nested list recursed and segfaulted on drop. Children are
// moved to a worklist and released one level at a time; shared/cyclic
// children (use_count > 1) are left for the cycle collector.
static void dismantleValue(Value v, std::vector<Value>& work) {
    if (v.kind == Value::Kind::Arr && v.arr && v.arr.use_count() == 1) {
        for (auto& e : *v.arr) work.push_back(std::move(e));
        v.arr->clear();
    } else if (v.kind == Value::Kind::Map && v.map && v.map.use_count() == 1) {
        for (auto& kv : *v.map) work.push_back(std::move(kv.second));
        v.map->clear();
    }
}
template <typename T>
static void gcDeleter(T* raw) {
    std::vector<Value> work;
    if constexpr (std::is_same<T, std::vector<Value>>::value) {
        for (auto& e : *raw) work.push_back(std::move(e));
        raw->clear();
    } else if constexpr (std::is_same<T, std::map<std::string, Value>>::value) {
        for (auto& kv : *raw) work.push_back(std::move(kv.second));
        raw->clear();
    }
    delete raw;
    while (!work.empty()) {
        Value v = std::move(work.back());
        work.pop_back();
        dismantleValue(std::move(v), work);
    }
}
template <typename T, typename... Args>
static std::shared_ptr<T> gcMake(GcKind kind, Args&&... args) {
    // Env/Function need no dismantling deleter (only containers do),
    // so make_shared gives one allocation instead of two.
    std::shared_ptr<T> p;
    if constexpr (std::is_same<T, Env>::value || std::is_same<T, Function>::value) {
        p = std::make_shared<T>(std::forward<Args>(args)...);
    } else {
        p = std::shared_ptr<T>(new T(std::forward<Args>(args)...),
                               &gcDeleter<T>);
    }
    gcRegistry().push_back({std::weak_ptr<void>(p), kind});
    if (++gcAllocTotal >= gcNextCollectAt && !gcRunning) gcCollect();
    return p;
}

// A closure capturing an env chain is what can create a reference
// cycle (env -> function -> env). Register the chain at capture time;
// envs nobody captures stay out of the registry entirely.
static void gcRegisterEnvChain(const EnvPtr& env) {
    for (EnvPtr e = env; e && !e->gcRegistered; e = e->parent) {
        e->gcRegistered = true;
        gcRegistry().push_back({std::weak_ptr<void>(e), GcKind::Env});
        if (++gcAllocTotal >= gcNextCollectAt && !gcRunning) gcCollect();
    }
}

static void gcEdgesOf(const GcEntry& e, void* self,
                      std::vector<void*>& out) {
    auto pushValue = [&](const Value& v) {
        if (v.kind == Value::Kind::Arr && v.arr) out.push_back(v.arr.get());
        else if (v.kind == Value::Kind::Map && v.map) out.push_back(v.map.get());
        else if (v.kind == Value::Kind::Func && v.func) out.push_back(v.func.get());
    };
    switch (e.kind) {
        case GcKind::Env: {
            Env* env = static_cast<Env*>(self);
            if (env->parent) out.push_back(env->parent.get());
            for (auto& kv : env->vars.entries) pushValue(kv.second);
            for (auto& al : env->aliases)
                if (al.second.first) out.push_back(al.second.first.get());
            for (auto& d : env->recordDecls)
                for (auto& m : d.second->methods)
                    if (m.second) out.push_back(m.second.get());
            break;
        }
        case GcKind::Func: {
            Function* fn = static_cast<Function*>(self);
            if (fn->closure) out.push_back(fn->closure.get());
            break;
        }
        case GcKind::Arr: {
            auto* arr = static_cast<std::vector<Value>*>(self);
            for (auto& v : *arr) pushValue(v);
            break;
        }
        case GcKind::Map: {
            auto* m = static_cast<std::map<std::string, Value>*>(self);
            for (auto& kv : *m) pushValue(kv.second);
            break;
        }
    }
}

static long long gcCollect() {
    if (gcRunning) return 0;
    gcRunning = true;
    gcCollections++;
    auto& reg = gcRegistry();
    // Snapshot: lock every live entry (this adds one reference each,
    // accounted for below) and prune the expired ones.
    struct Live {
        std::shared_ptr<void> keep;
        GcKind kind;
        long internal = 0;
        bool reachable = false;
        std::vector<void*> edges;
    };
    std::vector<Live> live;
    live.reserve(reg.size());
    std::vector<GcEntry> pruned;
    pruned.reserve(reg.size());
    for (auto& e : reg) {
        if (auto p = e.weak.lock()) {
            live.push_back({p, e.kind, 0, false, {}});
            pruned.push_back(e);
        }
    }
    reg.swap(pruned);
    std::unordered_map<void*, size_t> index;
    index.reserve(live.size() * 2);
    for (size_t i = 0; i < live.size(); i++) index[live[i].keep.get()] = i;
    for (size_t i = 0; i < live.size(); i++) {
        GcEntry e{live[i].keep, live[i].kind};
        gcEdgesOf(e, live[i].keep.get(), live[i].edges);
        for (void* t : live[i].edges) {
            auto it = index.find(t);
            if (it != index.end()) live[it->second].internal++;
        }
    }
    // Roots: referenced from outside the registered graph. The +1 is
    // our own snapshot lock.
    std::vector<size_t> stack;
    for (size_t i = 0; i < live.size(); i++) {
        long external = live[i].keep.use_count() - 1 - live[i].internal;
        if (external > 0) { live[i].reachable = true; stack.push_back(i); }
    }
    while (!stack.empty()) {
        size_t i = stack.back(); stack.pop_back();
        for (void* t : live[i].edges) {
            auto it = index.find(t);
            if (it != index.end() && !live[it->second].reachable) {
                live[it->second].reachable = true;
                stack.push_back(it->second);
            }
        }
    }
    long long collected = 0;
    for (auto& o : live) {
        if (o.reachable) continue;
        collected++;
        void* self = o.keep.get();
        switch (o.kind) {
            case GcKind::Env: {
                Env* env = static_cast<Env*>(self);
                env->vars.entries.clear();
                env->vars.index.clear();
                env->aliases.clear();
                env->recordDecls.clear();
                env->traitDecls.clear();
                env->enumDecls.clear();
                env->parent.reset();
                break;
            }
            case GcKind::Func:
                static_cast<Function*>(self)->closure.reset();
                break;
            case GcKind::Arr:
                static_cast<std::vector<Value>*>(self)->clear();
                break;
            case GcKind::Map:
                static_cast<std::map<std::string, Value>*>(self)->clear();
                break;
        }
    }
    gcCollectedTotal += collected;
    long long liveCount = (long long)live.size() - collected;
    long long gap = liveCount < 8192 ? 8192 : (liveCount > 262144 ? 262144 : liveCount);
    gcNextCollectAt = gcAllocTotal + gap;
    gcRunning = false;
    return collected;
    // `live` snapshot releases here; broken cycles now destruct.
}

// ---------------------------------------------------------------------------
// Interpreter
// ---------------------------------------------------------------------------
struct Interpreter {
    // Builtins live in their own env. The main program's globals and each
    // imported module's env are children of `builtins` — never of each
    // other — so a module function's `<-` locals can never collide with
    // (or overwrite) the caller's globals, and vice versa.
    EnvPtr builtins;
    EnvPtr global;
    inline static thread_local int depth = 0;
    int maxDepth = 2000;
    inline static thread_local int tryDepth = 0;   // >0 inside try: tail calls must not skip catch
    inline static thread_local int noMustDepth = 0; // >0 in contract clauses / declaration defaults: must has no function to return from there
    inline static thread_local int funcDepth = 0;  // >0 inside a user function body
    std::mt19937_64 rng;
    std::unordered_map<std::string, std::string> recordTokenNames; // token -> record name (all versions)
    std::unordered_map<std::string, std::shared_ptr<RecordType>> recordByToken;
    long long nextRecordId = 1;
    long long nextTraitId = 1;
    // Tokens of every enum declaration ever made, so type()/`is` can
    // tell a real enum payload from a forged %{__tag: ...} map. Name
    // resolution itself is scoped per-Env (EnumDeclInfo), never global:
    // an inner/module enum must not clobber an outer one (LANG-03).
    std::unordered_set<std::string> enumTokenSet;
    // trait declaration id -> record tokens with a checked `impl`
    std::unordered_map<long long, std::unordered_set<std::string>> traitImpls;
    // Record tokens with a checked `impl Plus for Record`: the ONLY
    // operator overload in Vela, and only same-record `a + b`.
    std::unordered_set<std::string> plusImpls;
    std::unordered_map<std::string, EnvPtr> moduleCache;
    std::vector<std::string> dirStack;
    struct DeferEntry { EnvPtr env; StmtPtr body; int kind = 0; };
    std::vector<DeferEntry> defers;
    size_t deferScope = 0;
    // check "name" { } blocks: collected while running with checks on,
    // executed after the program finishes (see run()).
    bool runChecks = false;
    int checksPassed = 0;
    int checksFailed = 0;
    int checkDepth = 0;
    struct PendingCheck {
        std::string name;
        std::shared_ptr<BlockStmt> body;
        EnvPtr env;
        int line = 1;
    };
    std::vector<PendingCheck> pendingChecks;
    // Record maps whose `always` is being checked right now, so an
    // invariant that (through a method) assigns to the same record
    // fails cleanly instead of recursing forever.
    std::vector<void*> invariantChecking;
    // Run defers above mark, LIFO. failed=false runs plain + when-done
    // defers; failed=true runs plain + when-failed defers. Every
    // matching defer runs even if one throws; returns the first error.
    std::exception_ptr runDefers(size_t mark, bool failed);
    void checkRecordAlways(const std::shared_ptr<RecordType>& rt,
                           const Value& obj, int line);
    void runPendingChecks(size_t mark);
    struct FrameInfo {
        const std::string* name = nullptr; // points into Function (alive during call)
        std::string owned; // materialized copy for errorStack snapshots
        int line = 0;
        std::string format() const {
            const std::string& n = owned.empty() && name ? *name : owned;
            return n + " (line " + std::to_string(line) + ")";
        }
    };
    inline static thread_local std::vector<FrameInfo> callStack;
    inline static thread_local std::vector<FrameInfo> errorStack; // snapshot for error reporting after unwind
    inline static thread_local bool errorStackLive = false; // snapshot belongs to the error now unwinding
    std::string formatErrorStack() const {
        std::string out;
        for (const auto& f : errorStack) {
            if (!out.empty()) out += "\n";
            out += "    in " + f.format();
        }
        return out;
    }
    std::unordered_set<std::string> loadingModules;
    inline static thread_local bool tailArmed = false; // return position: next call reuses the frame
    // A tail call is a flag, not a C++ exception: throwing TailCallSignal
    // per tail call cost ~19us a hop (100k tail calls took ~1.9s, almost
    // all of it exception unwinding). CallExpr/PipeExpr in tail position
    // stash callee+args here and answer nil; the returning flag unwinds
    // blocks/loops/defers exactly as a plain return does, and
    // Interpreter::call's trampoline consumes the stash and loops.
    // tailReturnTypes/tailPromises collect each tail-calling frame's
    // return annotation and promises, which still bind the final answer.
    inline static thread_local bool tailPending = false;
    inline static thread_local Value tailCallee;
    inline static thread_local std::vector<Value> tailArgs;
    inline static thread_local int tailLine = 0;
    inline static thread_local std::vector<std::pair<std::string, EnvPtr>> tailReturnTypes;
    inline static thread_local std::vector<PendingPromise> tailPromises;
    // Return is a flag, not a C++ exception: throwing per return was a
    // major cost in recursive code. ReturnSignal remains only for
    // returns inside defers, where it must replace the outer return.
    inline static thread_local bool returning = false;
    inline static thread_local Value returnValue;
    int deferDepth = 0;
    bool profiling = false;
    std::map<std::string, std::pair<long long, double>> profile; // name -> calls, seconds
    std::unordered_map<const Env*, std::string> modulePaths;
    // Cooperative tasks: one Vela task executes at a time (turn token),
    // so shared interpreter state needs no locks around evaluation.
    struct TaskState {
        Value fn; std::vector<Value> args; Value result;
        std::string error; bool done = false; bool blocked = false;
        std::thread th;
    };
    std::vector<std::shared_ptr<TaskState>> tasks;
    std::shared_ptr<std::mutex> taskMutex = std::make_shared<std::mutex>();
    std::shared_ptr<std::condition_variable> taskCv = std::make_shared<std::condition_variable>();
    int taskTurn = -1; // -1 = main thread
    bool taskAbort = false; // set at shutdown: wake parked tasks so they end
    // Wake every parked task and wait for them to finish. Without this,
    // a deadlocked (or never-run) task stayed parked on the condition
    // variable while the interpreter was destroyed — the process hung
    // forever after printing its error.
    void shutdownTasks() {
        if (tasks.empty()) return;
        {
            std::lock_guard<std::mutex> lk(*taskMutex);
            bool anyLeft = false;
            for (auto& t : tasks) if (!t->done) anyLeft = true;
            if (anyLeft) taskAbort = true;
        }
        taskCv->notify_all();
        // Join, never detach-and-hope: a task that marked itself done
        // may still be unwinding through interpreter state.
        for (auto& t : tasks) if (t->th.joinable()) t->th.join();
    }
    ~Interpreter() { shutdownFlows(); shutdownTasks(); }
    struct ChannelState { std::deque<Value> q; size_t cap = 0; };
    std::unordered_map<long long, std::shared_ptr<ChannelState>> channels;
    long long nextChannelId = 1;
    std::unordered_map<long long, void*> sqliteDbs;
    long long nextSqliteId = 1;
    std::vector<std::string> fileStack; // module files being loaded
    std::string mainFile = "<input>"; // display name for peek() in the main program
    // GUI (Tk via dlopen): one window per process, Vela callbacks by name.
    void* guiInterp = nullptr;
    std::unordered_map<std::string, Value> guiCallbacks;
    long long guiCallbackSeq = 0;

    // Debugger (vela debug): breakpoints/step/next/locals/stack.
    bool debugOn = false;
    std::unordered_set<int> debugBreaks;
    int debugStep = 0; // 0 run, 1 step into, 2 step over
    int debugStepDepth = 0;
    std::vector<std::string> debugLines;
    std::vector<const std::string*> funcFiles;
    void debugHook(int line, const EnvPtr& env);
    // Event loop timers (after/every/run_loop).
    struct Timer { long long id; std::chrono::steady_clock::time_point due;
                   long long repeatMs; Value fn; bool cancelled = false; };
    std::vector<Timer> timers;
    long long nextTimerId = 1;
    bool loopStopped = false;

    // ---- Flows (lazy generators: `flow name(...) { give x; }`) ----
    // A flow body runs on its own thread, parked at each `give`, but
    // the handshake guarantees exactly one thread executes Vela at a
    // time: the consumer parks while the flow runs and vice versa.
    // Interpreter state that belongs to one execution (defers, module
    // loading stacks, check collection, record-invariant guard) is
    // swapped in/out at every hand-off, so a suspended flow's defers
    // can never be run or popped by its consumer. Thread-local state
    // (call stack, returning, tail-call stash, depth) is already
    // per-thread by construction.
    struct FlowContext {
        std::vector<DeferEntry> defers;
        int deferDepth = 0;
        std::vector<void*> invariantChecking;
        std::vector<PendingCheck> pendingChecks;
        int checkDepth = 0;
        std::vector<std::string> dirStack;
        std::vector<std::string> fileStack;
        std::vector<const std::string*> funcFiles;
    };
    FlowContext captureFlowContext();
    void installFlowContext(FlowContext&& ctx);
    std::vector<std::weak_ptr<FlowState>> flows; // for shutdown cleanup
    long long liveFlows = 0; // started, not yet finished (thread cap)
    Value makeFlow(const std::shared_ptr<Function>& fn,
                   std::vector<Value>& args, int line);
    // Pull one value: true + out, or false when the flow is finished.
    // Throws the body's error (with its stack), or a reuse error when
    // the flow already finished/was closed/failed on an earlier pull.
    bool flowPull(const std::shared_ptr<FlowState>& st, int line, Value& out);
    // Close early: unwind the body so its defers run. Idempotent on a
    // finished flow; a defer failure during close propagates.
    void flowClose(const std::shared_ptr<FlowState>& st, int line);
    std::exception_ptr flowCloseQuiet(const std::shared_ptr<FlowState>& st, int line);
    void shutdownFlows();
    // Shared pull/close handshake. Caller has checked the state.
    void flowDrive(const std::shared_ptr<FlowState>& st, int line, bool close,
                   bool& hasValue, Value& out);
    void checkCallableShape(const std::shared_ptr<Function>& fn,
                            const std::vector<Value>& args, int line);

    Interpreter();
    void run(const std::vector<StmtPtr>& program);
    Value call(const Value& callee, std::vector<Value>& args, int line);
    // runFlowBody: only the flow runner passes true, to run a flow
    // function's body instead of answering a fresh lazy flow value.
    Value callOnce(const Value& callee, std::vector<Value>& args, int line,
                   bool runFlowBody = false);
    EnvPtr loadModule(const std::string& path, int line);
};

// One live flow instance. The body thread and the pulling thread hand
// control back and forth through `resume`; `state` is only touched
// under `m`, except read-only printing of a suspended/finished flow.
struct FlowState {
    enum class State { Fresh, Suspended, Running, Done, Closed, Failed };
    std::mutex m;
    std::condition_variable cv;
    State state = State::Fresh;
    bool resume = false;        // consumer -> body: run to next give/end
    bool closeRequested = false;
    bool closing = false;       // close unwind in flight: give is an error
    bool yielded = false;       // body -> consumer: yieldedValue is ready
    Value yieldedValue;
    std::exception_ptr error;   // body failure, rethrown to the puller
    std::vector<std::pair<std::string, int>> errorFrames; // body call stack
    std::shared_ptr<Function> fn;
    std::vector<Value> args;
    int callLine = 1;
    int nestDepth = 0;          // flows pulling flows (thread-chain cap)
    int giveFuncDepth = -1;     // funcDepth of the body frame itself
    std::thread th;
    bool joined = false;
    Interpreter::FlowContext ctx; // this flow's swapped-out interp state
    bool ctxValid = false;
    std::string displayName() const {
        return (fn && !fn->name.empty()) ? fn->name : std::string("<flow>");
    }
};
// The flow whose body is running on this thread, if any. `give` is
// only legal directly in that body: same funcDepth, not in a defer.
static thread_local FlowState* g_currentFlow = nullptr;
static thread_local int g_flowNest = 0;

static thread_local Interpreter* g_activeInterp = nullptr;
static std::vector<std::string> g_programArgs;
static std::string g_scriptDir = ".";  // folder of the main program
static bool g_profile = false;
static bool g_runChecks = false; // vela test / check --checks / --checks
static bool g_debug = false;
static std::unordered_set<int> g_debugBreaks;
struct DebugQuit {};


// ---------------------------------------------------------------------------
// Value helpers
// ---------------------------------------------------------------------------
static std::string numToString(double v) {
    if (std::isnan(v)) return "nan";
    if (std::isinf(v)) return v > 0 ? "inf" : "-inf";
    if (v == std::floor(v) && std::abs(v) < 1e15) {
        std::ostringstream oss;
        oss << static_cast<long long>(v);
        return oss.str();
    }
    // Shortest of 15/16/17 significant digits that parses back to the
    // exact same double, so printed numbers round-trip (LANG-06).
    for (int prec : {15, 16, 17}) {
        std::ostringstream oss;
        oss << std::setprecision(prec) << v;
        if (std::strtod(oss.str().c_str(), nullptr) == v) return oss.str();
    }
    std::ostringstream oss;
    oss << std::setprecision(17) << v;
    return oss.str();
}

static bool toDecimal(const Value& v, DecVal& out) {
    if (v.kind == Value::Kind::Dec) { out = decOf(v); return true; }
    if (v.kind == Value::Kind::Big) { out = DecVal{*v.big, 0}; return true; }
    if (v.kind == Value::Kind::Num && std::isfinite(v.n)) {
        bool ok = false;
        out = decParse(numToString(v.n), ok);
        return ok;
    }
    return false;
}

// Exact numbers are real numbers: every place a plain num works as a
// number (math builtins, indexes, slices, ranges, repeat counts), a
// bigint or decimal works too — exactness is preserved where the
// operation is exact (abs/floor/min/...), and only genuinely
// approximate operations (sin/log/sqrt/...) convert to double.
static bool isNumeric(const Value& v) {
    return v.kind == Value::Kind::Num || v.kind == Value::Kind::Big ||
           v.kind == Value::Kind::Dec;
}
static double numericToDouble(const Value& v) {
    if (v.kind == Value::Kind::Num) return v.n;
    if (v.kind == Value::Kind::Big) return bigToDouble(*v.big);
    return std::strtod(decToString(decOf(v)).c_str(), nullptr);
}
// Exact comparison across num/bigint/decimal. Caller handles nan
// (toDecimal rejects non-finite nums, so inf compares by double).
static int numericCmp(const Value& a, const Value& b) {
    DecVal x, y;
    if (toDecimal(a, x) && toDecimal(b, y)) return decCmp(x, y);
    double dx = numericToDouble(a), dy = numericToDouble(b);
    return dx < dy ? -1 : dx > dy ? 1 : 0;
}
// Whole-number value clamped to +-4e18 (so bounds checks, not casts,
// decide). Returns false when the value has a fractional part or is
// non-finite; exact kinds are checked exactly, never via double.
static bool numericWholeClamped(const Value& v, long long& out) {
    const long long LIM = 4000000000000000000LL;
    if (v.kind == Value::Kind::Num) {
        if (!std::isfinite(v.n) || v.n != std::floor(v.n)) return false;
        out = v.n > (double)LIM ? LIM : v.n < -(double)LIM ? -LIM
                                                           : (long long)v.n;
        return true;
    }
    BigInt whole;
    if (v.kind == Value::Kind::Big) {
        whole = *v.big;
    } else if (v.kind == Value::Kind::Dec) {
        DecVal d = decOf(v);
        if (d.scale == 0) {
            whole = d.coeff;
        } else {
            BigInt q, r;
            BigInt mag = d.coeff; int sg = mag.sign; mag.sign = mag.sign ? 1 : 0;
            bigDivModMag(mag, bigPow10(d.scale), q, r);
            if (r.sign != 0) return false;
            q.sign = q.mag.empty() ? 0 : sg;
            whole = q;
        }
    } else {
        return false;
    }
    std::string text = bigToString(whole);
    bool neg = !text.empty() && text[0] == '-';
    std::string digits = neg ? text.substr(1) : text;
    if (digits.size() > 19) { out = neg ? -LIM : LIM; return true; }
    unsigned long long mag = 0;
    for (char c : digits) mag = mag * 10 + (unsigned long long)(c - '0');
    if (mag > (unsigned long long)LIM) { out = neg ? -LIM : LIM; return true; }
    out = neg ? -(long long)mag : (long long)mag;
    return true;
}
// floor/ceil/round (half away from zero, like round() on nums) for a
// decimal, staying decimal at scale 0 — money never detours via double.
static DecVal decToWhole(const DecVal& d, const std::string& mode) {
    if (d.scale == 0) return d;
    BigInt mag = d.coeff; int sg = mag.sign; mag.sign = mag.sign ? 1 : 0;
    BigInt q, r;
    BigInt divisor = bigPow10(d.scale);
    bigDivModMag(mag, divisor, q, r);
    bool up = false;
    if (r.sign != 0) {
        if (mode == "floor") up = sg < 0;
        else if (mode == "ceil") up = sg > 0;
        else up = bigCmpMag(bigAdd(r, r), divisor) >= 0; // round
    }
    if (up) { BigInt one; one.sign = 1; one.mag = {1}; q = bigAdd(q, one); }
    q.sign = q.mag.empty() ? 0 : sg;
    return DecVal{q, 0};
}
static std::string quoteString(const std::string& s) {
    std::string r = "\"";
    for (char c : s) {
        switch (c) {
            case '"':  r += "\\\""; break;
            case '\\': r += "\\\\"; break;
            case '\n': r += "\\n";  break;
            case '\t': r += "\\t";  break;
            case '\r': r += "\\r";  break;
            default:   r += c;      break;
        }
    }
    r += "\"";
    return r;
}

// UTF-8 code-point helpers: Vela strings are UTF-8 text (SPEC section 1),
// so len/index/slice/chars count characters, not bytes. Invalid bytes are
// treated as single characters so malformed input never crashes or splits.
static std::vector<std::string> utf8Chars(const std::string& s) {
    std::vector<std::string> out;
    size_t i = 0;
    while (i < s.size()) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        size_t len = 1;
        if ((c & 0xE0) == 0xC0) len = 2;
        else if ((c & 0xF0) == 0xE0) len = 3;
        else if ((c & 0xF8) == 0xF0) len = 4;
        if (len > 1) {
            if (i + len > s.size()) len = 1;
            else {
                for (size_t k = 1; k < len; k++) {
                    if ((static_cast<unsigned char>(s[i + k]) & 0xC0) != 0x80) { len = 1; break; }
                }
            }
        }
        out.push_back(s.substr(i, len));
        i += len;
    }
    return out;
}
static size_t utf8Len(const std::string& s) { return utf8Chars(s).size(); }

// Simple (one-character) Unicode case mapping for upper/lower: ASCII,
// Latin-1, Greek and Cyrillic. std::toupper only handled ASCII bytes, so
// upper("héllo") kept the é small and Cyrillic/Greek never changed.
// Characters whose case change is not one-to-one (ß -> SS, İ) are left
// unchanged rather than mangled.
static uint32_t utf8Decode(const std::string& ch) {
    const unsigned char* u = reinterpret_cast<const unsigned char*>(ch.data());
    if (ch.size() == 1) return u[0];
    if (ch.size() == 2) return ((u[0] & 0x1F) << 6) | (u[1] & 0x3F);
    if (ch.size() == 3) return ((u[0] & 0x0F) << 12) | ((u[1] & 0x3F) << 6) | (u[2] & 0x3F);
    if (ch.size() == 4) return ((u[0] & 0x07) << 18) | ((u[1] & 0x3F) << 12) | ((u[2] & 0x3F) << 6) | (u[3] & 0x3F);
    return 0xFFFFFFFFu;
}
static std::string utf8Encode(uint32_t cp) {
    std::string r;
    if (cp < 0x80) r += static_cast<char>(cp);
    else if (cp < 0x800) {
        r += static_cast<char>(0xC0 | (cp >> 6));
        r += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        r += static_cast<char>(0xE0 | (cp >> 12));
        r += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        r += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        r += static_cast<char>(0xF0 | (cp >> 18));
        r += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        r += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        r += static_cast<char>(0x80 | (cp & 0x3F));
    }
    return r;
}
static uint32_t caseMapCodePoint(uint32_t cp, bool toUpper) {
    if (toUpper) {
        if (cp >= 'a' && cp <= 'z') return cp - 32;
        if ((cp >= 0xE0 && cp <= 0xF6) || (cp >= 0xF8 && cp <= 0xFE)) return cp - 32; // à-ö, ø-þ
        if (cp == 0xFF) return 0x178;                    // ÿ -> Ÿ
        if (cp >= 0x3B1 && cp <= 0x3C1) return cp - 32;  // α-ρ
        if (cp == 0x3C2) return 0x3A3;                   // ς -> Σ
        if (cp >= 0x3C3 && cp <= 0x3CB) return cp - 32;  // σ-ϋ
        if (cp >= 0x430 && cp <= 0x44F) return cp - 32;  // а-я
        if (cp == 0x451) return 0x401;                   // ё -> Ё
        if (cp == 0x454) return 0x404;                   // є -> Є
        if (cp == 0x456) return 0x406;                   // і -> І
        if (cp == 0x457) return 0x407;                   // ї -> Ї
        if (cp == 0x491) return 0x490;                   // ґ -> Ґ
        switch (cp) { // Greek with tonos
            case 0x3AC: return 0x386; case 0x3AD: return 0x388;
            case 0x3AE: return 0x389; case 0x3AF: return 0x38A;
            case 0x3CC: return 0x38C; case 0x3CD: return 0x38E;
            case 0x3CE: return 0x38F;
            default: return cp;
        }
    }
    if (cp >= 'A' && cp <= 'Z') return cp + 32;
    if ((cp >= 0xC0 && cp <= 0xD6) || (cp >= 0xD8 && cp <= 0xDE)) return cp + 32; // À-Ö, Ø-Þ
    if (cp == 0x178) return 0xFF;                        // Ÿ -> ÿ
    if (cp == 0x1E9E) return 0xDF;                       // ẞ -> ß
    if (cp >= 0x391 && cp <= 0x3A1) return cp + 32;      // Α-Ρ
    if (cp >= 0x3A3 && cp <= 0x3AB) return cp + 32;      // Σ-Ϋ (Σ -> σ)
    if (cp >= 0x410 && cp <= 0x42F) return cp + 32;      // А-Я
    if (cp == 0x401) return 0x451;
    if (cp == 0x404) return 0x454;
    if (cp == 0x406) return 0x456;
    if (cp == 0x407) return 0x457;
    if (cp == 0x490) return 0x491;
    switch (cp) {
        case 0x386: return 0x3AC; case 0x388: return 0x3AD;
        case 0x389: return 0x3AE; case 0x38A: return 0x3AF;
        case 0x38C: return 0x3CC; case 0x38E: return 0x3CD;
        case 0x38F: return 0x3CE;
        default: return cp;
    }
}
static std::string caseMapString(const std::string& s, bool toUpper) {
    std::string out;
    for (const std::string& ch : utf8Chars(s)) {
        uint32_t cp = utf8Decode(ch);
        if (cp == 0xFFFFFFFFu) { out += ch; continue; } // invalid byte: pass through
        uint32_t mapped = caseMapCodePoint(cp, toUpper);
        out += (mapped == cp) ? ch : utf8Encode(mapped);
    }
    return out;
}


// Printing walks values with an explicit stack, not C++ recursion:
// a value nested 100000 deep (a <- [a] in a loop) used to segfault the
// interpreter when printed. Cycle markers ([...] / %{...}) are unchanged.
static std::string valueToString(const Value& root, bool nested) {
    struct Item {
        bool isLit;
        std::string lit;
        Value val;
        static Item Lit(std::string t) { Item i; i.isLit = true; i.lit = std::move(t); return i; }
        static Item Val(const Value& v) { Item i; i.isLit = false; i.val = v; return i; }
    };
    struct Frame {
        std::vector<Item> items;
        size_t next = 0;
        const void* selfPtr = nullptr;
    };
    auto scalarText = [](const Value& v, bool nestedFlag, std::string& out) -> bool {
        switch (v.kind) {
            case Value::Kind::Nil:  out = "nil"; return true;
            case Value::Kind::Num:  out = numToString(v.n); return true;
            case Value::Kind::Bool: out = v.b ? "true" : "false"; return true;
            case Value::Kind::Str:  out = nestedFlag ? quoteString(v.s) : v.s; return true;
            case Value::Kind::Range: {
                // Print the real bounds and step: (0 to 10 by 2) used to
                // print "<range 0 to 10>", hiding the step, and fractional
                // bounds were truncated to whole numbers.
                out = "<range " + numToString(v.rangeStart) +
                      (v.rangeIncl ? " through " : " to ") +
                      numToString(v.rangeEnd);
                double step = v.rangeStep == 0 ? 1.0 : v.rangeStep;
                if (step != 1.0) out += " by " + numToString(step);
                out += ">";
                return true;
            }
            case Value::Kind::Func:
                out = (v.func && !v.func->name.empty() && v.func->name != "<lambda>")
                          ? ("<fn " + v.func->name + ">") : "<fn>";
                return true;
            case Value::Kind::Native: out = "<native fn>"; return true;
            case Value::Kind::Flow: {
                out = "<flow " + v.flow->displayName();
                switch (v.flow->state) {
                    case FlowState::State::Done:   out += " done"; break;
                    case FlowState::State::Closed: out += " closed"; break;
                    case FlowState::State::Failed: out += " failed"; break;
                    default: break;
                }
                out += ">";
                return true;
            }
            case Value::Kind::Tensor: out = tensorToString(*v.tensor); return true;
            case Value::Kind::Big: out = bigToString(*v.big); return true;
            case Value::Kind::Dec: out = decToString(decOf(v)); return true;
            default: return false; // Arr / Map expand into frames
        }
    };
    std::string result;
    std::string rootScalar;
    if (scalarText(root, nested, rootScalar)) return rootScalar;

    std::unordered_set<const void*> seen;
    std::vector<Frame> stack;
    auto pushFrame = [&](const Value& v) {
        // Caller checked: v is Arr/Map and not already on the path.
        Frame f;
        f.selfPtr = (v.kind == Value::Kind::Arr)
                        ? static_cast<const void*>(v.arr.get())
                        : static_cast<const void*>(v.map.get());
        seen.insert(f.selfPtr);
        if (v.kind == Value::Kind::Arr) {
            f.items.push_back(Item::Lit("["));
            for (size_t i = 0; i < v.arr->size(); i++) {
                if (i) f.items.push_back(Item::Lit(", "));
                f.items.push_back(Item::Val((*v.arr)[i]));
            }
            f.items.push_back(Item::Lit("]"));
        } else {
            auto tit = v.map->find("__tag");
            auto eit = v.map->find("__enum");
            auto rit = v.map->find("__record");
            if (tit != v.map->end() && tit->second.kind == Value::Kind::Str &&
                v.map->count("__enum_token")) {
                f.items.push_back(Item::Lit(tit->second.s + "("));
                bool first = true;
                for (size_t i = 0;; i++) {
                    auto ait = v.map->find(std::to_string(i));
                    if (ait == v.map->end()) break;
                    if (!first) f.items.push_back(Item::Lit(", "));
                    first = false;
                    f.items.push_back(Item::Val(ait->second));
                }
                f.items.push_back(Item::Lit(")"));
            } else if (eit != v.map->end() && eit->second.kind == Value::Kind::Str) {
                f.items.push_back(Item::Lit("<enum " + eit->second.s + ">"));
            } else if (rit != v.map->end() && rit->second.kind == Value::Kind::Str &&
                       v.map->count("__record_token")) {
                f.items.push_back(Item::Lit(rit->second.s + "{"));
                bool first = true;
                for (const auto& kv : *v.map) {
                    if (kv.first == "__record" || kv.first == "__record_id" || kv.first == "__record_token") continue;
                    if (kv.second.kind == Value::Kind::Func || kv.second.kind == Value::Kind::Native) continue;
                    if (!first) f.items.push_back(Item::Lit(", "));
                    first = false;
                    f.items.push_back(Item::Lit(kv.first + ": "));
                    f.items.push_back(Item::Val(kv.second));
                }
                f.items.push_back(Item::Lit("}"));
            } else if (isSetMap(v)) {
                f.items.push_back(Item::Lit("#{"));
                bool first = true;
                for (const auto& kv : *v.map) {
                    if (kv.first == "__set") continue;
                    if (!first) f.items.push_back(Item::Lit(", "));
                    first = false;
                    f.items.push_back(Item::Val(kv.second));
                }
                f.items.push_back(Item::Lit("}"));
            } else if (v.map->count("__channel")) {
                f.items.push_back(Item::Lit("<channel>"));
            } else if (v.map->count("__sqlite")) {
                f.items.push_back(Item::Lit("<sqlite db>"));
            } else {
                f.items.push_back(Item::Lit("%{"));
                bool first = true;
                for (const auto& kv : *v.map) {
                    if (kv.first == "__module") continue;
                    if (!first) f.items.push_back(Item::Lit(", "));
                    first = false;
                    f.items.push_back(Item::Lit(quoteString(kv.first) + ": "));
                    f.items.push_back(Item::Val(kv.second));
                }
                f.items.push_back(Item::Lit("}"));
            }
        }
        stack.push_back(std::move(f));
    };

    pushFrame(root);
    while (!stack.empty()) {
        Frame& f = stack.back();
        if (f.next >= f.items.size()) {
            seen.erase(f.selfPtr);
            stack.pop_back();
            continue;
        }
        Item item = f.items[f.next++];
        if (item.isLit) { result += item.lit; continue; }
        std::string text;
        if (scalarText(item.val, true, text)) { result += text; continue; }
        const void* ptr = (item.val.kind == Value::Kind::Arr)
                              ? static_cast<const void*>(item.val.arr.get())
                              : static_cast<const void*>(item.val.map.get());
        if (seen.count(ptr)) {
            result += (item.val.kind == Value::Kind::Arr) ? "[...]" : "%{...}";
            continue;
        }
        pushFrame(item.val); // may reallocate stack; f not used after this
    }
    return result;
}
std::string Value::toString(bool nested) const {
    // Scalar fast path: string "+" calls toString on both sides, and
    // routing every call through the container walker below made
    // s <- s + "x" in a loop 2.5x slower.
    switch (kind) {
        case Kind::Nil:  return "nil";
        case Kind::Num:  return numToString(n);
        case Kind::Big:  return bigToString(*big);
        case Kind::Dec:  return decToString(decOf(*this));
        case Kind::Bool: return b ? "true" : "false";
        case Kind::Str:  return nested ? quoteString(s) : s;
        default:         return valueToString(*this, nested);
    }
}

// Equality walks with an explicit stack and remembers container pairs
// already being compared, so deeply nested values compare correctly
// (the old depth-200 guard silently answered false past 200 levels)
// and two separately built cyclic values with the same shape are equal.
static bool valuesEqual(const Value& a0, const Value& b0) {
    std::vector<std::pair<Value, Value>> work;
    work.emplace_back(a0, b0);
    std::unordered_set<const void*> seenPairs; // hashed pair of container ptrs
    auto pairKey = [](const void* x, const void* y) {
        return reinterpret_cast<const void*>(
            reinterpret_cast<uintptr_t>(x) * 1000003u ^ reinterpret_cast<uintptr_t>(y));
    };
    while (!work.empty()) {
        auto [a, b] = work.back();
        work.pop_back();
        if (a.kind != b.kind) {
            DecVal da, db;
            if ((a.kind == Value::Kind::Dec || b.kind == Value::Kind::Dec) &&
                toDecimal(a, da) && toDecimal(b, db)) {
                if (decCmp(da, db) != 0) return false;
                continue;
            }
            // 5 == 5n: a whole number equals the same bigint exactly.
            if ((a.kind == Value::Kind::Big && b.kind == Value::Kind::Num) ||
                (a.kind == Value::Kind::Num && b.kind == Value::Kind::Big)) {
                const Value& bigV = a.kind == Value::Kind::Big ? a : b;
                const Value& numV = a.kind == Value::Kind::Num ? a : b;
                bool ok = false;
                BigInt nb = bigFromDouble(numV.n, ok);
                if (!ok || bigCmp(*bigV.big, nb) != 0) return false;
                continue;
            }
            return false;
        }
        switch (a.kind) {
            case Value::Kind::Nil:  break;
            case Value::Kind::Num:  if (a.n != b.n) return false; break;
            case Value::Kind::Str:  if (a.s != b.s) return false; break;
            case Value::Kind::Bool: if (a.b != b.b) return false; break;
            case Value::Kind::Arr: {
                if (a.arr == b.arr) break;
                if (a.arr->size() != b.arr->size()) return false;
                if (!seenPairs.insert(pairKey(a.arr.get(), b.arr.get())).second) break;
                for (size_t i = 0; i < a.arr->size(); i++)
                    work.emplace_back((*a.arr)[i], (*b.arr)[i]);
                break;
            }
            case Value::Kind::Map: {
                if (a.map == b.map) break;
                // Methods are fresh Function objects per record instance;
                // structural equality compares data, not method identity
                // (set membership already dedupes twins this way).
                auto dataCount = [](const Value& m) {
                    size_t n = 0;
                    for (const auto& kv : *m.map)
                        if (kv.second.kind != Value::Kind::Func &&
                            kv.second.kind != Value::Kind::Native) n++;
                    return n;
                };
                if (dataCount(a) != dataCount(b)) return false;
                // Sets compare by member identity keys, so #{nan} ==
                // #{nan} agrees with set_has/union (nan != nan as a
                // number, but it is the same set member).
                if (isSetMap(a) && isSetMap(b)) {
                    for (const auto& kv : *a.map)
                        if (!b.map->count(kv.first)) return false;
                    break;
                }
                if (!seenPairs.insert(pairKey(a.map.get(), b.map.get())).second) break;
                for (const auto& kv : *a.map) {
                    if (kv.second.kind == Value::Kind::Func ||
                        kv.second.kind == Value::Kind::Native) continue;
                    auto it = b.map->find(kv.first);
                    if (it == b.map->end()) return false;
                    if (it->second.kind == Value::Kind::Func ||
                        it->second.kind == Value::Kind::Native) return false;
                    work.emplace_back(kv.second, it->second);
                }
                break;
            }
            case Value::Kind::Range:
                if (!(a.rangeStart == b.rangeStart && a.rangeEnd == b.rangeEnd &&
                      a.rangeIncl == b.rangeIncl && a.rangeStep == b.rangeStep))
                    return false;
                break;
            case Value::Kind::Func:   if (a.func != b.func) return false; break;
            case Value::Kind::Flow:   if (a.flow != b.flow) return false; break;
            case Value::Kind::Native: if (a.native != b.native) return false; break;
            case Value::Kind::Big:
                if (bigCmp(*a.big, *b.big) != 0) return false;
                break;
            case Value::Kind::Dec:
                if (decCmp(decOf(a), decOf(b)) != 0) return false;
                break;
            case Value::Kind::Tensor:
                if (a.tensor->shape != b.tensor->shape) return false;
                if (a.tensor->data.size() != b.tensor->data.size()) return false;
                for (size_t i = 0; i < a.tensor->data.size(); i++)
                    if (a.tensor->data[i] != b.tensor->data[i]) return false;
                break;
        }
    }
    return true;
}

static bool truthy(const Value& v) {
    switch (v.kind) {
        case Value::Kind::Nil:  return false;
        case Value::Kind::Bool: return v.b;
        case Value::Kind::Num:  return v.n != 0.0;
        case Value::Kind::Str:  return !v.s.empty();
        case Value::Kind::Arr:  return !v.arr->empty();
        case Value::Kind::Map:
            // A set's map always holds its __set marker, so an empty
            // set looked non-empty (truthy) while [], %{}, "" and 0
            // are falsy. Count members, not internal keys.
            if (isSetMap(v)) return v.map->size() > 1;
            return !v.map->empty();
        case Value::Kind::Tensor: return !v.tensor->data.empty();
        case Value::Kind::Big: return v.big->sign != 0;
        case Value::Kind::Dec: return v.big->sign != 0;
        default: return true;
    }
}

static std::string typeName(const Value& v) {
    switch (v.kind) {
        case Value::Kind::Nil:  return "nil";
        case Value::Kind::Num:  return "num";
        case Value::Kind::Str:  return "str";
        case Value::Kind::Bool: return "bool";
        case Value::Kind::Arr:  return "arr";
        case Value::Kind::Map:
            if (isSetMap(v)) return "set";
            if (v.map->count("__record")) {
                auto it = v.map->find("__record");
                if (it != v.map->end() && it->second.kind == Value::Kind::Str)
                    return it->second.s;
            }
            if (v.map->count("__tag")) {
                auto it = v.map->find("__tag");
                if (it != v.map->end() && it->second.kind == Value::Kind::Str)
                    return it->second.s;
            }
            return "map";
        case Value::Kind::Range: return "range";
        case Value::Kind::Func: return "fn";
        case Value::Kind::Native: return "fn";
        case Value::Kind::Tensor: return "tensor";
        case Value::Kind::Flow: return "flow";
        case Value::Kind::Big: return "bigint";
        case Value::Kind::Dec: return "decimal";
    }
    return "?";
}

// Identity key for set membership / unique(): type-tagged so values that
// print the same but are different types stay different members
// (1 vs "1", nil vs "nil", true vs "true"). Nested strings are quoted.
static std::string setKey(const Value& v, int depth = 0) {
    // Exact encoding: numbers by their bit pattern, not by their
    // 15-significant-digit printed form — 1.000000000000010 and
    // 1.000000000000011 print alike but are different numbers, and a
    // set must agree with == about whether they are the same member.
    if (depth > 100) return typeName(v) + "\x1f" + v.toString(true);
    switch (v.kind) {
        case Value::Kind::Nil: return "nil";
        case Value::Kind::Bool: return v.b ? "bool\x1f" "1" : "bool\x1f" "0";
        case Value::Kind::Num: {
            if (v.n == 0) return "num\x1f" "0"; // -0 == 0
            if (std::isnan(v.n)) return "num\x1fnan";
            uint64_t bits;
            std::memcpy(&bits, &v.n, sizeof(bits));
            // Order-preserving transform, so set iteration/printing
            // stays in numeric order like it did with printed keys.
            bits = (bits & 0x8000000000000000ULL) ? ~bits
                                                  : bits | 0x8000000000000000ULL;
            char buf[32];
            std::snprintf(buf, sizeof(buf), "num\x1f%016llx",
                          static_cast<unsigned long long>(bits));
            return buf;
        }
        case Value::Kind::Str: {
            // Alphabetical order (like the old printed keys), with the
            // separator bytes escaped so nested encodings stay exact.
            std::string out = "str\x1f";
            for (char c : v.s) {
                out += c;
                if (c == '\x1e' || c == '\x1f') out += c;
            }
            return out + "\x1e";
        }
        case Value::Kind::Big: {
            // 1n == 1, so they must be the same set member: a bigint
            // a double holds exactly uses the number key.
            double d = bigToDouble(*v.big);
            bool ok = false;
            if (std::isfinite(d) && bigCmp(*v.big, bigFromDouble(d, ok)) == 0 && ok) {
                Value asNum = Value::Num(d);
                return setKey(asNum, depth);
            }
            return "bigint\x1f" + bigToString(*v.big);
        }
        case Value::Kind::Dec: {
            // 2.5d == 2.5 and 0.1d == 0.1 (plain numbers convert by
            // their printed form), so a decimal that a plain number
            // equals exactly must use that number's key — otherwise
            // #{2.5, 2.5d} held two members that print and compare
            // the same, and 2.5 in #{2.5d} was false.
            {
                double dv = std::strtod(decToString(decOf(v)).c_str(), nullptr);
                DecVal asDec;
                if (std::isfinite(dv) && toDecimal(Value::Num(dv), asDec) &&
                    decCmp(asDec, decOf(v)) == 0)
                    return setKey(Value::Num(dv), depth);
            }
            DecVal d = decOf(v);
            if (d.coeff.sign == 0) return setKey(Value::Num(0), depth);
            while (d.scale > 0 && d.coeff.sign != 0) {
                BigInt q, r; BigInt ten; ten.sign = 1; ten.mag = {10};
                BigInt m = d.coeff; int sg = m.sign; m.sign = 1;
                bigDivModMag(m, ten, q, r);
                if (r.sign != 0) break;
                q.sign = q.mag.empty() ? 0 : sg;
                d.coeff = q; d.scale--;
            }
            if (d.scale == 0) return setKey(Value::Big(d.coeff), depth);
            return "decimal\x1f" + decToString(d);
        }
        case Value::Kind::Arr: {
            std::string out = "arr\x1f[";
            for (const auto& e : *v.arr) { out += setKey(e, depth + 1); out += "\x1e"; }
            return out + "]";
        }
        case Value::Kind::Map: {
            std::string out = typeName(v) + "\x1f{";
            for (const auto& kv : *v.map) {
                out += kv.first;
                out += "\x1f";
                out += setKey(kv.second, depth + 1);
                out += "\x1e";
            }
            return out + "}";
        }
        case Value::Kind::Range:
            return "range\x1f" + setKey(Value::Num(v.rangeStart), depth + 1) +
                   setKey(Value::Num(v.rangeEnd), depth + 1) +
                   setKey(Value::Num(v.rangeStep), depth + 1) +
                   (v.rangeIncl ? "i" : "x");
        case Value::Kind::Func:
        case Value::Kind::Native:
            return typeName(v) + "\x1f" + v.toString(true);
        case Value::Kind::Flow: {
            char buf[40];
            std::snprintf(buf, sizeof(buf), "flow\x1f%p",
                          static_cast<const void*>(v.flow.get()));
            return buf;
        }
        case Value::Kind::Tensor: {
            std::string out = "tensor\x1f" + tensorShapeText(v.tensor->shape) + "\x1f";
            for (double d : v.tensor->data) {
                if (d == 0) { out += "0\x1e"; continue; }
                uint64_t bits; std::memcpy(&bits, &d, sizeof(bits));
                char buf[24];
                std::snprintf(buf, sizeof(buf), "%016llx\x1e",
                              static_cast<unsigned long long>(bits));
                out += buf;
            }
            return out;
        }
    }
    return typeName(v);
}

// A set holds a snapshot of each member, taken when the member goes
// in, and hands out a fresh copy when a member comes out (repeat,
// comprehension, keys/values, spread). Membership is by contents, so
// the stored value must never change behind its key: before this,
// xs <- [1, 2]; s := #{xs}; push(xs, 3); printed #{[1, 2, 3]} while
// [1, 2, 3] in s was false and [1, 2] in s was true. Defined after
// makeTensor below; iterative and cycle-aware like printing/==.
static Value snapshotValue(const Value& v);

// How many values a range yields. Iteration is count-based
// (start + k*step) everywhere, so spread / repeat / len always agree
// and a step smaller than the float spacing at huge magnitudes
// (1e18 through 1e18) terminates instead of looping forever.
static double rangeCount(double s, double e, double st, bool incl) {
    if (st == 0) st = 1.0;
    double span = st > 0 ? (e - s) / st : (s - e) / (-st);
    if (!(span > 0)) return (incl && s == e) ? 1 : 0;
    // Relative epsilon: an absolute 1e-12 vanishes below the float
    // spacing at large magnitudes (repeat 100000 times ran 100001).
    if (incl) return std::floor(span + 1e-9) + 1;
    return std::ceil(span - 1e-9);
}

static bool matchesSimpleType(const Value& v, const std::string& type,
                              const EnvPtr& env, Interpreter& I) {
    if (type.empty() || type == "any") return true;
    bool ok = false;
    if      (type == "num")  ok = v.kind == Value::Kind::Num;
    else if (type == "str")  ok = v.kind == Value::Kind::Str;
    else if (type == "bool") ok = v.kind == Value::Kind::Bool;
    else if (type == "arr" || type == "array")  ok = v.kind == Value::Kind::Arr;
    else if (type == "map")  ok = v.kind == Value::Kind::Map && !isSetMap(v);
    else if (type == "set")  ok = v.kind == Value::Kind::Map && isSetMap(v);
    else if (type == "range") ok = v.kind == Value::Kind::Range;
    else if (type == "fn" || type == "function")   ok = v.kind == Value::Kind::Func || v.kind == Value::Kind::Native;
    else if (type == "nil")  ok = v.kind == Value::Kind::Nil;
    else if (type == "bigint") ok = v.kind == Value::Kind::Big;
    else if (type == "decimal") ok = v.kind == Value::Kind::Dec;
    else if (type == "tensor") ok = v.kind == Value::Kind::Tensor;
    else if (type == "flow") ok = v.kind == Value::Kind::Flow;
    else {
        // Record / trait / enum annotations accept exactly what `is`
        // accepts: scoped declaration identity, trait impls, payload
        // and unit variants.
        ok = (typeName(v) == type);
        if (!ok && env) {
            if (auto td = env->findTrait(type)) {
                if (v.kind == Value::Kind::Map) {
                    auto tok = v.map->find("__record_token");
                    auto implIt = I.traitImpls.find(td->id);
                    ok = tok != v.map->end() && tok->second.kind == Value::Kind::Str &&
                         I.recordByToken.count(tok->second.s) &&
                         implIt != I.traitImpls.end() && implIt->second.count(tok->second.s);
                    if (ok) for (const auto& sig : td->methods) {
                        auto mit = v.map->find(sig.name);
                        if (mit == v.map->end() ||
                            (mit->second.kind != Value::Kind::Func &&
                             mit->second.kind != Value::Kind::Native)) { ok = false; break; }
                    }
                }
            } else if (auto rt = env->findRecord(type)) {
                if (v.kind == Value::Kind::Map) {
                    auto tok = v.map->find("__record_token");
                    ok = tok != v.map->end() && tok->second.kind == Value::Kind::Str &&
                         tok->second.s == rt->token;
                }
            } else {
                std::string base = type.substr(0, type.find('.'));
                if (v.kind == Value::Kind::Map) {
                    auto tit = v.map->find("__tag");
                    if (tit != v.map->end() && tit->second.kind == Value::Kind::Str) {
                        const std::string& tag = tit->second.s;
                        ok = tag == type ||
                             (tag.size() > type.size() && tag.compare(0, type.size(), type) == 0 &&
                              tag[type.size()] == '.');
                        auto ed = env->findEnum(base);
                        if (ok && ed) {
                            auto tok = v.map->find("__enum_token");
                            ok = tok != v.map->end() && tok->second.kind == Value::Kind::Str &&
                                 tok->second.s == ed->token;
                        }
                    }
                } else if (v.kind == Value::Kind::Str) {
                    Value* enumVal = env->lookup(base);
                    if (enumVal && enumVal->kind == Value::Kind::Map &&
                        enumVal->map->count("__enum")) {
                        if (v.s == type && type.find('.') != std::string::npos)
                            ok = enumVal->map->count(type.substr(base.size() + 1)) > 0;
                        else if (v.s.size() > type.size() &&
                                 v.s.compare(0, type.size(), type) == 0 && v.s[type.size()] == '.')
                            ok = enumVal->map->count(v.s.substr(type.size() + 1)) > 0;
                    }
                }
            }
        }
    }

    return ok;
}

// Richer annotations: arr<num>, map<str, num>, set<str>, num? (num or
// nil), num | str (either), and any nesting of those —
// map<str, arr<num?>>, arr<num | str>, arr<arr<num>>. The parser stores
// every annotation as one canonical string (see Parser::parseTypeName);
// this is the matching half. Annotations are checked at binding, call,
// return, and record construction/assignment — the same moments plain
// annotations always were — and the check is deep: every element, map
// value, and set member must fit, or the error names the exact spot.
struct TypeNode {
    enum class Kind { Name, Optional, Union, Generic } kind = Kind::Name;
    std::string name;                 // Name / Generic base ("arr", "Point")
    std::vector<TypeNode> args;       // Optional: 1, Union: 2+, Generic: 1-2
    std::string text;                 // canonical spelling, for errors
};

struct TypeTextParser {
    std::string s;
    size_t pos = 0;
    int line = 1;
    int depth = 0;
    [[noreturn]] void bad(const std::string& why) {
        throw RuntimeError(line, "bad type annotation '" + s + "': " + why +
            " — examples: arr<num>, map<str, num>, num?, num | str");
    }
    void skip() { while (pos < s.size() && s[pos] == ' ') pos++; }
    bool eat(char c) { skip(); if (pos < s.size() && s[pos] == c) { pos++; return true; } return false; }
    std::string ident() {
        skip();
        size_t begin = pos;
        while (pos < s.size() && (std::isalnum((unsigned char)s[pos]) || s[pos] == '_')) pos++;
        if (pos == begin) bad("expected a type name");
        return s.substr(begin, pos - begin);
    }
    TypeNode parseUnion() {
        TypeNode first = parsePostfix();
        skip();
        if (pos >= s.size() || s[pos] != '|') return first;
        TypeNode u;
        u.kind = TypeNode::Kind::Union;
        u.args.push_back(std::move(first));
        while (eat('|')) u.args.push_back(parsePostfix());
        for (size_t i = 0; i < u.args.size(); i++) {
            if (i) u.text += " | ";
            u.text += u.args[i].text;
        }
        return u;
    }
    TypeNode parsePostfix() {
        TypeNode n = parsePrimary();
        if (eat('?')) {
            TypeNode o;
            o.kind = TypeNode::Kind::Optional;
            o.text = n.text + "?";
            o.args.push_back(std::move(n));
            return o;
        }
        return n;
    }
    TypeNode parsePrimary() {
        if (++depth > 64) bad("nested too deeply");
        TypeNode n;
        n.name = ident();
        n.text = n.name;
        if (eat('.')) { // qualified enum variant: Shape.Circle
            std::string member = ident();
            n.name += "." + member;
            n.text = n.name;
        }
        if (eat('<')) {
            if (n.name != "arr" && n.name != "array" && n.name != "map" && n.name != "set")
                bad("only arr, map and set take <...> after the name, not '" + n.name + "'");
            n.kind = TypeNode::Kind::Generic;
            n.args.push_back(parseUnion());
            while (eat(',')) n.args.push_back(parseUnion());
            if (!eat('>')) bad("expected '>' to close the <...> part");
            size_t want = n.name == "map" ? 2 : 1;
            if (n.args.size() != want)
                bad(n.name == "map"
                    ? "map takes two types, key and value — write map<str, num>"
                    : "'" + n.name + "' takes one type inside <...> — write " + n.name + "<num>");
            if (n.name == "map" &&
                !(n.args[0].kind == TypeNode::Kind::Name &&
                  (n.args[0].name == "str" || n.args[0].name == "any")))
                bad("map keys are always str in Vela — write map<str, " + n.args[1].text + ">");
            n.text = n.name + "<";
            for (size_t i = 0; i < n.args.size(); i++) {
                if (i) n.text += ", ";
                n.text += n.args[i].text;
            }
            n.text += ">";
        }
        depth--;
        return n;
    }
    TypeNode parse() {
        TypeNode n = parseUnion();
        skip();
        if (pos != s.size()) bad("unexpected '" + s.substr(pos) + "' after the type");
        return n;
    }
};

// On a mismatch, `detail` says where: "element 1: expected num, got
// str", "key \"age\": expected num, got str", or a plain expected/got.
static bool matchesTypeNode(const Value& v, const TypeNode& n,
                            const EnvPtr& env, Interpreter& I,
                            std::string& detail) {
    switch (n.kind) {
        case TypeNode::Kind::Name:
            if (matchesSimpleType(v, n.name, env, I)) return true;
            detail = "expected " + n.text + ", got " + typeName(v);
            return false;
        case TypeNode::Kind::Optional: {
            if (v.kind == Value::Kind::Nil) return true;
            if (matchesTypeNode(v, n.args[0], env, I, detail)) return true;
            // Keep the deep spot for arr<num>?; for num? the plain
            // expected/got already says everything.
            if (n.args[0].kind == TypeNode::Kind::Name)
                detail = "expected " + n.text + ", got " + typeName(v);
            return false;
        }
        case TypeNode::Kind::Union: {
            for (const auto& a : n.args) {
                std::string inner;
                if (matchesTypeNode(v, a, env, I, inner)) return true;
            }
            detail = "expected " + n.text + ", got " + typeName(v);
            return false;
        }
        case TypeNode::Kind::Generic: {
            auto locate = [&](const std::string& where, const std::string& inner) {
                detail = where + (inner.rfind("expected ", 0) == 0 ? ": " : ", ") + inner;
            };
            if (n.name == "arr" || n.name == "array") {
                if (v.kind != Value::Kind::Arr) {
                    detail = "expected " + n.text + ", got " + typeName(v);
                    return false;
                }
                for (size_t i = 0; i < v.arr->size(); i++) {
                    std::string inner;
                    if (!matchesTypeNode((*v.arr)[i], n.args[0], env, I, inner)) {
                        locate("element " + std::to_string(i), inner);
                        return false;
                    }
                }
                return true;
            }
            if (n.name == "set") {
                if (!isSetMap(v)) {
                    detail = "expected " + n.text + ", got " + typeName(v);
                    return false;
                }
                for (const auto& kv : *v.map) {
                    if (kv.first == "__set") continue;
                    std::string inner;
                    if (!matchesTypeNode(kv.second, n.args[0], env, I, inner)) {
                        locate("member " + kv.second.toString(true), inner);
                        return false;
                    }
                }
                return true;
            }
            // map<str, V>: a plain map only — a record, enum payload,
            // set, or module namespace is not a map of values, however
            // its insides are stored.
            bool plainMap = v.kind == Value::Kind::Map && !isSetMap(v) &&
                !v.map->count("__record") && !v.map->count("__tag") &&
                !v.map->count("__enum") && !v.map->count("__module");
            if (!plainMap) {
                detail = "expected " + n.text + ", got " + typeName(v);
                return false;
            }
            for (const auto& kv : *v.map) {
                std::string inner;
                if (!matchesTypeNode(kv.second, n.args[1], env, I, inner)) {
                    locate("key " + quoteString(kv.first), inner);
                    return false;
                }
            }
            return true;
        }
    }
    return false;
}

static void checkType(const Value& v, const std::string& type, int line,
                      const EnvPtr& env, Interpreter& I, bool isReturn = false) {
    if (type.empty() || type == "any") return;
    bool rich = type.find_first_of("<>?|") != std::string::npos;
    if (!rich) {
        if (matchesSimpleType(v, type, env, I)) return;
        throw RuntimeError(line, std::string(isReturn ? "return" : "binding") +
                                    " type mismatch: expected " + type +
                                    ", got " + typeName(v));
    }
    TypeTextParser parser{type, 0, line, 0};
    TypeNode node = parser.parse();
    std::string detail;
    if (matchesTypeNode(v, node, env, I, detail)) return;
    std::string msg = std::string(isReturn ? "return" : "binding") +
                      " type mismatch: expected " + node.text +
                      ", got " + typeName(v);
    if (!detail.empty() && detail != "expected " + node.text + ", got " + typeName(v))
        msg += " (" + detail + ")";
    throw RuntimeError(line, msg);
}

// Truncating whole value (slice bounds/steps truncate fractions for
// nums today; exact kinds follow the same rule, checked exactly).
static bool numericTruncClamped(const Value& v, long long& out) {
    if (v.kind == Value::Kind::Dec) {
        DecVal d = decOf(v);
        if (d.scale == 0) return numericWholeClamped(v, out);
        BigInt q, r;
        BigInt mag = d.coeff; int sg = mag.sign; mag.sign = mag.sign ? 1 : 0;
        bigDivModMag(mag, bigPow10(d.scale), q, r);
        q.sign = q.mag.empty() ? 0 : sg;
        return numericWholeClamped(Value::Big(q), out);
    }
    if (v.kind == Value::Kind::Num) {
        if (!std::isfinite(v.n)) return false;
        const long long LIM = 4000000000000000000LL;
        out = v.n > (double)LIM ? LIM : v.n < -(double)LIM ? -LIM
                                                           : (long long)v.n;
        return true;
    }
    return numericWholeClamped(v, out);
}

// Index from any numeric kind: xs[1n] and xs[1.0d] mean xs[1]; a
// fractional decimal/bigint index errors exactly like a fractional num.
static long long indexValue(const Value& idx, int line, const std::string& what) {
    if (!isNumeric(idx))
        throw RuntimeError(line, what + " index must be a number");
    long long i = 0;
    if (!numericWholeClamped(idx, i)) {
        if (idx.kind == Value::Kind::Num && !std::isfinite(idx.n))
            throw RuntimeError(line, "index must be a finite number");
        throw RuntimeError(line, "index must be a whole number");
    }
    return i;
}

// Bitwise operands must be whole numbers in 64-bit range. Casting a
// fraction (5.5 & 3) or a huge/infinite double straight to long long
// silently truncated or was undefined behaviour.
static long long toBitwiseInt(double d, int line, const std::string& op) {
    if (!std::isfinite(d) || d != std::floor(d))
        throw TypeMismatchError(line, "operator '" + op + "' needs whole numbers (got " +
                                     numToString(d) + ") — round it first with floor(...), ceil(...) or round(...)");
    if (d < -9223372036854775808.0 || d >= 9223372036854775808.0)
        throw TypeMismatchError(line, "operator '" + op + "' operand is too large for 64-bit bitwise math");
    return static_cast<long long>(d);
}

// ---------------------------------------------------------------------------
// Tensors + AI math (native core)
//
// Why native? Training a neural net is millions of multiply-adds.
// In interpreted Vela loops that is far too slow to be real; in one
// contiguous block of doubles with C++ loops it is fast on CPU, and
// the same flat block can be handed to a GPU. So the tensor value,
// broadcasting arithmetic, matmul, reductions and activations live
// here, while autograd / layers / optimizers / data live in readable
// Vela in std/ai.vel — the part a learner should be able to read.
//
// Devices are honest: "cpu" always works. "gpu" only works when a
// real OpenCL GPU device answered at runtime (loaded with dlopen,
// no headers and no link dependency, so the one-file build is
// unchanged). Asking for gpu without one is a clean error that says
// what happened and how to fix it — never a silent CPU fake.
// ---------------------------------------------------------------------------

static std::string tensorShapeText(const std::vector<long long>& shape) {
    std::string out = "[";
    for (size_t i = 0; i < shape.size(); i++) {
        if (i) out += ", ";
        out += std::to_string(shape[i]);
    }
    return out + "]";
}

static long long tensorNumel(const std::vector<long long>& shape) {
    long long n = 1;
    for (long long d : shape) n *= d;
    return shape.empty() ? 1 : n;
}

static std::vector<long long> tensorStrides(const std::vector<long long>& shape) {
    std::vector<long long> st(shape.size(), 1);
    for (long long i = static_cast<long long>(shape.size()) - 2; i >= 0; i--)
        st[static_cast<size_t>(i)] = st[static_cast<size_t>(i) + 1] * shape[static_cast<size_t>(i) + 1];
    return st;
}

static Value makeTensor(std::vector<long long> shape, std::vector<double> data,
                        const std::string& device = "cpu") {
    auto t = std::make_shared<TensorData>();
    t->shape = std::move(shape);
    t->data = std::move(data);
    t->device = device;
    return Value::Tensor(t);
}

static Value snapshotValue(const Value& root) {
    if (root.kind != Value::Kind::Arr && root.kind != Value::Kind::Map &&
        root.kind != Value::Kind::Tensor)
        return root; // scalars, strings, ranges, functions: already values
    // First pass: an empty copy of every container, memoised by
    // identity so shared parts stay shared and cycles stay cycles.
    // Second pass: fill the copies. No recursion, so a value nested
    // 100000 deep snapshots without touching the C++ stack.
    std::unordered_map<const void*, Value> memo;
    std::vector<Value> work;
    auto emptyCopy = [&](const Value& v) -> Value {
        const void* id = v.kind == Value::Kind::Arr ? (const void*)v.arr.get()
                       : v.kind == Value::Kind::Map ? (const void*)v.map.get()
                                                    : (const void*)v.tensor.get();
        auto it = memo.find(id);
        if (it != memo.end()) return it->second;
        Value copy;
        if (v.kind == Value::Kind::Arr)
            copy = Value::Arr(gcMake<std::vector<Value>>(GcKind::Arr));
        else if (v.kind == Value::Kind::Map)
            copy = Value::Map(gcMake<std::map<std::string, Value>>(GcKind::Map));
        else
            copy = makeTensor(v.tensor->shape, v.tensor->data, v.tensor->device);
        memo.emplace(id, copy);
        work.push_back(v);
        return copy;
    };
    Value out = emptyCopy(root);
    while (!work.empty()) {
        Value v = work.back();
        work.pop_back();
        if (v.kind == Value::Kind::Tensor) continue; // data copied above
        Value copy = emptyCopy(v);
        auto child = [&](const Value& c) -> Value {
            if (c.kind == Value::Kind::Arr || c.kind == Value::Kind::Map ||
                c.kind == Value::Kind::Tensor)
                return emptyCopy(c);
            return c;
        };
        if (v.kind == Value::Kind::Arr) {
            copy.arr->reserve(v.arr->size());
            for (const auto& c : *v.arr) copy.arr->push_back(child(c));
        } else {
            for (const auto& kv : *v.map) (*copy.map)[kv.first] = child(kv.second);
        }
    }
    return out;
}

static std::string tensorToString(const TensorData& t) {
    long long total = tensorNumel(t.shape);
    if (total > 64 || t.shape.size() > 3) {
        return "tensor(shape=" + tensorShapeText(t.shape) +
               ", device=\"" + t.device + "\")";
    }
    std::function<std::string(size_t, long long)> render =
        [&](size_t dim, long long offset) -> std::string {
        if (dim == t.shape.size()) return numToString(t.data[static_cast<size_t>(offset)]);
        long long stride = 1;
        for (size_t i = dim + 1; i < t.shape.size(); i++) stride *= t.shape[i];
        std::string out = "[";
        for (long long i = 0; i < t.shape[dim]; i++) {
            if (i) out += ", ";
            out += render(dim + 1, offset + i * stride);
        }
        return out + "]";
    };
    std::string body = t.shape.empty() ? numToString(t.data.empty() ? 0 : t.data[0])
                                       : render(0, 0);
    if (t.device != "cpu") return "tensor(" + body + ", device=\"" + t.device + "\")";
    return "tensor(" + body + ")";
}

// --- OpenCL GPU backend (dlopen, zero build dependencies) -----------------
namespace vela_gpu {

struct Info {
    bool available = false;
    std::string backend = "cpu";
    std::string name;
    std::string vendor;
    bool fp64 = false;
    long long maxWorkGroup = 0;
    std::string reason;
};

#if defined(VELA_NO_GPU) || defined(_WIN32)
// Windows-native Vela does not build yet (POSIX only, ROADMAP item 11),
// so there is no LoadLibrary path to test; say so plainly.
inline Info& info() {
    static Info i;
    i.reason = "this Vela was built without the GPU backend (VELA_NO_GPU) or for a platform without one yet";
    return i;
}
inline bool tryInit() { return false; }
inline bool binary(const std::string&, const TensorData&, const TensorData&,
                   const std::vector<long long>&, std::vector<double>&) { return false; }
inline bool unary(int, const TensorData&, std::vector<double>&) { return false; }
inline bool matmul(const TensorData&, const TensorData&, long long, long long, long long,
                   std::vector<double>&) { return false; }
inline bool transpose2d(const TensorData&, std::vector<double>&) { return false; }
inline bool reduceSum(const TensorData&, long long, const std::vector<long long>&,
                      std::vector<double>&) { return false; }

#else
using cl_int = int32_t;
using cl_uint = uint32_t;
using cl_ulong = uint64_t;
using cl_bool = uint32_t;
using Handle = void*;
struct Int4 { int32_t x, y, z, w; };

struct Api {
    void* lib = nullptr;
    cl_int (*getPlatformIDs)(cl_uint, Handle*, cl_uint*) = nullptr;
    cl_int (*getDeviceIDs)(Handle, cl_ulong, cl_uint, Handle*, cl_uint*) = nullptr;
    cl_int (*getDeviceInfo)(Handle, cl_uint, size_t, void*, size_t*) = nullptr;
    Handle (*createContext)(const void*, cl_uint, const Handle*, void*, void*, cl_int*) = nullptr;
    Handle (*createQueue)(Handle, Handle, cl_ulong, cl_int*) = nullptr;
    Handle (*createProgram)(Handle, cl_uint, const char**, const size_t*, cl_int*) = nullptr;
    cl_int (*buildProgram)(Handle, cl_uint, const Handle*, const char*, void*, void*) = nullptr;
    cl_int (*getProgramBuildInfo)(Handle, Handle, cl_uint, size_t, void*, size_t*) = nullptr;
    Handle (*createKernel)(Handle, const char*, cl_int*) = nullptr;
    cl_int (*setKernelArg)(Handle, cl_uint, size_t, const void*) = nullptr;
    Handle (*createBuffer)(Handle, cl_ulong, size_t, void*, cl_int*) = nullptr;
    cl_int (*enqueueWrite)(Handle, Handle, cl_bool, size_t, size_t, const void*, cl_uint, const Handle*, Handle*) = nullptr;
    cl_int (*enqueueRead)(Handle, Handle, cl_bool, size_t, size_t, void*, cl_uint, const Handle*, Handle*) = nullptr;
    cl_int (*enqueueNDRange)(Handle, Handle, cl_uint, const size_t*, const size_t*, const size_t*, cl_uint, const Handle*, Handle*) = nullptr;
    cl_int (*finish)(Handle) = nullptr;
    cl_int (*releaseMem)(Handle) = nullptr;
    cl_int (*releaseKernel)(Handle) = nullptr;
};

struct Runtime {
    Api api;
    Info info;
    bool tried = false;
    Handle device = nullptr, context = nullptr, queue = nullptr, program = nullptr;
};

inline Runtime& rt() { static Runtime r; return r; }
inline Info& info() { return rt().info; }

inline const char* kernelSource(bool fp64) {
    static const std::string src64 =
        "#pragma OPENCL EXTENSION cl_khr_fp64 : enable\n"
        "typedef double real;\n";
    static const std::string src32 = "typedef float real;\n";
    static const char* body = R"CL(
__kernel void vela_binary(__global const real* a, __global const real* b,
                          __global real* out, int4 oshape, int4 astride,
                          int4 bstride, int op, int n) {
    int gid = get_global_id(0);
    if (gid >= n) return;
    int tmp = gid;
    int ia = 0, ib = 0;
    int os[4] = {oshape.x, oshape.y, oshape.z, oshape.w};
    int as[4] = {astride.x, astride.y, astride.z, astride.w};
    int bs[4] = {bstride.x, bstride.y, bstride.z, bstride.w};
    int coord[4];
    for (int d = 3; d >= 0; d--) { coord[d] = tmp % os[d]; tmp /= os[d]; }
    for (int d = 0; d < 4; d++) { ia += coord[d] * as[d]; ib += coord[d] * bs[d]; }
    real x = a[ia], y = b[ib], r = 0;
    if (op == 0) r = x + y;
    else if (op == 1) r = x - y;
    else if (op == 2) r = x * y;
    else if (op == 3) r = x / y;
    else if (op == 4) r = fmod(x, y);
    else r = pow(x, y);
    out[gid] = r;
}
__kernel void vela_unary(__global const real* a, __global real* out,
                         int op, int n) {
    int gid = get_global_id(0);
    if (gid >= n) return;
    real x = a[gid], r = 0;
    if (op == 0) r = -x;
    else if (op == 1) r = x > 0 ? x : 0;
    else if (op == 2) r = 1 / (1 + exp(-x));
    else if (op == 3) r = tanh(x);
    else if (op == 4) r = exp(x);
    else if (op == 5) r = log(x);
    else if (op == 6) r = sqrt(x);
    else if (op == 7) r = fabs(x);
    else if (op == 8) r = floor(x);
    else if (op == 9) r = ceil(x);
    else if (op == 10) r = round(x);
    else r = (real)((x > 0) - (x < 0));
    out[gid] = r;
}
__kernel void vela_matmul(__global const real* a, __global const real* b,
                          __global real* out, int M, int N, int K) {
    int gid = get_global_id(0);
    if (gid >= M * N) return;
    int row = gid / N, col = gid % N;
    real acc = 0;
    for (int k = 0; k < K; k++) acc += a[row * K + k] * b[k * N + col];
    out[gid] = acc;
}
__kernel void vela_transpose(__global const real* a, __global real* out,
                             int rows, int cols) {
    int gid = get_global_id(0);
    if (gid >= rows * cols) return;
    int r = gid / cols, c = gid % cols;
    out[c * rows + r] = a[gid];
}
__kernel void vela_reduce_sum(__global const real* a, __global real* out,
                              int4 oshape, int4 istride, int axis,
                              int axisDim, int n) {
    int gid = get_global_id(0);
    if (gid >= n) return;
    int tmp = gid;
    int os[4] = {oshape.x, oshape.y, oshape.z, oshape.w};
    int is[4] = {istride.x, istride.y, istride.z, istride.w};
    int coord[4];
    for (int d = 3; d >= 0; d--) { coord[d] = tmp % os[d]; tmp /= os[d]; }
    int base = 0;
    for (int d = 0; d < 4; d++) if (d != axis) base += coord[d] * is[d];
    real acc = 0;
    for (int i = 0; i < axisDim; i++) acc += a[base + i * is[axis]];
    out[gid] = acc;
}
)CL";
    static std::string full64, full32;
    if (full64.empty()) { full64 = src64 + body; full32 = src32 + body; }
    return fp64 ? full64.c_str() : full32.c_str();
}

inline bool loadApi(std::string& reason) {
    Runtime& r = rt();
    const char* names[] = {"libOpenCL.so.1", "libOpenCL.so",
                           "/System/Library/Frameworks/OpenCL.framework/OpenCL"};
    for (const char* n : names) {
        r.api.lib = dlopen(n, RTLD_NOW);
        if (r.api.lib) break;
    }
    if (!r.api.lib) {
        reason = "the OpenCL library (libOpenCL) was not found on this machine";
        return false;
    }
    auto sym = [&](const char* name) -> void* { return dlsym(r.api.lib, name); };
    r.api.getPlatformIDs = reinterpret_cast<decltype(r.api.getPlatformIDs)>(sym("clGetPlatformIDs"));
    r.api.getDeviceIDs = reinterpret_cast<decltype(r.api.getDeviceIDs)>(sym("clGetDeviceIDs"));
    r.api.getDeviceInfo = reinterpret_cast<decltype(r.api.getDeviceInfo)>(sym("clGetDeviceInfo"));
    r.api.createContext = reinterpret_cast<decltype(r.api.createContext)>(sym("clCreateContext"));
    r.api.createQueue = reinterpret_cast<decltype(r.api.createQueue)>(sym("clCreateCommandQueue"));
    r.api.createProgram = reinterpret_cast<decltype(r.api.createProgram)>(sym("clCreateProgramWithSource"));
    r.api.buildProgram = reinterpret_cast<decltype(r.api.buildProgram)>(sym("clBuildProgram"));
    r.api.getProgramBuildInfo = reinterpret_cast<decltype(r.api.getProgramBuildInfo)>(sym("clGetProgramBuildInfo"));
    r.api.createKernel = reinterpret_cast<decltype(r.api.createKernel)>(sym("clCreateKernel"));
    r.api.setKernelArg = reinterpret_cast<decltype(r.api.setKernelArg)>(sym("clSetKernelArg"));
    r.api.createBuffer = reinterpret_cast<decltype(r.api.createBuffer)>(sym("clCreateBuffer"));
    r.api.enqueueWrite = reinterpret_cast<decltype(r.api.enqueueWrite)>(sym("clEnqueueWriteBuffer"));
    r.api.enqueueRead = reinterpret_cast<decltype(r.api.enqueueRead)>(sym("clEnqueueReadBuffer"));
    r.api.enqueueNDRange = reinterpret_cast<decltype(r.api.enqueueNDRange)>(sym("clEnqueueNDRangeKernel"));
    r.api.finish = reinterpret_cast<decltype(r.api.finish)>(sym("clFinish"));
    r.api.releaseMem = reinterpret_cast<decltype(r.api.releaseMem)>(sym("clReleaseMemObject"));
    r.api.releaseKernel = reinterpret_cast<decltype(r.api.releaseKernel)>(sym("clReleaseKernel"));
    if (!r.api.getPlatformIDs || !r.api.getDeviceIDs || !r.api.createContext ||
        !r.api.createQueue || !r.api.createProgram || !r.api.buildProgram ||
        !r.api.createKernel || !r.api.setKernelArg || !r.api.createBuffer ||
        !r.api.enqueueWrite || !r.api.enqueueRead || !r.api.enqueueNDRange) {
        reason = "the OpenCL library is missing functions Vela needs";
        return false;
    }
    return true;
}

inline std::string deviceString(Handle dev, cl_uint what) {
    char buf[1024] = {0};
    size_t got = 0;
    if (rt().api.getDeviceInfo(dev, what, sizeof(buf) - 1, buf, &got) != 0) return "";
    return std::string(buf);
}

inline bool tryInit() {
    Runtime& r = rt();
    if (r.tried) return r.info.available;
    r.tried = true;
    std::string reason;
    if (!loadApi(reason)) { r.info.reason = reason; return false; }
    cl_uint nPlat = 0;
    if (r.api.getPlatformIDs(0, nullptr, &nPlat) != 0 || nPlat == 0) {
        r.info.reason = "no OpenCL platforms were found (no GPU driver answered)";
        return false;
    }
    std::vector<Handle> plats(nPlat);
    r.api.getPlatformIDs(nPlat, plats.data(), nullptr);
    const cl_ulong CL_DEVICE_TYPE_GPU = 1ull << 2;
    Handle dev = nullptr;
    for (Handle p : plats) {
        cl_uint nDev = 0;
        if (r.api.getDeviceIDs(p, CL_DEVICE_TYPE_GPU, 0, nullptr, &nDev) == 0 && nDev > 0) {
            std::vector<Handle> devs(nDev);
            r.api.getDeviceIDs(p, CL_DEVICE_TYPE_GPU, nDev, devs.data(), nullptr);
            dev = devs[0];
            break;
        }
    }
    if (!dev) {
        r.info.reason = "OpenCL is present but no GPU device was found";
        return false;
    }
    r.device = dev;
    r.info.name = deviceString(dev, 0x102B);    // CL_DEVICE_NAME
    r.info.vendor = deviceString(dev, 0x102C);  // CL_DEVICE_VENDOR
    std::string ext = deviceString(dev, 0x1030); // CL_DEVICE_EXTENSIONS
    r.info.fp64 = ext.find("cl_khr_fp64") != std::string::npos;
    size_t wg = 0;
    if (r.api.getDeviceInfo(dev, 0x1004, sizeof(wg), &wg, nullptr) == 0)
        r.info.maxWorkGroup = static_cast<long long>(wg);
    cl_int err = 0;
    r.context = r.api.createContext(nullptr, 1, &dev, nullptr, nullptr, &err);
    if (!r.context) { r.info.reason = "could not create an OpenCL context"; return false; }
    r.queue = r.api.createQueue(r.context, dev, 0, &err);
    if (!r.queue) { r.info.reason = "could not create an OpenCL command queue"; return false; }
    const char* src = kernelSource(r.info.fp64);
    r.program = r.api.createProgram(r.context, 1, &src, nullptr, &err);
    if (!r.program) { r.info.reason = "could not create the OpenCL kernel program"; return false; }
    if (r.api.buildProgram(r.program, 1, &dev, nullptr, nullptr, nullptr) != 0) {
        char log[2048] = {0};
        if (r.api.getProgramBuildInfo)
            r.api.getProgramBuildInfo(r.program, dev, 0x1183, sizeof(log) - 1, log, nullptr);
        r.info.reason = std::string("the GPU kernels did not compile on this device: ") + log;
        return false;
    }
    r.info.available = true;
    r.info.backend = "opencl";
    r.info.reason = "";
    return true;
}

// Run one kernel: inputs are host double blocks, output is one host
// double block. Conversion to float happens only when the device has
// no fp64, and gpu_info() reports that honestly.
struct GpuRun {
    std::vector<Handle> bufs;
    Handle kernel = nullptr;
    ~GpuRun() {
        Runtime& r = rt();
        for (Handle b : bufs) if (b && r.api.releaseMem) r.api.releaseMem(b);
        if (kernel && r.api.releaseKernel) r.api.releaseKernel(kernel);
    }
    Handle upload(const std::vector<double>& data) {
        Runtime& r = rt();
        cl_int err = 0;
        size_t bytes = (r.info.fp64 ? sizeof(double) : sizeof(float)) *
                       (data.empty() ? 1 : data.size());
        Handle buf = r.api.createBuffer(r.context, 1 /*READ_WRITE*/, bytes, nullptr, &err);
        if (!buf) throw RuntimeError(0, "GPU buffer allocation failed");
        bufs.push_back(buf);
        if (!data.empty()) {
            if (r.info.fp64) {
                if (r.api.enqueueWrite(r.queue, buf, 1, 0, bytes, data.data(), 0, nullptr, nullptr) != 0)
                    throw RuntimeError(0, "GPU upload failed");
            } else {
                std::vector<float> f(data.begin(), data.end());
                if (r.api.enqueueWrite(r.queue, buf, 1, 0, bytes, f.data(), 0, nullptr, nullptr) != 0)
                    throw RuntimeError(0, "GPU upload failed");
            }
        }
        return buf;
    }
    Handle output(size_t n) {
        Runtime& r = rt();
        cl_int err = 0;
        size_t bytes = (r.info.fp64 ? sizeof(double) : sizeof(float)) * (n ? n : 1);
        Handle buf = r.api.createBuffer(r.context, 1, bytes, nullptr, &err);
        if (!buf) throw RuntimeError(0, "GPU buffer allocation failed");
        bufs.push_back(buf);
        return buf;
    }
    void arg(cl_uint i, size_t size, const void* p) {
        if (rt().api.setKernelArg(kernel, i, size, p) != 0)
            throw RuntimeError(0, "GPU kernel argument failed");
    }
    void launch(const char* name) {
        Runtime& r = rt();
        cl_int err = 0;
        kernel = r.api.createKernel(r.program, name, &err);
        if (!kernel) throw RuntimeError(0, std::string("GPU kernel '") + name + "' not found");
    }
    void run(size_t n, Handle outBuf, std::vector<double>& out) {
        Runtime& r = rt();
        size_t global = n ? n : 1;
        if (r.api.enqueueNDRange(r.queue, kernel, 1, nullptr, &global, nullptr, 0, nullptr, nullptr) != 0)
            throw RuntimeError(0, "GPU kernel launch failed");
        if (r.api.finish) r.api.finish(r.queue);
        out.assign(n, 0.0);
        if (n == 0) return;
        if (r.info.fp64) {
            if (r.api.enqueueRead(r.queue, outBuf, 1, 0, n * sizeof(double), out.data(), 0, nullptr, nullptr) != 0)
                throw RuntimeError(0, "GPU download failed");
        } else {
            std::vector<float> f(n);
            if (r.api.enqueueRead(r.queue, outBuf, 1, 0, n * sizeof(float), f.data(), 0, nullptr, nullptr) != 0)
                throw RuntimeError(0, "GPU download failed");
            for (size_t i = 0; i < n; i++) out[i] = f[i];
        }
    }
};

inline Int4 pad4(const std::vector<long long>& v, long long fill) {
    Int4 r{static_cast<int32_t>(fill), static_cast<int32_t>(fill),
           static_cast<int32_t>(fill), static_cast<int32_t>(fill)};
    int32_t* slots[4] = {&r.x, &r.y, &r.z, &r.w};
    size_t off = 4 - std::min<size_t>(v.size(), 4);
    for (size_t i = 0; i < v.size() && i < 4; i++)
        *slots[off + i] = static_cast<int32_t>(v[i]);
    return r;
}

inline bool binary(const std::string& op, const TensorData& a, const TensorData& b,
                   const std::vector<long long>& oshape, std::vector<double>& out) {
    if (!tryInit() || oshape.size() > 4) return false;
    auto bstrides = [](const std::vector<long long>& s, size_t nd) {
        std::vector<long long> st(nd, 0);
        auto real = tensorStrides(s);
        size_t off = nd - s.size();
        for (size_t i = 0; i < s.size(); i++)
            st[off + i] = (s[i] == 1) ? 0 : real[i];
        return st;
    };
    size_t nd = oshape.size();
    Int4 os = pad4(oshape, 1);
    Int4 as = pad4(bstrides(a.shape, nd), 0);
    Int4 bs = pad4(bstrides(b.shape, nd), 0);
    int code = op == "+" ? 0 : op == "-" ? 1 : op == "*" ? 2 : op == "/" ? 3 : op == "%" ? 4 : 5;
    int n = static_cast<int>(tensorNumel(oshape));
    GpuRun g;
    Handle ba = g.upload(a.data), bb = g.upload(b.data);
    Handle bo = g.output(static_cast<size_t>(n));
    g.launch("vela_binary");
    g.arg(0, sizeof(Handle), &ba); g.arg(1, sizeof(Handle), &bb);
    g.arg(2, sizeof(Handle), &bo); g.arg(3, sizeof(Int4), &os);
    g.arg(4, sizeof(Int4), &as);   g.arg(5, sizeof(Int4), &bs);
    g.arg(6, sizeof(int), &code);  g.arg(7, sizeof(int), &n);
    g.run(static_cast<size_t>(n), bo, out);
    return true;
}

inline bool unary(int code, const TensorData& a, std::vector<double>& out) {
    if (!tryInit()) return false;
    int n = static_cast<int>(a.data.size());
    GpuRun g;
    Handle ba = g.upload(a.data);
    Handle bo = g.output(a.data.size());
    g.launch("vela_unary");
    g.arg(0, sizeof(Handle), &ba); g.arg(1, sizeof(Handle), &bo);
    g.arg(2, sizeof(int), &code);  g.arg(3, sizeof(int), &n);
    g.run(a.data.size(), bo, out);
    return true;
}

inline bool matmul(const TensorData& a, const TensorData& b,
                   long long M, long long N, long long K, std::vector<double>& out) {
    if (!tryInit()) return false;
    int m = static_cast<int>(M), n = static_cast<int>(N), k = static_cast<int>(K);
    GpuRun g;
    Handle ba = g.upload(a.data), bb = g.upload(b.data);
    Handle bo = g.output(static_cast<size_t>(M * N));
    g.launch("vela_matmul");
    g.arg(0, sizeof(Handle), &ba); g.arg(1, sizeof(Handle), &bb);
    g.arg(2, sizeof(Handle), &bo); g.arg(3, sizeof(int), &m);
    g.arg(4, sizeof(int), &n);     g.arg(5, sizeof(int), &k);
    g.run(static_cast<size_t>(M * N), bo, out);
    return true;
}

inline bool transpose2d(const TensorData& a, std::vector<double>& out) {
    if (!tryInit() || a.shape.size() != 2) return false;
    int rows = static_cast<int>(a.shape[0]), cols = static_cast<int>(a.shape[1]);
    GpuRun g;
    Handle ba = g.upload(a.data);
    Handle bo = g.output(a.data.size());
    g.launch("vela_transpose");
    g.arg(0, sizeof(Handle), &ba); g.arg(1, sizeof(Handle), &bo);
    g.arg(2, sizeof(int), &rows);  g.arg(3, sizeof(int), &cols);
    g.run(a.data.size(), bo, out);
    return true;
}

inline bool reduceSum(const TensorData& a, long long axis,
                      const std::vector<long long>& oshape, std::vector<double>& out) {
    if (!tryInit() || a.shape.size() > 4) return false;
    Int4 os = pad4(oshape, 1);
    Int4 is = pad4(tensorStrides(a.shape), 0);
    int ax = static_cast<int>(axis + (4 - static_cast<long long>(a.shape.size())));
    int axisDim = static_cast<int>(a.shape[static_cast<size_t>(axis)]);
    int n = static_cast<int>(tensorNumel(oshape));
    GpuRun g;
    Handle ba = g.upload(a.data);
    Handle bo = g.output(static_cast<size_t>(n));
    g.launch("vela_reduce_sum");
    g.arg(0, sizeof(Handle), &ba); g.arg(1, sizeof(Handle), &bo);
    g.arg(2, sizeof(Int4), &os);   g.arg(3, sizeof(Int4), &is);
    g.arg(4, sizeof(int), &ax);    g.arg(5, sizeof(int), &axisDim);
    g.arg(6, sizeof(int), &n);
    g.run(static_cast<size_t>(n), bo, out);
    return true;
}
#endif
} // namespace vela_gpu

static void requireDevice(const std::string& device, int line) {
    if (device == "cpu") return;
    if (device == "gpu") {
        if (vela_gpu::tryInit()) return;
        throw RuntimeError(line,
            "GPU training was asked for, but no GPU backend answered: " +
            vela_gpu::info().reason +
            ". How to fix: use device \"cpu\" (it always works), or run on a machine "
            "whose GPU driver provides OpenCL (for example the AMD driver on Windows, "
            "or a Linux OpenCL ICD) and check gpu_info() — Vela will not pretend the "
            "CPU is a GPU");
    }
    throw RuntimeError(line, "unknown device \"" + device +
                             "\" — devices are \"cpu\" and \"gpu\"");
}

static const TensorData& needTensor(const Value& v, const char* what, int line) {
    if (v.kind != Value::Kind::Tensor)
        throw RuntimeError(line, std::string(what) + " expects a tensor, got " + typeName(v) +
                                     " — make one with tensor([...])");
    return *v.tensor;
}

static std::vector<long long> broadcastShape(const std::vector<long long>& a,
                                             const std::vector<long long>& b,
                                             const std::string& op, int line) {
    size_t nd = std::max(a.size(), b.size());
    std::vector<long long> out(nd, 1);
    for (size_t i = 0; i < nd; i++) {
        long long da = i + a.size() >= nd ? a[i + a.size() - nd] : 1;
        long long db = i + b.size() >= nd ? b[i + b.size() - nd] : 1;
        if (da == 0 || db == 0) {
            // A zero dimension broadcasts only with 0 or 1 and the
            // result stays empty (NumPy rule). Taking max(0, 1) = 1
            // here made tensor([]) + 1 read past the empty data.
            if (da == 0 && (db == 0 || db == 1)) out[i] = 0;
            else if (db == 0 && da == 1) out[i] = 0;
            else
                throw RuntimeError(line,
                    "tensor shapes " + tensorShapeText(a) + " and " + tensorShapeText(b) +
                    " cannot broadcast for '" + op + "' — dimensions must match or be 1");
        }
        else if (da == db || da == 1 || db == 1) out[i] = std::max(da, db);
        else
            throw RuntimeError(line,
                "tensor shapes " + tensorShapeText(a) + " and " + tensorShapeText(b) +
                " cannot broadcast for '" + op + "' — dimensions must match or be 1 "
                "(example: [32, 10] + [10] works, [32, 10] + [32] does not; "
                "reshape the second to [32, 1])");
    }
    return out;
}

static double applyScalarOp(const std::string& op, double x, double y) {
    if (op == "+") return x + y;
    if (op == "-") return x - y;
    if (op == "*") return x * y;
    if (op == "/") return x / y;   // tensor math follows float rules: x/0 is inf
    if (op == "%") return std::fmod(x, y);
    return std::pow(x, y);         // **
}

static Value tensorBinary(const std::string& op, const Value& a, const Value& b, int line) {
    // One side may be a plain number (scalar broadcast).
    TensorData scalarA, scalarB;
    const TensorData* ta = nullptr;
    const TensorData* tb = nullptr;
    if (a.kind == Value::Kind::Tensor) ta = a.tensor.get();
    else if (a.kind == Value::Kind::Num) { scalarA.data = {a.n}; ta = &scalarA; }
    if (b.kind == Value::Kind::Tensor) tb = b.tensor.get();
    else if (b.kind == Value::Kind::Num) { scalarB.data = {b.n}; tb = &scalarB; }
    if (!ta || !tb)
        throw TypeMismatchError(line, "operator '" + op + "' with a tensor expects a tensor "
                                     "or a number on the other side (got " +
                                     typeName(a) + " and " + typeName(b) + ")");
    std::string device = "cpu";
    bool aGpu = ta->device == "gpu", bGpu = tb->device == "gpu";
    if (aGpu && bGpu) device = "gpu";
    else if (aGpu || bGpu) {
        const TensorData& other = aGpu ? *tb : *ta;
        bool otherScalar = other.shape.empty();
        if (!otherScalar)
            throw RuntimeError(line,
                "tensor device mismatch for '" + op + "': one tensor is on \"gpu\" and "
                "the other is on \"cpu\" — move one with to_device(t, \"gpu\") or "
                "to_device(t, \"cpu\") so both live in the same place");
        device = "gpu";
    }
    auto oshape = broadcastShape(ta->shape, tb->shape, op, line);
    long long total = tensorNumel(oshape);
    std::vector<double> out(static_cast<size_t>(total));
    if (device == "gpu" &&
        vela_gpu::binary(op, *ta, *tb, oshape, out))
        return makeTensor(oshape, std::move(out), device);
    if (device == "gpu")
        throw RuntimeError(line, "GPU tensor operation '" + op +
                                     "' could not run on the GPU backend");
    // Contiguous fast paths: same shape, or scalar broadcast. The
    // general path below recomputes coordinates per element.
    if (ta->shape == tb->shape || ta->shape.empty() || tb->shape.empty()) {
        const double* __restrict__ pa = ta->data.data();
        const double* __restrict__ pb = tb->data.data();
        double* __restrict__ po = out.data();
        bool aScalar = ta->shape.empty(), bScalar = tb->shape.empty();
        auto run = [&](auto fn) {
            if (aScalar) { double x = pa[0]; for (long long i = 0; i < total; i++) po[i] = fn(x, pb[i]); }
            else if (bScalar) { double y = pb[0]; for (long long i = 0; i < total; i++) po[i] = fn(pa[i], y); }
            else for (long long i = 0; i < total; i++) po[i] = fn(pa[i], pb[i]);
        };
        if (op == "+") run([](double x, double y) { return x + y; });
        else if (op == "-") run([](double x, double y) { return x - y; });
        else if (op == "*") run([](double x, double y) { return x * y; });
        else if (op == "/") run([](double x, double y) { return x / y; });
        else if (op == "%") run([](double x, double y) { return std::fmod(x, y); });
        else if (op == "**") run([](double x, double y) { return std::pow(x, y); });
        else goto general_path;
        return makeTensor(oshape, std::move(out), device);
    }
    general_path:
    auto stridesFor = [&](const std::vector<long long>& s) {
        std::vector<long long> st(oshape.size(), 0);
        auto real = tensorStrides(s);
        size_t off = oshape.size() - s.size();
        for (size_t i = 0; i < s.size(); i++)
            st[off + i] = (s[i] == 1) ? 0 : real[i];
        return st;
    };
    auto sa = stridesFor(ta->shape), sb = stridesFor(tb->shape);
    std::vector<long long> coord(oshape.size(), 0);
    for (long long flat = 0; flat < total; flat++) {
        long long tmp = flat, ia = 0, ib = 0;
        for (long long d = static_cast<long long>(oshape.size()) - 1; d >= 0; d--) {
            coord[static_cast<size_t>(d)] = oshape[static_cast<size_t>(d)] == 0
                ? 0 : tmp % oshape[static_cast<size_t>(d)];
            if (oshape[static_cast<size_t>(d)] != 0) tmp /= oshape[static_cast<size_t>(d)];
        }
        for (size_t d = 0; d < oshape.size(); d++) {
            ia += coord[d] * sa[d];
            ib += coord[d] * sb[d];
        }
        out[static_cast<size_t>(flat)] = applyScalarOp(
            op, ta->data[static_cast<size_t>(ia)], tb->data[static_cast<size_t>(ib)]);
    }
    return makeTensor(oshape, std::move(out), device);
}

static Value tensorUnary(const TensorData& t, int gpuCode,
                         const std::function<double(double)>& fn) {
    std::vector<double> out(t.data.size());
    if (t.device == "gpu") {
        if (!vela_gpu::unary(gpuCode, t, out))
            throw RuntimeError(0, "GPU tensor operation could not run on the GPU backend");
        return makeTensor(t.shape, std::move(out), t.device);
    }
    for (size_t i = 0; i < t.data.size(); i++) out[i] = fn(t.data[i]);
    return makeTensor(t.shape, std::move(out), t.device);
}

static Value tensorMatmul(const Value& av, const Value& bv, int line) {
    const TensorData& a = needTensor(av, "matmul", line);
    const TensorData& b = needTensor(bv, "matmul", line);
    if (a.device != b.device)
        throw RuntimeError(line,
            "matmul device mismatch: left tensor is on \"" + a.device +
            "\" and right tensor is on \"" + b.device +
            "\" — move one with to_device(...) so both live in the same place");
    if (a.shape.empty() || b.shape.empty())
        throw RuntimeError(line, "matmul needs at least 1-D tensors, got shapes " +
                                     tensorShapeText(a.shape) + " and " +
                                     tensorShapeText(b.shape));
    bool aVec = a.shape.size() == 1, bVec = b.shape.size() == 1;
    std::vector<long long> as = aVec ? std::vector<long long>{1, a.shape[0]} : a.shape;
    std::vector<long long> bs = bVec ? std::vector<long long>{b.shape[0], 1} : b.shape;
    long long M = as[as.size() - 2], K = as[as.size() - 1];
    long long K2 = bs[bs.size() - 2], N = bs[bs.size() - 1];
    if (K != K2)
        throw RuntimeError(line,
            "matmul shape mismatch: " + tensorShapeText(a.shape) + " @ " +
            tensorShapeText(b.shape) + " — the inner dimensions must match (" +
            std::to_string(K) + " vs " + std::to_string(K2) +
            "). How to fix: transpose one side, for example a @ transpose(b)");
    std::vector<long long> abatch(as.begin(), as.end() - 2);
    std::vector<long long> bbatch(bs.begin(), bs.end() - 2);
    auto batch = broadcastShape(abatch, bbatch, "@", line);
    std::vector<long long> oshape = batch;
    oshape.push_back(M); oshape.push_back(N);
    long long batches = tensorNumel(batch);
    std::vector<double> out(static_cast<size_t>(batches * M * N), 0.0);
    auto batchOffset = [&](const std::vector<long long>& s, long long batchIdx,
                           long long block) {
        // Offset of this batch block inside a possibly-broadcast tensor.
        std::vector<long long> coord(batch.size(), 0);
        long long tmp = batchIdx;
        for (long long d = static_cast<long long>(batch.size()) - 1; d >= 0; d--) {
            coord[static_cast<size_t>(d)] = batch[static_cast<size_t>(d)] == 0
                ? 0 : tmp % batch[static_cast<size_t>(d)];
            if (batch[static_cast<size_t>(d)] != 0) tmp /= batch[static_cast<size_t>(d)];
        }
        long long off = 0, stride = block;
        for (long long d = static_cast<long long>(s.size()) - 1; d >= 0; d--) {
            size_t bd = batch.size() - s.size() + static_cast<size_t>(d);
            long long c = (s[static_cast<size_t>(d)] == 1) ? 0 : coord[bd];
            off += c * stride;
            stride *= s[static_cast<size_t>(d)];
        }
        return off;
    };
    if (a.device == "gpu") {
        if (batches != 1)
            throw RuntimeError(line, "batched matmul on GPU is not supported yet — "
                                         "loop over batches, or move the tensors to \"cpu\"");
        if (!vela_gpu::matmul(a, b, M, N, K, out))
            throw RuntimeError(line, "GPU matmul could not run on the GPU backend");
    } else {
        for (long long batchIdx = 0; batchIdx < batches; batchIdx++) {
            long long ao = batchOffset(abatch, batchIdx, M * K);
            long long bo = batchOffset(bbatch, batchIdx, K * N);
            long long oo = batchIdx * M * N;
            for (long long i = 0; i < M; i++) {
                for (long long k = 0; k < K; k++) {
                    double aik = a.data[static_cast<size_t>(ao + i * K + k)];
                    const double* brow = &b.data[static_cast<size_t>(bo + k * N)];
                    double* orow = &out[static_cast<size_t>(oo + i * N)];
                    for (long long j = 0; j < N; j++) orow[j] += aik * brow[j];
                }
            }
        }
    }
    std::vector<long long> finalShape;
    if (aVec && bVec) finalShape = {};
    else if (aVec) { finalShape = batch; finalShape.push_back(N); }
    else if (bVec) { finalShape = batch; finalShape.push_back(M); }
    else finalShape = oshape;
    return makeTensor(finalShape, std::move(out), a.device);
}

static long long normalizeAxis(long long axis, size_t ndim, const std::string& what, int line) {
    long long ax = axis < 0 ? axis + static_cast<long long>(ndim) : axis;
    if (ax < 0 || ax >= static_cast<long long>(ndim))
        throw RuntimeError(line, what + " axis " + std::to_string(axis) +
                                     " is out of range for a " +
                                     std::to_string(ndim) + "-D tensor (valid: " +
                                     std::to_string(-static_cast<long long>(ndim)) +
                                     " .. " + std::to_string(static_cast<long long>(ndim) - 1) + ")");
    return ax;
}

static Value tensorReduce(const TensorData& t, long long axis, bool keepDim,
                          bool mean, int line) {
    if (t.shape.empty()) {
        if (axis != 0 && axis != -1)
            throw RuntimeError(line, "cannot reduce a scalar tensor along axis " +
                                         std::to_string(axis));
        return makeTensor(keepDim ? std::vector<long long>{1} : std::vector<long long>{},
                          t.data, t.device);
    }
    long long ax = normalizeAxis(axis, t.shape.size(), mean ? "mean" : "sum", line);
    if (mean && t.shape[static_cast<size_t>(ax)] == 0)
        throw RuntimeError(line, "mean of an empty tensor along axis " +
                                     std::to_string(ax) + " — there is nothing to average");
    std::vector<long long> oshape = t.shape;
    oshape[static_cast<size_t>(ax)] = 1;
    std::vector<double> out(static_cast<size_t>(tensorNumel(oshape)), 0.0);
    if (t.device == "gpu") {
        if (!vela_gpu::reduceSum(t, ax, oshape, out))
            throw RuntimeError(line, "GPU reduction could not run on the GPU backend");
    } else {
        auto istr = tensorStrides(t.shape);
        auto ostr = tensorStrides(oshape);
        std::vector<long long> coord(t.shape.size(), 0);
        long long total = tensorNumel(t.shape);
        for (long long flat = 0; flat < total; flat++) {
            long long tmp = flat;
            for (long long d = static_cast<long long>(t.shape.size()) - 1; d >= 0; d--) {
                coord[static_cast<size_t>(d)] = t.shape[static_cast<size_t>(d)] == 0
                    ? 0 : tmp % t.shape[static_cast<size_t>(d)];
                if (t.shape[static_cast<size_t>(d)] != 0) tmp /= t.shape[static_cast<size_t>(d)];
            }
            long long oo = 0;
            for (size_t d = 0; d < t.shape.size(); d++)
                if (static_cast<long long>(d) != ax) oo += coord[d] * ostr[d];
            (void)istr;
            out[static_cast<size_t>(oo)] += t.data[static_cast<size_t>(flat)];
        }
    }
    if (mean) {
        double denom = static_cast<double>(t.shape[static_cast<size_t>(ax)]);
        for (double& v : out) v /= denom;
    }
    if (!keepDim) oshape.erase(oshape.begin() + ax);
    return makeTensor(oshape, std::move(out), t.device);
}

static Value tensorFromValue(const Value& v, const std::string& device, int line) {
    requireDevice(device, line);
    if (v.kind == Value::Kind::Tensor) {
        if (v.tensor->device == device) return v;
        return makeTensor(v.tensor->shape, v.tensor->data, device);
    }
    if (isNumeric(v)) return makeTensor({}, {numericToDouble(v)}, device);
    if (v.kind != Value::Kind::Arr)
        throw RuntimeError(line, "tensor(...) expects a number or nested arrays of "
                                     "numbers, got " + typeName(v) +
                                     " — example: tensor([[1, 2], [3, 4]])");
    std::vector<long long> shape;
    std::vector<double> data;
    std::function<void(const Value&, size_t)> walk = [&](const Value& x, size_t depth) {
        if (isNumeric(x)) {
            if (depth != shape.size())
                throw RuntimeError(line, "tensor(...) arrays must be rectangular — "
                                             "every row needs the same shape");
            data.push_back(numericToDouble(x));
            return;
        }
        if (x.kind != Value::Kind::Arr)
            throw RuntimeError(line, "tensor(...) expects only numbers inside, got " +
                                         typeName(x));
        if (depth == shape.size()) shape.push_back(static_cast<long long>(x.arr->size()));
        else if (shape[depth] != static_cast<long long>(x.arr->size()))
            throw RuntimeError(line, "tensor(...) arrays must be rectangular — row lengths "
                                         "differ (" + std::to_string(shape[depth]) + " vs " +
                                         std::to_string(x.arr->size()) + ")");
        for (const auto& e : *x.arr) walk(e, depth + 1);
    };
    walk(v, 0);
    return makeTensor(shape, std::move(data), device);
}

static Value tensorToList(const TensorData& t) {
    std::function<Value(size_t, long long)> build = [&](size_t dim, long long offset) -> Value {
        if (dim == t.shape.size()) return Value::Num(t.data[static_cast<size_t>(offset)]);
        long long stride = 1;
        for (size_t i = dim + 1; i < t.shape.size(); i++) stride *= t.shape[i];
        auto arr = gcMake<std::vector<Value>>(GcKind::Arr);
        for (long long i = 0; i < t.shape[dim]; i++)
            arr->push_back(build(dim + 1, offset + i * stride));
        return Value::Arr(arr);
    };
    if (t.shape.empty()) return Value::Num(t.data.empty() ? 0 : t.data[0]);
    return build(0, 0);
}

static std::vector<long long> parseShapeArg(const Value& v, const std::string& what, int line) {
    std::vector<long long> shape;
    auto one = [&](const Value& x) {
        long long entry = 0;
        if (!isNumeric(x) || !numericWholeClamped(x, entry) || entry < -1)
            throw RuntimeError(line, what + " shape entries must be whole numbers "
                                          "(or -1 to infer one dimension), got " +
                                          x.toString(false));
        if (entry > 100000000LL)
            throw RuntimeError(line, what + " shape entry " + x.toString(false) +
                                          " is too large (one dimension is capped at 100 million)");
        shape.push_back(entry);
    };
    if (isNumeric(v)) one(v);
    else if (v.kind == Value::Kind::Arr) {
        if (v.arr->size() > 8)
            throw RuntimeError(line, what + " supports at most 8 dimensions");
        for (const auto& e : *v.arr) one(e);
    } else {
        throw RuntimeError(line, what + " expects a shape like [32, 10], got " + typeName(v));
    }
    long long total = 1;
    for (long long d : shape) {
        if (d > 0) {
            total *= d;
            if (total > 268435456LL)
                throw RuntimeError(line, what + " shape " + tensorShapeText(shape) +
                                             " is too large (over 268 million numbers)");
        }
    }
    return shape;
}

static Value applyBinary(const std::string& op, const Value& a, const Value& b, int line);
static Value applyBinaryCode(int code, const std::string& op, const Value& a, const Value& b, int line) {
    if (a.kind == Value::Kind::Num && b.kind == Value::Kind::Num) {
        double x = a.n, y = b.n;
        switch (code) {
            case OP_ADD: return Value::Num(x + y);
            case OP_SUB: return Value::Num(x - y);
            case OP_MUL: return Value::Num(x * y);
            case OP_DIV:
                if (y == 0.0) throw RuntimeError(line, "division by zero");
                return Value::Num(x / y);
            case OP_MOD:
                if (y == 0.0) throw RuntimeError(line, "modulo by zero");
                return Value::Num(std::fmod(x, y));
            case OP_POW: return Value::Num(std::pow(x, y));
            case OP_LT: return Value::Bool(x < y);
            case OP_LE: return Value::Bool(x <= y);
            case OP_GT: return Value::Bool(x > y);
            case OP_GE: return Value::Bool(x >= y);
            case OP_EQ: return Value::Bool(x == y);
            case OP_NE: return Value::Bool(x != y);
            default: break;
        }
    }
    return applyBinary(op, a, b, line);
}
static Value applyBinary(const std::string& op, const Value& a, const Value& b, int line) {
    // Numeric fast path: the common case pays no dispatch cascade.
    if (a.kind == Value::Kind::Num && b.kind == Value::Kind::Num &&
        op.size() <= 2) {
        double x = a.n, y = b.n;
        if (op == "+") return Value::Num(x + y);
        if (op == "-") return Value::Num(x - y);
        if (op == "*") return Value::Num(x * y);
        if (op == "/") {
            if (y == 0.0) throw RuntimeError(line, "division by zero");
            return Value::Num(x / y);
        }
        if (op == "%") {
            if (y == 0.0) throw RuntimeError(line, "modulo by zero");
            return Value::Num(std::fmod(x, y));
        }
        if (op == "**") return Value::Num(std::pow(x, y));
        if (op == "<") return Value::Bool(x < y);
        if (op == "<=") return Value::Bool(x <= y);
        if (op == ">") return Value::Bool(x > y);
        if (op == ">=") return Value::Bool(x >= y);
        if (op == "==") return Value::Bool(x == y);
        if (op == "!=") return Value::Bool(x != y);
    }
    if (op == "@") return tensorMatmul(a, b, line);
    if ((a.kind == Value::Kind::Tensor || b.kind == Value::Kind::Tensor) &&
        (op == "+" || op == "-" || op == "*" || op == "/" || op == "%" || op == "**") &&
        a.kind != Value::Kind::Str && b.kind != Value::Kind::Str)
        return tensorBinary(op, a, b, line);
    if ((a.kind == Value::Kind::Dec || b.kind == Value::Kind::Dec) &&
        op != "in" && op != "==" && op != "!=" &&
        a.kind != Value::Kind::Str && b.kind != Value::Kind::Str) {
        DecVal x, y;
        if (!toDecimal(a, x) || !toDecimal(b, y))
            throw TypeMismatchError(line, "operator '" + op + "' expects numbers (got " +
                                         typeName(a) + " and " + typeName(b) + ")");
        int sc = std::max(x.scale, y.scale);
        if (op == "+") return Value::Dec(DecVal{bigAdd(decAlign(x, sc).coeff, decAlign(y, sc).coeff), sc});
        if (op == "-") return Value::Dec(DecVal{bigSub(decAlign(x, sc).coeff, decAlign(y, sc).coeff), sc});
        if (op == "*") return Value::Dec(DecVal{bigMul(x.coeff, y.coeff), x.scale + y.scale});
        if (op == "/") {
            bool ok = false;
            DecVal r = decDiv(x, y, ok);
            if (!ok) throw RuntimeError(line, "division by zero");
            return Value::Dec(r);
        }
        if (op == "%") {
            if (y.coeff.sign == 0) throw RuntimeError(line, "modulo by zero");
            BigInt q, r;
            bigDivModMag(decAlign(x, sc).coeff, decAlign(y, sc).coeff, q, r);
            r.sign = r.mag.empty() ? 0 : x.coeff.sign;
            return Value::Dec(DecVal{r, sc});
        }
        if (op == "**") {
            if (decCmp(y, decRound(y, 0)) != 0)
                throw RuntimeError(line, "decimal ** needs a whole-number exponent — use num(x) ** num(y) for fractional powers");
            double yd = std::strtod(decToString(y).c_str(), nullptr);
            if (yd < -10000 || yd > 10000)
                throw RuntimeError(line, "decimal exponent out of range (-10000 to 10000)");
            DecVal r{BigInt{1, {1}}, 0};
            long long times = yd < 0 ? -(long long)yd : (long long)yd;
            for (long long i = 0; i < times; i++)
                r = DecVal{bigMul(r.coeff, x.coeff), r.scale + x.scale};
            if (yd < 0) {
                // 2d ** -2 is exactly 0.25: reciprocal via the same
                // division rule as /, never a double detour.
                if (x.coeff.sign == 0)
                    throw RuntimeError(line, "0 to a negative power is division by zero — guard the base first, e.g.  when x != 0 { ... }");
                bool ok = false;
                DecVal inv = decDiv(DecVal{BigInt{1, {1}}, 0}, r, ok);
                if (!ok) throw RuntimeError(line, "division by zero");
                return Value::Dec(inv);
            }
            return Value::Dec(r);
        }
        if (op == "<")  return Value::Bool(decCmp(x, y) < 0);
        if (op == "<=") return Value::Bool(decCmp(x, y) <= 0);
        if (op == ">")  return Value::Bool(decCmp(x, y) > 0);
        if (op == ">=") return Value::Bool(decCmp(x, y) >= 0);
        throw TypeMismatchError(line, "operator '" + op + "' does not work on decimals — convert with num(...) or bigint(...) first");
    }
    if ((a.kind == Value::Kind::Big || b.kind == Value::Kind::Big) &&
        op != "in" && op != "==" && op != "!=" &&
        a.kind != Value::Kind::Str && b.kind != Value::Kind::Str) {
        // Bigint arithmetic: exact with bigints and whole numbers;
        // a fractional/inf/nan partner falls back to double math.
        auto toBig = [](const Value& v, BigInt& out) -> bool {
            if (v.kind == Value::Kind::Big) { out = *v.big; return true; }
            if (v.kind == Value::Kind::Num) {
                bool ok = false;
                out = bigFromDouble(v.n, ok);
                return ok;
            }
            return false;
        };
        BigInt x, y;
        bool xBig = toBig(a, x), yBig = toBig(b, y);
        if (!xBig || !yBig) {
            if ((a.kind != Value::Kind::Big && a.kind != Value::Kind::Num) ||
                (b.kind != Value::Kind::Big && b.kind != Value::Kind::Num))
                throw TypeMismatchError(line, "operator '" + op + "' expects numbers (got " +
                                             typeName(a) + " and " + typeName(b) + ")");
            double dx = a.kind == Value::Kind::Big ? bigToDouble(*a.big) : a.n;
            double dy = b.kind == Value::Kind::Big ? bigToDouble(*b.big) : b.n;
            if (op == "+") return Value::Num(dx + dy);
            if (op == "-") return Value::Num(dx - dy);
            if (op == "*") return Value::Num(dx * dy);
            if (op == "/") {
                if (dy == 0.0) throw RuntimeError(line, "division by zero");
                return Value::Num(dx / dy);
            }
            if (op == "%") {
                if (dy == 0.0) throw RuntimeError(line, "modulo by zero");
                return Value::Num(std::fmod(dx, dy));
            }
            if (op == "**") return Value::Num(std::pow(dx, dy));
            if (op == "<")  return Value::Bool(dx < dy);
            if (op == "<=") return Value::Bool(dx <= dy);
            if (op == ">")  return Value::Bool(dx > dy);
            if (op == ">=") return Value::Bool(dx >= dy);
            throw TypeMismatchError(line, "operator '" + op + "' needs whole numbers — "
                                     "convert with bigint(...) or round(...) first");
        }
        if (op == "+") return Value::Big(bigAdd(x, y));
        if (op == "-") return Value::Big(bigSub(x, y));
        if (op == "*") return Value::Big(bigMul(x, y));
        if (op == "/" && (a.kind == Value::Kind::Num || b.kind == Value::Kind::Num)) {
            // One plain side means a plain answer: 10 / 4 is 2.5, so
            // 10 / 4n must not silently truncate to 2 (and 1 / 3n to
            // 0). Write both sides with n (10n / 4n) for the exact
            // truncating bigint quotient, or use decimal for exact
            // fractions. Modulo stays exact below: it loses nothing.
            double dx = a.kind == Value::Kind::Big ? bigToDouble(*a.big) : a.n;
            double dy = b.kind == Value::Kind::Big ? bigToDouble(*b.big) : b.n;
            if (dy == 0.0) throw RuntimeError(line, "division by zero");
            return Value::Num(dx / dy);
        }
        if (op == "/" || op == "%") {
            if (y.sign == 0)
                throw RuntimeError(line, op == "/" ? "division by zero" : "modulo by zero");
            BigInt q, r;
            bigDivModMag(x, y, q, r);
            if (op == "/") { q.sign = q.mag.empty() ? 0 : x.sign * y.sign; return Value::Big(q); }
            r.sign = r.mag.empty() ? 0 : x.sign;
            return Value::Big(r);
        }
        if (op == "**") {
            if (y.sign < 0)
                throw RuntimeError(line, "bigint ** needs a non-negative exponent — "
                                         "use num(x) ** num(y) for fractional powers");
            double yd = bigToDouble(y);
            if (yd > 10000000.0)
                throw RuntimeError(line, "bigint exponent is too large");
            bool ok = false;
            BigInt r = bigPow(x, (long long)yd, ok);
            if (!ok) throw RuntimeError(line, "bigint ** result would be over a million bits — too large");
            return Value::Big(r);
        }
        if (op == "<")  return Value::Bool(bigCmp(x, y) < 0);
        if (op == "<=") return Value::Bool(bigCmp(x, y) <= 0);
        if (op == ">")  return Value::Bool(bigCmp(x, y) > 0);
        if (op == ">=") return Value::Bool(bigCmp(x, y) >= 0);
        if (op == "&" || op == "|" || op == "^")
            return Value::Big(bigBitwise(x, y, op[0]));
        if (op == "<<" || op == ">>") {
            double yd = bigToDouble(y);
            if (y.sign < 0 || yd > 1000000.0)
                throw RuntimeError(line, "shift amount out of range — '" + op +
                                             "' shifts a bigint by 0 to 1000000");
            return Value::Big(op == "<<" ? bigShiftLeft(x, (long long)yd)
                                         : bigShiftRight(x, (long long)yd));
        }
        throw RuntimeError(line, "unknown operator '" + op + "'");
    }
    if (op == "in") {
        if (b.kind == Value::Kind::Flow)
            throw RuntimeError(line,
                "cannot test membership in a flow without consuming it "
                "— repeat over it, or spread it first: x in [...flow]");
        if (b.kind == Value::Kind::Tensor) {
            if (!isNumeric(a))
                throw TypeMismatchError(line, "'in' on a tensor expects a number on the left — example: 3 in tensor([1, 3])");
            double want = numericToDouble(a);
            for (double d : b.tensor->data)
                if (d == want) return Value::Bool(true);
            return Value::Bool(false);
        }
        // value in collection (readable membership)
        if (b.kind == Value::Kind::Arr) {
            for (const auto& v : *b.arr)
                if (valuesEqual(v, a)) return Value::Bool(true);
            return Value::Bool(false);
        }
        if (b.kind == Value::Kind::Str && a.kind == Value::Kind::Str)
            return Value::Bool(b.s.find(a.s) != std::string::npos);
        if (b.kind == Value::Kind::Map) {
            if (isSetMap(b))
                return Value::Bool(b.map->count(setKey(a)) > 0);
            if (a.kind == Value::Kind::Str)
                return Value::Bool(b.map->count(a.s) > 0);
            return Value::Bool(false);
        }
        if (b.kind == Value::Kind::Range && isNumeric(a)) {
            double av = numericToDouble(a);
            double step = b.rangeStep == 0 ? 1.0 : b.rangeStep;
            double lo = std::min(b.rangeStart, b.rangeEnd);
            double hi = std::max(b.rangeStart, b.rangeEnd);
            bool inside = b.rangeIncl ? (av >= lo && av <= hi)
                                      : (step > 0 ? (av >= lo && av < hi)
                                                  : (av > lo && av <= hi));
            if (!inside) return Value::Bool(false);
            double k = (av - b.rangeStart) / step;
            return Value::Bool(std::abs(k - std::round(k)) < 1e-9);
        }
        throw TypeMismatchError(line, "'in' expects a list, string, map, set, or range on the right — example: 3 in nums");
    }
    if (op == "+") {
        if (a.kind == Value::Kind::Nil || b.kind == Value::Kind::Nil)
            throw TypeMismatchError(line, "cannot use '+' with nil — check try_num(...) or make sure both sides have values");
        if (a.kind == Value::Kind::Str && b.kind == Value::Kind::Str) {
            std::string r;
            r.reserve(a.s.size() + b.s.size());
            r += a.s;
            r += b.s;
            return Value::Str(std::move(r));
        }
        if (a.kind == Value::Kind::Str || b.kind == Value::Kind::Str) {
            return Value::Str(a.toString(false) + b.toString(false));
        }
        if (a.kind == Value::Kind::Num && b.kind == Value::Kind::Num) {
            return Value::Num(a.n + b.n);
        }
        throw TypeMismatchError(line, "operator '+' expects numbers or strings (got " + typeName(a) + " and " + typeName(b) + ")");
    }
    if (op == "==") return Value::Bool(valuesEqual(a, b));
    if (op == "!=") return Value::Bool(!valuesEqual(a, b));

    if (op == "<" || op == "<=" || op == ">" || op == ">=") {
        if (a.kind == Value::Kind::Num && b.kind == Value::Kind::Num) {
            if (op == "<")  return Value::Bool(a.n <  b.n);
            if (op == "<=") return Value::Bool(a.n <= b.n);
            if (op == ">")  return Value::Bool(a.n >  b.n);
            return Value::Bool(a.n >= b.n);
        }
        if (a.kind == Value::Kind::Str && b.kind == Value::Kind::Str) {
            if (op == "<")  return Value::Bool(a.s <  b.s);
            if (op == "<=") return Value::Bool(a.s <= b.s);
            if (op == ">")  return Value::Bool(a.s >  b.s);
            return Value::Bool(a.s >= b.s);
        }
        throw TypeMismatchError(line, "operator '" + op + "' expects two numbers or two strings (got " +
                                     typeName(a) + " and " + typeName(b) + ")");
    }

    if (a.kind == Value::Kind::Nil || b.kind == Value::Kind::Nil)
        throw TypeMismatchError(line, "cannot use '" + op + "' with nil — use try_num(...) and check for nil before math");
    if (a.kind != Value::Kind::Num || b.kind != Value::Kind::Num) {
        throw TypeMismatchError(line, "operator '" + op + "' expects numbers (got " + typeName(a) + " and " + typeName(b) + ")");
    }
    double x = a.n, y = b.n;
    if (op == "-")  return Value::Num(x - y);
    if (op == "*")  return Value::Num(x * y);
    if (op == "/") {
        if (y == 0.0) throw RuntimeError(line, "division by zero");
        return Value::Num(x / y);
    }
    if (op == "%") {
        if (y == 0.0) throw RuntimeError(line, "modulo by zero");
        return Value::Num(std::fmod(x, y));
    }
    if (op == "**") return Value::Num(std::pow(x, y));
    // Bitwise (operate on whole-number values only)
    long long ix = toBitwiseInt(x, line, op);
    long long iy = toBitwiseInt(y, line, op);
    if (op == "&")  return Value::Num(static_cast<double>(ix & iy));
    if (op == "|")  return Value::Num(static_cast<double>(ix | iy));
    if (op == "^")  return Value::Num(static_cast<double>(ix ^ iy));
    if (op == "<<") {
        if (iy < 0 || iy >= 63)
            throw RuntimeError(line, "shift amount out of range — '<<' shifts by a whole number from 0 to 62");
        if (ix < 0 || ix > (9223372036854775807LL >> iy))
            throw RuntimeError(line, "shift result is too large for 64-bit bitwise math");
        return Value::Num(static_cast<double>(ix << iy));
    }
    if (op == ">>") {
        if (iy < 0 || iy >= 63)
            throw RuntimeError(line, "shift amount out of range — '>>' shifts by a whole number from 0 to 62");
        return Value::Num(static_cast<double>(ix >> iy));
    }
    throw RuntimeError(line, "unknown operator '" + op + "'");
}

static Value indexGet(const Value& obj, const Value& idx, int line) {
    if (obj.kind == Value::Kind::Flow)
        throw RuntimeError(line,
            "a flow cannot be indexed — pull values with repeat, "
            "flow.next(), or spread it: [...flow][0]");
    if (obj.kind == Value::Kind::Tensor) {
        const TensorData& t = *obj.tensor;
        if (t.shape.empty())
            throw RuntimeError(line, "a scalar tensor cannot be indexed — use item(t) for its number");
        long long i = indexValue(idx, line, "tensor");
        long long n = t.shape[0];
        if (i < 0) i += n;
        if (i < 0 || i >= n)
            throw RuntimeError(line, "tensor index " + std::to_string(i) +
                                         " out of bounds for shape " +
                                         tensorShapeText(t.shape) + " (valid: 0 .. " +
                                         std::to_string(n - 1) + ", or negative from the end)");
        long long block = tensorNumel(t.shape) / (n == 0 ? 1 : n);
        std::vector<double> sub(t.data.begin() + i * block,
                                t.data.begin() + (i + 1) * block);
        if (t.shape.size() == 1) return Value::Num(sub.empty() ? 0 : sub[0]);
        return makeTensor(std::vector<long long>(t.shape.begin() + 1, t.shape.end()),
                          std::move(sub), t.device);
    }
    if (obj.kind == Value::Kind::Arr) {
        long long i = indexValue(idx, line, "array");
        long long n = static_cast<long long>(obj.arr->size());
        if (i < 0) i += n;
        if (i < 0 || i >= n) throw RuntimeError(line, "array index out of bounds (valid indices are 0 .. length-1, or negative from the end)");
        return (*obj.arr)[static_cast<size_t>(i)];
    }
    if (obj.kind == Value::Kind::Str) {
        long long i = indexValue(idx, line, "string");
        auto chars = utf8Chars(obj.s);
        long long n = static_cast<long long>(chars.size());
        if (i < 0) i += n;
        if (i < 0 || i >= n) throw RuntimeError(line, "string index out of bounds");
        return Value::Str(chars[static_cast<size_t>(i)]);
    }
    if (obj.kind == Value::Kind::Map) {
        if (isSetMap(obj))
            throw RuntimeError(line, "a set cannot be indexed or destructured by position — "
                                     "sets have no order; use repeat x in s, or sorted(Set.to_list(s)) from std/set.vel first");
        if (idx.kind != Value::Kind::Str) throw RuntimeError(line, "map key must be a string");
        // Shaped values (record / enum payload / set) use dot access for
        // their fixed fields; ["..."] must not leak internals or read a
        // typo as nil.
        auto rit = obj.map->find("__record");
        if (rit != obj.map->end() && rit->second.kind == Value::Kind::Str)
            throw RuntimeError(line, "record '" + rit->second.s + "' fields use dot access, e.g. value." +
                                         idx.s + " — not value[\"" + idx.s + "\"]");
        auto tit = obj.map->find("__tag");
        if (tit != obj.map->end() && tit->second.kind == Value::Kind::Str)
            throw RuntimeError(line, "enum value '" + tit->second.s + "' fields use dot access, e.g. value." +
                                         idx.s + " — not value[\"" + idx.s + "\"]");
        if (isSetMap(obj))
            throw RuntimeError(line, "a set cannot be indexed — use contains(s, x) or repeat x in s");
        auto it = obj.map->find(idx.s);
        if (it == obj.map->end()) return Value::Nil();
        return it->second;
    }
    throw TypeMismatchError(line, "cannot index value of type " + typeName(obj));
}

static void indexSet(Value& obj, const Value& idx, const Value& val, int line) {
    if (obj.kind == Value::Kind::Tensor) {
        TensorData& t = *obj.tensor;
        if (t.shape.empty())
            throw RuntimeError(line, "a scalar tensor cannot be index-assigned");
        long long i = indexValue(idx, line, "tensor");
        long long n = t.shape[0];
        if (i < 0) i += n;
        if (i < 0 || i >= n)
            throw RuntimeError(line, "tensor index out of bounds for shape " +
                                         tensorShapeText(t.shape));
        long long block = tensorNumel(t.shape) / (n == 0 ? 1 : n);
        if (t.shape.size() == 1) {
            if (!isNumeric(val))
                throw RuntimeError(line, "assigning into a 1-D tensor expects a number, got " +
                                             typeName(val));
            t.data[static_cast<size_t>(i)] = numericToDouble(val);
            return;
        }
        const TensorData& src = needTensor(val, "tensor row assignment", line);
        std::vector<long long> want(t.shape.begin() + 1, t.shape.end());
        if (src.shape != want)
            throw RuntimeError(line, "tensor row shape mismatch: this tensor needs a row of shape " +
                                         tensorShapeText(want) + ", got " +
                                         tensorShapeText(src.shape));
        std::copy(src.data.begin(), src.data.end(), t.data.begin() + i * block);
        return;
    }
    if (obj.kind == Value::Kind::Arr) {
        long long i = indexValue(idx, line, "array");
        long long n = static_cast<long long>(obj.arr->size());
        if (i < 0) i += n;
        if (i < 0 || i >= n) throw RuntimeError(line, "array index out of bounds (valid indices are 0 .. length-1, or negative from the end)");
        (*obj.arr)[static_cast<size_t>(i)] = val;
        return;
    }
    if (obj.kind == Value::Kind::Map) {
        if (idx.kind != Value::Kind::Str) throw RuntimeError(line, "map key must be a string");
        // Index assignment must not bypass record field/type checks or
        // corrupt a set / enum payload's internal shape.
        auto rit = obj.map->find("__record");
        if (rit != obj.map->end() && rit->second.kind == Value::Kind::Str)
            throw RuntimeError(line, "record '" + rit->second.s + "' fields use dot access, e.g. value." +
                                         idx.s + " <- ... — not value[\"" + idx.s + "\"] <- ...");
        auto tit = obj.map->find("__tag");
        if (tit != obj.map->end() && tit->second.kind == Value::Kind::Str)
            throw RuntimeError(line, "enum value '" + tit->second.s + "' cannot be changed — make a new one instead");
        if (isSetMap(obj))
            throw RuntimeError(line, "a set cannot be index-assigned — use set_add(s, x) / set_remove(s, x)");
        (*obj.map)[idx.s] = val;
        return;
    }
    throw RuntimeError(line, "cannot index-assign value of type " + typeName(obj));
}

// ---------------------------------------------------------------------------
// Expression evaluation
// ---------------------------------------------------------------------------
Value LiteralExpr::eval(const EnvPtr&, Interpreter&) { return value; }

Value VarExpr::eval(const EnvPtr& env, Interpreter&) {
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
static void assignIndexTarget(IndexExpr* ie, const EnvPtr& env, Interpreter& I,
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
static bool evalPlus(Interpreter& I, const Value& a, const Value& b, int line, Value& out) {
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

Value AssignExpr::eval(const EnvPtr& env, Interpreter& I) {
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
                throw RuntimeError(line, "cannot assign to immutable variable '" + ve->name + "'");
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

Value BinaryExpr::eval(const EnvPtr& env, Interpreter& I) {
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

Value UnaryExpr::eval(const EnvPtr& env, Interpreter& I) {
    Value v = operand->eval(env, I);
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

Value MustExpr::eval(const EnvPtr& env, Interpreter& I) {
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

static void syncModuleMap(Value& obj, Interpreter& I);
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

Value CallExpr::eval(const EnvPtr& env, Interpreter& I) {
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
static void syncModuleMap(Value& obj, Interpreter& I) {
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
static bool isInternalKey(const std::string& k) {
    return k == "__set" || k == "__record" || k == "__record_id" ||
           k == "__record_token" || k == "__tag" || k == "__enum" ||
           k == "__module" || k == "__channel" || k == "__sqlite" ||
           k == "__enum_token";
}
static bool isShapedMap(const Value& v) {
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
                         Interpreter& I, Value& out) {
    if (obj.kind != Value::Kind::Map) return false;
    auto mit = obj.map->find("__module");
    if (mit == obj.map->end() || mit->second.kind != Value::Kind::Str) return false;
    auto cit = I.moduleCache.find(mit->second.s);
    if (cit == I.moduleCache.end()) return false;
    if (!name.empty() && name[0] == '_') { out = Value::Nil(); return true; }
    auto vit = cit->second->vars.find(name);
    out = vit == cit->second->vars.end() ? Value::Nil() : vit->second;
    return true;
}

Value IndexExpr::eval(const EnvPtr& env, Interpreter& I) {
    Value obj = object->eval(env, I);
    Value idx = index->eval(env, I);
    if (idx.kind == Value::Kind::Str) {
        Value member;
        if (moduleMember(obj, idx.s, I, member)) return member;
    }
    syncModuleMap(obj, I);
    return indexGet(obj, idx, line);
}

Value FieldExpr::eval(const EnvPtr& env, Interpreter& I) {
    Value obj = object->eval(env, I);
    {
        Value member;
        if (moduleMember(obj, field, I, member)) return member;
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

Value SliceExpr::eval(const EnvPtr& env, Interpreter& I) {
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
        auto uchars = utf8Chars(obj.s);
        long long n = static_cast<long long>(uchars.size());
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
                if (i >= 0 && i < n) out += uchars[static_cast<size_t>(i)];
        } else {
            for (long long i = s; i > e; i += stepVal)
                if (i >= 0 && i < n) out += uchars[static_cast<size_t>(i)];
        }
        return Value::Str(out);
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
    throw RuntimeError(line, "slice expects array, string, or tensor");
}

Value IsExpr::eval(const EnvPtr& env, Interpreter& I) {
    Value v = operand->eval(env, I);

    // Readable emptiness checks: x is empty / x is not empty
    if (this->typeName == "empty" || this->typeName == "not_empty") {
        bool emp = false;
        if (v.kind == Value::Kind::Nil) emp = true;
        else if (v.kind == Value::Kind::Str) emp = v.s.empty();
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
                                     "bigint", "decimal", "flow"};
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
                                     "num, bigint, decimal, str, bool, arr, map, set, range, fn, nil, tensor, flow (or a record/enum you declared); " +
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

static bool validFormatSpec(const std::string& spec, std::string& err) {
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

static std::string formatWithSpec(const Value& v, const std::string& specText, int line) {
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

Value StringInterpExpr::eval(const EnvPtr& env, Interpreter& I) {
    std::string out;
    for (const auto& p : parts) {
        if (p.isLiteral) out += p.text;
        else if (!p.spec.empty()) out += formatWithSpec(p.expr->eval(env, I), p.spec, line);
        else out += p.expr->eval(env, I).toString(false);
    }
    return Value::Str(out);
}

Value DestructureGetExpr::eval(const EnvPtr& env, Interpreter& I) {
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

Value PeekExpr::eval(const EnvPtr& env, Interpreter& I) {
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

Value RangeExpr::eval(const EnvPtr& env, Interpreter& I) {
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

Value PipeExpr::eval(const EnvPtr& env, Interpreter& I) {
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
static bool patternIsCatchAll(const Pattern& p) {
    if (p.kind == Pattern::PKind::Wildcard || p.kind == Pattern::PKind::Binding) return true;
    if (p.kind == Pattern::PKind::Or)
        for (const auto& e : p.elems) if (patternIsCatchAll(e)) return true;
    return false;
}
static bool patternCoversVariant(const Pattern& p, const std::string& tag, size_t arity) {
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
    std::string tag;
    if (p.kind == Pattern::PKind::EnumData) tag = p.enumTag;
    else if (p.kind == Pattern::PKind::Literal && p.literal.kind == Value::Kind::Str) tag = p.literal.s;
    else return;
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
static std::string describePattern(const Pattern& p) {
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
static std::string matchExhaustivenessError(const std::vector<MatchArm>& arms,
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
    if (p.kind == Pattern::PKind::EnumData) {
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

Value MatchExpr::eval(const EnvPtr& env, Interpreter& I) {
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

Value ArrayExpr::eval(const EnvPtr& env, Interpreter& I) {
    I.tailArmed = false;
    auto v = gcMake<std::vector<Value>>(GcKind::Arr);
    for (const auto& e : elems) {
        Value val = e.expr->eval(env, I);
        if (e.spread) {
            if (val.kind == Value::Kind::Arr) {
                for (const auto& x : *val.arr) v->push_back(x);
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
                throw RuntimeError(line, "spread expects array, set, range, tensor or flow");
            }
        } else {
            v->push_back(val);
        }
    }
    return Value::Arr(v);
}

Value MapExpr::eval(const EnvPtr& env, Interpreter& I) {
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

Value SetLiteralExpr::eval(const EnvPtr& env, Interpreter& I) {
    I.tailArmed = false;
    auto m = gcMake<std::map<std::string, Value>>(GcKind::Map);
    (*m)["__set"] = Value::Str(setToken());
    for (const auto& e : elems) {
        Value v = e->eval(env, I);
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

Value CompExpr::eval(const EnvPtr& env, Interpreter& I) {
    I.tailArmed = false;
    auto list = gcMake<std::vector<Value>>(GcKind::Arr);
    auto map = gcMake<std::map<std::string, Value>>(GcKind::Map);
    if (kind == 2) (*map)["__set"] = Value::Str(setToken());
    std::function<void(size_t, const EnvPtr&)> walk = [&](size_t ci, const EnvPtr& scope) {
        if (ci == clauses.size()) {
            Value v = valueExpr->eval(scope, I);
            if (kind == 0) list->push_back(v);
            else if (kind == 2) (*map)[setKey(v)] = snapshotValue(v);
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

Value LambdaExpr::eval(const EnvPtr& env, Interpreter& I) {
    auto fn = gcMake<Function>(GcKind::Func);
    if (!I.fileStack.empty()) fn->sourceFile = I.fileStack.back();
    fn->name = "<lambda>";
    fn->params = params;
    fn->returnType = returnType;
    fn->needs = needs;
    fn->promises = promises;
    fn->body = body;
    fn->closure = env;
    gcRegisterEnvChain(env);
    return Value::Func(fn);
}

Value TernaryExpr::eval(const EnvPtr& env, Interpreter& I) {
    bool tail = I.tailArmed; I.tailArmed = false;
    bool c = truthy(cond->eval(env, I));
    I.tailArmed = tail;
    Value r = c ? thenE->eval(env, I) : elseE->eval(env, I);
    I.tailArmed = false;
    return r;
}

// ---------------------------------------------------------------------------
// Statement execution
// ---------------------------------------------------------------------------
// Evaluate one contract clause. A clause must answer true or false:
// anything else (or an error while evaluating) is a broken clause, and
// the caller of this helper blames whoever wrote the clause — for a
// `needs` that is false the caller is blamed, for a `needs` that
// cannot even be evaluated the function that wrote it is.
static bool evalContractClause(const ContractClause& clause, const EnvPtr& env,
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
[[noreturn]] static void rethrowWithDefer(std::exception_ptr orig,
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
                           " (also, a defer failed: " + extra + ")");
    } catch (const ErrorSignal& e) {
        throw ErrorSignal{Value::Str(e.value.toString(false) +
                           " (also, a defer failed: " + extra + ")"), e.line};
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

Value BlockStmt::exec(const EnvPtr& env, Interpreter& I) {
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

Value ExprStmt::exec(const EnvPtr& env, Interpreter& I) {
    return expr->eval(env, I);
}

Value BindStmt::exec(const EnvPtr& env, Interpreter& I) {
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
        Value obj = fe->object->eval(env, I);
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
                    if (df.first == fe->field) { declared = true; checkType(v, df.second, line, env, I); }
                }
                if (!declared)
                    throw RuntimeError(line, "record '" + rit->second.s + "' has no field '" + fe->field + "'");
            } else if (!obj.map->count(fe->field)) {
                throw RuntimeError(line, "record '" + rit->second.s + "' has no field '" + fe->field + "'");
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
        if (recordType && !recordType->always.empty()) {
            // Tentative assignment: if the new value breaks the
            // record's `always`, put the old value back — a failed
            // assignment must never leave a broken record behind.
            auto oldIt = obj.map->find(fe->field);
            bool hadOld = oldIt != obj.map->end();
            Value oldValue = hadOld ? oldIt->second : Value::Nil();
            (*obj.map)[fe->field] = v;
            try {
                I.checkRecordAlways(recordType, obj, line);
            } catch (...) {
                if (hadOld) (*obj.map)[fe->field] = oldValue;
                else obj.map->erase(fe->field);
                throw;
            }
            return Value::Nil();
        }
        (*obj.map)[fe->field] = v;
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

Value IfStmt::exec(const EnvPtr& env, Interpreter& I) {
    if (truthy(cond->eval(env, I))) return thenB->exec(env, I);
    if (elseB) return elseB->exec(env, I);
    return Value::Nil();
}

Value WhileStmt::exec(const EnvPtr& env, Interpreter& I) {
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

Value DrawStmt::exec(const EnvPtr& env, Interpreter& I) {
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


Value ForRangeStmt::exec(const EnvPtr& env, Interpreter& I) {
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

Value ForEachStmt::exec(const EnvPtr& env, Interpreter& I) {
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
static void checkDeclaration(const EnvPtr& env, const std::string& name,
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

Value FuncDeclStmt::exec(const EnvPtr& env, Interpreter& I) {
    checkDeclaration(env, name, "function", line);
    auto fn = gcMake<Function>(GcKind::Func);
    fn->name = name;
    fn->params = params;
    fn->returnType = returnType;
    fn->needs = needs;
    fn->promises = promises;
    fn->body = body;
    fn->isFlow = isFlow;
    fn->closure = env;
    gcRegisterEnvChain(env);
    if (!I.fileStack.empty()) fn->sourceFile = I.fileStack.back();
    env->define(name, Value::Func(fn), true);
    env->declKinds[name] = "function";
    return Value::Nil();
}

Value ReturnStmt::exec(const EnvPtr& env, Interpreter& I) {
    // Tail call: `-> f(args);` as the last act of a function reuses the
    // frame (trampoline in Interpreter::call), so tail recursion runs in
    // constant stack. Skipped inside try, where catch must see errors.
    if (value && I.funcDepth > 0 && I.tryDepth == 0) {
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

Value BreakStmt::exec(const EnvPtr&, Interpreter&) {
    throw BreakSignal{};
}

Value ContinueStmt::exec(const EnvPtr&, Interpreter&) {
    throw ContinueSignal{};
}

Value AssertStmt::exec(const EnvPtr& env, Interpreter& I) {
    if (!truthy(cond->eval(env, I))) {
        std::string msg = "assertion failed";
        if (message) msg = message->eval(env, I).toString(false);
        throw RuntimeError(line, msg);
    }
    return Value::Nil();
}

Value DeferStmt::exec(const EnvPtr& env, Interpreter& I) {
    I.defers.push_back({env, body, kind});
    return Value::Nil();
}

Value GiveStmt::exec(const EnvPtr& env, Interpreter& I) {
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
    // (or closes us, which unwinds from exactly here).
    bool close = false;
    {
        std::unique_lock<std::mutex> lk(st->m);
        st->yieldedValue = v;
        st->yielded = true;
        st->resume = false;
        st->state = FlowState::State::Suspended;
        st->cv.notify_all();
        st->cv.wait(lk, [&] { return st->resume; });
        close = st->closeRequested;
        if (close) st->closing = true;
    }
    if (close) throw FlowCloseSignal{};
    return Value::Nil();
}

Value CheckStmt::exec(const EnvPtr& env, Interpreter& I) {
    // Skipped on a normal run: check blocks are tests, not program.
    if (!I.runChecks) return Value::Nil();
    // A check inside a check is just part of the outer check.
    if (I.checkDepth > 0) return body->exec(env, I);
    I.pendingChecks.push_back({name, body, env, line});
    return Value::Nil();
}

Value ThrowStmt::exec(const EnvPtr& env, Interpreter& I) {
    throw ErrorSignal{value->eval(env, I), line};
}

Value TryCatchStmt::exec(const EnvPtr& env, Interpreter& I) {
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

Value RecordDeclStmt::exec(const EnvPtr& env, Interpreter& I) {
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

Value EnumDeclStmt::exec(const EnvPtr& env, Interpreter& I) {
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

Value TraitDeclStmt::exec(const EnvPtr& env, Interpreter& I) {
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
        }
    bool replaced = false;
    for (auto& d : env->traitDecls)
        if (d.first == name) { d.second = td; replaced = true; }
    if (!replaced) env->traitDecls.push_back({name, td});
    env->define(name, Value::Str(name), true);
    env->declKinds[name] = "trait";
    return Value::Nil();
}

Value ImplStmt::exec(const EnvPtr& env, Interpreter& I) {
    static const char* builtins[] = {"num", "bigint", "decimal", "str", "bool",
        "arr", "array", "map", "set", "range", "fn", "function", "nil", "tensor", "any"};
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

Value ImportStmt::exec(const EnvPtr& env, Interpreter& I) {
    EnvPtr mod = I.loadModule(path, line);
    if (!names.empty()) {
        // import { a, b } from "x.vel"
        for (const auto& n : names) {
            if (!n.empty() && n[0] == '_')
                throw RuntimeError(line, "module does not export '" + n +
                                   "' — names starting with _ are private to the module");
            Value* v = mod->lookup(n);
            if (!v)
                throw RuntimeError(line, "module does not export '" + n + "'");
            env->defineAlias(n, mod, n);
        }
    } else if (!asName.empty()) {
        auto m = gcMake<std::map<std::string, Value>>(GcKind::Map);
        for (const auto& kv : mod->vars) {
            if (!kv.first.empty() && kv.first[0] == '_') continue;
            (*m)[kv.first] = kv.second;
        }
        auto pit = I.modulePaths.find(mod.get());
        if (pit != I.modulePaths.end()) (*m)["__module"] = Value::Str(pit->second);
        env->define(asName, Value::Map(m), true);
    } else {
        for (const auto& kv : mod->vars) {
            if (!kv.first.empty() && kv.first[0] == '_') continue;
            env->defineAlias(kv.first, mod, kv.first);
        }
    }
    return Value::Nil();
}

Value RecordConstructExpr::eval(const EnvPtr& env, Interpreter& I) {
    std::shared_ptr<RecordType> rt;
    if (!qualifier.empty()) {
        Value* ns = env->lookup(qualifier);
        if (!ns || ns->kind != Value::Kind::Map || !ns->map->count(typeName))
            throw RuntimeError(line, "namespace '" + qualifier + "' has no record '" + typeName + "'");
        auto mit = ns->map->find("__module");
        if (mit != ns->map->end() && mit->second.kind == Value::Kind::Str) {
            auto cit = I.moduleCache.find(mit->second.s);
            if (cit != I.moduleCache.end()) rt = cit->second->findRecord(typeName);
        }
        if (!rt)
            throw RuntimeError(line, "namespace '" + qualifier + "' has no record '" + typeName + "'");
    } else {
        rt = env->findRecord(typeName);
        if (!rt) {
            throw RuntimeError(line, "unknown record type '" + typeName + "'");
        }
    }
    auto m = gcMake<std::map<std::string, Value>>(GcKind::Map);
    (*m)["__record"] = Value::Str(typeName);
    (*m)["__record_id"] = Value::Num(static_cast<double>(rt->id));
    (*m)["__record_token"] = Value::Str(rt->token);
    // Spread copies first: new User{...ada, role: "admin"} starts from
    // ada's fields; explicit fields after the spread override them.
    for (const auto& sp : spreads) {
        Value src = sp->eval(env, I);
        if (src.kind != Value::Kind::Map || isSetMap(src))
            throw RuntimeError(line, "record spread expects a record or map to copy fields from");
        auto tok = src.map->find("__record_token");
        if (tok != src.map->end() &&
            (tok->second.kind != Value::Kind::Str || tok->second.s != rt->token))
            throw RuntimeError(line, "cannot spread a different record into '" + typeName +
                "' — spread a " + typeName + " (or a plain map with its fields)");
        for (const auto& df : rt->fields) {
            auto fit = src.map->find(df.first);
            if (fit != src.map->end()) (*m)[df.first] = fit->second;
        }
        if (tok == src.map->end())
            for (const auto& kv : *src.map) {
                if (kv.first.size() >= 2 && kv.first[0] == '_' && kv.first[1] == '_') continue;
                bool declared = false;
                for (const auto& df : rt->fields) if (df.first == kv.first) declared = true;
                if (!declared)
                    throw RuntimeError(line, "record '" + typeName + "' has no field '" +
                        kv.first + "' (from the spread map)");
            }
    }
    std::vector<std::string> given;
    for (const auto& f : fields) {
        bool declared = false;
        for (const auto& df : rt->fields) if (df.first == f.first) declared = true;
        if (!declared)
            throw RuntimeError(line, "record '" + typeName + "' has no field '" + f.first + "'");
        for (const auto& g : given)
            if (g == f.first)
                throw RuntimeError(line, "record '" + typeName + "' field '" + f.first + "' was given more than once");
        given.push_back(f.first);
        (*m)[f.first] = f.second->eval(env, I);
    }
    for (const auto& df : rt->fields) {
        auto fit = m->find(df.first);
        if (fit == m->end()) {
            // Field default: evaluated fresh each construction, in the
            // scope where the record was declared.
            ExprPtr def;
            for (const auto& d : rt->defaults) if (d.first == df.first) def = d.second;
            if (!def)
                throw RuntimeError(line, "record '" + typeName + "' is missing field '" + df.first + "'");
            I.noMustDepth++;
            try { (*m)[df.first] = def->eval(rt->declEnv ? rt->declEnv : env, I); }
            catch (...) { I.noMustDepth--; throw; }
            I.noMustDepth--;
            fit = m->find(df.first);
        }
        checkType(fit->second, df.second, line, env, I);
    }
    // Attach methods (shared Function objects; call uses method-self sugar when first param is self)
    for (const auto& meth : rt->methods) {
        auto fv = gcMake<Function>(GcKind::Func, *meth.second);
        fv->closure = env;
        gcRegisterEnvChain(env);
        (*m)[meth.first] = Value::Func(fv);
    }
    Value record = Value::Map(m);
    I.checkRecordAlways(rt, record, line);
    return record;
}

// ---------------------------------------------------------------------------
// Interpreter implementation
// ---------------------------------------------------------------------------
namespace {
struct DepthGuard {
    int& d;
    explicit DepthGuard(int& d) : d(d) { ++d; }
    ~DepthGuard() { --d; }
};
} // namespace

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
            st->th = std::thread(flowRunner, this, st);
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
            throw RuntimeError(line, "could not start flow '" + st->displayName() + "' (thread creation failed)");
        }
    }
    st->cv.notify_all();
    std::exception_ptr error;
    std::vector<std::pair<std::string, int>> frames;
    bool finished = false;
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
    funcDepth++;
    try {
        funcFiles.push_back(&fn->sourceFile);
        try { if (fn->body) fn->body->exec(callEnv, *this); }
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
        for (const auto& s : program) {
            debugHook(s->line, global); s->exec(global, *this);
            if (returning) { returning = false; throw ReturnSignal{returnValue}; }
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


// ---------------------------------------------------------------------------
// Visual art — software canvas + BMP/PPM export (Vela drawing)
// ---------------------------------------------------------------------------
namespace vela_art {
struct RGBA { uint8_t r=0, g=0, b=0, a=255; };
struct Canvas {
    int w = 0, h = 0;
    std::vector<uint8_t> px; // RGBA row-major
    RGBA fill{255,255,255,255};
    RGBA stroke{0,0,0,255};
    double strokeW = 1.0;
    bool doFill = true;
    bool doStroke = true;
    bool active = false;

    void ensure() const {
        if (!active || w <= 0 || h <= 0)
            throw RuntimeError(0, "no canvas — call canvas(width, height) first");
    }
    void resize(int nw, int nh) {
        if (nw <= 0 || nh <= 0 || nw > 8192 || nh > 8192)
            throw RuntimeError(0, "canvas size must be 1..8192");
        w = nw; h = nh;
        px.assign(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u, 255);
        // default clear white-ish dark ground will be set by ground()
        for (size_t i = 0; i < px.size(); i += 4) {
            px[i] = 20; px[i+1] = 20; px[i+2] = 28; px[i+3] = 255;
        }
        active = true;
    }
    size_t idx(int x, int y) const {
        return (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4u;
    }
    void blend(int x, int y, RGBA c) {
        if (x < 0 || y < 0 || x >= w || y >= h) return;
        size_t i = idx(x, y);
        if (c.a >= 255) {
            px[i] = c.r; px[i+1] = c.g; px[i+2] = c.b; px[i+3] = 255;
            return;
        }
        float a = c.a / 255.f;
        float ia = 1.f - a;
        px[i]   = static_cast<uint8_t>(c.r * a + px[i]   * ia);
        px[i+1] = static_cast<uint8_t>(c.g * a + px[i+1] * ia);
        px[i+2] = static_cast<uint8_t>(c.b * a + px[i+2] * ia);
        px[i+3] = 255;
    }
    void clear(RGBA c) {
        ensure();
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                size_t i = idx(x, y);
                px[i]=c.r; px[i+1]=c.g; px[i+2]=c.b; px[i+3]=255;
            }
    }
    void setPixel(int x, int y, RGBA c) { blend(x, y, c); }

    void drawLine(int x0, int y0, int x1, int y1, RGBA c, int thickness) {
        auto plot = [&](int x, int y) {
            if (thickness <= 1) { setPixel(x, y, c); return; }
            int r = thickness / 2;
            for (int dy = -r; dy <= r; dy++)
                for (int dx = -r; dx <= r; dx++)
                    if (dx*dx + dy*dy <= r*r + r) setPixel(x+dx, y+dy, c);
        };
        int dx = std::abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
        int dy = -std::abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
        int err = dx + dy;
        while (true) {
            plot(x0, y0);
            if (x0 == x1 && y0 == y1) break;
            int e2 = 2 * err;
            if (e2 >= dy) { err += dy; x0 += sx; }
            if (e2 <= dx) { err += dx; y0 += sy; }
        }
    }
    void fillRect(int x, int y, int bw, int bh, RGBA c) {
        for (int j = 0; j < bh; j++)
            for (int i = 0; i < bw; i++)
                setPixel(x + i, y + j, c);
    }
    void strokeRect(int x, int y, int bw, int bh, RGBA c, int t) {
        drawLine(x, y, x+bw-1, y, c, t);
        drawLine(x, y+bh-1, x+bw-1, y+bh-1, c, t);
        drawLine(x, y, x, y+bh-1, c, t);
        drawLine(x+bw-1, y, x+bw-1, y+bh-1, c, t);
    }
    void fillCircle(int cx, int cy, int rad, RGBA c) {
        if (rad < 0) return;
        int r2 = rad * rad;
        for (int y = -rad; y <= rad; y++)
            for (int x = -rad; x <= rad; x++)
                if (x*x + y*y <= r2) setPixel(cx+x, cy+y, c);
    }
    void fillEllipse(int cx, int cy, int rw, int rh, RGBA c) {
        if (rw <= 0 || rh <= 0) return;
        for (int y = -rh; y <= rh; y++)
            for (int x = -rw; x <= rw; x++) {
                double nx = double(x) / rw, ny = double(y) / rh;
                if (nx*nx + ny*ny <= 1.0) setPixel(cx+x, cy+y, c);
            }
    }
    void strokeEllipse(int cx, int cy, int rw, int rh, RGBA c, int t) {
        if (rw <= 0 || rh <= 0) return;
        int outer = std::max(1, t);
        for (int y = -rh - outer; y <= rh + outer; y++)
            for (int x = -rw - outer; x <= rw + outer; x++) {
                double nx = double(x) / rw, ny = double(y) / rh;
                double d = nx*nx + ny*ny;
                double nx2 = double(x) / (rw + outer), ny2 = double(y) / (rh + outer);
                double dout = nx2*nx2 + ny2*ny2;
                if (d > 1.0 && dout <= 1.0) setPixel(cx+x, cy+y, c);
            }
    }
    void strokeCircle(int cx, int cy, int rad, RGBA c, int t) {
        if (rad <= 0) { setPixel(cx, cy, c); return; }
        // ring between rad-t/2 and rad+t/2
        int outer = rad + std::max(0, t/2);
        int inner = std::max(0, rad - std::max(1, t/2));
        int o2 = outer*outer, i2 = inner*inner;
        for (int y = -outer; y <= outer; y++)
            for (int x = -outer; x <= outer; x++) {
                int d = x*x + y*y;
                if (d <= o2 && d >= i2) setPixel(cx+x, cy+y, c);
            }
    }
    void fillTriangle(int x0,int y0,int x1,int y1,int x2,int y2, RGBA c) {
        // barycentric bounding box
        int minx = std::min({x0,x1,x2}), maxx = std::max({x0,x1,x2});
        int miny = std::min({y0,y1,y2}), maxy = std::max({y0,y1,y2});
        auto area = [](int ax,int ay,int bx,int by,int cx,int cy) {
            return (bx-ax)*(cy-ay) - (by-ay)*(cx-ax);
        };
        int A = area(x0,y0,x1,y1,x2,y2);
        if (A == 0) return;
        for (int y = miny; y <= maxy; y++)
            for (int x = minx; x <= maxx; x++) {
                int a0 = area(x1,y1,x2,y2,x,y);
                int a1 = area(x2,y2,x0,y0,x,y);
                int a2 = area(x0,y0,x1,y1,x,y);
                if ((A > 0 && a0 >= 0 && a1 >= 0 && a2 >= 0) ||
                    (A < 0 && a0 <= 0 && a1 <= 0 && a2 <= 0))
                    setPixel(x, y, c);
            }
    }
};

static Canvas g;

static RGBA parseColor(const Value& v);
static RGBA colorFromArgs(const std::vector<Value>& args, const char* ctx) {
    if (args.size() == 1) return parseColor(args[0]);
    if (args.size() == 3 || args.size() == 4) {
        auto ch = [&](size_t i) {
            if (args[i].kind != Value::Kind::Num)
                throw RuntimeError(0, std::string(ctx) + " expects numbers for r,g,b components");
            return static_cast<uint8_t>(std::max(0.0, std::min(255.0, args[i].n)));
        };
        uint8_t a = 255;
        if (args.size() == 4) a = ch(3);
        return RGBA{ch(0), ch(1), ch(2), a};
    }
    throw RuntimeError(0, std::string(ctx) + " expects color string, gray, [r,g,b], or r,g,b[,a]");
}
static RGBA parseColor(const Value& v) {
    if (v.kind == Value::Kind::Num) {
        int g = static_cast<int>(std::max(0.0, std::min(255.0, v.n)));
        return RGBA{static_cast<uint8_t>(g),static_cast<uint8_t>(g),static_cast<uint8_t>(g),255};
    }
    if (v.kind == Value::Kind::Arr && v.arr && v.arr->size() >= 3) {
        auto ch = [&](size_t i) {
            double n = (*v.arr)[i].kind == Value::Kind::Num ? (*v.arr)[i].n : 0;
            return static_cast<uint8_t>(std::max(0.0, std::min(255.0, n)));
        };
        uint8_t a = 255;
        if (v.arr->size() >= 4) a = ch(3);
        return RGBA{ch(0),ch(1),ch(2),a};
    }
    if (v.kind != Value::Kind::Str)
        throw RuntimeError(0, "color expects \"#rrggbb\", gray number, or [r,g,b]");
    std::string s = v.s;
    if (!s.empty() && s[0] == '#') s = s.substr(1);
    auto hex = [](char c) -> int {
        if (c >= '0' && c <= '9') return c-'0';
        if (c >= 'a' && c <= 'f') return c-'a'+10;
        if (c >= 'A' && c <= 'F') return c-'A'+10;
        return 0;
    };
    if (s.size() == 3) {
        int r = hex(s[0])*17, g = hex(s[1])*17, b = hex(s[2])*17;
        return RGBA{static_cast<uint8_t>(r),static_cast<uint8_t>(g),static_cast<uint8_t>(b),255};
    }
    if (s.size() >= 6) {
        int r = hex(s[0])*16+hex(s[1]);
        int g = hex(s[2])*16+hex(s[3]);
        int b = hex(s[4])*16+hex(s[5]);
        int a = 255;
        if (s.size() >= 8) a = hex(s[6])*16+hex(s[7]);
        return RGBA{static_cast<uint8_t>(r),static_cast<uint8_t>(g),static_cast<uint8_t>(b),static_cast<uint8_t>(a)};
    }
    throw RuntimeError(0, "bad color string (use #rgb or #rrggbb)");
}

static int iNum(const Value& v, const char* ctx) {
    if (v.kind != Value::Kind::Num) throw RuntimeError(0, std::string(ctx) + " expects numbers");
    return static_cast<int>(std::lround(v.n));
}

static bool saveBMP(const std::string& path) {
    g.ensure();
    int w = g.w, h = g.h;
    int rowSize = (w * 3 + 3) & ~3;
    int dataSize = rowSize * h;
    int fileSize = 54 + dataSize;
    std::ofstream out(path, std::ios::binary);
    if (!out) return false;
    auto u16 = [&](uint16_t v) { out.put(char(v & 255)); out.put(char((v>>8)&255)); };
    auto u32 = [&](uint32_t v) {
        out.put(char(v & 255)); out.put(char((v>>8)&255));
        out.put(char((v>>16)&255)); out.put(char((v>>24)&255));
    };
    out.put('B'); out.put('M');
    u32(fileSize); u32(0); u32(54);
    u32(40); u32(w); u32(h);
    u16(1); u16(24); u32(0); u32(dataSize);
    u32(2835); u32(2835); u32(0); u32(0);
    std::vector<char> row(rowSize, 0);
    for (int y = h - 1; y >= 0; y--) {
        for (int x = 0; x < w; x++) {
            size_t i = g.idx(x, y);
            row[x*3+0] = char(g.px[i+2]); // B
            row[x*3+1] = char(g.px[i+1]); // G
            row[x*3+2] = char(g.px[i+0]); // R
        }
        out.write(row.data(), rowSize);
    }
    return bool(out);
}

static bool savePPM(const std::string& path) {
    g.ensure();
    std::ofstream out(path, std::ios::binary);
    if (!out) return false;
    out << "P6\n" << g.w << " " << g.h << "\n255\n";
    for (int y = 0; y < g.h; y++)
        for (int x = 0; x < g.w; x++) {
            size_t i = g.idx(x, y);
            out.put(char(g.px[i])); out.put(char(g.px[i+1])); out.put(char(g.px[i+2]));
        }
    return bool(out);
}
} // namespace vela_art

// ---------------------------------------------------------------------------
// Safe regex engine (Thompson NFA / Pike VM).
//
// std::regex backtracks: re_match("^(a+)+$", "aaaa...b") hangs for
// minutes on a 30-char string (measured 2026-12-23). This engine runs
// in time linear in the text length for every pattern, so no pattern
// can hang a Vela program. Supported: literals, ., ^, $, character
// classes [a-z] [^...], escapes \d \D \w \W \s \S \n \t \r and
// escaped punctuation, capturing groups (...), non-capturing (?:...),
// alternation |, quantifiers * + ? {m} {m,} {m,n} with lazy forms
// (*? +? ?? {m,n}?). Backreferences and lookaround are rejected with
// a clear error: they are exactly what makes backtracking explode.
// Matching is by Unicode code point; positions are character
// positions, like substr/index_of everywhere else in Vela.
// ---------------------------------------------------------------------------
namespace vela_re {
struct ReError { std::string msg; };
// Character set over Unicode code points, as inclusive ranges.
struct CharSet {
    std::vector<std::pair<int,int>> ranges;
    void add(int lo, int hi) { ranges.push_back({lo, hi}); }
    void addOne(int cp) { add(cp, cp); }
    void unite(const CharSet& o) {
        ranges.insert(ranges.end(), o.ranges.begin(), o.ranges.end());
    }
    bool test(int cp) const {
        for (auto& r : ranges) if (cp >= r.first && cp <= r.second) return true;
        return false;
    }
    CharSet negated() const {
        std::vector<std::pair<int,int>> sorted = ranges;
        std::sort(sorted.begin(), sorted.end());
        CharSet out; int next = 0;
        for (auto& r : sorted) {
            if (r.first > next) out.add(next, r.first - 1);
            next = std::max(next, r.second + 1);
        }
        if (next <= 0x10FFFF) out.add(next, 0x10FFFF);
        return out;
    }
};
static std::vector<int> decodeUtf8(const std::string& s) {
    std::vector<int> out;
    size_t i = 0;
    while (i < s.size()) {
        unsigned char c = (unsigned char)s[i];
        int len = 1, cp = c;
        if ((c & 0xE0) == 0xC0) { len = 2; cp = c & 0x1F; }
        else if ((c & 0xF0) == 0xE0) { len = 3; cp = c & 0x0F; }
        else if ((c & 0xF8) == 0xF0) { len = 4; cp = c & 0x07; }
        if (len > 1) {
            bool ok = i + (size_t)len <= s.size();
            if (ok) for (int k = 1; k < len; k++)
                if (((unsigned char)s[i+k] & 0xC0) != 0x80) ok = false;
            if (!ok) { len = 1; cp = c; }
            else for (int k = 1; k < len; k++)
                cp = (cp << 6) | ((unsigned char)s[i+k] & 0x3F);
        }
        out.push_back(cp);
        i += len;
    }
    return out;
}
struct Node {
    enum Kind { Empty, CharClass, AssertStart, AssertEnd, Concat, Alt, Repeat, Group } kind = Empty;
    CharSet cls;
    std::vector<std::shared_ptr<Node>> kids;
    std::shared_ptr<Node> child;
    int mn = 0, mx = 0; bool greedy = true; int group = 0;
};
using NodePtr = std::shared_ptr<Node>;
static NodePtr mk(Node::Kind k) { auto n = std::make_shared<Node>(); n->kind = k; return n; }
static CharSet classFor(int c) {
    CharSet b;
    switch (c) {
        case 'd': case 'D': b.add('0','9'); break;
        case 'w': case 'W': b.add('a','z'); b.add('A','Z'); b.add('0','9'); b.addOne('_'); break;
        case 's': case 'S': for (int s : {' ','\t','\n','\r','\f','\v'}) b.addOne(s); break;
    }
    if (c=='D'||c=='W'||c=='S') return b.negated();
    return b;
}
struct Parser {
    std::vector<int> p; size_t i = 0; int groups = 0; int depth = 0;
    explicit Parser(const std::string& pat) : p(decodeUtf8(pat)) {}
    [[noreturn]] void fail(const std::string& m) { throw ReError{m}; }
    int peek() { return i < p.size() ? p[i] : 0; }
    int get() { return i < p.size() ? p[i++] : 0; }
    NodePtr parseAlt() {
        auto first = parseConcat();
        if (peek() != '|') return first;
        auto alt = mk(Node::Alt); alt->kids.push_back(first);
        while (peek() == '|') { i++; alt->kids.push_back(parseConcat()); }
        return alt;
    }
    NodePtr parseConcat() {
        auto cat = mk(Node::Concat);
        while (i < p.size() && peek() != '|' && peek() != ')')
            cat->kids.push_back(parseRepeat());
        if (cat->kids.empty()) return mk(Node::Empty);
        if (cat->kids.size() == 1) return cat->kids[0];
        return cat;
    }
    NodePtr parseRepeat() {
        auto atom = parseAtom();
        int wraps = 0;
        while (true) {
            if (++wraps > 500) fail("regex is nested too deeply (over 500 quantifiers) — simplify the pattern");
            int c = peek();
            int mn, mx;
            if (c == '*') { i++; mn = 0; mx = -1; }
            else if (c == '+') { i++; mn = 1; mx = -1; }
            else if (c == '?') { i++; mn = 0; mx = 1; }
            else if (c == '{') {
                size_t save = i; i++;
                std::string a, b; bool comma = false;
                while (peek() >= '0' && peek() <= '9') a += (char)get();
                if (peek() == ',') { comma = true; i++; while (peek() >= '0' && peek() <= '9') b += (char)get(); }
                if (peek() != '}' || a.empty()) { i = save; break; }
                i++;
                mn = std::stoi(a);
                mx = comma ? (b.empty() ? -1 : std::stoi(b)) : mn;
                if (mx >= 0 && mx < mn) fail("regex repeat {" + a + "," + b + "} has max smaller than min");
                if (mn > 1000 || mx > 1000) fail("regex repeat count over 1000 is not supported");
            } else break;
            if (atom->kind == Node::AssertStart || atom->kind == Node::AssertEnd)
                fail("regex quantifier cannot follow ^ or $");
            auto rep = mk(Node::Repeat);
            rep->child = atom; rep->mn = mn; rep->mx = mx;
            if (peek() == '?') { i++; rep->greedy = false; }
            atom = rep;
        }
        return atom;
    }
    NodePtr charNode(CharSet cls) { auto n = mk(Node::CharClass); n->cls = std::move(cls); return n; }
    NodePtr parseAtom() {
        int c = get();
        if (c == '(') {
            bool capturing = true;
            if (peek() == '?') {
                i++;
                if (peek() == ':') { i++; capturing = false; }
                else fail("regex lookaround / (?...) constructs are not supported — Vela regex is linear-time and has no backtracking; rewrite without lookahead");
            }
            int g = capturing ? ++groups : 0;
            if (++depth > 500) fail("regex is nested too deeply (over 500 groups) — simplify the pattern");
            auto inner = parseAlt();
            depth--;
            if (get() != ')') fail("regex is missing a closing )");
            if (!capturing) return inner;
            auto n = mk(Node::Group); n->group = g; n->child = inner; return n;
        }
        if (c == '[') return parseClass();
        if (c == '.') { CharSet b; b.addOne('\n'); return charNode(b.negated()); }
        if (c == '^') return mk(Node::AssertStart);
        if (c == '$') return mk(Node::AssertEnd);
        if (c == '\\') return parseEscape(false);
        if (c == '*' || c == '+' || c == '?')
            fail(std::string("regex quantifier '") + (char)c + "' has nothing before it");
        if (c == 0) fail("regex ended unexpectedly");
        CharSet b; b.addOne(c); return charNode(b);
    }
    NodePtr parseEscape(bool inClass) {
        int c = get();
        if (c == 0) fail("regex ends with a lone backslash");
        if (c=='d'||c=='D'||c=='w'||c=='W'||c=='s'||c=='S') return charNode(classFor(c));
        if (c >= '1' && c <= '9')
            fail("regex backreferences (\\" + std::string(1,(char)c) + ") are not supported — Vela regex is linear-time; match the text directly instead");
        CharSet b;
        switch (c) {
            case 'n': b.addOne('\n'); break;
            case 't': b.addOne('\t'); break;
            case 'r': b.addOne('\r'); break;
            case 'f': b.addOne('\f'); break;
            case 'v': b.addOne('\v'); break;
            case '0': b.addOne(0); break;
            case 'b': case 'B':
                if (!inClass) fail("regex word-boundary \\b is not supported yet");
                b.addOne('\b'); break;
            default:
                if (c < 128 && isalnum(c)) fail(std::string("unknown regex escape \\") + (char)c);
                b.addOne(c); break;
        }
        return charNode(b);
    }
    NodePtr parseClass() {
        bool neg = false;
        if (peek() == '^') { neg = true; i++; }
        CharSet b;
        bool first = true;
        while (true) {
            if (i >= p.size()) fail("regex character class [ is missing a closing ]");
            if (peek() == ']' && !first) { i++; break; }
            first = false;
            CharSet lo;
            int loCh = -1;
            if (peek() == '\\') {
                i++;
                int e = peek();
                if (e=='d'||e=='D'||e=='w'||e=='W'||e=='s'||e=='S') { lo = classFor(get()); }
                else { auto n = parseEscape(true); lo = n->cls;
                       if (lo.ranges.size() == 1 && lo.ranges[0].first == lo.ranges[0].second)
                           loCh = lo.ranges[0].first; }
            } else {
                loCh = get(); lo.addOne(loCh);
            }
            if (loCh >= 0 && peek() == '-' && i + 1 < p.size() && p[i+1] != ']') {
                i++;
                int hiCh;
                if (peek() == '\\') { i++; auto n = parseEscape(true); hiCh = -1;
                    if (n->cls.ranges.size() == 1 && n->cls.ranges[0].first == n->cls.ranges[0].second)
                        hiCh = n->cls.ranges[0].first;
                    if (hiCh < 0) fail("regex class range needs single characters on both sides of -");
                } else hiCh = get();
                if (hiCh < loCh) fail("regex class range is backwards (start after end)");
                b.add(loCh, hiCh);
            } else b.unite(lo);
        }
        if (neg) b = b.negated();
        return charNode(b);
    }
};
struct Inst {
    enum Op { CharClass, Split, Jmp, Save, AssertStart, AssertEnd, Match } op;
    CharSet cls{}; int x = -1, y = -1; int slot = 0;
};
struct Frag { int start; std::vector<std::pair<int,int>> outs; };
struct Compiler {
    std::vector<Inst> prog;
    int emit(Inst in) {
        if (prog.size() > 20000) throw ReError{"regex is too large (over 20000 states)"};
        prog.push_back(std::move(in)); return (int)prog.size() - 1;
    }
    void patch(const std::vector<std::pair<int,int>>& outs, int target) {
        for (auto& o : outs) (o.second == 0 ? prog[o.first].x : prog[o.first].y) = target;
    }
    Frag compile(const NodePtr& n) {
        switch (n->kind) {
            case Node::Empty: { Inst in{Inst::Jmp}; int id = emit(in); return {id, {{id,0}}}; }
            case Node::CharClass: { Inst in{Inst::CharClass}; in.cls = n->cls; int id = emit(in); return {id, {{id,0}}}; }
            case Node::AssertStart: { Inst in{Inst::AssertStart}; int id = emit(in); return {id, {{id,0}}}; }
            case Node::AssertEnd: { Inst in{Inst::AssertEnd}; int id = emit(in); return {id, {{id,0}}}; }
            case Node::Concat: {
                Frag cur = compile(n->kids[0]);
                int start = cur.start;
                for (size_t k = 1; k < n->kids.size(); k++) {
                    Frag nxt = compile(n->kids[k]);
                    patch(cur.outs, nxt.start); cur = nxt;
                }
                return {start, cur.outs};
            }
            case Node::Alt: {
                Frag acc = compile(n->kids[0]);
                for (size_t k = 1; k < n->kids.size(); k++) {
                    Frag nxt = compile(n->kids[k]);
                    Inst sp{Inst::Split}; sp.x = acc.start; sp.y = nxt.start;
                    int id = emit(sp);
                    std::vector<std::pair<int,int>> outs = acc.outs;
                    outs.insert(outs.end(), nxt.outs.begin(), nxt.outs.end());
                    acc = {id, outs};
                }
                return acc;
            }
            case Node::Group: {
                Inst s1{Inst::Save}; s1.slot = 2 * n->group; int a = emit(s1);
                Frag inner = compile(n->child);
                prog[a].x = inner.start;
                Inst s2{Inst::Save}; s2.slot = 2 * n->group + 1; int b = emit(s2);
                patch(inner.outs, b);
                return {a, {{b,0}}};
            }
            case Node::Repeat: return compileRepeat(n);
        }
        return {0, {}};
    }
    Frag star(const NodePtr& child, bool greedy) {
        Frag inner = compile(child);
        Inst sp{Inst::Split};
        sp.x = greedy ? inner.start : -1;
        sp.y = greedy ? -1 : inner.start;
        int id = emit(sp);
        patch(inner.outs, id);
        return {id, {{id, greedy ? 1 : 0}}};
    }
    Frag quest(const NodePtr& child, bool greedy) {
        Frag inner = compile(child);
        Inst sp{Inst::Split};
        sp.x = greedy ? inner.start : -1;
        sp.y = greedy ? -1 : inner.start;
        int id = emit(sp);
        auto outs = inner.outs; outs.push_back({id, greedy ? 1 : 0});
        return {id, outs};
    }
    Frag compileRepeat(const NodePtr& n) {
        std::vector<Frag> parts;
        for (int k = 0; k < n->mn; k++) parts.push_back(compile(n->child));
        if (n->mx < 0) {
            if (n->mn == 0) return star(n->child, n->greedy);
            parts.push_back(star(n->child, n->greedy));
        } else {
            for (int k = n->mn; k < n->mx; k++) parts.push_back(quest(n->child, n->greedy));
        }
        if (parts.empty()) { Inst in{Inst::Jmp}; int id = emit(in); return {id, {{id,0}}}; }
        int start = parts[0].start;
        for (size_t k = 1; k < parts.size(); k++) patch(parts[k-1].outs, parts[k].start);
        return {start, parts.back().outs};
    }
};
struct Regex {
    std::vector<Inst> prog; int groups = 0;
    explicit Regex(const std::string& pattern) {
        Parser parser(pattern);
        NodePtr ast = parser.parseAlt();
        if (parser.i < parser.p.size())
            throw ReError{"regex has an unmatched ) — check the parentheses"};
        groups = parser.groups;
        Compiler c;
        Inst s0{Inst::Save}; s0.slot = 0; int a = c.emit(s0);
        Frag body = c.compile(ast);
        c.prog[a].x = body.start;
        Inst s1{Inst::Save}; s1.slot = 1; int b = c.emit(s1);
        c.patch(body.outs, b);
        Inst m{Inst::Match}; int mid = c.emit(m);
        c.prog[b].x = mid;
        prog = std::move(c.prog);
    }
    struct Thread { int pc; std::vector<int> caps; };
    void addThread(std::vector<Thread>& list, std::vector<char>& seen,
                   int pc, std::vector<int> caps, int pos, int textLen) const {
        if (pc < 0 || seen[pc]) return;
        seen[pc] = 1;
        const Inst& in = prog[pc];
        switch (in.op) {
            case Inst::Jmp: addThread(list, seen, in.x, caps, pos, textLen); break;
            case Inst::Split:
                addThread(list, seen, in.x, caps, pos, textLen);
                addThread(list, seen, in.y, caps, pos, textLen);
                break;
            case Inst::Save: {
                caps[in.slot] = pos;
                addThread(list, seen, in.x, caps, pos, textLen);
                break;
            }
            case Inst::AssertStart:
                if (pos == 0) addThread(list, seen, in.x, caps, pos, textLen);
                break;
            case Inst::AssertEnd:
                if (pos == textLen) addThread(list, seen, in.x, caps, pos, textLen);
                break;
            default: list.push_back({pc, std::move(caps)}); break;
        }
    }
    // Leftmost-first search at or after character position `from`.
    // Caps are CHARACTER positions (not bytes), like every other
    // string position in Vela.
    std::vector<int> search(const std::string& text, int from = 0) const {
        std::vector<int> cps = decodeUtf8(text);
        int n = (int)cps.size();
        std::vector<Thread> clist, nlist;
        std::vector<int> matched;
        for (int pos = from; pos <= n; pos++) {
            if (matched.empty()) {
                std::vector<char> seen(prog.size(), 0);
                for (auto& t : clist) seen[t.pc] = 1;
                std::vector<int> caps(2 * (groups + 1), -1);
                addThread(clist, seen, 0, caps, pos, n);
            }
            for (size_t ti = 0; ti < clist.size(); ti++) {
                if (prog[clist[ti].pc].op == Inst::Match) {
                    matched = clist[ti].caps;
                    clist.resize(ti);
                    break;
                }
            }
            if (pos == n) break;
            int ch = cps[pos];
            nlist.clear();
            std::vector<char> seen(prog.size(), 0);
            for (auto& t : clist) {
                const Inst& in = prog[t.pc];
                if (in.op == Inst::CharClass && in.cls.test(ch))
                    addThread(nlist, seen, in.x, t.caps, pos + 1, n);
            }
            clist.swap(nlist);
            if (clist.empty() && !matched.empty()) break;
        }
        return matched;
    }
};
} // namespace vela_re

// ---------------------------------------------------------------------------
// SHA-256 (FIPS 180-4), self-contained — no external crypto dependency.
// ---------------------------------------------------------------------------
namespace vela_sha {
static inline uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
static std::string digest(const std::string& data) {
    static const uint32_t K[64] = {
        0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
        0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
        0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
        0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
        0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
        0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
        0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
        0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2};
    uint32_t h[8] = {0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
    std::string msg = data;
    uint64_t bits = (uint64_t)data.size() * 8;
    msg += (char)0x80;
    while (msg.size() % 64 != 56) msg += (char)0;
    for (int i = 7; i >= 0; i--) msg += (char)((bits >> (i * 8)) & 0xff);
    for (size_t off = 0; off < msg.size(); off += 64) {
        uint32_t w[64];
        for (int i = 0; i < 16; i++)
            w[i] = ((uint32_t)(unsigned char)msg[off+4*i] << 24) | ((uint32_t)(unsigned char)msg[off+4*i+1] << 16) |
                   ((uint32_t)(unsigned char)msg[off+4*i+2] << 8) | (uint32_t)(unsigned char)msg[off+4*i+3];
        for (int i = 16; i < 64; i++) {
            uint32_t s0 = rotr(w[i-15],7) ^ rotr(w[i-15],18) ^ (w[i-15] >> 3);
            uint32_t s1 = rotr(w[i-2],17) ^ rotr(w[i-2],19) ^ (w[i-2] >> 10);
            w[i] = w[i-16] + s0 + w[i-7] + s1;
        }
        uint32_t a=h[0],b=h[1],c=h[2],d=h[3],e=h[4],f=h[5],g=h[6],hh=h[7];
        for (int i = 0; i < 64; i++) {
            uint32_t S1 = rotr(e,6) ^ rotr(e,11) ^ rotr(e,25);
            uint32_t ch = (e & f) ^ (~e & g);
            uint32_t t1 = hh + S1 + ch + K[i] + w[i];
            uint32_t S0 = rotr(a,2) ^ rotr(a,13) ^ rotr(a,22);
            uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            uint32_t t2 = S0 + maj;
            hh=g; g=f; f=e; e=d+t1; d=c; c=b; b=a; a=t1+t2;
        }
        h[0]+=a; h[1]+=b; h[2]+=c; h[3]+=d; h[4]+=e; h[5]+=f; h[6]+=g; h[7]+=hh;
    }
    std::string out;
    for (int i = 0; i < 8; i++)
        for (int j = 3; j >= 0; j--) out += (char)((h[i] >> (j * 8)) & 0xff);
    return out;
}
static std::string hex(const std::string& raw) {
    static const char* H = "0123456789abcdef";
    std::string out;
    for (unsigned char c : raw) { out += H[c >> 4]; out += H[c & 15]; }
    return out;
}
static std::string hmac(const std::string& key, const std::string& data) {
    std::string k = key.size() > 64 ? digest(key) : key;
    k.resize(64, 0);
    std::string ipad, opad;
    for (char c : k) { ipad += (char)(c ^ 0x36); opad += (char)(c ^ 0x5c); }
    return digest(opad + digest(ipad + data));
}
} // namespace vela_sha

Interpreter::Interpreter() : rng(std::random_device{}()) {
    builtins = makeEnv();
    global = makeEnv(builtins);

    auto def = [&](const std::string& name,
                   std::function<Value(std::vector<Value>&)> f) {
        auto nf = std::make_shared<NativeFunction>();
        nf->fn = std::move(f);
        builtins->define(name, Value::Native(nf), true);
    };
    // Array-or-flow snapshot for the collection builtins that consume
    // a whole sequence (map/filter/reduce/sum/sorted): a flow is
    // pulled to the end. any/all pull one at a time instead, so they
    // can stop (and close) an endless flow early.
    auto arrOrFlow = [this](const Value& v, const char* what) -> std::vector<Value> {
        if (v.kind == Value::Kind::Arr) return *v.arr;
        if (v.kind == Value::Kind::Flow) {
            std::vector<Value> out;
            Value item;
            while (flowPull(v.flow, 0, item)) out.push_back(item);
            return out;
        }
        throw RuntimeError(0, std::string(what) + " expects an array or a flow");
    };

    def("print", [](std::vector<Value>& args) -> Value {
        for (size_t i = 0; i < args.size(); i++) {
            if (i) std::cout << ' ';
            std::cout << args[i].toString(false);
        }
        std::cout << '\n';
        return Value::Nil();
    });

    def("len", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1) throw RuntimeError(0, "len expects 1 argument");
        const Value& v = args[0];
        if (v.kind == Value::Kind::Str) return Value::Num(static_cast<double>(utf8Len(v.s)));
        if (v.kind == Value::Kind::Arr) return Value::Num(static_cast<double>(v.arr->size()));
        if (v.kind == Value::Kind::Map) {
            Value vv = v;
            if (g_activeInterp) syncModuleMap(vv, *g_activeInterp);
            bool shaped = isShapedMap(vv);
            size_t n = 0;
            for (const auto& kv : *vv.map) {
                if (shaped && isInternalKey(kv.first)) continue;
                // enum payloads store fields twice (number + name)
                if (vv.map->count("__tag") && !kv.first.empty() &&
                    kv.first[0] >= '0' && kv.first[0] <= '9') continue;
                n++;
            }
            return Value::Num(static_cast<double>(n));
        }
        if (v.kind == Value::Kind::Range) {
            return Value::Num(rangeCount(v.rangeStart, v.rangeEnd,
                                         v.rangeStep, v.rangeIncl));
        }
        if (v.kind == Value::Kind::Tensor) {
            if (v.tensor->shape.empty())
                throw RuntimeError(0, "len of a scalar tensor — use numel(t) for the total count");
            return Value::Num(static_cast<double>(v.tensor->shape[0]));
        }
        if (v.kind == Value::Kind::Flow)
            throw RuntimeError(0, "a flow has no length until it runs — repeat over it, or spread it: len([...flow])");
        throw RuntimeError(0, "len expects a string, array, map, set, range, or tensor");
    });

    def("type", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1) throw RuntimeError(0, "type expects 1 argument");
        const Value& v = args[0];
        if (v.kind == Value::Kind::Map && isSetMap(v)) return Value::Str("set");
        if (v.kind == Value::Kind::Map && v.map->count("__record")) {
            auto it = v.map->find("__record");
            if (it != v.map->end() && it->second.kind == Value::Kind::Str) {
                if (g_activeInterp) {
                    auto tok = v.map->find("__record_token");
                    bool known = tok != v.map->end() &&
                                 tok->second.kind == Value::Kind::Str &&
                                 g_activeInterp->recordTokenNames.count(tok->second.s) &&
                                 g_activeInterp->recordTokenNames[tok->second.s] == it->second.s;
                    if (!known)
                        return Value::Str("map"); // forged shape, not a record
                }
                return Value::Str(it->second.s);
            }
        }
        if (v.kind == Value::Kind::Map && v.map->count("__tag")) {
            auto it = v.map->find("__tag");
            if (it != v.map->end() && it->second.kind == Value::Kind::Str) {
                if (g_activeInterp) {
                    auto tok = v.map->find("__enum_token");
                    if (tok == v.map->end() || tok->second.kind != Value::Kind::Str ||
                        !g_activeInterp->enumTokenSet.count(tok->second.s))
                        return Value::Str("map");
                }
                return Value::Str(it->second.s);
            }
        }
        return Value::Str(typeName(v));
    });

    def("str", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1) throw RuntimeError(0, "str expects 1 argument");
        return Value::Str(args[0].toString(false));
    });

    def("num", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1) throw RuntimeError(0, "num expects 1 argument");
        const Value& v = args[0];
        if (v.kind == Value::Kind::Num) return v;
        if (v.kind == Value::Kind::Big) return Value::Num(bigToDouble(*v.big));
        if (v.kind == Value::Kind::Dec) return Value::Num(std::strtod(decToString(decOf(v)).c_str(), nullptr));
        if (v.kind == Value::Kind::Bool) return Value::Num(v.b ? 1.0 : 0.0);
        if (v.kind == Value::Kind::Str) {
            try {
                char* endp = nullptr;
                double d = std::strtod(v.s.c_str(), &endp);
                size_t idx = static_cast<size_t>(endp - v.s.c_str());
                if (idx == 0) throw std::invalid_argument("empty");
                if (std::isinf(d)) {
                    std::string t = v.s;
                    for (auto& c : t) c = std::tolower(static_cast<unsigned char>(c));
                    if (t.find("inf") == std::string::npos)
                        throw std::out_of_range("overflow");
                }
                while (idx < v.s.size() && std::isspace(static_cast<unsigned char>(v.s[idx]))) idx++;
                if (idx != v.s.size()) throw std::invalid_argument("trailing");
                return Value::Num(d);
            } catch (...) {
                throw RuntimeError(0, "cannot convert '" + v.s + "' to number (use try_num(...) if you want nil instead of an error)");
            }
        }
        throw RuntimeError(0, "cannot convert " + typeName(v) + " to number");
    });

    def("bigint", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1) throw RuntimeError(0, "bigint expects 1 argument");
        const Value& v = args[0];
        if (v.kind == Value::Kind::Big) return v;
        if (v.kind == Value::Kind::Num) {
            bool ok = false;
            BigInt b = bigFromDouble(v.n, ok);
            if (!ok) throw RuntimeError(0, "bigint(...) needs a whole number, got " +
                                               v.toString(false) + " — round it first");
            return Value::Big(std::move(b));
        }
        if (v.kind == Value::Kind::Str) {
            std::string t = v.s;
            size_t b0 = t.find_first_not_of(" \t\r\n");
            size_t e0 = t.find_last_not_of(" \t\r\n");
            t = (b0 == std::string::npos) ? "" : t.substr(b0, e0 - b0 + 1);
            bool ok = false;
            BigInt b = bigFromString(t, ok);
            if (!ok) throw RuntimeError(0, "cannot convert '" + v.s +
                                               "' to bigint (digits with an optional minus)");
            return Value::Big(std::move(b));
        }
        throw RuntimeError(0, "cannot convert " + typeName(v) + " to bigint");
    });

    def("byte_len", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Str)
            throw RuntimeError(0, "byte_len expects a string");
        return Value::Num((double)args[0].s.size());
    });
    def("canonical_path", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Str)
            throw RuntimeError(0, "canonical_path expects a path string");
        char* rp = realpath(args[0].s.c_str(), nullptr);
        if (!rp) return Value::Nil();
        std::string out = rp;
        free(rp);
        return Value::Str(out);
    });
    def("decimal", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1) throw RuntimeError(0, "decimal expects 1 argument — example: decimal(\"12.30\")");
        const Value& v = args[0];
        DecVal d;
        if (toDecimal(v, d)) return Value::Dec(d);
        if (v.kind == Value::Kind::Str) {
            bool ok = false;
            d = decParse(v.s, ok);
            if (ok) return Value::Dec(d);
        }
        throw RuntimeError(0, "cannot convert " + typeName(v) + " to decimal — example: decimal(\"12.30\")");
    });
    def("decimal_round", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || !isNumeric(args[1]))
            throw RuntimeError(0, "decimal_round expects (value, places) — example: decimal_round(price, 2)");
        DecVal d;
        if (!toDecimal(args[0], d))
            throw RuntimeError(0, "decimal_round expects a decimal first");
        long long pl = 0;
        if (!numericWholeClamped(args[1], pl) || pl < 0 || pl > 1000)
            throw RuntimeError(0, "decimal_round places must be a whole number from 0 to 1000");
        return Value::Dec(decRound(d, (int)pl));
    });

    // Soft conversion: returns nil instead of throwing on failure
    def("try_num", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1) throw RuntimeError(0, "try_num expects 1 argument");
        const Value& v = args[0];
        if (v.kind == Value::Kind::Num) return v;
        if (v.kind == Value::Kind::Big) return Value::Num(bigToDouble(*v.big));
        if (v.kind == Value::Kind::Dec) return Value::Num(std::strtod(decToString(decOf(v)).c_str(), nullptr));
        if (v.kind == Value::Kind::Bool) return Value::Num(v.b ? 1.0 : 0.0);
        if (v.kind == Value::Kind::Nil) return Value::Nil();
        if (v.kind == Value::Kind::Str) {
            if (v.s.empty()) return Value::Nil();
            try {
                char* endp = nullptr;
                double d = std::strtod(v.s.c_str(), &endp);
                size_t idx = static_cast<size_t>(endp - v.s.c_str());
                if (idx == 0) throw std::invalid_argument("empty");
                if (std::isinf(d)) {
                    std::string t = v.s;
                    for (auto& c : t) c = std::tolower(static_cast<unsigned char>(c));
                    if (t.find("inf") == std::string::npos)
                        throw std::out_of_range("overflow");
                }
                while (idx < v.s.size() && std::isspace(static_cast<unsigned char>(v.s[idx]))) idx++;
                if (idx != v.s.size()) return Value::Nil();
                return Value::Num(d);
            } catch (...) {
                return Value::Nil();
            }
        }
        return Value::Nil();
    });

    def("call_depth", [](std::vector<Value>&) -> Value {
        return Value::Num(g_activeInterp ? static_cast<double>(g_activeInterp->depth) : 0);
    });
    def("set_max_depth", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Num)
            throw RuntimeError(0, "set_max_depth expects a number");
        if (!g_activeInterp) return Value::Nil();
        if (!std::isfinite(args[0].n))
            throw RuntimeError(0, "set_max_depth expects a finite number");
        // Clamp to a stack-safe maximum: each Vela frame is several
        // C++ frames, so an unbounded limit segfaults instead of
        // erroring. 2000 is the proven-safe ceiling.
        long long want = static_cast<long long>(args[0].n);
        int d = want < 8 ? 8 : (want > 2000 ? 2000 : static_cast<int>(want));
        g_activeInterp->maxDepth = d;
        return Value::Num(static_cast<double>(d));
    });
    def("mem_usage", [](std::vector<Value>&) -> Value {
        std::ifstream in("/proc/self/status");
        std::string key; long kb = 0;
        while (in >> key) {
            if (key == "VmRSS:") { in >> kb; break; }
            std::string rest; std::getline(in, rest);
        }
        return Value::Num(static_cast<double>(kb * 1024L));
    });
    def("cpu_time", [](std::vector<Value>&) -> Value {
        return Value::Num(static_cast<double>(std::clock()) / double(CLOCKS_PER_SEC));
    });
    def("stack_trace", [](std::vector<Value>&) -> Value {
        auto arr = gcMake<std::vector<Value>>(GcKind::Arr);
        if (g_activeInterp) {
            const auto& frames = !g_activeInterp->callStack.empty()
                                     ? g_activeInterp->callStack
                                     : g_activeInterp->errorStack;
            for (const auto& f : frames)
                arr->push_back(Value::Str(f.format()));
        }
        return Value::Arr(arr);
    });
    def("bool", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1) throw RuntimeError(0, "bool expects 1 argument");
        return Value::Bool(truthy(args[0]));
    });

    def("push", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2) throw RuntimeError(0, "push expects 2 arguments");
        if (args[0].kind != Value::Kind::Arr) throw RuntimeError(0, "push expects an array as first argument");
        args[0].arr->push_back(args[1]);
        return Value::Nil();
    });

    def("pop", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1) throw RuntimeError(0, "pop expects 1 argument");
        if (args[0].kind != Value::Kind::Arr) throw RuntimeError(0, "pop expects an array");
        if (args[0].arr->empty()) throw RuntimeError(0, "pop from empty array");
        Value v = args[0].arr->back();
        args[0].arr->pop_back();
        return v;
    });

    def("keys", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Map)
            throw RuntimeError(0, "keys expects a map");
        Value v = args[0];
        if (g_activeInterp) syncModuleMap(v, *g_activeInterp);
        bool shaped = isShapedMap(v);
        auto out = gcMake<std::vector<Value>>(GcKind::Arr);
        for (const auto& kv : *v.map) {
            if (shaped && isInternalKey(kv.first)) continue;
            if (v.map->count("__tag") && !kv.first.empty() &&
                kv.first[0] >= '0' && kv.first[0] <= '9') continue;
            // A set's keys are its members, never the internal encoding.
            out->push_back(isSetMap(v) ? snapshotValue(kv.second)
                                       : Value::Str(kv.first));
        }
        return Value::Arr(out);
    });

    def("values", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Map)
            throw RuntimeError(0, "values expects a map");
        Value v = args[0];
        if (g_activeInterp) syncModuleMap(v, *g_activeInterp);
        bool shaped = isShapedMap(v);
        bool isSet = isSetMap(v);
        auto out = gcMake<std::vector<Value>>(GcKind::Arr);
        for (const auto& kv : *v.map) {
            if (shaped && isInternalKey(kv.first)) continue;
            if (v.map->count("__tag") && !kv.first.empty() &&
                kv.first[0] >= '0' && kv.first[0] <= '9') continue;
            out->push_back(isSet ? snapshotValue(kv.second) : kv.second);
        }
        return Value::Arr(out);
    });

    def("has", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Map || args[1].kind != Value::Kind::Str)
            throw RuntimeError(0, "has expects a map and a string key");
        Value v = args[0];
        if (g_activeInterp) syncModuleMap(v, *g_activeInterp);
        if (isShapedMap(v) && isInternalKey(args[1].s)) return Value::Bool(false);
        return Value::Bool(v.map->count(args[1].s) > 0);
    });

    def("sum", [this, arrOrFlow](std::vector<Value>& args) -> Value {
        if (!args.empty() && args[0].kind == Value::Kind::Tensor) {
            const TensorData& t = *args[0].tensor;
            if (args.size() == 1) {
                double total = 0;
                for (double d : t.data) total += d;
                return Value::Num(total);
            }
            if (args.size() >= 2 && args[1].kind == Value::Kind::Num) {
                bool keep = args.size() >= 3 && truthy(args[2]);
                return tensorReduce(t, static_cast<long long>(args[1].n), keep, false, 0);
            }
            throw RuntimeError(0, "sum(tensor) or sum(tensor, axis) — example: sum(x, 0)");
        }
        if (args.size() != 1)
            throw RuntimeError(0, "sum expects an array, a flow, or a tensor");
        std::vector<Value> items = arrOrFlow(args[0], "sum");
        bool anyDec = false;
        for (const auto& v : items) if (v.kind == Value::Kind::Dec) anyDec = true;
        if (anyDec) {
            DecVal total{BigInt{}, 0};
            for (const auto& v : items) {
                DecVal d;
                if (!toDecimal(v, d)) throw RuntimeError(0, "sum expects an array of numbers");
                int sc = std::max(total.scale, d.scale);
                total = DecVal{bigAdd(decAlign(total, sc).coeff, decAlign(d, sc).coeff), sc};
            }
            return Value::Dec(total);
        }
        double total = 0.0;
        bool anyBig = false;
        BigInt bigTotal;
        for (const auto& v : items) {
            if (v.kind == Value::Kind::Big) {
                if (!anyBig) {
                    bool ok = false;
                    bigTotal = bigFromDouble(total, ok);
                    if (!ok) throw RuntimeError(0, "sum: cannot add bigint to a fractional total exactly");
                    anyBig = true;
                }
                bigTotal = bigAdd(bigTotal, *v.big);
            } else if (v.kind == Value::Kind::Num) {
                if (anyBig) {
                    bool ok = false;
                    BigInt add = bigFromDouble(v.n, ok);
                    if (!ok) return Value::Num(bigToDouble(bigTotal) + v.n);
                    bigTotal = bigAdd(bigTotal, add);
                } else total += v.n;
            } else {
                throw RuntimeError(0, "sum expects an array of numbers");
            }
        }
        if (anyBig) return Value::Big(bigTotal);
        return Value::Num(total);
    });

    def("map", [this, arrOrFlow](std::vector<Value>& args) -> Value {
        if (args.size() != 2)
            throw RuntimeError(0, "map expects an array or flow and a function");
        std::vector<Value> snapshot = arrOrFlow(args[0], "map");
        auto out = gcMake<std::vector<Value>>(GcKind::Arr);
        out->reserve(snapshot.size());
        for (auto& v : snapshot) {
            std::vector<Value> a{v};
            out->push_back(call(args[1], a, 0));
        }
        return Value::Arr(out);
    });

    def("filter", [this, arrOrFlow](std::vector<Value>& args) -> Value {
        if (args.size() != 2)
            throw RuntimeError(0, "filter expects an array or flow and a function");
        std::vector<Value> snapshot = arrOrFlow(args[0], "filter");
        auto out = gcMake<std::vector<Value>>(GcKind::Arr);
        for (auto& v : snapshot) {
            std::vector<Value> a{v};
            if (truthy(call(args[1], a, 0))) out->push_back(v);
        }
        return Value::Arr(out);
    });

    def("reduce", [this, arrOrFlow](std::vector<Value>& args) -> Value {
        if (args.size() != 3)
            throw RuntimeError(0, "reduce expects an array or flow, a function, and an initial value");
        Value acc = args[2];
        std::vector<Value> snapshot = arrOrFlow(args[0], "reduce");
        for (auto& v : snapshot) {
            std::vector<Value> a{acc, v};
            acc = call(args[1], a, 0);
        }
        return acc;
    });

    def("upper", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Str)
            throw RuntimeError(0, "upper expects a string");
        return Value::Str(caseMapString(args[0].s, true));
    });

    def("lower", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Str)
            throw RuntimeError(0, "lower expects a string");
        return Value::Str(caseMapString(args[0].s, false));
    });

    def("split", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Str || args[1].kind != Value::Kind::Str)
            throw RuntimeError(0, "split expects 2 strings");
        auto out = gcMake<std::vector<Value>>(GcKind::Arr);
        const std::string& s = args[0].s;
        const std::string& sep = args[1].s;
        if (sep.empty()) {
            for (const auto& c : utf8Chars(s)) out->push_back(Value::Str(c));
            return Value::Arr(out);
        }
        size_t start = 0;
        size_t p;
        while ((p = s.find(sep, start)) != std::string::npos) {
            out->push_back(Value::Str(s.substr(start, p - start)));
            start = p + sep.size();
        }
        out->push_back(Value::Str(s.substr(start)));
        return Value::Arr(out);
    });

    def("join", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Arr || args[1].kind != Value::Kind::Str)
            throw RuntimeError(0, "join expects an array and a string");
        std::string r;
        for (size_t i = 0; i < args[0].arr->size(); i++) {
            if (i) r += args[1].s;
            r += (*args[0].arr)[i].toString(false);
        }
        return Value::Str(r);
    });

    def("substr", [](std::vector<Value>& args) -> Value {
        if (args.size() != 3 || args[0].kind != Value::Kind::Str ||
            !isNumeric(args[1]) || !isNumeric(args[2]))
            throw RuntimeError(0, "substr expects a string, start, and length");
        long long start = 0, len = 0;
        if (!numericWholeClamped(args[1], start) ||
            !numericWholeClamped(args[2], len))
            throw RuntimeError(0, "substr start and length must be whole numbers — round first with floor(...) or round(...)");
        auto uchars = utf8Chars(args[0].s);
        long long n = static_cast<long long>(uchars.size());
        if (start < 0) start += n;
        if (start < 0) start = 0;
        if (start > n) start = n;
        if (len < 0) len = 0;
        if (start + len > n) len = n - start;
        std::string out;
        for (long long i = start; i < start + len; i++) out += uchars[static_cast<size_t>(i)];
        return Value::Str(out);
    });

    def("find", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Str || args[1].kind != Value::Kind::Str)
            throw RuntimeError(0, "find expects 2 strings");
        size_t p = args[0].s.find(args[1].s);
        return Value::Num(p == std::string::npos ? -1.0 : static_cast<double>(utf8Len(args[0].s.substr(0, p))));
    });

    auto addMath1 = [&](const std::string& name, std::function<double(double)> fn,
                        int gpuCode = -1) {
        std::string nm = name;
        def(name, [fn, nm, gpuCode](std::vector<Value>& args) -> Value {
            if (args.size() == 1 && args[0].kind == Value::Kind::Tensor) {
                if (args[0].tensor->device == "gpu" && gpuCode < 0)
                    throw RuntimeError(0, nm + " on a GPU tensor is not supported yet — "
                                               "move it with to_device(t, \"cpu\") first");
                return tensorUnary(*args[0].tensor, gpuCode, fn);
            }
            if (args.size() != 1 || !isNumeric(args[0]))
                throw RuntimeError(0, nm + " expects a number or a tensor");
            // Exact kinds stay exact where the operation is exact:
            // abs(-1.5d) is 1.5d, floor(19.99d) is 19d, abs(-5n) is 5n.
            // Only approximate functions (sin/log/sqrt/...) convert.
            if (args[0].kind == Value::Kind::Big) {
                if (nm == "abs") {
                    BigInt r = *args[0].big;
                    if (r.sign < 0) r.sign = 1;
                    return Value::Big(r);
                }
                if (nm == "floor" || nm == "ceil" || nm == "round")
                    return args[0];
                if (nm == "sign")
                    return Value::Num((double)args[0].big->sign);
            }
            if (args[0].kind == Value::Kind::Dec) {
                DecVal d = decOf(args[0]);
                if (nm == "abs") {
                    if (d.coeff.sign < 0) d.coeff.sign = 1;
                    return Value::Dec(d);
                }
                if (nm == "floor" || nm == "ceil" || nm == "round")
                    return Value::Dec(decToWhole(d, nm));
                if (nm == "sign")
                    return Value::Num((double)d.coeff.sign);
            }
            return Value::Num(fn(numericToDouble(args[0])));
        });
    };

    addMath1("sqrt",  [](double x) { return std::sqrt(x); }, 6);
    addMath1("sin",   [](double x) { return std::sin(x); });
    addMath1("cos",   [](double x) { return std::cos(x); });
    addMath1("tan",   [](double x) { return std::tan(x); });
    addMath1("asin",  [](double x) { return std::asin(x); });
    addMath1("acos",  [](double x) { return std::acos(x); });
    addMath1("atan",  [](double x) { return std::atan(x); });
    addMath1("log",   [](double x) { return std::log(x); }, 5);
    addMath1("log2",  [](double x) { return std::log2(x); });
    addMath1("log10", [](double x) { return std::log10(x); });
    addMath1("exp",   [](double x) { return std::exp(x); }, 4);
    addMath1("abs",   [](double x) { return std::fabs(x); }, 7);
    addMath1("floor", [](double x) { return std::floor(x); }, 8);
    addMath1("ceil",  [](double x) { return std::ceil(x); }, 9);
    addMath1("round", [](double x) { return std::round(x); }, 10);
    addMath1("sign",  [](double x) {
        if (std::isnan(x)) return x;
        return static_cast<double>((x > 0) - (x < 0));
    }, 11);
    addMath1("tanh",  [](double x) { return std::tanh(x); }, 3);
    addMath1("sinh",  [](double x) { return std::sinh(x); });
    addMath1("cosh",  [](double x) { return std::cosh(x); });

    def("pow", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || !isNumeric(args[0]) || !isNumeric(args[1]))
            throw RuntimeError(0, "pow expects 2 numbers");
        // Exact base + whole exponent stays exact, like **.
        if (args[0].kind != Value::Kind::Num || args[1].kind != Value::Kind::Num)
            return applyBinary("**", args[0], args[1], 0);
        return Value::Num(std::pow(args[0].n, args[1].n));
    });

    def("atan2", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || !isNumeric(args[0]) || !isNumeric(args[1]))
            throw RuntimeError(0, "atan2 expects 2 numbers");
        return Value::Num(std::atan2(numericToDouble(args[0]), numericToDouble(args[1])));
    });

    def("min", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || !isNumeric(args[0]) || !isNumeric(args[1]))
            throw RuntimeError(0, "min expects 2 numbers");
        // Exact comparison, winning value keeps its kind (money stays
        // decimal); nan propagates by position, as before.
        if (args[0].kind == Value::Kind::Num && std::isnan(args[0].n)) return args[0];
        if (args[1].kind == Value::Kind::Num && std::isnan(args[1].n)) return args[1];
        return numericCmp(args[0], args[1]) <= 0 ? args[0] : args[1];
    });

    def("max", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || !isNumeric(args[0]) || !isNumeric(args[1]))
            throw RuntimeError(0, "max expects 2 numbers");
        if (args[0].kind == Value::Kind::Num && std::isnan(args[0].n)) return args[0];
        if (args[1].kind == Value::Kind::Num && std::isnan(args[1].n)) return args[1];
        return numericCmp(args[0], args[1]) >= 0 ? args[0] : args[1];
    });

    def("random", [this](std::vector<Value>& args) -> Value {
        if (!args.empty()) throw RuntimeError(0, "random expects no arguments");
        std::uniform_real_distribution<double> dist(0.0, 1.0);
        return Value::Num(dist(rng));
    });

    def("contains", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2) throw RuntimeError(0, "contains expects 2 arguments");
        if (args[0].kind == Value::Kind::Arr) {
            for (const auto& v : *args[0].arr) {
                if (valuesEqual(v, args[1])) return Value::Bool(true);
            }
            return Value::Bool(false);
        }
        if (args[0].kind == Value::Kind::Str && args[1].kind == Value::Kind::Str) {
            return Value::Bool(args[0].s.find(args[1].s) != std::string::npos);
        }
        if (args[0].kind == Value::Kind::Map) {
            if (isSetMap(args[0])) {
                return Value::Bool(args[0].map->count(setKey(args[1])) > 0);
            }
            if (args[1].kind == Value::Kind::Str)
                return Value::Bool(args[0].map->count(args[1].s) > 0);
            return Value::Bool(false);
        }
        if (args[0].kind == Value::Kind::Flow)
            throw RuntimeError(0, "cannot test membership in a flow without consuming it — repeat over it, or spread it first: contains([...flow], x)");
        // Ranges and tensors answer contains() exactly like `in`.
        if (args[0].kind == Value::Kind::Range || args[0].kind == Value::Kind::Tensor)
            return applyBinary("in", args[1], args[0], 0);
        throw RuntimeError(0, "contains expects an array, string, map, set, range, or tensor");
    });

    def("sorted", [this, arrOrFlow](std::vector<Value>& args) -> Value {
        if (args.empty() || args.size() > 2)
            throw RuntimeError(0, "sorted expects an array or flow and an optional compare function");
        auto out = gcMake<std::vector<Value>>(GcKind::Arr, arrOrFlow(args[0], "sorted"));
        if (args.size() == 2) {
            Value cmp = args[1];
            auto less = [&](const Value& a, const Value& b) {
                std::vector<Value> ca{a, b};
                Value r = call(cmp, ca, 0);
                if (r.kind == Value::Kind::Bool) return r.b;
                if (r.kind == Value::Kind::Num) {
                    if (std::isnan(r.n))
                        throw RuntimeError(0, "sorted compare function returned nan — it must return a number (negative, 0, or positive) or bool for every pair");
                    return r.n < 0;
                }
                throw RuntimeError(0, "sorted compare function must return a number or bool");
            };
            // Merge sort, not std::sort: an inconsistent compare
            // function (always -1, always true) violates std::sort's
            // strict-weak-ordering requirement and segfaulted. Merge
            // sort always terminates with some permutation, and is
            // stable for consistent comparators.
            std::vector<Value> tmp(out->size());
            for (size_t width = 1; width < out->size(); width *= 2) {
                for (size_t lo = 0; lo < out->size(); lo += 2 * width) {
                    size_t mid = std::min(lo + width, out->size());
                    size_t hi = std::min(lo + 2 * width, out->size());
                    size_t i = lo, j = mid, k = lo;
                    while (i < mid && j < hi)
                        tmp[k++] = less((*out)[j], (*out)[i]) ? (*out)[j++] : (*out)[i++];
                    while (i < mid) tmp[k++] = (*out)[i++];
                    while (j < hi) tmp[k++] = (*out)[j++];
                }
                *out = tmp;
            }
        } else {
            // Default order is defined only within one kind: numbers
            // numerically, strings lexically. Mixing kinds used to fall
            // back to text comparison, which is not a consistent ordering
            // (undefined behaviour inside std::sort) and silently hid bugs.
            for (const Value& v : *out) {
                if (v.kind == Value::Kind::Num && std::isnan(v.n))
                    throw RuntimeError(0, "sorted cannot order nan — nan is neither smaller nor larger than any number; remove it or pass a compare function");
                if (v.kind != Value::Kind::Num && v.kind != Value::Kind::Str &&
                    v.kind != Value::Kind::Big && v.kind != Value::Kind::Dec)
                    throw RuntimeError(0, "sorted expects all numbers or all strings (got " + typeName(v) + ") — pass a compare function for other values");
                bool vText = v.kind == Value::Kind::Str;
                bool firstText = (*out)[0].kind == Value::Kind::Str;
                if (vText != firstText)
                    throw RuntimeError(0, "sorted cannot mix numbers and strings — pass a compare function to define the order");
            }
            std::sort(out->begin(), out->end(), [](const Value& a, const Value& b) {
                if (a.kind == Value::Kind::Str) return a.s < b.s;
                DecVal da, db;
                if ((a.kind == Value::Kind::Dec || b.kind == Value::Kind::Dec) &&
                    toDecimal(a, da) && toDecimal(b, db))
                    return decCmp(da, db) < 0;
                if (a.kind == Value::Kind::Big && b.kind == Value::Kind::Big)
                    return bigCmp(*a.big, *b.big) < 0;
                if (a.kind == Value::Kind::Big) {
                    bool ok = false;
                    BigInt bb = bigFromDouble(b.n, ok);
                    return ok ? bigCmp(*a.big, bb) < 0 : bigToDouble(*a.big) < b.n;
                }
                if (b.kind == Value::Kind::Big) {
                    bool ok = false;
                    BigInt aa = bigFromDouble(a.n, ok);
                    return ok ? bigCmp(aa, *b.big) < 0 : a.n < bigToDouble(*b.big);
                }
                return a.n < b.n;
            });
        }
        return Value::Arr(out);
    });

    def("reverse", [](std::vector<Value>& args) -> Value {
        if (args.size() == 1 && args[0].kind == Value::Kind::Str) {
            auto cs = utf8Chars(args[0].s);
            std::string out;
            for (auto it = cs.rbegin(); it != cs.rend(); ++it) out += *it;
            return Value::Str(out);
        }
        if (args.size() != 1 || args[0].kind != Value::Kind::Arr)
            throw RuntimeError(0, "reverse expects an array or string");
        auto out = gcMake<std::vector<Value>>(GcKind::Arr, *args[0].arr);
        std::reverse(out->begin(), out->end());
        return Value::Arr(out);
    });

    def("any", [this](std::vector<Value>& args) -> Value {
        if (args.size() != 2)
            throw RuntimeError(0, "any expects (array or flow, fn)");
        if (args[0].kind == Value::Kind::Flow) {
            try {
                Value item;
                while (flowPull(args[0].flow, 0, item)) {
                    std::vector<Value> a{item};
                    if (truthy(call(args[1], a, 0))) {
                        flowClose(args[0].flow, 0);
                        return Value::Bool(true);
                    }
                }
            } catch (...) {
                std::exception_ptr orig = std::current_exception();
                rethrowWithDefer(orig, flowCloseQuiet(args[0].flow, 0));
            }
            return Value::Bool(false);
        }
        if (args[0].kind != Value::Kind::Arr)
            throw RuntimeError(0, "any expects (array or flow, fn)");
        for (auto& v : *args[0].arr) {
            std::vector<Value> a{v};
            if (truthy(call(args[1], a, 0))) return Value::Bool(true);
        }
        return Value::Bool(false);
    });

    def("all", [this](std::vector<Value>& args) -> Value {
        if (args.size() != 2)
            throw RuntimeError(0, "all expects (array or flow, fn)");
        if (args[0].kind == Value::Kind::Flow) {
            try {
                Value item;
                while (flowPull(args[0].flow, 0, item)) {
                    std::vector<Value> a{item};
                    if (!truthy(call(args[1], a, 0))) {
                        flowClose(args[0].flow, 0);
                        return Value::Bool(false);
                    }
                }
            } catch (...) {
                std::exception_ptr orig = std::current_exception();
                rethrowWithDefer(orig, flowCloseQuiet(args[0].flow, 0));
            }
            return Value::Bool(true);
        }
        if (args[0].kind != Value::Kind::Arr)
            throw RuntimeError(0, "all expects (array or flow, fn)");
        for (auto& v : *args[0].arr) {
            std::vector<Value> a{v};
            if (!truthy(call(args[1], a, 0))) return Value::Bool(false);
        }
        return Value::Bool(true);
    });

    def("zip", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Arr || args[1].kind != Value::Kind::Arr)
            throw RuntimeError(0, "zip expects two arrays");
        size_t n = std::min(args[0].arr->size(), args[1].arr->size());
        auto out = gcMake<std::vector<Value>>(GcKind::Arr);
        for (size_t i = 0; i < n; i++) {
            auto pair = gcMake<std::vector<Value>>(GcKind::Arr);
            pair->push_back((*args[0].arr)[i]);
            pair->push_back((*args[1].arr)[i]);
            out->push_back(Value::Arr(pair));
        }
        return Value::Arr(out);
    });

    def("range", [](std::vector<Value>& args) -> Value {
        for (const auto& a : args)
            if (a.kind != Value::Kind::Num) throw RuntimeError(0, "range expects numbers");
        if (args.size() == 1) return Value::Range(0, args[0].n, false);
        if (args.size() == 2) return Value::Range(args[0].n, args[1].n, false);
        if (args.size() == 3) {
            if (args[2].n == 0) throw RuntimeError(0, "range step cannot be 0");
            return Value::Range(args[0].n, args[1].n, false, args[2].n);
        }
        throw RuntimeError(0, "range expects 1 to 3 numbers: range(end), range(start, end), or range(start, end, step)");
    });

    def("chars", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Str)
            throw RuntimeError(0, "chars expects a string");
        auto out = gcMake<std::vector<Value>>(GcKind::Arr);
        for (const auto& c : utf8Chars(args[0].s)) out->push_back(Value::Str(c));
        return Value::Arr(out);
    });

    def("replace", [](std::vector<Value>& args) -> Value {
        if (args.size() != 3 || args[0].kind != Value::Kind::Str ||
            args[1].kind != Value::Kind::Str || args[2].kind != Value::Kind::Str)
            throw RuntimeError(0, "replace expects (str, from, to)");
        std::string s = args[0].s, from = args[1].s, to = args[2].s;
        if (from.empty()) return Value::Str(s);
        std::string out;
        size_t pos = 0;
        while (true) {
            size_t found = s.find(from, pos);
            if (found == std::string::npos) { out += s.substr(pos); break; }
            out += s.substr(pos, found - pos);
            out += to;
            pos = found + from.size();
        }
        return Value::Str(out);
    });

    def("trim", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Str)
            throw RuntimeError(0, "trim expects a string");
        const std::string& s = args[0].s;
        size_t start = 0, end = s.size();
        while (start < end && std::isspace(static_cast<unsigned char>(s[start]))) start++;
        while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) end--;
        return Value::Str(s.substr(start, end - start));
    });

    
    def("to_upper", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Str)
            throw RuntimeError(0, "to_upper expects a string");
        return Value::Str(caseMapString(args[0].s, true));
    });
    def("to_lower", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Str)
            throw RuntimeError(0, "to_lower expects a string");
        return Value::Str(caseMapString(args[0].s, false));
    });
    def("index_of", [](std::vector<Value>& args) -> Value {
        if (args.size() == 2 && args[0].kind == Value::Kind::Arr) {
            for (size_t i = 0; i < args[0].arr->size(); i++)
                if (valuesEqual((*args[0].arr)[i], args[1])) return Value::Num(static_cast<double>(i));
            return Value::Num(-1);
        }
        if (args.size() != 2 || args[0].kind != Value::Kind::Str || args[1].kind != Value::Kind::Str)
            throw RuntimeError(0, "index_of expects (string, substring) or (array, value)");
        auto p = args[0].s.find(args[1].s);
        if (p == std::string::npos) return Value::Num(-1);
        return Value::Num(static_cast<double>(utf8Len(args[0].s.substr(0, p))));
    });
    def("pad_left", [](std::vector<Value>& args) -> Value {
        if (args.size() < 2 || args[0].kind != Value::Kind::Str || args[1].kind != Value::Kind::Num)
            throw RuntimeError(0, "pad_left expects (string, width, [fill])");
        if (!std::isfinite(args[1].n) || args[1].n > 10000000)
            throw RuntimeError(0, "pad_left width must be a finite number up to 10000000");
        std::string s = args[0].s;
        size_t w = static_cast<size_t>(args[1].n > 0 ? args[1].n : 0);
        std::string fill = " ";
        if (args.size() >= 3 && args[2].kind == Value::Kind::Str && !args[2].s.empty())
            fill = utf8Chars(args[2].s)[0];
        if (utf8Len(s) >= w) return Value::Str(s);
        std::string pad;
        for (size_t i = utf8Len(s); i < w; i++) pad += fill;
        return Value::Str(pad + s);
    });
    def("pad_right", [](std::vector<Value>& args) -> Value {
        if (args.size() < 2 || args[0].kind != Value::Kind::Str || args[1].kind != Value::Kind::Num)
            throw RuntimeError(0, "pad_right expects (string, width, [fill])");
        if (!std::isfinite(args[1].n) || args[1].n > 10000000)
            throw RuntimeError(0, "pad_right width must be a finite number up to 10000000");
        std::string s = args[0].s;
        size_t w = static_cast<size_t>(args[1].n > 0 ? args[1].n : 0);
        std::string fill = " ";
        if (args.size() >= 3 && args[2].kind == Value::Kind::Str && !args[2].s.empty())
            fill = utf8Chars(args[2].s)[0];
        if (utf8Len(s) >= w) return Value::Str(s);
        std::string pad;
        for (size_t i = utf8Len(s); i < w; i++) pad += fill;
        return Value::Str(s + pad);
    });
def("starts_with", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Str || args[1].kind != Value::Kind::Str)
            throw RuntimeError(0, "starts_with expects two strings");
        return Value::Bool(args[0].s.compare(0, args[1].s.size(), args[1].s) == 0);
    });

    def("ends_with", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Str || args[1].kind != Value::Kind::Str)
            throw RuntimeError(0, "ends_with expects two strings");
        if (args[1].s.size() > args[0].s.size()) return Value::Bool(false);
        return Value::Bool(args[0].s.compare(args[0].s.size() - args[1].s.size(), args[1].s.size(), args[1].s) == 0);
    });

    // ---- Sets (represented as maps with __set marker) ----
    def("set", [](std::vector<Value>& args) -> Value {
        auto m = gcMake<std::map<std::string, Value>>(GcKind::Map);
        (*m)["__set"] = Value::Str(setToken());
        for (auto& a : args) {
            (*m)[setKey(a)] = snapshotValue(a);
        }
        return Value::Map(m);
    });

    def("set_has", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Map)
            throw RuntimeError(0, "set_has expects (set, value)");
        return Value::Bool(args[0].map->count(setKey(args[1])) > 0);
    });

    def("set_add", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Map)
            throw RuntimeError(0, "set_add expects (set, value)");
        (*args[0].map)[setKey(args[1])] = snapshotValue(args[1]);
        return args[0];
    });

    def("set_remove", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Map)
            throw RuntimeError(0, "set_remove expects (set, value)");
        args[0].map->erase(setKey(args[1]));
        return args[0];
    });

    def("union", [](std::vector<Value>& args) -> Value {
        // alias
        if (args.size() != 2 || args[0].kind != Value::Kind::Map || args[1].kind != Value::Kind::Map ||
            !isSetMap(args[0]) || !isSetMap(args[1]))
            throw RuntimeError(0, "union expects two sets");
        auto m = gcMake<std::map<std::string, Value>>(GcKind::Map, *args[0].map);
        for (const auto& kv : *args[1].map) (*m)[kv.first] = kv.second;
        (*m)["__set"] = Value::Str(setToken());
        return Value::Map(m);
    });
    def("intersect", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Map || args[1].kind != Value::Kind::Map ||
            !isSetMap(args[0]) || !isSetMap(args[1]))
            throw RuntimeError(0, "intersect expects two sets");
        auto m = gcMake<std::map<std::string, Value>>(GcKind::Map);
        (*m)["__set"] = Value::Str(setToken());
        for (const auto& kv : *args[0].map) {
            if (kv.first == "__set") continue;
            if (args[1].map->count(kv.first)) (*m)[kv.first] = kv.second;
        }
        return Value::Map(m);
    });
    def("difference", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Map || args[1].kind != Value::Kind::Map ||
            !isSetMap(args[0]) || !isSetMap(args[1]))
            throw RuntimeError(0, "difference expects two sets");
        auto m = gcMake<std::map<std::string, Value>>(GcKind::Map);
        (*m)["__set"] = Value::Str(setToken());
        for (const auto& kv : *args[0].map) {
            if (kv.first == "__set") continue;
            if (!args[1].map->count(kv.first)) (*m)[kv.first] = kv.second;
        }
        return Value::Map(m);
    });
    def("set_union", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Map || args[1].kind != Value::Kind::Map ||
            !isSetMap(args[0]) || !isSetMap(args[1]))
            throw RuntimeError(0, "set_union expects two sets");
        auto m = gcMake<std::map<std::string, Value>>(GcKind::Map, *args[0].map);
        for (const auto& kv : *args[1].map) (*m)[kv.first] = kv.second;
        (*m)["__set"] = Value::Str(setToken());
        return Value::Map(m);
    });
    def("set_intersect", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Map || args[1].kind != Value::Kind::Map ||
            !isSetMap(args[0]) || !isSetMap(args[1]))
            throw RuntimeError(0, "set_intersect expects two sets");
        auto m = gcMake<std::map<std::string, Value>>(GcKind::Map);
        (*m)["__set"] = Value::Str(setToken());
        for (const auto& kv : *args[0].map) {
            if (kv.first == "__set") continue;
            if (args[1].map->count(kv.first)) (*m)[kv.first] = kv.second;
        }
        return Value::Map(m);
    });
    def("set_difference", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Map || args[1].kind != Value::Kind::Map ||
            !isSetMap(args[0]) || !isSetMap(args[1]))
            throw RuntimeError(0, "set_difference expects two sets");
        auto m = gcMake<std::map<std::string, Value>>(GcKind::Map);
        (*m)["__set"] = Value::Str(setToken());
        for (const auto& kv : *args[0].map) {
            if (kv.first == "__set") continue;
            if (!args[1].map->count(kv.first)) (*m)[kv.first] = kv.second;
        }
        return Value::Map(m);
    });

    // ---- File I/O ----
    def("read_file", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Str)
            throw RuntimeError(0, "read_file expects a path string");
        struct stat st {};
        if (::stat(args[0].s.c_str(), &st) == 0 && S_ISDIR(st.st_mode))
            throw RuntimeError(0, "read_file: '" + args[0].s +
                                  "' is a folder, not a file — use list_dir to see inside it");
        std::ifstream in(args[0].s, std::ios::binary);
        if (!in) throw RuntimeError(0, "cannot open file '" + args[0].s + "'");
        std::stringstream ss; ss << in.rdbuf();
        return Value::Str(ss.str());
    });

    def("write_file", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Str || args[1].kind != Value::Kind::Str)
            throw RuntimeError(0, "write_file expects (path, content)");
        std::ofstream out(args[0].s, std::ios::binary);
        if (!out) throw RuntimeError(0, "cannot write file '" + args[0].s + "'");
        out << args[1].s;
        return Value::Nil();
    });

    def("append_file", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Str || args[1].kind != Value::Kind::Str)
            throw RuntimeError(0, "append_file expects (path, content)");
        std::ofstream out(args[0].s, std::ios::binary | std::ios::app);
        if (!out) throw RuntimeError(0, "cannot append file '" + args[0].s + "'");
        out << args[1].s;
        return Value::Nil();
    });

    def("list_dir", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Str)
            throw RuntimeError(0, "list_dir expects a path string");
        DIR* d = opendir(args[0].s.c_str());
        if (!d) throw RuntimeError(0, "cannot open directory '" + args[0].s + "'");
        auto out = gcMake<std::vector<Value>>(GcKind::Arr);
        while (dirent* ent = readdir(d)) {
            std::string n = ent->d_name;
            if (n == "." || n == "..") continue;
            out->push_back(Value::Str(n));
        }
        closedir(d);
        return Value::Arr(out);
    });

    def("base64_encode", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Str)
            throw RuntimeError(0, "base64_encode expects a string");
        static const char* T = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        const std::string& in = args[0].s;
        std::string out;
        unsigned val = 0; int valb = -6;
        for (unsigned char c : in) {
            val = (val << 8) + c;
            valb += 8;
            while (valb >= 0) {
                out.push_back(T[(val >> valb) & 0x3F]);
                valb -= 6;
            }
        }
        if (valb > -6) out.push_back(T[((val << 8) >> (valb + 8)) & 0x3F]);
        while (out.size() % 4) out.push_back('=');
        return Value::Str(out);
    });

    def("hex_encode", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Str)
            throw RuntimeError(0, "hex_encode expects a string");
        static const char* H = "0123456789abcdef";
        std::string out;
        for (unsigned char c : args[0].s) {
            out.push_back(H[c >> 4]);
            out.push_back(H[c & 0xF]);
        }
        return Value::Str(out);
    });

    // ---- JSON (minimal) ----
    def("json_stringify", [](std::vector<Value>& args) -> Value {
        if (args.size() < 1) throw RuntimeError(0, "json_stringify expects a value");
        std::function<std::string(const Value&, int)> ser;
        ser = [&](const Value& v, int depth) -> std::string {
            if (depth > 200) throw RuntimeError(0, "json_stringify: value is nested too deeply or contains a cycle");
            switch (v.kind) {
                case Value::Kind::Nil: return "null";
                case Value::Kind::Bool: return v.b ? "true" : "false";
                case Value::Kind::Big: return bigToString(*v.big);
                case Value::Kind::Dec: return decToString(decOf(v));
                case Value::Kind::Num: {
                    // JSON has no nan/inf; writing null silently changed
                    // the data. Fail loudly instead.
                    if (!std::isfinite(v.n))
                        throw RuntimeError(0, "json_stringify: " + numToString(v.n) +
                                                  " has no JSON form — replace it with a finite number or nil first");
                    std::ostringstream o; o << std::setprecision(17) << v.n; return o.str();
                }
                case Value::Kind::Str: {
                    std::string r = "\"";
                    // Invalid UTF-8 bytes would emit invalid JSON;
                    // replace each bad byte with U+FFFD.
                    std::string clean;
                    for (size_t i = 0; i < v.s.size();) {
                        unsigned char c = static_cast<unsigned char>(v.s[i]);
                        size_t n = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 :
                                   (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 0;
                        bool ok = n > 0 && i + n <= v.s.size();
                        if (ok) for (size_t j = 1; j < n; j++)
                            if ((static_cast<unsigned char>(v.s[i + j]) & 0xC0) != 0x80) ok = false;
                        if (ok) { clean.append(v.s, i, n); i += n; }
                        else { clean += "\xef\xbf\xbd"; i++; }
                    }
                    for (char c : clean) {
                        if (c == '"') r += "\\\"";
                        else if (c == '\\') r += "\\\\";
                        else if (c == '\n') r += "\\n";
                        else if (c == '\t') r += "\\t";
                        else if (c == '\r') r += "\\r";
                        else if (static_cast<unsigned char>(c) < 0x20) {
                            char buf[8];
                            std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned char>(c));
                            r += buf;
                        }
                        else r += c;
                    }
                    return r + "\"";
                }
                case Value::Kind::Arr: {
                    std::string r = "[";
                    for (size_t i = 0; i < v.arr->size(); i++) {
                        if (i) r += ",";
                        r += ser((*v.arr)[i], depth + 1);
                    }
                    return r + "]";
                }
                case Value::Kind::Map: {
                    // Shaped values must not leak their internal markers:
                    // a set used to encode as {"num\\u001f1":1,...} and an
                    // enum payload as {"0":2,"r":2}. A set is a JSON array
                    // of its members; a record is an object of its fields
                    // (methods skipped); enum values have no JSON form.
                    if (isSetMap(v)) {
                        std::string r = "[";
                        bool first = true;
                        for (const auto& kv : *v.map) {
                            if (kv.first == "__set") continue;
                            if (!first) r += ",";
                            first = false;
                            r += ser(kv.second, depth + 1);
                        }
                        return r + "]";
                    }
                    auto tit = v.map->find("__tag");
                    if (tit != v.map->end() && tit->second.kind == Value::Kind::Str)
                        throw RuntimeError(0, "json_stringify: enum value '" + tit->second.s +
                                                  "' has no JSON form — convert it to a map or string first");
                    auto eit = v.map->find("__enum");
                    if (eit != v.map->end() && eit->second.kind == Value::Kind::Str)
                        throw RuntimeError(0, "json_stringify: enum '" + eit->second.s +
                                                  "' itself has no JSON form — stringify one of its values instead");
                    bool isRecord = v.map->count("__record") > 0;
                    std::string r = "{";
                    bool first = true;
                    for (const auto& kv : *v.map) {
                        if (kv.first == "__record" || kv.first == "__record_id" || kv.first == "__record_token") continue;
                        if (kv.first == "__module" || kv.first == "__channel" || kv.first == "__sqlite")
                            throw RuntimeError(0, "json_stringify: a module/channel/database handle has no JSON form");
                        if (isRecord && (kv.second.kind == Value::Kind::Func ||
                                         kv.second.kind == Value::Kind::Native)) continue;
                        if (!first) r += ",";
                        first = false;
                        r += ser(Value::Str(kv.first), depth + 1) + ":" + ser(kv.second, depth + 1);
                    }
                    return r + "}";
                }
                case Value::Kind::Tensor:
                    return ser(tensorToList(*v.tensor), depth + 1);
                case Value::Kind::Range:
                    throw RuntimeError(0, "json_stringify: a range has no JSON form — convert it with range(...) values in an array first");
                case Value::Kind::Func:
                case Value::Kind::Native:
                    throw RuntimeError(0, "json_stringify: a function has no JSON form — remove it or replace it with data first");
                case Value::Kind::Flow:
                    throw RuntimeError(0, "json_stringify: a flow has no JSON form — spread it first: json_stringify([...flow])");
            }
            return "null";
        };
        return Value::Str(ser(args[0], 0));
    });

    def("json_parse", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Str)
            throw RuntimeError(0, "json_parse expects a string");
        const std::string& s = args[0].s;
        size_t i = 0;
        auto skip = [&]() { while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) i++; };
        std::function<Value(int)> parse;
        parse = [&](int depth) -> Value {
            if (depth > 200) throw RuntimeError(0, "json: nested too deeply");
            skip();
            if (i >= s.size()) throw RuntimeError(0, "json: unexpected end");
            if (s.compare(i, 4, "null") == 0) { i += 4; return Value::Nil(); }
            if (s.compare(i, 4, "true") == 0) { i += 4; return Value::Bool(true); }
            if (s.compare(i, 5, "false") == 0) { i += 5; return Value::Bool(false); }
            if (s[i] == '"') {
                i++;
                std::string out;
                while (i < s.size() && s[i] != '"') {
                    if (s[i] == '\\' && i + 1 < s.size()) {
                        char e = s[++i];
                        if (e == 'n') out += '\n';
                        else if (e == 't') out += '\t';
                        else if (e == 'r') out += '\r';
                        else if (e == 'b') out += '\b';
                        else if (e == 'f') out += '\f';
                        else if (e == '"') out += '"';
                        else if (e == '\\') out += '\\';
                        else if (e == '/') out += '/';
                        else if (e == 'u') {
                            auto hex4 = [&]() -> unsigned {
                                if (i + 4 >= s.size()) throw RuntimeError(0, "json: bad \\u escape");
                                unsigned v = 0;
                                for (int k = 1; k <= 4; k++) {
                                    char h = s[i + k];
                                    v <<= 4;
                                    if (h >= '0' && h <= '9') v += static_cast<unsigned>(h - '0');
                                    else if (h >= 'a' && h <= 'f') v += static_cast<unsigned>(h - 'a' + 10);
                                    else if (h >= 'A' && h <= 'F') v += static_cast<unsigned>(h - 'A' + 10);
                                    else throw RuntimeError(0, "json: bad \\u escape");
                                }
                                i += 4;
                                return v;
                            };
                            unsigned cp = hex4();
                            if (cp >= 0xD800 && cp <= 0xDBFF) {
                                if (!(i + 2 < s.size() && s[i + 1] == '\\' && s[i + 2] == 'u'))
                                    throw RuntimeError(0, "json: lone high surrogate in \\u escape");
                                i += 2;
                                unsigned lo = hex4();
                                if (lo < 0xDC00 || lo > 0xDFFF)
                                    throw RuntimeError(0, "json: high surrogate not followed by a low surrogate in \\u escape");
                                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                            } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                                throw RuntimeError(0, "json: lone low surrogate in \\u escape");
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
                        }
                        else throw RuntimeError(0, std::string("json: invalid escape '\\") + e + "' in string");
                        i++;
                    } else if (static_cast<unsigned char>(s[i]) < 0x20) {
                        throw RuntimeError(0, "json: unescaped control character in string");
                    } else if (static_cast<unsigned char>(s[i]) < 0x80) {
                        out += s[i++];
                    } else {
                        // Validate one raw UTF-8 sequence (no overlong
                        // forms, no surrogates, nothing past U+10FFFF).
                        unsigned char c0 = static_cast<unsigned char>(s[i]);
                        int len = (c0 >= 0xF0) ? 4 : (c0 >= 0xE0) ? 3 : (c0 >= 0xC2) ? 2 : 0;
                        if (len == 0 || i + static_cast<size_t>(len) > s.size())
                            throw RuntimeError(0, "json: invalid UTF-8 in string");
                        unsigned cp = c0 & (len == 2 ? 0x1F : len == 3 ? 0x0F : 0x07);
                        for (int k = 1; k < len; k++) {
                            unsigned char cc = static_cast<unsigned char>(s[i + k]);
                            if ((cc & 0xC0) != 0x80)
                                throw RuntimeError(0, "json: invalid UTF-8 in string");
                            cp = (cp << 6) | (cc & 0x3F);
                        }
                        unsigned minCp = len == 2 ? 0x80 : len == 3 ? 0x800 : 0x10000;
                        if (cp < minCp || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
                            throw RuntimeError(0, "json: invalid UTF-8 in string");
                        out.append(s, i, static_cast<size_t>(len));
                        i += static_cast<size_t>(len);
                    }
                }
                if (i >= s.size()) throw RuntimeError(0, "json: unterminated string");
                i++;
                return Value::Str(out);
            }
            if (s[i] == '[') {
                i++;
                auto arr = gcMake<std::vector<Value>>(GcKind::Arr);
                skip();
                if (i < s.size() && s[i] == ']') { i++; return Value::Arr(arr); }
                while (true) {
                    arr->push_back(parse(depth + 1));
                    skip();
                    if (i < s.size() && s[i] == ',') { i++; continue; }
                    break;
                }
                skip();
                if (i >= s.size() || s[i] != ']') throw RuntimeError(0, "json: expected ]");
                i++;
                return Value::Arr(arr);
            }
            if (s[i] == '{') {
                i++;
                auto m = gcMake<std::map<std::string, Value>>(GcKind::Map);
                skip();
                if (i < s.size() && s[i] == '}') { i++; return Value::Map(m); }
                while (true) {
                    skip();
                    Value k = parse(depth + 1);
                    if (k.kind != Value::Kind::Str) throw RuntimeError(0, "json: object key must be string");
                    skip();
                    if (i >= s.size() || s[i] != ':') throw RuntimeError(0, "json: expected :");
                    i++;
                    (*m)[k.s] = parse(depth + 1);
                    skip();
                    if (i < s.size() && s[i] == ',') { i++; continue; }
                    break;
                }
                skip();
                if (i >= s.size() || s[i] != '}') throw RuntimeError(0, "json: expected }");
                i++;
                return Value::Map(m);
            }
            // number — strict JSON grammar:
            // -?(0|[1-9][0-9]*)(\.[0-9]+)?([eE][+-]?[0-9]+)?
            size_t start = i;
            if (s[i] == '-') i++;
            if (i >= s.size() || !std::isdigit(static_cast<unsigned char>(s[i])))
                throw RuntimeError(0, "json: invalid number");
            if (s[i] == '0') i++;
            else while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) i++;
            if (i < s.size() && s[i] == '.') {
                i++;
                if (i >= s.size() || !std::isdigit(static_cast<unsigned char>(s[i])))
                    throw RuntimeError(0, "json: invalid number — digits required after '.'");
                while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) i++;
            }
            if (i < s.size() && (s[i] == 'e' || s[i] == 'E')) {
                i++;
                if (i < s.size() && (s[i] == '+' || s[i] == '-')) i++;
                if (i >= s.size() || !std::isdigit(static_cast<unsigned char>(s[i])))
                    throw RuntimeError(0, "json: invalid number — digits required in exponent");
                while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) i++;
            }
            std::string tok = s.substr(start, i - start);
            // A JSON integer a double cannot hold exactly becomes a
            // bigint, so ids and counters survive the round trip.
            if (tok.find_first_not_of("-0123456789") == std::string::npos &&
                tok.size() - (tok[0] == '-' ? 1 : 0) > 15) {
                bool ok = false;
                BigInt bv = bigFromString(tok, ok);
                if (ok) return Value::Big(std::move(bv));
            }
            double d = std::strtod(tok.c_str(), nullptr);
            if (std::isinf(d)) throw RuntimeError(0, "json: invalid number");
            return Value::Num(d);
        };
        Value result = parse(0);
        skip();
        if (i != s.size()) throw RuntimeError(0, "json: unexpected trailing characters");
        return result;
    });

    // ---- More collections ----
    def("flatten", [](std::vector<Value>& args) -> Value {
        if (args.size() == 1 && args[0].kind == Value::Kind::Tensor) {
            const TensorData& t = *args[0].tensor;
            return makeTensor({tensorNumel(t.shape)}, t.data, t.device);
        }
        if (args.size() != 1 || args[0].kind != Value::Kind::Arr)
            throw RuntimeError(0, "flatten expects an array or a tensor");
        auto out = gcMake<std::vector<Value>>(GcKind::Arr);
        for (const auto& v : *args[0].arr) {
            if (v.kind == Value::Kind::Arr) {
                for (const auto& x : *v.arr) out->push_back(x);
            } else out->push_back(v);
        }
        return Value::Arr(out);
    });

    def("unique", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Arr)
            throw RuntimeError(0, "unique expects an array");
        auto out = gcMake<std::vector<Value>>(GcKind::Arr);
        std::unordered_set<std::string> seen;
        for (const auto& v : *args[0].arr) {
            std::string k = setKey(v);
            if (seen.insert(k).second) out->push_back(v);
        }
        return Value::Arr(out);
    });

    def("concat", [](std::vector<Value>& args) -> Value {
        // Tensor form: concat([a, b], axis). Array form (older):
        // concat([1, 2], [3]) joins arrays. The first argument
        // decides: an array whose first item is a tensor.
        if (!args.empty() && args[0].kind == Value::Kind::Arr &&
            !args[0].arr->empty() &&
            (*args[0].arr)[0].kind == Value::Kind::Tensor) {
            if (args.empty() || args.size() > 2 || args[0].kind != Value::Kind::Arr ||
                args[0].arr->empty())
                throw RuntimeError(0, "concat expects ([tensors], axis) — example: concat([a, b], 0)");
            const TensorData& first = needTensor((*args[0].arr)[0], "concat", 0);
            long long axis = 0;
            if (args.size() == 2) {
                if (args[1].kind != Value::Kind::Num)
                    throw RuntimeError(0, "concat axis must be a number");
                axis = normalizeAxis(static_cast<long long>(args[1].n),
                                     first.shape.size(), "concat", 0);
            }
            std::vector<long long> oshape = first.shape;
            long long axisTotal = 0;
            for (const auto& v : *args[0].arr) {
                const TensorData& t = needTensor(v, "concat", 0);
                if (t.shape.size() != first.shape.size() || t.device != first.device)
                    throw RuntimeError(0, "concat tensors must have the same dimensions and device");
                for (size_t d = 0; d < t.shape.size(); d++)
                    if (static_cast<long long>(d) != axis && t.shape[d] != first.shape[d])
                        throw RuntimeError(0, "concat shape mismatch: " +
                                                  tensorShapeText(first.shape) + " vs " +
                                                  tensorShapeText(t.shape) +
                                                  " (only the concat axis may differ)");
                axisTotal += t.shape[static_cast<size_t>(axis)];
            }
            oshape[static_cast<size_t>(axis)] = axisTotal;
            std::vector<double> out(static_cast<size_t>(tensorNumel(oshape)), 0.0);
            auto ostr = tensorStrides(oshape);
            long long axisOff = 0;
            for (const auto& v : *args[0].arr) {
                const TensorData& t = *v.tensor;
                std::vector<long long> coord(t.shape.size(), 0);
                long long total = tensorNumel(t.shape);
                for (long long flat = 0; flat < total; flat++) {
                    long long tmp = flat;
                    for (long long d = static_cast<long long>(t.shape.size()) - 1; d >= 0; d--) {
                        coord[static_cast<size_t>(d)] = t.shape[static_cast<size_t>(d)] == 0
                            ? 0 : tmp % t.shape[static_cast<size_t>(d)];
                        if (t.shape[static_cast<size_t>(d)] != 0) tmp /= t.shape[static_cast<size_t>(d)];
                    }
                    coord[static_cast<size_t>(axis)] += axisOff;
                    long long oo = 0;
                    for (size_t d = 0; d < t.shape.size(); d++) oo += coord[d] * ostr[d];
                    out[static_cast<size_t>(oo)] = t.data[static_cast<size_t>(flat)];
                }
                axisOff += t.shape[static_cast<size_t>(axis)];
            }
            return makeTensor(oshape, std::move(out), first.device);
        }
        // concat(tensor, tensor) must not silently become a list of
        // two tensors: tensor concat takes a list plus an axis.
        for (auto& a : args)
            if (a.kind == Value::Kind::Tensor)
                throw RuntimeError(0, "concat of tensors takes a list and an axis — example: concat([a, b], 0). How to fix: wrap the tensors in [ ] and pass the axis");
        auto out = gcMake<std::vector<Value>>(GcKind::Arr);
        for (auto& a : args) {
            if (a.kind == Value::Kind::Arr) {
                for (const auto& x : *a.arr) out->push_back(x);
            } else out->push_back(a);
        }
        return Value::Arr(out);
    });

    def("enumerate", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Arr)
            throw RuntimeError(0, "enumerate expects an array");
        auto out = gcMake<std::vector<Value>>(GcKind::Arr);
        for (size_t i = 0; i < args[0].arr->size(); i++) {
            auto pair = gcMake<std::vector<Value>>(GcKind::Arr);
            pair->push_back(Value::Num(static_cast<double>(i)));
            pair->push_back((*args[0].arr)[i]);
            out->push_back(Value::Arr(pair));
        }
        return Value::Arr(out);
    });

    def("chunks", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Arr || !isNumeric(args[1]))
            throw RuntimeError(0, "chunks expects (array, size)");
        long long sizeLL = 0;
        if (!numericWholeClamped(args[1], sizeLL) || sizeLL < 1)
            throw RuntimeError(0, "chunks size must be a whole number > 0");
        size_t n = static_cast<size_t>(sizeLL);
        auto out = gcMake<std::vector<Value>>(GcKind::Arr);
        for (size_t i = 0; i < args[0].arr->size(); i += n) {
            auto chunk = gcMake<std::vector<Value>>(GcKind::Arr);
            for (size_t j = i; j < i + n && j < args[0].arr->size(); j++)
                chunk->push_back((*args[0].arr)[j]);
            out->push_back(Value::Arr(chunk));
        }
        return Value::Arr(out);
    });

    def("eprint", [](std::vector<Value>& args) -> Value {
        for (size_t i = 0; i < args.size(); i++) {
            if (i) std::cerr << ' ';
            std::cerr << args[i].toString(false);
        }
        std::cerr << '\n';
        return Value::Nil();
    });

    // peek(value[, label]) — print to stderr and return the value, so
    // it can sit inside an expression or a pipe while debugging. The
    // direct/pipe syntax is a special form (PeekExpr) that also knows
    // the file, line, and source text; this native is what a saved
    // reference (f := peek; f(x)) calls. displayName marks it so the
    // special form can tell the built-in from a user's own peek.
    {
        auto nf = std::make_shared<NativeFunction>();
        nf->displayName = "peek";
        nf->fn = [](std::vector<Value>& args) -> Value {
            if (args.empty() || args.size() > 2)
                throw RuntimeError(0, "peek expects peek(value) or peek(value, \"label\")");
            if (args.size() == 2 && args[1].kind != Value::Kind::Str)
                throw RuntimeError(0, "peek label must be text — example: peek(total, \"sum\")");
            std::cerr << "peek: ";
            if (args.size() == 2 && !args[1].s.empty()) std::cerr << args[1].s << ": ";
            std::cerr << args[0].toString(true) << "\n";
            return args[0];
        };
        builtins->define("peek", Value::Native(nf), true);
    }

    def("readline", [](std::vector<Value>& args) -> Value {
        if (!args.empty()) std::cout << args[0].toString(false) << std::flush;
        std::string line;
        if (!std::getline(std::cin, line)) return Value::Nil();
        return Value::Str(line);
    });
    // ask — same as readline (clearer word for prompts)
    def("ask", [](std::vector<Value>& args) -> Value {
        if (!args.empty()) std::cout << args[0].toString(false) << std::flush;
        std::string line;
        if (!std::getline(std::cin, line)) return Value::Nil();
        return Value::Str(line);
    });
    // say — same as print (short, friendly)
    def("say", [this](std::vector<Value>& args) -> Value {
        for (size_t i = 0; i < args.size(); i++) {
            if (i) std::cout << ' ';
            std::cout << args[i].toString(false);
        }
        std::cout << '\n';
        return Value::Nil();
    });

    // gcd/lcm in long double: casting 1e20 to int64 was undefined
    // behaviour and produced a negative gcd; inf/nan answered 2.
    auto gcdImpl = [](double x, double y, const char* who) -> long double {
        if (!std::isfinite(x) || !std::isfinite(y))
            throw RuntimeError(0, std::string(who) +
                               " expects finite numbers (got inf or nan)");
        if (x != std::floor(x) || y != std::floor(y))
            throw RuntimeError(0, std::string(who) +
                               " expects whole numbers — round first with floor(...) or round(...)");
        long double a = std::fabs(static_cast<long double>(x));
        long double b = std::fabs(static_cast<long double>(y));
        while (b != 0) { long double t = std::fmod(a, b); a = b; b = t; }
        return a;
    };
    // Exact kinds get exact gcd/lcm: gcd(12n, 18n) is 6n at any size,
    // never a double detour. Fractional inputs throw (gcdImpl checks):
    // gcd(12.9, 8.2) used to silently answer for 12 and 8.
    auto bigGcd = [](BigInt a, BigInt b) {
        if (a.sign < 0) a.sign = 1;
        if (b.sign < 0) b.sign = 1;
        while (b.sign != 0) {
            BigInt q, r;
            bigDivModMag(a, b, q, r);
            a = b; b = r;
        }
        return a;
    };
    auto wholeBig = [](const Value& v, BigInt& out) -> bool {
        if (v.kind == Value::Kind::Big) { out = *v.big; return true; }
        if (v.kind == Value::Kind::Dec) {
            DecVal d = decOf(v);
            if (decCmp(d, decToWhole(d, "floor")) != 0) return false;
            out = decToWhole(d, "floor").coeff;
            return true;
        }
        if (v.kind == Value::Kind::Num) {
            bool ok = false;
            out = bigFromDouble(v.n, ok);
            return ok;
        }
        return false;
    };
    def("gcd", [gcdImpl, bigGcd, wholeBig](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || !isNumeric(args[0]) || !isNumeric(args[1]))
            throw RuntimeError(0, "gcd expects two numbers");
        BigInt x, y;
        if ((args[0].kind != Value::Kind::Num || args[1].kind != Value::Kind::Num) &&
            wholeBig(args[0], x) && wholeBig(args[1], y)) {
            BigInt g = bigGcd(x, y);
            if (args[0].kind == Value::Kind::Dec || args[1].kind == Value::Kind::Dec)
                return Value::Dec(DecVal{g, 0});
            return Value::Big(g);
        }
        return Value::Num(static_cast<double>(
            gcdImpl(numericToDouble(args[0]), numericToDouble(args[1]), "gcd")));
    });

    def("lcm", [gcdImpl, bigGcd, wholeBig](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || !isNumeric(args[0]) || !isNumeric(args[1]))
            throw RuntimeError(0, "lcm expects two numbers");
        BigInt x, y;
        if ((args[0].kind != Value::Kind::Num || args[1].kind != Value::Kind::Num) &&
            wholeBig(args[0], x) && wholeBig(args[1], y)) {
            if (x.sign == 0 || y.sign == 0) {
                if (args[0].kind == Value::Kind::Dec || args[1].kind == Value::Kind::Dec)
                    return Value::Dec(DecVal{BigInt{}, 0});
                return Value::Big(BigInt{});
            }
            BigInt g = bigGcd(x, y);
            BigInt q, r;
            BigInt xm = x; xm.sign = 1;
            bigDivModMag(xm, g, q, r);
            BigInt ym = y; ym.sign = 1;
            BigInt out = bigMul(q, ym);
            if (args[0].kind == Value::Kind::Dec || args[1].kind == Value::Kind::Dec)
                return Value::Dec(DecVal{out, 0});
            return Value::Big(out);
        }
        double xd = numericToDouble(args[0]), yd = numericToDouble(args[1]);
        long double g = gcdImpl(xd, yd, "lcm");
        if (g == 0) return Value::Num(0);
        long double r = std::fabs(static_cast<long double>(xd)) / g *
                        std::fabs(static_cast<long double>(yd));
        if (r > static_cast<long double>(std::numeric_limits<double>::max()))
            throw RuntimeError(0, "lcm result is too large to represent");
        return Value::Num(static_cast<double>(r));
    });

    def("is_prime", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || !isNumeric(args[0]))
            throw RuntimeError(0, "is_prime expects a number");
        long long n = 0;
        if (!numericWholeClamped(args[0], n))
            throw RuntimeError(0, "is_prime expects a whole number — round first with floor(...) or round(...)");
        if (n > 1000000000000LL)
            throw RuntimeError(0, "is_prime: that number is too large to test by trial division (limit 1000000000000)");
        if (n < 2) return Value::Bool(false);
        if (n < 4) return Value::Bool(true);
        if (n % 2 == 0 || n % 3 == 0) return Value::Bool(false);
        for (long long i = 5; i * i <= n; i += 6)
            if (n % i == 0 || n % (i + 2) == 0) return Value::Bool(false);
        return Value::Bool(true);
    });



    // --- Visual art ---
    def("rgb", [](std::vector<Value>& args) -> Value {
        if (args.size() != 3) throw RuntimeError(0, "rgb expects (r, g, b) each 0..255");
        auto arr = gcMake<std::vector<Value>>(GcKind::Arr);
        for (int i = 0; i < 3; i++) {
            if (args[i].kind != Value::Kind::Num) throw RuntimeError(0, "rgb components must be numbers");
            arr->push_back(Value::Num(std::max(0.0, std::min(255.0, args[i].n))));
        }
        return Value::Arr(arr);
    });
    def("rgba", [](std::vector<Value>& args) -> Value {
        if (args.size() != 4) throw RuntimeError(0, "rgba expects (r, g, b, a) each 0..255");
        auto arr = gcMake<std::vector<Value>>(GcKind::Arr);
        for (int i = 0; i < 4; i++) {
            if (args[i].kind != Value::Kind::Num) throw RuntimeError(0, "rgba components must be numbers");
            arr->push_back(Value::Num(std::max(0.0, std::min(255.0, args[i].n))));
        }
        return Value::Arr(arr);
    });
    def("canvas", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2)
            throw RuntimeError(0, "canvas expects (width, height)");
        int w = vela_art::iNum(args[0], "canvas");
        int h = vela_art::iNum(args[1], "canvas");
        vela_art::g.resize(w, h);
        return Value::Nil();
    });
    def("ground", [](std::vector<Value>& args) -> Value {
        if (args.empty()) throw RuntimeError(0, "ground expects a color or r,g,b");
        vela_art::g.ensure();
        vela_art::g.clear(vela_art::colorFromArgs(args, "ground"));
        return Value::Nil();
    });
    def("paper", [](std::vector<Value>& args) -> Value {
        if (args.empty()) throw RuntimeError(0, "paper expects a color or r,g,b");
        vela_art::g.ensure();
        vela_art::g.clear(vela_art::colorFromArgs(args, "paper"));
        return Value::Nil();
    });
    def("ink", [](std::vector<Value>& args) -> Value {
        if (args.empty()) throw RuntimeError(0, "ink expects a color or r,g,b");
        vela_art::g.fill = vela_art::colorFromArgs(args, "ink");
        vela_art::g.doFill = true;
        return Value::Nil();
    });
    def("paint", [](std::vector<Value>& args) -> Value {
        if (args.empty()) throw RuntimeError(0, "paint expects a color or r,g,b");
        vela_art::g.fill = vela_art::colorFromArgs(args, "paint");
        vela_art::g.doFill = true;
        return Value::Nil();
    });
    def("edge", [](std::vector<Value>& args) -> Value {
        if (args.empty()) throw RuntimeError(0, "edge expects a color or r,g,b");
        vela_art::g.stroke = vela_art::colorFromArgs(args, "edge");
        vela_art::g.doStroke = true;
        return Value::Nil();
    });
    def("edge_w", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Num)
            throw RuntimeError(0, "edge_w expects a number");
        vela_art::g.strokeW = std::max(1.0, args[0].n);
        return Value::Nil();
    });
    def("no_ink", [](std::vector<Value>&) -> Value {
        vela_art::g.doFill = false;
        return Value::Nil();
    });
    def("no_edge", [](std::vector<Value>&) -> Value {
        vela_art::g.doStroke = false;
        return Value::Nil();
    });
    def("dot", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2) throw RuntimeError(0, "dot expects (x, y) or (tensor, tensor)");
        if (args[0].kind == Value::Kind::Tensor ||
            args[1].kind == Value::Kind::Tensor) {
            const TensorData& a = needTensor(args[0], "dot", 0);
            const TensorData& b = needTensor(args[1], "dot", 0);
            if (a.shape.size() != 1 || b.shape.size() != 1 || a.shape != b.shape)
                throw RuntimeError(0, "dot expects two 1-D tensors of the same length, got " +
                                          tensorShapeText(a.shape) + " and " +
                                          tensorShapeText(b.shape));
            double total = 0;
            for (size_t i = 0; i < a.data.size(); i++) total += a.data[i] * b.data[i];
            return Value::Num(total);
        }
        vela_art::g.ensure();
        int x = vela_art::iNum(args[0], "dot");
        int y = vela_art::iNum(args[1], "dot");
        auto c = vela_art::g.doStroke ? vela_art::g.stroke : vela_art::g.fill;
        int t = static_cast<int>(std::lround(vela_art::g.strokeW));
        if (t <= 1) vela_art::g.setPixel(x, y, c);
        else {
            int r = t / 2;
            for (int dy=-r; dy<=r; dy++)
                for (int dx=-r; dx<=r; dx++)
                    if (dx*dx+dy*dy <= r*r+r) vela_art::g.setPixel(x+dx, y+dy, c);
        }
        return Value::Nil();
    });
    def("line", [](std::vector<Value>& args) -> Value {
        if (args.size() != 4) throw RuntimeError(0, "line expects (x1, y1, x2, y2)");
        vela_art::g.ensure();
        int t = static_cast<int>(std::lround(vela_art::g.strokeW));
        vela_art::g.drawLine(
            vela_art::iNum(args[0],"line"), vela_art::iNum(args[1],"line"),
            vela_art::iNum(args[2],"line"), vela_art::iNum(args[3],"line"),
            vela_art::g.stroke, std::max(1, t));
        return Value::Nil();
    });
    def("box", [](std::vector<Value>& args) -> Value {
        if (args.size() != 4) throw RuntimeError(0, "box expects (x, y, w, h)");
        vela_art::g.ensure();
        int x = vela_art::iNum(args[0],"box");
        int y = vela_art::iNum(args[1],"box");
        int bw = vela_art::iNum(args[2],"box");
        int bh = vela_art::iNum(args[3],"box");
        if (bw < 0) { x += bw; bw = -bw; }
        if (bh < 0) { y += bh; bh = -bh; }
        if (vela_art::g.doFill) vela_art::g.fillRect(x, y, bw, bh, vela_art::g.fill);
        if (vela_art::g.doStroke) {
            int t = static_cast<int>(std::lround(vela_art::g.strokeW));
            vela_art::g.strokeRect(x, y, bw, bh, vela_art::g.stroke, std::max(1, t));
        }
        return Value::Nil();
    });
    def("circle", [](std::vector<Value>& args) -> Value {
        if (args.size() != 3) throw RuntimeError(0, "circle expects (cx, cy, size) — size is diameter");
        vela_art::g.ensure();
        int cx = vela_art::iNum(args[0],"circle");
        int cy = vela_art::iNum(args[1],"circle");
        int size = std::abs(vela_art::iNum(args[2],"circle"));
        int rad = size / 2;
        if (vela_art::g.doFill) vela_art::g.fillCircle(cx, cy, rad, vela_art::g.fill);
        if (vela_art::g.doStroke) {
            int t = static_cast<int>(std::lround(vela_art::g.strokeW));
            vela_art::g.strokeCircle(cx, cy, rad, vela_art::g.stroke, std::max(1, t));
        }
        return Value::Nil();
    });

    def("ellipse", [](std::vector<Value>& args) -> Value {
        if (args.size() != 4) throw RuntimeError(0, "ellipse expects (cx, cy, width, height)");
        vela_art::g.ensure();
        int cx = vela_art::iNum(args[0],"ellipse");
        int cy = vela_art::iNum(args[1],"ellipse");
        int rw = std::abs(vela_art::iNum(args[2],"ellipse")) / 2;
        int rh = std::abs(vela_art::iNum(args[3],"ellipse")) / 2;
        if (vela_art::g.doFill) vela_art::g.fillEllipse(cx, cy, rw, rh, vela_art::g.fill);
        if (vela_art::g.doStroke) {
            int t = static_cast<int>(std::lround(vela_art::g.strokeW));
            vela_art::g.strokeEllipse(cx, cy, rw, rh, vela_art::g.stroke, std::max(1, t));
        }
        return Value::Nil();
    });
    def("poly", [](std::vector<Value>& args) -> Value {
        // poly([[x,y], [x,y], ...])
        if (args.size() != 1 || args[0].kind != Value::Kind::Arr)
            throw RuntimeError(0, "poly expects an array of [x,y] points");
        vela_art::g.ensure();
        auto& pts = *args[0].arr;
        if (pts.size() < 3) throw RuntimeError(0, "poly needs at least 3 points");
        std::vector<std::pair<int,int>> p;
        p.reserve(pts.size());
        for (const auto& pt : pts) {
            if (pt.kind != Value::Kind::Arr || !pt.arr || pt.arr->size() < 2)
                throw RuntimeError(0, "poly points must be [x, y]");
            p.push_back({vela_art::iNum((*pt.arr)[0], "poly"), vela_art::iNum((*pt.arr)[1], "poly")});
        }
        // fan triangulation from first point for fill
        if (vela_art::g.doFill) {
            for (size_t i = 1; i + 1 < p.size(); i++)
                vela_art::g.fillTriangle(p[0].first, p[0].second,
                    p[i].first, p[i].second, p[i+1].first, p[i+1].second, vela_art::g.fill);
        }
        if (vela_art::g.doStroke) {
            int t = static_cast<int>(std::lround(vela_art::g.strokeW));
            for (size_t i = 0; i < p.size(); i++) {
                auto& a = p[i];
                auto& b = p[(i + 1) % p.size()];
                vela_art::g.drawLine(a.first, a.second, b.first, b.second, vela_art::g.stroke, std::max(1,t));
            }
        }
        return Value::Nil();
    });
    def("gradient", [](std::vector<Value>& args) -> Value {
        // gradient(colorTop, colorBottom) — vertical fill of whole canvas
        if (args.size() != 2) throw RuntimeError(0, "gradient expects (topColor, bottomColor)");
        vela_art::g.ensure();
        auto c0 = vela_art::parseColor(args[0]);
        auto c1 = vela_art::parseColor(args[1]);
        for (int y = 0; y < vela_art::g.h; y++) {
            double t = vela_art::g.h <= 1 ? 0.0 : double(y) / double(vela_art::g.h - 1);
            vela_art::RGBA c;
            c.r = static_cast<uint8_t>(c0.r + (c1.r - c0.r) * t);
            c.g = static_cast<uint8_t>(c0.g + (c1.g - c0.g) * t);
            c.b = static_cast<uint8_t>(c0.b + (c1.b - c0.b) * t);
            c.a = 255;
            for (int x = 0; x < vela_art::g.w; x++) vela_art::g.setPixel(x, y, c);
        }
        return Value::Nil();
    });

    def("gradient_h", [](std::vector<Value>& args) -> Value {
        // gradient_h(leftColor, rightColor) — horizontal
        if (args.size() != 2) throw RuntimeError(0, "gradient_h expects (leftColor, rightColor)");
        vela_art::g.ensure();
        auto c0 = vela_art::parseColor(args[0]);
        auto c1 = vela_art::parseColor(args[1]);
        for (int x = 0; x < vela_art::g.w; x++) {
            double tt = vela_art::g.w <= 1 ? 0.0 : double(x) / double(vela_art::g.w - 1);
            vela_art::RGBA c;
            c.r = static_cast<uint8_t>(c0.r + (c1.r - c0.r) * tt);
            c.g = static_cast<uint8_t>(c0.g + (c1.g - c0.g) * tt);
            c.b = static_cast<uint8_t>(c0.b + (c1.b - c0.b) * tt);
            c.a = 255;
            for (int y = 0; y < vela_art::g.h; y++) vela_art::g.setPixel(x, y, c);
        }
        return Value::Nil();
    });
    def("art_get_pixel", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2) throw RuntimeError(0, "art_get_pixel expects (x, y)");
        vela_art::g.ensure();
        int x = vela_art::iNum(args[0], "art_get_pixel");
        int y = vela_art::iNum(args[1], "art_get_pixel");
        if (x < 0 || y < 0 || x >= vela_art::g.w || y >= vela_art::g.h)
            return Value::Nil();
        size_t i = vela_art::g.idx(x, y);
        auto arr = gcMake<std::vector<Value>>(GcKind::Arr);
        arr->push_back(Value::Num(vela_art::g.px[i]));
        arr->push_back(Value::Num(vela_art::g.px[i+1]));
        arr->push_back(Value::Num(vela_art::g.px[i+2]));
        return Value::Arr(arr);
    });
    def("tri", [](std::vector<Value>& args) -> Value {
        if (args.size() != 6) throw RuntimeError(0, "tri expects (x1,y1,x2,y2,x3,y3)");
        vela_art::g.ensure();
        int x0=vela_art::iNum(args[0],"tri"), y0=vela_art::iNum(args[1],"tri");
        int x1=vela_art::iNum(args[2],"tri"), y1=vela_art::iNum(args[3],"tri");
        int x2=vela_art::iNum(args[4],"tri"), y2=vela_art::iNum(args[5],"tri");
        if (vela_art::g.doFill) vela_art::g.fillTriangle(x0,y0,x1,y1,x2,y2, vela_art::g.fill);
        if (vela_art::g.doStroke) {
            int t = static_cast<int>(std::lround(vela_art::g.strokeW));
            auto c = vela_art::g.stroke;
            vela_art::g.drawLine(x0,y0,x1,y1,c,t);
            vela_art::g.drawLine(x1,y1,x2,y2,c,t);
            vela_art::g.drawLine(x2,y2,x0,y0,c,t);
        }
        return Value::Nil();
    });

    def("noise", [](std::vector<Value>& args) -> Value {
        // value noise in [0,1) — deterministic hash-based
        auto fade = [](double t) { return t * t * t * (t * (t * 6 - 15) + 10); };
        auto lerp = [](double a, double b, double t) { return a + (b - a) * t; };
        auto hash = [](int x, int y) -> double {
            uint32_t n = static_cast<uint32_t>(x) * 374761393u + static_cast<uint32_t>(y) * 668265263u;
            n = (n ^ (n >> 13)) * 1274126177u;
            n ^= (n >> 16);
            return (n & 0x7fffffff) / static_cast<double>(0x80000000u);
        };
        if (args.size() == 1 && args[0].kind == Value::Kind::Num) {
            double x = args[0].n;
            int x0 = static_cast<int>(std::floor(x));
            double tx = fade(x - x0);
            return Value::Num(lerp(hash(x0, 0), hash(x0 + 1, 0), tx));
        }
        if (args.size() == 2 && args[0].kind == Value::Kind::Num && args[1].kind == Value::Kind::Num) {
            double x = args[0].n, y = args[1].n;
            int x0 = static_cast<int>(std::floor(x));
            int y0 = static_cast<int>(std::floor(y));
            double tx = fade(x - x0);
            double ty = fade(y - y0);
            double v00 = hash(x0, y0), v10 = hash(x0+1, y0);
            double v01 = hash(x0, y0+1), v11 = hash(x0+1, y0+1);
            double a = lerp(v00, v10, tx);
            double b = lerp(v01, v11, tx);
            return Value::Num(lerp(a, b, ty));
        }
        throw RuntimeError(0, "noise expects (x) or (x, y)");
    });
    def("art_pixel", [](std::vector<Value>& args) -> Value {
        if (args.size() != 3) throw RuntimeError(0, "art_pixel expects (x, y, color)");
        vela_art::g.ensure();
        int x = vela_art::iNum(args[0], "art_pixel");
        int y = vela_art::iNum(args[1], "art_pixel");
        vela_art::g.setPixel(x, y, vela_art::parseColor(args[2]));
        return Value::Nil();
    });
    def("save_art", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Str)
            throw RuntimeError(0, "save_art expects a file path string");
        std::string path = args[0].s;
        bool ok = false;
        auto ends = [&](const char* suf) {
            size_t n = std::strlen(suf);
            return path.size() >= n && path.compare(path.size()-n, n, suf) == 0;
        };
        if (ends(".ppm") || ends(".PPM")) ok = vela_art::savePPM(path);
        else {
            // default BMP (also if .bmp / .png / anything else)
            if (ends(".png") || ends(".PNG")) {
                // honest: write .bmp alongside note — still write BMP bytes to given path if user insists
                // Prefer rewriting extension to .bmp for correctness when .png requested
                std::string bmp = path;
                if (ends(".png")) bmp = path.substr(0, path.size()-4) + ".bmp";
                if (ends(".PNG")) bmp = path.substr(0, path.size()-4) + ".bmp";
                ok = vela_art::saveBMP(bmp);
                if (ok && bmp != path) {
                    // also try original path as bmp content with .bmp name only
                }
                path = bmp;
            } else {
                ok = vela_art::saveBMP(path);
            }
        }
        if (!ok) throw RuntimeError(0, "save_art failed to write: " + path);
        return Value::Str(path);
    });
    def("art_width", [](std::vector<Value>&) -> Value {
        vela_art::g.ensure();
        return Value::Num(vela_art::g.w);
    });
    def("art_height", [](std::vector<Value>&) -> Value {
        vela_art::g.ensure();
        return Value::Num(vela_art::g.h);
    });

    def("exit", [](std::vector<Value>& args) -> Value {
        // exit("x") used to exit 0 and exit(2.9) silently truncated:
        // a wrong code is a silent wrong answer to the shell.
        int code = 0;
        if (args.size() > 1)
            throw RuntimeError(0, "exit expects at most one argument: exit() or exit(code)");
        if (args.size() == 1) {
            long long c = 0;
            if (!isNumeric(args[0]) || !numericWholeClamped(args[0], c) ||
                c < 0 || c > 255)
                throw RuntimeError(0, "exit code must be a whole number from 0 to 255, got " +
                                          args[0].toString(false));
            code = static_cast<int>(c);
        }
        std::exit(code);
        return Value::Nil();
    });
    def("getenv", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Str)
            throw RuntimeError(0, "getenv expects a string name");
        // A NUL byte would silently truncate the name at the C
        // boundary and read a different variable than asked for.
        if (args[0].s.empty() || args[0].s.find('=') != std::string::npos ||
            args[0].s.find('\0') != std::string::npos)
            throw RuntimeError(0, "getenv expects a variable name (non-empty, without '=' or NUL bytes)");
        const char* v = std::getenv(args[0].s.c_str());
        if (!v) return Value::Nil();
        return Value::Str(v);
    });
    def("setenv", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Str || args[1].kind != Value::Kind::Str)
            throw RuntimeError(0, "setenv expects (name, value) strings");
        // Same truncation guard: never store a shorter name/value
        // than the caller wrote and pretend it worked.
        if (args[0].s.empty() || args[0].s.find('=') != std::string::npos ||
            args[0].s.find('\0') != std::string::npos)
            throw RuntimeError(0, "setenv expects a variable name (non-empty, without '=' or NUL bytes)");
        if (args[1].s.find('\0') != std::string::npos)
            throw RuntimeError(0, "setenv value cannot contain NUL bytes (environment values are plain text)");
#ifdef _WIN32
        _putenv_s(args[0].s.c_str(), args[1].s.c_str());
#else
        setenv(args[0].s.c_str(), args[1].s.c_str(), 1);
#endif
        return Value::Nil();
    });
    def("args", [](std::vector<Value>&) -> Value {
        auto arr = gcMake<std::vector<Value>>(GcKind::Arr);
        for (const auto& a : g_programArgs) arr->push_back(Value::Str(a));
        return Value::Arr(arr);
    });
    def("cwd", [](std::vector<Value>&) -> Value {
        char buf[PATH_MAX];
        if (!getcwd(buf, sizeof(buf))) throw RuntimeError(0, "cwd failed");
        return Value::Str(buf);
    });
    def("script_dir", [](std::vector<Value>&) -> Value {
        // Folder holding the main program (for a built app, the
        // folder holding the executable) — assets live beside the
        // program, not beside wherever the user happened to cd.
        return Value::Str(g_scriptDir);
    });
    def("chdir", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Str)
            throw RuntimeError(0, "chdir expects a path string");
        if (::chdir(args[0].s.c_str()) != 0)
            throw RuntimeError(0, "chdir failed: " + args[0].s);
        return Value::Nil();
    });
    def("sleep", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || !isNumeric(args[0]))
            throw RuntimeError(0, "sleep expects seconds (number)");
        double sec = numericToDouble(args[0]);
        if (!std::isfinite(sec))
            throw RuntimeError(0, "sleep seconds must be a finite number");
        if (sec < 0)
            throw RuntimeError(0, "sleep seconds cannot be negative, got " +
                                      numToString(sec));
        std::this_thread::sleep_for(std::chrono::duration<double>(sec));
        return Value::Nil();
    });
    def("platform", [](std::vector<Value>&) -> Value {
#ifdef _WIN32
        return Value::Str("windows");
#elif __APPLE__
        return Value::Str("macos");
#else
        return Value::Str("linux");
#endif
    });
    def("file_exists", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Str)
            throw RuntimeError(0, "file_exists expects a path string");
        std::ifstream in(args[0].s);
        return Value::Bool(in.good());
    });
    def("remove_file", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Str)
            throw RuntimeError(0, "remove_file expects a path string");
        return Value::Bool(std::remove(args[0].s.c_str()) == 0);
    });
    def("run", [](std::vector<Value>& args) -> Value {
        // run("command") -> %{status: n, stdout: str}
        if (args.size() != 1 || args[0].kind != Value::Kind::Str)
            throw RuntimeError(0, "run expects a command string");
        std::string cmd = args[0].s + " 2>&1";
        FILE* pipe = popen(cmd.c_str(), "r");
        if (!pipe) throw RuntimeError(0, "run failed to start process");
        std::string out;
        char buf[4096];
        size_t nread;
        while ((nread = fread(buf, 1, sizeof(buf), pipe)) > 0)
            out.append(buf, nread);  // keep NUL bytes and what follows
        int st = pclose(pipe);
        int code = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
        auto m = gcMake<std::map<std::string, Value>>(GcKind::Map);
        (*m)["status"] = Value::Num(code);
        (*m)["stdout"] = Value::Str(out);
        return Value::Map(m);
    });

    def("now", [](std::vector<Value>& args) -> Value {
        (void)args;
        using namespace std::chrono;
        auto ms = duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
        return Value::Num(static_cast<double>(ms));
    });

    def("partition", [this](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Arr)
            throw RuntimeError(0, "partition expects (array, fn)");
        auto yes = gcMake<std::vector<Value>>(GcKind::Arr);
        auto no = gcMake<std::vector<Value>>(GcKind::Arr);
        for (auto& v : *args[0].arr) {
            std::vector<Value> a{v};
            if (truthy(call(args[1], a, 0))) yes->push_back(v);
            else no->push_back(v);
        }
        auto out = gcMake<std::vector<Value>>(GcKind::Arr);
        out->push_back(Value::Arr(yes));
        out->push_back(Value::Arr(no));
        return Value::Arr(out);
    });

    def("windows", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Arr || !isNumeric(args[1]))
            throw RuntimeError(0, "windows expects (array, size)");
        long long n = 0;
        if (!numericWholeClamped(args[1], n) || n <= 0)
            throw RuntimeError(0, "windows size must be a whole number > 0");
        auto out = gcMake<std::vector<Value>>(GcKind::Arr);
        long long len = static_cast<long long>(args[0].arr->size());
        for (long long i = 0; i + n <= len; i++) {
            auto w = gcMake<std::vector<Value>>(GcKind::Arr);
            for (long long j = 0; j < n; j++) w->push_back((*args[0].arr)[static_cast<size_t>(i + j)]);
            out->push_back(Value::Arr(w));
        }
        return Value::Arr(out);
    });

    def("group_by", [this](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Arr)
            throw RuntimeError(0, "group_by expects (array, fn)");
        auto m = gcMake<std::map<std::string, Value>>(GcKind::Map);
        for (auto& v : *args[0].arr) {
            std::vector<Value> a{v};
            Value key = call(args[1], a, 0);
            // Typed keys, like std/bag: grouping by str(key) put the
            // number 1 and the text "1" in one group silently.
            std::string ks;
            switch (key.kind) {
                case Value::Kind::Str:  ks = "str:" + key.s; break;
                case Value::Kind::Num:
                    if (!std::isfinite(key.n))
                        throw RuntimeError(0, "group_by key cannot be inf or nan — it has no honest group name");
                    ks = "num:" + numToString(key.n); break;
                case Value::Kind::Bool: ks = std::string("bool:") + (key.b ? "true" : "false"); break;
                case Value::Kind::Nil:  ks = "nil:"; break;
                case Value::Kind::Big:  ks = "bigint:" + bigToString(*key.big); break;
                case Value::Kind::Dec:  ks = "decimal:" + decToString(decOf(key)); break;
                default:
                    throw RuntimeError(0, "group_by key must be text, a number, a boolean or nil, got " +
                                              typeName(key) + " — return a simple label from the function");
            }
            if (!m->count(ks)) {
                (*m)[ks] = Value::Arr(gcMake<std::vector<Value>>(GcKind::Arr));
            }
            (*m)[ks].arr->push_back(v);
        }
        return Value::Map(m);
    });

    // --- Text codes, hashing, secure random (grand sweep) -------------
    def("chr", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Num)
            throw RuntimeError(0, "chr expects a code point number, e.g. chr(65) is \"A\"");
        double d = args[0].n;
        if (d != std::floor(d) || d < 0 || d > 0x10FFFF || (d >= 0xD800 && d <= 0xDFFF))
            throw RuntimeError(0, "chr code point must be a whole number from 0 to 1114111 (not a surrogate)");
        uint32_t cp = (uint32_t)d;
        std::string out;
        if (cp < 0x80) out += (char)cp;
        else if (cp < 0x800) { out += (char)(0xC0 | (cp >> 6)); out += (char)(0x80 | (cp & 0x3F)); }
        else if (cp < 0x10000) { out += (char)(0xE0 | (cp >> 12)); out += (char)(0x80 | ((cp >> 6) & 0x3F)); out += (char)(0x80 | (cp & 0x3F)); }
        else { out += (char)(0xF0 | (cp >> 18)); out += (char)(0x80 | ((cp >> 12) & 0x3F)); out += (char)(0x80 | ((cp >> 6) & 0x3F)); out += (char)(0x80 | (cp & 0x3F)); }
        return Value::Str(out);
    });
    def("ord", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Str || args[0].s.empty())
            throw RuntimeError(0, "ord expects a non-empty string, e.g. ord(\"A\") is 65");
        const unsigned char* s = (const unsigned char*)args[0].s.data();
        uint32_t cp; int len;
        if (s[0] < 0x80) { cp = s[0]; len = 1; }
        else if ((s[0] & 0xE0) == 0xC0) { cp = s[0] & 0x1F; len = 2; }
        else if ((s[0] & 0xF0) == 0xE0) { cp = s[0] & 0x0F; len = 3; }
        else if ((s[0] & 0xF8) == 0xF0) { cp = s[0] & 0x07; len = 4; }
        else throw RuntimeError(0, "ord: string does not start with valid UTF-8");
        if ((int)args[0].s.size() < len)
            throw RuntimeError(0, "ord: string does not start with valid UTF-8");
        for (int i = 1; i < len; i++) {
            if ((s[i] & 0xC0) != 0x80)
                throw RuntimeError(0, "ord: string does not start with valid UTF-8");
            cp = (cp << 6) | (s[i] & 0x3F);
        }
        return Value::Num(cp);
    });
    def("base64_decode", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Str)
            throw RuntimeError(0, "base64_decode expects a string");
        auto val = [](char c) -> int {
            if (c >= 'A' && c <= 'Z') return c - 'A';
            if (c >= 'a' && c <= 'z') return c - 'a' + 26;
            if (c >= '0' && c <= '9') return c - '0' + 52;
            if (c == '+') return 62;
            if (c == '/') return 63;
            return -1;
        };
        const std::string& in = args[0].s;
        std::string clean;
        for (size_t i = 0; i < in.size(); i++) {
            char c = in[i];
            if (c==' '||c=='\n'||c=='\r'||c=='\t') continue;
            if (c == '=') {
                for (size_t j = i; j < in.size(); j++)
                    if (in[j] != '=' && in[j]!=' ' && in[j]!='\n' && in[j]!='\r' && in[j]!='\t')
                        throw RuntimeError(0, "base64_decode: data after = padding at position " + std::to_string(j));
                break;
            }
            if (val(c) < 0)
                throw RuntimeError(0, std::string("base64_decode: invalid character '") + c +
                                      "' at position " + std::to_string(i));
            clean += c;
        }
        if (clean.size() % 4 == 1)
            throw RuntimeError(0, "base64_decode: length cannot be 1 mod 4 — the text is truncated");
        std::string out;
        unsigned acc = 0; int accBits = 0;
        for (char c : clean) {
            acc = ((acc << 6) | (unsigned)val(c)) & 0xFFFFFFu; accBits += 6;
            if (accBits >= 8) { accBits -= 8; out += (char)((acc >> accBits) & 0xFF); }
        }
        return Value::Str(out);
    });
    def("sha256", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Str)
            throw RuntimeError(0, "sha256 expects a string");
        return Value::Str(vela_sha::hex(vela_sha::digest(args[0].s)));
    });
    def("sha256_file", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Str)
            throw RuntimeError(0, "sha256_file expects a path string");
        std::ifstream in(args[0].s, std::ios::binary);
        if (!in) throw RuntimeError(0, "sha256_file: cannot open '" + args[0].s + "'");
        std::stringstream ss; ss << in.rdbuf();
        return Value::Str(vela_sha::hex(vela_sha::digest(ss.str())));
    });
    def("hmac_sha256", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Str || args[1].kind != Value::Kind::Str)
            throw RuntimeError(0, "hmac_sha256 expects (key, message) strings");
        return Value::Str(vela_sha::hex(vela_sha::hmac(args[0].s, args[1].s)));
    });
    def("pbkdf2_sha256", [](std::vector<Value>& args) -> Value {
        if (args.size() != 3 || args[0].kind != Value::Kind::Str ||
            args[1].kind != Value::Kind::Str || args[2].kind != Value::Kind::Num ||
            args[2].n < 1 || args[2].n != std::floor(args[2].n) || args[2].n > 10000000)
            throw RuntimeError(0, "pbkdf2_sha256 expects (password, salt, rounds 1..10000000)");
        std::string u = vela_sha::hmac(args[0].s, args[1].s + std::string("\0\0\0\x01", 4));
        std::string acc = u;
        for (long i = 1; i < (long)args[2].n; i++) {
            u = vela_sha::hmac(args[0].s, u);
            for (size_t j = 0; j < acc.size(); j++) acc[j] = (char)(acc[j] ^ u[j]);
        }
        return Value::Str(vela_sha::hex(acc));
    });
    def("random_bytes", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Num ||
            args[0].n != std::floor(args[0].n) || args[0].n < 0 || args[0].n > 1048576)
            throw RuntimeError(0, "random_bytes expects a whole count from 0 to 1048576");
        std::string raw;
        std::random_device rd;
        for (int i = 0; i < (int)args[0].n; i++) raw += (char)(rd() & 0xFF);
        return Value::Str(vela_sha::hex(raw));
    });
    def("uuid", [](std::vector<Value>& args) -> Value {
        if (!args.empty()) throw RuntimeError(0, "uuid expects no arguments");
        unsigned char b[16];
        std::random_device rd;
        for (int i = 0; i < 16; i++) b[i] = rd() & 0xFF;
        b[6] = (b[6] & 0x0F) | 0x40;
        b[8] = (b[8] & 0x3F) | 0x80;
        std::string raw((const char*)b, 16), h = vela_sha::hex(raw);
        return Value::Str(h.substr(0,8)+"-"+h.substr(8,4)+"-"+h.substr(12,4)+"-"+
                          h.substr(16,4)+"-"+h.substr(20,12));
    });
    def("utc_offset_min", [](std::vector<Value>& args) -> Value {
        if (!args.empty()) throw RuntimeError(0, "utc_offset_min expects no arguments");
        std::time_t t = std::time(nullptr);
        std::tm local{}, utc{};
        localtime_r(&t, &local); gmtime_r(&t, &utc);
        long diff = (long)std::difftime(std::mktime(&local), std::mktime(&utc));
        // mktime treats both as local; correct using tm_gmtoff when present.
#if defined(__linux__) || defined(__APPLE__)
        diff = (long)local.tm_gmtoff;
#endif
        return Value::Num(diff / 60.0);
    });
    def("write_out", [](std::vector<Value>& args) -> Value {
        for (size_t i = 0; i < args.size(); i++) {
            if (i) std::cout << ' ';
            std::cout << args[i].toString(false);
        }
        std::cout << std::flush;
        return Value::Nil();
    });
    def("term_size", [](std::vector<Value>& args) -> Value {
        if (!args.empty()) throw RuntimeError(0, "term_size expects no arguments");
        struct winsize ws{};
        long long cols = 80, rows = 24;
        if (ioctl(1, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0) {
            cols = ws.ws_col;
            rows = ws.ws_row;
        }
        auto out = gcMake<std::vector<Value>>(GcKind::Arr);
        out->push_back(Value::Num((double)cols));
        out->push_back(Value::Num((double)rows));
        return Value::Arr(out);
    });
    def("read_key", [](std::vector<Value>& args) -> Value {
        // One key press, no Enter needed: "a", "enter", "up", ...
        if (!args.empty()) throw RuntimeError(0, "read_key expects no arguments");
        if (!isatty(0))
            throw RuntimeError(0, "read_key needs a real terminal on stdin");
        struct termios before{}, raw{};
        tcgetattr(0, &before);
        raw = before;
        raw.c_lflag &= ~(ICANON | ECHO);
        raw.c_cc[VMIN] = 1;
        raw.c_cc[VTIME] = 0;
        tcsetattr(0, TCSANOW, &raw);
        char c = 0;
        ssize_t got = ::read(0, &c, 1);
        std::string key;
        if (got <= 0) key = "eof";
        else if (c == '\r' || c == '\n') key = "enter";
        else if (c == '\t') key = "tab";
        else if (c == 127 || c == '\b') key = "backspace";
        else if (c == 27) {
            char seq[2] = {0, 0};
            struct pollfd pfd{0, POLLIN, 0};
            if (poll(&pfd, 1, 30) > 0 && ::read(0, seq, 2) == 2 &&
                seq[0] == '[') {
                if (seq[1] == 'A') key = "up";
                else if (seq[1] == 'B') key = "down";
                else if (seq[1] == 'C') key = "right";
                else if (seq[1] == 'D') key = "left";
                else key = "escape";
            } else key = "escape";
        }
        else key = std::string(1, c);
        tcsetattr(0, TCSANOW, &before);
        return Value::Str(key);
    });
    def("is_terminal", [](std::vector<Value>& args) -> Value {
        if (!args.empty()) throw RuntimeError(0, "is_terminal expects no arguments");
        return Value::Bool(isatty(1) != 0);
    });
    // --- Filesystem depth ----------------------------------------------
    def("fs_stat", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Str)
            throw RuntimeError(0, "fs_stat expects a path string");
        struct stat st;
        if (stat(args[0].s.c_str(), &st) != 0) return Value::Nil();
        auto m = gcMake<std::map<std::string, Value>>(GcKind::Map);
        (*m)["kind"] = Value::Str(S_ISDIR(st.st_mode) ? "dir" : S_ISREG(st.st_mode) ? "file" : "other");
        (*m)["size"] = Value::Num((double)st.st_size);
        (*m)["modified_sec"] = Value::Num((double)st.st_mtime);
        return Value::Map(m);
    });
    def("fs_is_link", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Str)
            throw RuntimeError(0, "fs_is_link expects a path string");
        std::error_code ec;
        auto st = std::filesystem::symlink_status(args[0].s, ec);
        return Value::Bool(!ec && std::filesystem::is_symlink(st));
    });
    // Native remove_tree: never follows a symlink out of the tree, and
    // refuses the filesystem root, the current folder, any folder that
    // contains the current folder, and the home folder itself — however
    // the path is spelled ("./", "../", "x/..", "//" all resolve first).
    def("fs_remove_tree", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Str || args[0].s.empty())
            throw RuntimeError(0, "fs.remove_tree: refusing to delete '" +
                (args.size() == 1 ? args[0].toString(false) : std::string()) +
                "' — pass a real file or folder path");
        namespace fs = std::filesystem;
        fs::path path(args[0].s);
        std::error_code ec;
        auto lst = fs::symlink_status(path, ec);
        if (ec || !fs::exists(lst))
            throw RuntimeError(0, "fs.remove_tree: '" + args[0].s + "' does not exist");
        if (fs::is_symlink(lst)) {
            // Removing a link removes the link, never its target.
            if (!fs::remove(path, ec) || ec)
                throw RuntimeError(0, "fs.remove_tree: could not remove link '" +
                                          args[0].s + "'");
            return Value::Bool(true);
        }
        fs::path real = fs::canonical(path, ec);
        if (ec) throw RuntimeError(0, "fs.remove_tree: cannot resolve '" + args[0].s + "'");
        fs::path cwd = fs::canonical(fs::current_path(), ec);
        auto contains = [](const fs::path& outer, const fs::path& inner) {
            auto oi = outer.begin(), ii = inner.begin();
            for (; oi != outer.end(); ++oi, ++ii)
                if (ii == inner.end() || *oi != *ii) return false;
            return true;
        };
        bool refuse = real == real.root_path() || contains(real, cwd);
        if (const char* home = std::getenv("HOME")) {
            std::error_code hec;
            fs::path homeReal = fs::canonical(home, hec);
            if (!hec && real == homeReal) refuse = true;
        }
        if (refuse)
            throw RuntimeError(0, "fs.remove_tree: refusing to delete '" + args[0].s +
                "' — it is (or contains) the current folder or a root; "
                "pass a specific file or folder inside your project");
        // remove_all removes symlinks inside the tree as links; it does
        // not follow them into the folders they point at.
        fs::remove_all(real, ec);
        if (ec || fs::exists(fs::symlink_status(real, ec)))
            throw RuntimeError(0, "fs.remove_tree: could not fully delete '" +
                                      args[0].s + "'");
        return Value::Bool(true);
    });
    def("make_dir", [](std::vector<Value>& args) -> Value {
        if (args.empty() || args.size() > 2 || args[0].kind != Value::Kind::Str)
            throw RuntimeError(0, "make_dir expects (path) or (path, parents_bool)");
        bool parents = args.size() == 2 && args[1].kind == Value::Kind::Bool && args[1].b;
        if (!parents) {
            if (mkdir(args[0].s.c_str(), 0777) == 0) return Value::Bool(true);
            struct stat st;
            if (stat(args[0].s.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) return Value::Bool(false);
            throw RuntimeError(0, "make_dir could not create '" + args[0].s + "': " + std::strerror(errno));
        }
        std::string path = args[0].s, cur;
        bool made = false;
        for (size_t i = 0; i <= path.size(); i++) {
            if (i == path.size() || path[i] == '/') {
                if (!cur.empty() && cur != "." && cur != "/") {
                    if (mkdir(cur.c_str(), 0777) == 0) made = true;
                    else {
                        struct stat st;
                        if (stat(cur.c_str(), &st) != 0 || !S_ISDIR(st.st_mode))
                            throw RuntimeError(0, "make_dir could not create '" + cur + "': " + std::strerror(errno));
                    }
                }
                if (i < path.size()) cur += '/';
            } else cur += path[i];
        }
        return Value::Bool(made);
    });
    def("rename_file", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Str || args[1].kind != Value::Kind::Str)
            throw RuntimeError(0, "rename_file expects (from, to) path strings");
        if (std::rename(args[0].s.c_str(), args[1].s.c_str()) != 0)
            throw RuntimeError(0, "rename_file '" + args[0].s + "' -> '" + args[1].s +
                                  "' failed: " + std::strerror(errno));
        return Value::Nil();
    });
    def("copy_file", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Str || args[1].kind != Value::Kind::Str)
            throw RuntimeError(0, "copy_file expects (from, to) path strings");
        std::ifstream in(args[0].s, std::ios::binary);
        if (!in) throw RuntimeError(0, "copy_file cannot open '" + args[0].s + "' for reading");
        std::ofstream out(args[1].s, std::ios::binary | std::ios::trunc);
        if (!out) throw RuntimeError(0, "copy_file cannot open '" + args[1].s + "' for writing");
        out << in.rdbuf();
        if (!out) throw RuntimeError(0, "copy_file failed while writing '" + args[1].s + "'");
        return Value::Nil();
    });
    // --- Subprocess without a shell ------------------------------------
    def("run_argv", [](std::vector<Value>& args) -> Value {
        // run_argv([\"prog\", \"arg\", ...]) or run_argv(argv, input, timeout_ms)
        // -> %{status, stdout, stderr, timed_out}; no shell, no injection.
        if (args.empty() || args.size() > 3 || args[0].kind != Value::Kind::Arr ||
            args[0].arr->empty())
            throw RuntimeError(0, "run_argv expects a non-empty array like [\"ls\", \"-la\"]");
        std::vector<std::string> argv;
        for (auto& v : *args[0].arr) {
            if (v.kind != Value::Kind::Str)
                throw RuntimeError(0, "run_argv arguments must all be strings");
            argv.push_back(v.s);
        }
        std::string input;
        if (args.size() >= 2 && args[1].kind != Value::Kind::Nil) {
            if (args[1].kind != Value::Kind::Str)
                throw RuntimeError(0, "run_argv input must be a string or nil");
            input = args[1].s;
        }
        long timeoutMs = 0;
        if (args.size() >= 3 && args[2].kind != Value::Kind::Nil) {
            if (args[2].kind != Value::Kind::Num || args[2].n < 0)
                throw RuntimeError(0, "run_argv timeout_ms must be a non-negative number or nil");
            timeoutMs = (long)args[2].n;
        }
        int inPipe[2], outPipe[2], errPipe[2];
        if (pipe(inPipe) || pipe(outPipe) || pipe(errPipe))
            throw RuntimeError(0, "run_argv could not create pipes");
        pid_t pid = fork();
        if (pid < 0) throw RuntimeError(0, "run_argv could not start the process");
        if (pid == 0) {
            ::signal(SIGPIPE, SIG_DFL);
            dup2(inPipe[0], 0); dup2(outPipe[1], 1); dup2(errPipe[1], 2);
            close(inPipe[0]); close(inPipe[1]);
            close(outPipe[0]); close(outPipe[1]);
            close(errPipe[0]); close(errPipe[1]);
            std::vector<char*> cargv;
            for (auto& a : argv) cargv.push_back(const_cast<char*>(a.c_str()));
            cargv.push_back(nullptr);
            execvp(cargv[0], cargv.data());
            _exit(127);
        }
        close(inPipe[0]); close(outPipe[1]); close(errPipe[1]);
        // Writing input to a child that already exited must return
        // EPIPE, not kill the interpreter with SIGPIPE (CR-03).
        auto oldPipe = ::signal(SIGPIPE, SIG_IGN);
        // Feed stdin, drain stdout+stderr with poll so neither pipe blocks.
        int flags = fcntl(inPipe[1], F_GETFL, 0);
        fcntl(inPipe[1], F_SETFL, flags | O_NONBLOCK);
        fcntl(outPipe[0], F_SETFL, fcntl(outPipe[0], F_GETFL, 0) | O_NONBLOCK);
        fcntl(errPipe[0], F_SETFL, fcntl(errPipe[0], F_GETFL, 0) | O_NONBLOCK);
        std::string out, err;
        size_t written = 0;
        bool inOpen = true, outOpen = true, errOpen = true, timedOut = false;
        bool childDone = false;
        int status = 0;
        auto start = std::chrono::steady_clock::now();
        char buf[8192];
        // Keep looping while the child runs even if it closed both
        // output pipes: the timeout must still fire (CR-05).
        while (outOpen || errOpen || !childDone) {
            if (!childDone) {
                pid_t w = waitpid(pid, &status, WNOHANG);
                if (w == pid) childDone = true;
            }
            if (timeoutMs > 0 && std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - start).count() > timeoutMs) {
                kill(pid, SIGKILL); timedOut = true; break;
            }
            struct pollfd pfds[3];
            int nfds = 0;
            if (inOpen) { pfds[nfds] = {inPipe[1], POLLOUT, 0}; nfds++; }
            int outIdx = -1, errIdx = -1;
            if (outOpen) { outIdx = nfds; pfds[nfds] = {outPipe[0], POLLIN, 0}; nfds++; }
            if (errOpen) { errIdx = nfds; pfds[nfds] = {errPipe[0], POLLIN, 0}; nfds++; }
            int ready = nfds > 0 ? poll(pfds, nfds, 50)
                                  : (usleep(50000), 0);
            if (ready < 0 && errno != EINTR) break;
            if (inOpen) {
                if (written < input.size()) {
                    ssize_t w = write(inPipe[1], input.data() + written, input.size() - written);
                    if (w > 0) written += (size_t)w;
                    else if (w < 0 && errno != EAGAIN) { close(inPipe[1]); inOpen = false; }
                }
                if (inOpen && written >= input.size()) { close(inPipe[1]); inOpen = false; }
            }
            auto drain = [&](int fd, std::string& dst, bool& open) {
                ssize_t r;
                while ((r = read(fd, buf, sizeof(buf))) > 0) dst.append(buf, (size_t)r);
                if (r == 0) { close(fd); open = false; }
            };
            if (outOpen && outIdx >= 0 && (pfds[outIdx].revents & (POLLIN|POLLHUP))) drain(outPipe[0], out, outOpen);
            if (errOpen && errIdx >= 0 && (pfds[errIdx].revents & (POLLIN|POLLHUP))) drain(errPipe[0], err, errOpen);
        }
        if (inOpen) close(inPipe[1]);
        if (outOpen) close(outPipe[0]);
        if (errOpen) close(errPipe[0]);
        if (!childDone) waitpid(pid, &status, 0);
        ::signal(SIGPIPE, oldPipe);
        auto m = gcMake<std::map<std::string, Value>>(GcKind::Map);
        (*m)["status"] = timedOut ? Value::Nil()
                                  : Value::Num(WIFEXITED(status) ? WEXITSTATUS(status) : -1);
        (*m)["stdout"] = Value::Str(out);
        (*m)["stderr"] = Value::Str(err);
        (*m)["timed_out"] = Value::Bool(timedOut);
        return Value::Map(m);
    });
    // --- HTTP client (plain http; https needs TLS, honest error) -------
    def("http_request", [](std::vector<Value>& args) -> Value {
        // http_request(method, url, body_or_nil, headers_map_or_nil, timeout_ms)
        if (args.size() < 2 || args.size() > 5 ||
            args[0].kind != Value::Kind::Str || args[1].kind != Value::Kind::Str)
            throw RuntimeError(0, "http_request expects (method, url, body, headers, timeout_ms)");
        std::string method = args[0].s, url = args[1].s;
        auto hasCrlf = [](const std::string& x) {
            return x.find('\r') != std::string::npos ||
                   x.find('\n') != std::string::npos;
        };
        if (hasCrlf(method) || hasCrlf(url) ||
            method.find(' ') != std::string::npos)
            throw RuntimeError(0, "http_request: method and url must not contain spaces or line breaks");
        if (args.size() >= 4 && args[3].kind == Value::Kind::Map)
            for (auto& kv : *args[3].map)
                if (hasCrlf(kv.first) ||
                    (kv.second.kind == Value::Kind::Str && hasCrlf(kv.second.s)))
                    throw RuntimeError(0, "http_request: header names and values must not contain line breaks");
        std::string body;
        bool hasBody = args.size() >= 3 && args[2].kind == Value::Kind::Str;
        if (hasBody) body = args[2].s;
        long timeoutMs = 10000;
        if (args.size() >= 5 && args[4].kind == Value::Kind::Num) timeoutMs = (long)args[4].n;
        bool tls = url.rfind("https://", 0) == 0;
        if (!tls && url.rfind("http://", 0) != 0)
            throw RuntimeError(0, "http_request: url must start with http:// or https:// (got '" + url + "')");
        std::string rest = url.substr(tls ? 8 : 7);
        size_t slash = rest.find('/');
        std::string hostport = slash == std::string::npos ? rest : rest.substr(0, slash);
        std::string path = slash == std::string::npos ? "/" : rest.substr(slash);
        std::string host = hostport; int port = tls ? 443 : 80;
        size_t colon = hostport.rfind(':');
        if (colon != std::string::npos) {
            host = hostport.substr(0, colon);
            port = std::atoi(hostport.substr(colon + 1).c_str());
            if (port <= 0 || port > 65535)
                throw RuntimeError(0, "http_request: bad port in url '" + url + "'");
        }
        if (host.empty()) throw RuntimeError(0, "http_request: url has no host");
        // Proxy support: honor https_proxy/http_proxy (and uppercase),
        // with no_proxy bypass for listed hosts. HTTPS goes through a
        // CONNECT tunnel, so TLS still verifies the real origin.
        std::string proxyHost, proxyAuth;
        int proxyPort = 0;
        {
            auto envOf = [](const char* a, const char* b) -> std::string {
                const char* v = std::getenv(a);
                if (!v || !*v) v = std::getenv(b);
                return v ? v : "";
            };
            std::string noProxy = envOf("no_proxy", "NO_PROXY");
            bool bypass = false;
            size_t np = 0;
            while (np <= noProxy.size()) {
                size_t comma = noProxy.find(',', np);
                std::string item = noProxy.substr(np, comma == std::string::npos
                                                          ? std::string::npos : comma - np);
                size_t b0 = item.find_first_not_of(" \t");
                size_t e0 = item.find_last_not_of(" \t");
                item = b0 == std::string::npos ? "" : item.substr(b0, e0 - b0 + 1);
                if (item == "*" || item == host ||
                    (!item.empty() && item[0] == '.' && host.size() > item.size() &&
                     host.compare(host.size() - item.size(), item.size(), item) == 0))
                    bypass = true;
                if (comma == std::string::npos) break;
                np = comma + 1;
            }
            std::string proxy = bypass ? "" : (tls ? envOf("https_proxy", "HTTPS_PROXY")
                                                    : envOf("http_proxy", "HTTP_PROXY"));
            if (proxy.empty() && !bypass) proxy = envOf("all_proxy", "ALL_PROXY");
            if (!proxy.empty()) {
                std::string p = proxy;
                size_t scheme = p.find("://");
                if (scheme != std::string::npos) p = p.substr(scheme + 3);
                size_t pslash = p.find('/');
                if (pslash != std::string::npos) p = p.substr(0, pslash);
                size_t at = p.rfind('@');
                if (at != std::string::npos) {
                    std::string cred = p.substr(0, at);
                    p = p.substr(at + 1);
                    static const char* b64 =
                        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
                    std::string enc;
                    for (size_t i = 0; i < cred.size(); i += 3) {
                        size_t rem = cred.size() - i;
                        unsigned v = (unsigned char)cred[i] << 16;
                        if (rem > 1) v |= (unsigned char)cred[i + 1] << 8;
                        if (rem > 2) v |= (unsigned char)cred[i + 2];
                        enc += b64[(v >> 18) & 63];
                        enc += b64[(v >> 12) & 63];
                        enc += rem > 1 ? b64[(v >> 6) & 63] : '=';
                        enc += rem > 2 ? b64[v & 63] : '=';
                    }
                    proxyAuth = enc;
                }
                size_t pcolon = p.rfind(':');
                if (pcolon != std::string::npos) {
                    proxyHost = p.substr(0, pcolon);
                    proxyPort = std::atoi(p.substr(pcolon + 1).c_str());
                } else {
                    proxyHost = p;
                    proxyPort = 3128;
                }
                if (proxyHost.empty() || proxyPort <= 0 || proxyPort > 65535) {
                    proxyHost.clear(); proxyPort = 0; proxyAuth.clear();
                }
            }
        }
        bool useProxy = !proxyHost.empty();
        std::string connectHost = useProxy ? proxyHost : host;
        int connectPort = useProxy ? proxyPort : port;
        struct addrinfo hints{}, *res = nullptr;
        hints.ai_family = AF_UNSPEC; hints.ai_socktype = SOCK_STREAM;
        if (getaddrinfo(connectHost.c_str(), std::to_string(connectPort).c_str(), &hints, &res) != 0)
            throw RuntimeError(0, "http_request: could not resolve host '" + connectHost + "'");
        int sock = -1;
        for (auto* rp = res; rp; rp = rp->ai_next) {
            sock = socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
            if (sock < 0) continue;
            struct timeval tv{(long)(timeoutMs / 1000), (long)((timeoutMs % 1000) * 1000)};
            setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
            setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
            if (connect(sock, rp->ai_addr, rp->ai_addrlen) == 0) break;
            close(sock); sock = -1;
        }
        freeaddrinfo(res);
        if (sock < 0)
            throw RuntimeError(0, "http_request: could not connect to " + host + ":" +
                                  std::to_string(port) + " — is the server running?");
        if (useProxy && tls) {
            std::string target = host + ":" + std::to_string(port);
            std::string conn = "CONNECT " + target + " HTTP/1.1\r\nHost: " + target + "\r\n";
            if (!proxyAuth.empty()) conn += "Proxy-Authorization: Basic " + proxyAuth + "\r\n";
            conn += "\r\n";
            size_t csent = 0;
            while (csent < conn.size()) {
                ssize_t w = send(sock, conn.data() + csent, conn.size() - csent, 0);
                if (w <= 0) { close(sock); throw RuntimeError(0, "http_request: proxy CONNECT failed"); }
                csent += (size_t)w;
            }
            std::string resp;
            char cbuf[4096];
            while (resp.find("\r\n\r\n") == std::string::npos && resp.size() < 65536) {
                ssize_t r = recv(sock, cbuf, sizeof(cbuf), 0);
                if (r <= 0) break;
                resp.append(cbuf, (size_t)r);
            }
            int pstatus = 0;
            { std::istringstream hs(resp); std::string ver; hs >> ver >> pstatus; }
            if (pstatus != 200) {
                close(sock);
                throw RuntimeError(0, "http_request: proxy refused CONNECT to " + target +
                                          " (status " + std::to_string(pstatus) + ")");
            }
        }
        // HTTPS via dlopen'd OpenSSL (same no-link-dependency pattern as
        // SQLite/GPU): certificate chain AND hostname are verified, so
        // https:// here means the real thing, not encrypted-but-blind.
        struct TlsApi {
            void* sslLib = nullptr; void* cryptoLib = nullptr;
            const void* (*clientMethod)() = nullptr;
            void* (*ctxNew)(const void*) = nullptr;
            int (*ctxDefaultPaths)(void*) = nullptr;
            void (*ctxSetVerify)(void*, int, void*) = nullptr;
            void* (*sslNew)(void*) = nullptr;
            int (*sslSetFd)(void*, int) = nullptr;
            int (*sslSet1Host)(void*, const char*) = nullptr;
            long (*sslCtrl)(void*, int, long, void*) = nullptr;
            int (*sslConnect)(void*) = nullptr;
            int (*sslWrite)(void*, const void*, int) = nullptr;
            int (*sslRead)(void*, void*, int) = nullptr;
            int (*sslShutdown)(void*) = nullptr;
            void (*sslFree)(void*) = nullptr;
            void (*ctxFree)(void*) = nullptr;
            long (*sslVerifyResult)(void*) = nullptr;
            unsigned long (*errGet)() = nullptr;
            void (*errString)(unsigned long, char*, size_t) = nullptr;
            bool ok = false;
        };
        static TlsApi tlsApi;
        void* ssl = nullptr; void* sslCtx = nullptr;
        auto closeAll = [&]() {
            if (ssl) { tlsApi.sslShutdown(ssl); tlsApi.sslFree(ssl); ssl = nullptr; }
            if (sslCtx) { tlsApi.ctxFree(sslCtx); sslCtx = nullptr; }
            if (sock >= 0) { close(sock); sock = -1; }
        };
        if (tls) {
#if defined(_WIN32) || defined(VELA_NO_GPU)
            close(sock);
            throw RuntimeError(0, "http_request: https:// is not available in this build "
                                  "(no OpenSSL) — use http:// or run_argv([\"curl\", ...])");
#else
            if (!tlsApi.sslLib) {
                const char* sslNames[] = {"libssl.so.3", "libssl.so", "libssl.dylib", nullptr};
                const char* cryptoNames[] = {"libcrypto.so.3", "libcrypto.so", "libcrypto.dylib", nullptr};
                for (int i = 0; sslNames[i] && !tlsApi.sslLib; i++)
                    tlsApi.sslLib = dlopen(sslNames[i], RTLD_NOW);
                for (int i = 0; cryptoNames[i] && !tlsApi.cryptoLib; i++)
                    tlsApi.cryptoLib = dlopen(cryptoNames[i], RTLD_NOW);
                if (tlsApi.sslLib && tlsApi.cryptoLib) {
                    auto sym = [](void* lib, const char* n) { return dlsym(lib, n); };
                    tlsApi.clientMethod = (const void* (*)())sym(tlsApi.sslLib, "TLS_client_method");
                    tlsApi.ctxNew = (void* (*)(const void*))sym(tlsApi.sslLib, "SSL_CTX_new");
                    tlsApi.ctxDefaultPaths = (int (*)(void*))sym(tlsApi.sslLib, "SSL_CTX_set_default_verify_paths");
                    tlsApi.ctxSetVerify = (void (*)(void*, int, void*))sym(tlsApi.sslLib, "SSL_CTX_set_verify");
                    tlsApi.sslNew = (void* (*)(void*))sym(tlsApi.sslLib, "SSL_new");
                    tlsApi.sslSetFd = (int (*)(void*, int))sym(tlsApi.sslLib, "SSL_set_fd");
                    tlsApi.sslSet1Host = (int (*)(void*, const char*))sym(tlsApi.sslLib, "SSL_set1_host");
                    tlsApi.sslCtrl = (long (*)(void*, int, long, void*))sym(tlsApi.sslLib, "SSL_ctrl");
                    tlsApi.sslConnect = (int (*)(void*))sym(tlsApi.sslLib, "SSL_connect");
                    tlsApi.sslWrite = (int (*)(void*, const void*, int))sym(tlsApi.sslLib, "SSL_write");
                    tlsApi.sslRead = (int (*)(void*, void*, int))sym(tlsApi.sslLib, "SSL_read");
                    tlsApi.sslShutdown = (int (*)(void*))sym(tlsApi.sslLib, "SSL_shutdown");
                    tlsApi.sslFree = (void (*)(void*))sym(tlsApi.sslLib, "SSL_free");
                    tlsApi.ctxFree = (void (*)(void*))sym(tlsApi.sslLib, "SSL_CTX_free");
                    tlsApi.sslVerifyResult = (long (*)(void*))sym(tlsApi.sslLib, "SSL_get_verify_result");
                    tlsApi.errGet = (unsigned long (*)())sym(tlsApi.cryptoLib, "ERR_get_error");
                    tlsApi.errString = (void (*)(unsigned long, char*, size_t))sym(tlsApi.cryptoLib, "ERR_error_string_n");
                    tlsApi.ok = tlsApi.clientMethod && tlsApi.ctxNew && tlsApi.ctxDefaultPaths &&
                                tlsApi.ctxSetVerify && tlsApi.sslNew && tlsApi.sslSetFd &&
                                tlsApi.sslSet1Host && tlsApi.sslCtrl && tlsApi.sslConnect &&
                                tlsApi.sslWrite && tlsApi.sslRead && tlsApi.sslShutdown &&
                                tlsApi.sslFree && tlsApi.ctxFree && tlsApi.sslVerifyResult;
                }
            }
            if (!tlsApi.ok) {
                close(sock);
                throw RuntimeError(0, "http_request: https:// needs OpenSSL (libssl), which was "
                                      "not found on this system — use http:// or run_argv([\"curl\", ...])");
            }
            sslCtx = tlsApi.ctxNew(tlsApi.clientMethod());
            if (!sslCtx) { close(sock); throw RuntimeError(0, "http_request: could not create TLS context"); }
            tlsApi.ctxDefaultPaths(sslCtx);
            tlsApi.ctxSetVerify(sslCtx, 1 /* SSL_VERIFY_PEER */, nullptr);
            ssl = tlsApi.sslNew(sslCtx);
            if (!ssl) { closeAll(); throw RuntimeError(0, "http_request: could not create TLS session"); }
            tlsApi.sslSetFd(ssl, sock);
            tlsApi.sslSet1Host(ssl, host.c_str());
            // SNI: SSL_CTRL_SET_TLSEXT_HOSTNAME=55, TLSEXT_NAMETYPE_host_name=0
            tlsApi.sslCtrl(ssl, 55, 0, (void*)host.c_str());
            if (tlsApi.sslConnect(ssl) != 1) {
                std::string why = "handshake failed";
                if (tlsApi.errGet && tlsApi.errString) {
                    unsigned long e = tlsApi.errGet();
                    if (e) { char eb[256]; tlsApi.errString(e, eb, sizeof(eb)); why = eb; }
                }
                closeAll();
                throw RuntimeError(0, "http_request: TLS handshake with " + host + " failed: " + why);
            }
            if (tlsApi.sslVerifyResult(ssl) != 0) {
                closeAll();
                throw RuntimeError(0, "http_request: certificate for " + host +
                                      " did not verify — refusing to continue");
            }
#endif
        }
        std::string reqTarget = (useProxy && !tls) ? url : path;
        std::string req = method + " " + reqTarget + " HTTP/1.1\r\nHost: " + hostport +
                          "\r\nConnection: close\r\nAccept: */*\r\n";
        if (useProxy && !tls && !proxyAuth.empty())
            req += "Proxy-Authorization: Basic " + proxyAuth + "\r\n";
        if (args.size() >= 4 && args[3].kind == Value::Kind::Map) {
            for (auto& kv : *args[3].map)
                if (kv.second.kind == Value::Kind::Str)
                    req += kv.first + ": " + kv.second.s + "\r\n";
        }
        if (hasBody) req += "Content-Length: " + std::to_string(body.size()) + "\r\n";
        req += "\r\n" + body;
        size_t sent = 0;
        while (sent < req.size()) {
            ssize_t w = ssl ? tlsApi.sslWrite(ssl, req.data() + sent, (int)(req.size() - sent))
                            : send(sock, req.data() + sent, req.size() - sent, 0);
            if (w <= 0) { closeAll(); throw RuntimeError(0, "http_request: failed sending to " + host); }
            sent += (size_t)w;
        }
        std::string raw; char buf[8192]; ssize_t r;
        bool readFailed = false;
        while ((r = ssl ? tlsApi.sslRead(ssl, buf, sizeof(buf))
                        : recv(sock, buf, sizeof(buf), 0)) > 0) raw.append(buf, (size_t)r);
        if (!ssl && r < 0) readFailed = true;  // timeout/reset, not a clean end
        closeAll();
        if (readFailed)
            throw RuntimeError(0, "http_request: connection to " + host +
                                  " broke before the full response arrived");
        if (raw.empty())
            throw RuntimeError(0, "http_request: empty response from " + host +
                                  " (timed out after " + std::to_string(timeoutMs) + " ms?)");
        size_t headEnd = raw.find("\r\n\r\n");
        if (headEnd == std::string::npos)
            throw RuntimeError(0, "http_request: " + host +
                                  " closed before finishing the response headers");
        std::string head = raw.substr(0, headEnd);
        std::string respBody = raw.substr(headEnd + 4);
        int status = 0;
        {
            std::istringstream hs(head); std::string ver; hs >> ver >> status;
            if (ver.rfind("HTTP/", 0) != 0 || status < 100 || status > 599) {
                throw RuntimeError(0, "http_request: " + host +
                                      " sent a malformed response (bad status line)");
            }
        }
        auto headers = gcMake<std::map<std::string, Value>>(GcKind::Map);
        bool chunked = false;
        long long contentLength = -1;
        {
            std::istringstream hs(head); std::string line; std::getline(hs, line);
            while (std::getline(hs, line)) {
                if (!line.empty() && line.back() == '\r') line.pop_back();
                size_t c = line.find(':');
                if (c == std::string::npos) continue;
                std::string name = line.substr(0, c), value = line.substr(c + 1);
                size_t b = value.find_first_not_of(" \t");
                if (b != std::string::npos) value = value.substr(b);
                for (auto& ch : name) ch = std::tolower((unsigned char)ch);
                (*headers)[name] = Value::Str(value);
                if (name == "transfer-encoding" && value.find("chunked") != std::string::npos)
                    chunked = true;
                if (name == "content-length") {
                    char* endp = nullptr;
                    long long v = std::strtoll(value.c_str(), &endp, 10);
                    if (endp == value.c_str() || *endp != '\0' || v < 0)
                        throw RuntimeError(0, "http_request: " + host +
                                              " sent a bad Content-Length '" + value + "'");
                    if (contentLength >= 0 && contentLength != v)
                        throw RuntimeError(0, "http_request: " + host +
                                              " sent conflicting Content-Length headers");
                    contentLength = v;
                }
            }
        }
        // A short body is a failed download, never a success.
        // HEAD, 204 and 304 carry no body by definition.
        bool noBody = method == "HEAD" || status == 204 || status == 304 ||
                      (status >= 100 && status < 200);
        if (noBody) {
            respBody.clear();
        } else if (chunked) {
            std::string decoded; size_t p = 0; bool terminated = false;
            while (p < respBody.size()) {
                size_t eol = respBody.find("\r\n", p);
                if (eol == std::string::npos) break;
                std::string sizeText = respBody.substr(p, eol - p);
                size_t semi = sizeText.find(';');  // chunk extensions
                if (semi != std::string::npos) sizeText = sizeText.substr(0, semi);
                char* endp = nullptr;
                long long sz = std::strtoll(sizeText.c_str(), &endp, 16);
                if (endp == sizeText.c_str() || *endp != '\0' || sz < 0)
                    throw RuntimeError(0, "http_request: " + host +
                                          " sent a bad chunk size '" + sizeText + "'");
                if (sz == 0) { terminated = true; break; }
                if (eol + 2 + (size_t)sz + 2 > respBody.size() ||
                    respBody.compare(eol + 2 + (size_t)sz, 2, "\r\n") != 0)
                    break;  // cut off mid-chunk: handled below
                decoded += respBody.substr(eol + 2, (size_t)sz);
                p = eol + 2 + (size_t)sz + 2;
            }
            if (!terminated)
                throw RuntimeError(0, "http_request: connection closed before " +
                                      host + " finished sending the body " +
                                      "(chunked response never terminated)");
            respBody = decoded;
        } else if (contentLength >= 0) {
            if ((long long)respBody.size() < contentLength)
                throw RuntimeError(0, "http_request: connection closed before " +
                                      host + " finished sending the body (" +
                                      std::to_string(respBody.size()) + " of " +
                                      std::to_string(contentLength) + " bytes)");
            respBody = respBody.substr(0, (size_t)contentLength);
        }
        auto m = gcMake<std::map<std::string, Value>>(GcKind::Map);
        (*m)["status"] = Value::Num(status);
        (*m)["headers"] = Value::Map(headers);
        (*m)["body"] = Value::Str(respBody);
        return Value::Map(m);
    });

    // Regex: linear-time Pike VM (vela_re above) — no pattern can hang.
    auto reCompile = [](const std::string& pat) -> vela_re::Regex {
        try { return vela_re::Regex(pat); }
        catch (const vela_re::ReError& e) {
            throw RuntimeError(0, "invalid regex: " + e.msg);
        }
    };
    // Regex caps are character positions; convert to byte slices here.
    auto reSlice = [](const std::string& text, int a, int b) -> std::string {
        auto chars = utf8Chars(text);
        std::string out;
        for (int i = a; i < b && i < (int)chars.size(); i++)
            if (i >= 0) out += chars[i];
        return out;
    };
    auto reCharLen = [](const std::string& text) -> int {
        return (int)utf8Chars(text).size();
    };
    def("re_match", [reCompile](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Str || args[1].kind != Value::Kind::Str)
            throw RuntimeError(0, "re_match expects (pattern, string)");
        auto re = reCompile(args[0].s);
        return Value::Bool(!re.search(args[1].s).empty());
    });
    // --- HTTP server: http_serve(port, handler, max_requests, host) ----
    // handler(request_map) -> response_map %{status, headers, body},
    // a string (200 text/html), or nil (404). Blocking; max_requests 0
    // serves forever. std/web.vel builds routes/static/templates on top.
    // Connections are polled and buffered concurrently, so one idle or
    // slow-drip client cannot block the others (SEC-07); the handler
    // itself still runs one request at a time on this thread. Each
    // connection has one overall 10s deadline to deliver its request,
    // and sends carry a timeout too. A reset connection fails with
    // EPIPE, never SIGPIPE (ignored in main; MSG_NOSIGNAL where present).
    def("http_serve", [this](std::vector<Value>& args) -> Value {
        if (args.size() < 2 || args.size() > 4 ||
            args[0].kind != Value::Kind::Num ||
            (args[1].kind != Value::Kind::Func && args[1].kind != Value::Kind::Native))
            throw RuntimeError(0, "http_serve expects (port, handler, max_requests, host)");
        int port = (int)args[0].n;
        if (port < 0 || port > 65535)
            throw RuntimeError(0, "http_serve: port must be 0 to 65535 (0 picks a free port)");
        long long maxRequests = 0;
        if (args.size() >= 3 && args[2].kind == Value::Kind::Num)
            maxRequests = (long long)args[2].n;
        std::string host = "127.0.0.1";
        if (args.size() >= 4 && args[3].kind == Value::Kind::Str) host = args[3].s;
        Value handler = args[1];

        struct addrinfo hints{}, *res = nullptr;
        hints.ai_family = AF_UNSPEC; hints.ai_socktype = SOCK_STREAM;
        hints.ai_flags = AI_PASSIVE;
        if (getaddrinfo(host == "0.0.0.0" ? nullptr : host.c_str(),
                        std::to_string(port).c_str(), &hints, &res) != 0)
            throw RuntimeError(0, "http_serve: could not resolve host '" + host + "'");
        int listener = -1;
        for (auto* rp = res; rp; rp = rp->ai_next) {
            listener = socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
            if (listener < 0) continue;
            int one = 1;
            setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
            if (bind(listener, rp->ai_addr, rp->ai_addrlen) == 0 &&
                listen(listener, 64) == 0) break;
            close(listener); listener = -1;
        }
        freeaddrinfo(res);
        if (listener < 0)
            throw RuntimeError(0, "http_serve: could not listen on " + host + ":" +
                                      std::to_string(port) +
                                      " — is the port already in use?");
        if (port == 0) {
            struct sockaddr_storage ss{}; socklen_t sl = sizeof(ss);
            if (getsockname(listener, (struct sockaddr*)&ss, &sl) == 0) {
                if (ss.ss_family == AF_INET)
                    port = ntohs(((struct sockaddr_in*)&ss)->sin_port);
                else if (ss.ss_family == AF_INET6)
                    port = ntohs(((struct sockaddr_in6*)&ss)->sin6_port);
            }
            std::cerr << "http_serve: listening on http://" << host << ":" << port << "/\n";
        }
        auto respond = [](int client, int status, const std::string& ctype,
                          const std::string& respBody,
                          const std::map<std::string, Value>* extra,
                          bool headOnly) {
            static const std::map<int, const char*> reasons = {
                {200, "OK"}, {201, "Created"}, {204, "No Content"},
                {301, "Moved Permanently"}, {302, "Found"},
                {400, "Bad Request"}, {401, "Unauthorized"},
                {403, "Forbidden"}, {404, "Not Found"},
                {405, "Method Not Allowed"}, {408, "Request Timeout"},
                {413, "Payload Too Large"}, {500, "Internal Server Error"}};
            auto rit = reasons.find(status);
            std::string resp = "HTTP/1.1 " + std::to_string(status) + " " +
                (rit == reasons.end() ? "Status" : rit->second) + "\r\n";
            auto clean = [](std::string x) {
                std::string y;
                for (char ch : x) if (ch != '\r' && ch != '\n') y += ch;
                return y;
            };
            resp += "Content-Type: " + clean(ctype) + "\r\n";
            resp += "Content-Length: " + std::to_string(respBody.size()) + "\r\n";
            resp += "Connection: close\r\n";
            if (extra) for (auto& kv : *extra)
                if (kv.second.kind == Value::Kind::Str &&
                    kv.first != "content-type" && kv.first != "content-length")
                    resp += clean(kv.first) + ": " + clean(kv.second.s) + "\r\n";
            resp += "\r\n";
            if (!headOnly) resp += respBody;
            size_t sent = 0;
            while (sent < resp.size()) {
#ifdef MSG_NOSIGNAL
                ssize_t w = send(client, resp.data() + sent, resp.size() - sent,
                                 MSG_NOSIGNAL);
#else
                ssize_t w = send(client, resp.data() + sent, resp.size() - sent, 0);
#endif
                if (w <= 0) break; // dead client: EPIPE, not a crash
                sent += (size_t)w;
            }
        };
        struct Client {
            int fd;
            std::string raw;
            size_t headEnd = std::string::npos;
            long long contentLength = -1; // -1: header not parsed yet
            bool badLength = false;
            bool chunked = false;
            std::chrono::steady_clock::time_point deadline;
        };
        std::vector<Client> clients;
        long long served = 0;
        auto finishClient = [&](size_t i) {
            close(clients[i].fd);
            clients.erase(clients.begin() + (long)i);
            served++;
        };
        // Dispatch one complete (or definitively broken) request.
        std::function<void(size_t)> dispatch = [&](size_t i) {
            Client& c = clients[i];
            int client = c.fd;
            if (c.headEnd == std::string::npos) {
                respond(client, 400, "text/plain; charset=utf-8",
                        "bad request", nullptr, false);
                finishClient(i);
                return;
            }
            if (c.chunked) {
                // Chunked request bodies are not decoded here;
                // say so instead of handing the handler an empty body.
                respond(client, 501, "text/plain; charset=utf-8",
                        "chunked request bodies are not supported; send Content-Length",
                        nullptr, false);
                finishClient(i);
                return;
            }
            if (c.badLength || c.contentLength < 0) {
                respond(client, 400, "text/plain; charset=utf-8",
                        "bad request", nullptr, false);
                finishClient(i);
                return;
            }
            if (c.contentLength > 16 * 1024 * 1024) {
                respond(client, 413, "text/plain; charset=utf-8",
                        "request body too large", nullptr, false);
                finishClient(i);
                return;
            }
            if ((long long)(c.raw.size() - c.headEnd - 4) < c.contentLength) {
                // Client closed (or timed out) mid-body: never hand the
                // handler a truncated request as if it were whole.
                respond(client, 400, "text/plain; charset=utf-8",
                        "incomplete request body", nullptr, false);
                finishClient(i);
                return;
            }
            std::string head = c.raw.substr(0, c.headEnd);
            std::string reqBody = c.raw.substr(c.headEnd + 4,
                                               (size_t)c.contentLength);
            std::string method, target, version;
            {
                std::istringstream hs(head);
                hs >> method >> target >> version;
            }
            bool headOnly = method == "HEAD";
            auto reqHeaders = gcMake<std::map<std::string, Value>>(GcKind::Map);
            {
                std::istringstream hs(head); std::string line; std::getline(hs, line);
                while (std::getline(hs, line)) {
                    if (!line.empty() && line.back() == '\r') line.pop_back();
                    size_t colon = line.find(':');
                    if (colon == std::string::npos) continue;
                    std::string name = line.substr(0, colon),
                                value = line.substr(colon + 1);
                    size_t b = value.find_first_not_of(" \t");
                    value = b == std::string::npos ? "" : value.substr(b);
                    size_t e = value.find_last_not_of(" \t\r");
                    value = e == std::string::npos ? "" : value.substr(0, e + 1);
                    for (auto& ch : name) ch = std::tolower((unsigned char)ch);
                    (*reqHeaders)[name] = Value::Str(value);
                }
            }
            std::string path = target, query;
            size_t q = target.find('?');
            if (q != std::string::npos) {
                path = target.substr(0, q);
                query = target.substr(q + 1);
            }
            auto req = gcMake<std::map<std::string, Value>>(GcKind::Map);
            (*req)["method"] = Value::Str(method);
            (*req)["path"] = Value::Str(path);
            (*req)["query"] = Value::Str(query);
            (*req)["headers"] = Value::Map(reqHeaders);
            (*req)["body"] = Value::Str(reqBody);
            (*req)["port"] = Value::Num(port);
            try {
                std::vector<Value> hargs = {Value::Map(req)};
                Value out = call(handler, hargs, 0);
                if (out.isNil()) {
                    respond(client, 404, "text/plain; charset=utf-8",
                            "not found: " + path, nullptr, headOnly);
                } else if (out.kind == Value::Kind::Str) {
                    respond(client, 200, "text/html; charset=utf-8",
                            out.s, nullptr, headOnly);
                } else if (out.kind == Value::Kind::Map) {
                    int status = 200;
                    std::string ctype = "text/html; charset=utf-8";
                    std::string respBody;
                    auto sit = out.map->find("status");
                    if (sit != out.map->end() && sit->second.kind == Value::Kind::Num)
                        status = (int)sit->second.n;
                    if (status < 100 || status > 599) {
                        std::cerr << "http_serve handler error: status "
                                  << status << " is not a valid HTTP status\n";
                        respond(client, 500, "text/plain; charset=utf-8",
                                "internal error", nullptr, headOnly);
                        finishClient(i);
                        return;
                    }
                    auto bit = out.map->find("body");
                    if (bit != out.map->end() && bit->second.kind == Value::Kind::Str)
                        respBody = bit->second.s;
                    const std::map<std::string, Value>* extra = nullptr;
                    auto hit = out.map->find("headers");
                    if (hit != out.map->end() && hit->second.kind == Value::Kind::Map) {
                        extra = hit->second.map.get();
                        auto cit = extra->find("content-type");
                        if (cit != extra->end() && cit->second.kind == Value::Kind::Str)
                            ctype = cit->second.s;
                    }
                    respond(client, status, ctype, respBody, extra, headOnly);
                } else {
                    std::cerr << "http_serve handler error: handler must return "
                                 "a string, a response map, or nil\n";
                    respond(client, 500, "text/plain; charset=utf-8",
                            "internal error", nullptr, headOnly);
                }
            } catch (const RuntimeError& e) {
                // Detail goes to the server log only; the client gets a
                // plain 500 with no paths or internals (SEC-09).
                std::cerr << "http_serve handler error: " << e.what() << "\n";
                respond(client, 500, "text/plain; charset=utf-8",
                        "internal error", nullptr, headOnly);
            } catch (const ErrorSignal& e) {
                std::cerr << "http_serve handler error: "
                          << e.value.toString(false) << "\n";
                respond(client, 500, "text/plain; charset=utf-8",
                        "internal error", nullptr, headOnly);
            }
            finishClient(i);
        };
        while (maxRequests == 0 || served < maxRequests) {
            std::vector<struct pollfd> pfds;
            pfds.push_back({listener, POLLIN, 0});
            for (auto& c : clients) pfds.push_back({c.fd, POLLIN, 0});
            int ready = poll(pfds.data(), pfds.size(), 250);
            auto now = std::chrono::steady_clock::now();
            if (ready > 0 && (pfds[0].revents & POLLIN)) {
                int client = accept(listener, nullptr, nullptr);
                if (client >= 0) {
                    struct timeval tv{10, 0};
                    setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
                    setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
                    if (clients.size() < 128)
                        clients.push_back(Client{client, "", std::string::npos,
                            -1, false, false, now + std::chrono::seconds(10)});
                    else close(client); // shed load rather than grow forever
                }
            }
            // Walk backwards: dispatch/finish erases from clients.
            for (long i = (long)clients.size() - 1; i >= 0; i--) {
                if (maxRequests > 0 && served >= maxRequests) break;
                Client& c = clients[(size_t)i];
                short rev = (ready > 0 && (size_t)(i + 1) < pfds.size())
                                ? pfds[(size_t)i + 1].revents : 0;
                bool eof = false;
                if (rev & (POLLIN | POLLHUP | POLLERR)) {
                    char buf[8192];
                    ssize_t r = recv(c.fd, buf, sizeof(buf), 0);
                    if (r > 0) c.raw.append(buf, (size_t)r);
                    else eof = true;
                }
                if (c.headEnd == std::string::npos) {
                    c.headEnd = c.raw.find("\r\n\r\n");
                    if (c.headEnd != std::string::npos) {
                        // Parse headers line by line: only a real
                        // Content-Length header counts (a substring
                        // search also matched x-content-length:).
                        c.contentLength = 0;
                        std::istringstream hs(c.raw.substr(0, c.headEnd));
                        std::string line;
                        std::getline(hs, line);
                        while (std::getline(hs, line)) {
                            if (!line.empty() && line.back() == '\r')
                                line.pop_back();
                            size_t colon = line.find(':');
                            if (colon == std::string::npos) continue;
                            std::string name = line.substr(0, colon);
                            for (auto& ch : name)
                                ch = std::tolower((unsigned char)ch);
                            if (name == "transfer-encoding") {
                                std::string v = line.substr(colon + 1);
                                for (auto& ch : v)
                                    ch = std::tolower((unsigned char)ch);
                                if (v.find("chunked") != std::string::npos)
                                    c.chunked = true;
                                continue;
                            }
                            if (name != "content-length") continue;
                            std::string value = line.substr(colon + 1);
                            size_t b = value.find_first_not_of(" \t");
                            value = b == std::string::npos ? "" : value.substr(b);
                            char* endp = nullptr;
                            long long v = std::strtoll(value.c_str(), &endp, 10);
                            if (endp == value.c_str() || *endp != '\0' || v < 0)
                                c.badLength = true;
                            else if (c.contentLength != 0 && c.contentLength != v)
                                c.badLength = true; // conflicting lengths
                            else c.contentLength = v;
                        }
                    }
                }
                bool complete = c.headEnd != std::string::npos &&
                    (c.chunked || c.badLength || c.contentLength > 16 * 1024 * 1024 ||
                     (long long)(c.raw.size() - c.headEnd - 4) >= c.contentLength);
                if (complete || eof) {
                    dispatch((size_t)i);
                } else if (now > c.deadline) {
                    // One overall deadline per request: a slow drip
                    // cannot hold its slot (or the server) forever.
                    respond(c.fd, 408, "text/plain; charset=utf-8",
                            "request timeout", nullptr, false);
                    finishClient((size_t)i);
                } else if (c.raw.size() > 16 * 1024 * 1024 + 65536) {
                    respond(c.fd, 413, "text/plain; charset=utf-8",
                            "request too large", nullptr, false);
                    finishClient((size_t)i);
                }
            }
        }
        for (auto& c : clients) close(c.fd);
        close(listener);
        return Value::Num((double)served);
    });

    // --- GUI: Tk via dlopen (Tkinter-style, std/gui.vel wraps this) ----
    // One window per process. Callbacks are Vela functions registered as
    // Tcl commands; widget text travels through Tcl variables so no
    // quoting of user text is ever needed.
    struct GuiApi {
        void* tkLib = nullptr; void* tclLib = nullptr;
        void* (*createInterp)() = nullptr;
        int (*tkInit)(void*) = nullptr;
        int (*tclInit)(void*) = nullptr;
        int (*eval)(void*, const char*) = nullptr;
        const char* (*getResult)(void*) = nullptr;
        const char* (*setVar)(void*, const char*, const char*, int) = nullptr;
        const char* (*getVar)(void*, const char*, int) = nullptr;
        void* (*createCommand)(void*, const char*,
                               int (*)(void*, void*, int, const char**),
                               void*, void (*)(void*)) = nullptr;
        void (*mainLoop)() = nullptr;
        int (*doOneEvent)(int) = nullptr;
        void (*findExecutable)(const char*) = nullptr;
        bool ok = false;
    };
    static GuiApi guiApi;
    auto guiLoad = [&]() -> bool {
#if defined(_WIN32) || defined(VELA_NO_GPU)
        return false;
#else
        if (guiApi.ok) return true;
        const char* tkNames[] = {"libtk8.6.so", "libtk8.6.so.0", "libtk.so",
                                 "libtk8.6.dylib", nullptr};
        const char* tclNames[] = {"libtcl8.6.so", "libtcl8.6.so.0", "libtcl.so",
                                  "libtcl8.6.dylib", nullptr};
        for (int i = 0; tkNames[i] && !guiApi.tkLib; i++)
            guiApi.tkLib = dlopen(tkNames[i], RTLD_NOW);
        for (int i = 0; tclNames[i] && !guiApi.tclLib; i++)
            guiApi.tclLib = dlopen(tclNames[i], RTLD_NOW);
        if (!guiApi.tkLib || !guiApi.tclLib) return false;
        guiApi.createInterp = (void* (*)())dlsym(guiApi.tclLib, "Tcl_CreateInterp");
        guiApi.tkInit = (int (*)(void*))dlsym(guiApi.tkLib, "Tk_Init");
        guiApi.tclInit = (int (*)(void*))dlsym(guiApi.tclLib, "Tcl_Init");
        guiApi.eval = (int (*)(void*, const char*))dlsym(guiApi.tclLib, "Tcl_Eval");
        guiApi.getResult = (const char* (*)(void*))dlsym(guiApi.tclLib, "Tcl_GetStringResult");
        guiApi.setVar = (const char* (*)(void*, const char*, const char*, int))dlsym(guiApi.tclLib, "Tcl_SetVar");
        guiApi.getVar = (const char* (*)(void*, const char*, int))dlsym(guiApi.tclLib, "Tcl_GetVar");
        guiApi.createCommand = (void* (*)(void*, const char*,
            int (*)(void*, void*, int, const char**), void*, void (*)(void*)))
            dlsym(guiApi.tclLib, "Tcl_CreateCommand");
        guiApi.mainLoop = (void (*)())dlsym(guiApi.tkLib, "Tk_MainLoop");
        guiApi.doOneEvent = (int (*)(int))dlsym(guiApi.tclLib, "Tcl_DoOneEvent");
        guiApi.findExecutable = (void (*)(const char*))dlsym(guiApi.tclLib, "Tcl_FindExecutable");
        guiApi.ok = guiApi.createInterp && guiApi.tkInit && guiApi.eval &&
                    guiApi.getResult && guiApi.setVar && guiApi.getVar &&
                    guiApi.createCommand && guiApi.mainLoop && guiApi.doOneEvent;
        return guiApi.ok;
#endif
    };
    auto guiEval = [&](const std::string& script) -> std::string {
        if (!guiInterp)
            throw RuntimeError(0, "no GUI window yet — call gui_open(title) first "
                                  "(std/gui.vel: Gui.window(...))");
        if (guiApi.eval(guiInterp, script.c_str()) != 0) {
            const char* r = guiApi.getResult(guiInterp);
            throw RuntimeError(0, std::string("gui error: ") + (r ? r : "unknown"));
        }
        const char* r = guiApi.getResult(guiInterp);
        return r ? r : "";
    };
    auto guiId = [&](const Value& v, const char* what) -> std::string {
        if (v.kind != Value::Kind::Str || v.s.empty() ||
            !(std::isalpha((unsigned char)v.s[0]) || v.s[0] == '_'))
            throw RuntimeError(0, std::string(what) +
                " widget id must be a name like \"ok_button\"");
        for (char c : v.s)
            if (!std::isalnum((unsigned char)c) && c != '_')
                throw RuntimeError(0, std::string(what) +
                    " widget id must use letters, digits and _ only");
        return v.s;
    };
    auto guiPath = [guiEval](const std::string& id) -> std::string {
        std::string path = guiEval("vela_find . " + id);
        if (path.empty())
            throw RuntimeError(0, "gui: no widget named '" + id + "'");
        return path;
    };
    auto guiRegisterCallback = [&](const Value& fn) -> std::string {
        std::string name = "vela_cb_" + std::to_string(++guiCallbackSeq);
        guiCallbacks[name] = fn;
        char* nameCopy = strdup(name.c_str());
        guiApi.createCommand(guiInterp, name.c_str(),
            [](void* clientData, void*, int, const char**) -> int {
                const char* cbName = (const char*)clientData;
                Interpreter* I = g_activeInterp;
                if (!I) return 0;
                auto it = I->guiCallbacks.find(cbName);
                if (it == I->guiCallbacks.end()) return 0;
                try {
                    std::vector<Value> noArgs;
                    I->call(it->second, noArgs, 0);
                } catch (const RuntimeError& e) {
                    std::cerr << "gui callback error: " << e.what() << "\n";
                } catch (const ErrorSignal& e) {
                    std::cerr << "gui callback error: " << e.value.toString(false) << "\n";
                } catch (...) {
                    std::cerr << "gui callback error: unknown\n";
                }
                return 0;
            },
            nameCopy,
            [](void* clientData) { free(clientData); });
        return name;
    };

    def("gui_open", [this, guiLoad, guiEval](std::vector<Value>& args) -> Value {
        std::string title = args.size() >= 1 && args[0].kind == Value::Kind::Str
                                ? args[0].s : "Vela";
        long long w = args.size() >= 2 && args[1].kind == Value::Kind::Num ? (long long)args[1].n : 480;
        long long h = args.size() >= 3 && args[2].kind == Value::Kind::Num ? (long long)args[2].n : 360;
#if !defined(_WIN32) && !defined(__APPLE__)
        const char* display = std::getenv("DISPLAY");
        if (!display || !*display)
            throw RuntimeError(0, "gui_open: no display (DISPLAY is not set) — "
                                  "run on a desktop, or under Xvfb for headless testing");
#endif
        if (!guiLoad())
            throw RuntimeError(0, "gui_open: Tk libraries (libtk8.6/libtcl8.6) were not "
                                  "found on this system — install Tk, or use the web UI "
                                  "(std/web.vel) which needs no GUI libraries");
        if (!guiInterp) {
            if (guiApi.findExecutable) guiApi.findExecutable("vela");
            guiInterp = guiApi.createInterp();
            if (guiInterp && guiApi.tclInit) guiApi.tclInit(guiInterp);
            if (!guiInterp || guiApi.tkInit(guiInterp) != 0) {
                const char* r = guiInterp ? guiApi.getResult(guiInterp) : nullptr;
                guiInterp = nullptr;
                throw RuntimeError(0, std::string("gui_open: Tk could not start") +
                                          (r && *r ? std::string(": ") + r : ""));
            }
        }
        guiApi.setVar(guiInterp, "::vela_title", title.c_str(), 0);
        guiEval("wm title . $::vela_title");
        guiEval("wm geometry . " + std::to_string(w) + "x" + std::to_string(h));
        guiEval("proc vela_find {w id} { if {[winfo name $w] eq $id} "
                "{return $w}; foreach c [winfo children $w] { "
                "set r [vela_find $c $id]; if {$r ne \"\"} {return $r} }; "
                "return \"\" }");
        return Value::Bool(true);
    });
    def("gui_widget", [this, guiEval, guiId, guiRegisterCallback](std::vector<Value>& args) -> Value {
        // gui_widget(kind, id, text, extra) — extra is a callback for
        // button, [from,to] for slider, parent id string otherwise.
        if (args.size() < 2 || args[0].kind != Value::Kind::Str)
            throw RuntimeError(0, "gui_widget expects (kind, id, text, extra)");
        std::string kind = args[0].s;
        std::string id = guiId(args[1], "gui_widget");
        std::string text = args.size() >= 3 && args[2].kind == Value::Kind::Str ? args[2].s : "";
        std::string parent;
        if (args.size() >= 5 && args[4].kind == Value::Kind::Str && !args[4].s.empty())
            parent = guiId(args[4], "gui_widget parent");
        else if (args.size() >= 4 && args[3].kind == Value::Kind::Str && !args[3].s.empty())
            parent = guiId(args[3], "gui_widget parent");
        std::string path = (parent.empty() ? "." : "." + parent + ".") + id;
        std::string var = "::vela_text_" + id;
        if (kind == "label" || kind == "button" || kind == "checkbox") {
            guiApi.setVar(guiInterp, var.c_str(), text.c_str(), 0);
            if (kind == "label") {
                guiEval("label " + path + " -text $" + var);
            } else if (kind == "button") {
                std::string cmd;
                if (args.size() >= 4 &&
                    (args[3].kind == Value::Kind::Func || args[3].kind == Value::Kind::Native))
                    cmd = guiRegisterCallback(args[3]);
                guiEval("button " + path + " -text $" + var +
                        (cmd.empty() ? "" : " -command " + cmd));
            } else {
                guiApi.setVar(guiInterp, ("::vela_var_" + id).c_str(), "0", 0);
                guiEval("checkbutton " + path + " -text $" + var +
                        " -variable ::vela_var_" + id);
            }
        } else if (kind == "entry") {
            guiEval("entry " + path + " -width 30");
            if (!text.empty()) {
                guiApi.setVar(guiInterp, var.c_str(), text.c_str(), 0);
                guiEval(path + " insert 0 $" + var);
            }
        } else if (kind == "slider") {
            double from = 0, to = 100;
            if (args.size() >= 4 && args[3].kind == Value::Kind::Arr &&
                args[3].arr->size() >= 2) {
                from = (*args[3].arr)[0].n;
                to = (*args[3].arr)[1].n;
            }
            guiApi.setVar(guiInterp, ("::vela_var_" + id).c_str(),
                          numToString(from).c_str(), 0);
            guiEval("scale " + path + " -from " + numToString(from) +
                    " -to " + numToString(to) +
                    " -orient horizontal -variable ::vela_var_" + id);
        } else if (kind == "canvas") {
            long long cw = 400, ch = 300;
            if (args.size() >= 4 && args[3].kind == Value::Kind::Arr &&
                args[3].arr->size() >= 2) {
                cw = (long long)(*args[3].arr)[0].n;
                ch = (long long)(*args[3].arr)[1].n;
            }
            guiEval("canvas " + path + " -width " + std::to_string(cw) +
                    " -height " + std::to_string(ch) + " -background white");
        } else if (kind == "frame") {
            guiEval("frame " + path);
        } else {
            throw RuntimeError(0, "gui_widget: unknown kind '" + kind +
                "' (label, button, entry, checkbox, slider, canvas, frame)");
        }
        return Value::Str(id);
    });
    def("gui_pack", [guiEval, guiId](std::vector<Value>& args) -> Value {
        if (args.empty()) throw RuntimeError(0, "gui_pack expects a widget id");
        std::string id = guiId(args[0], "gui_pack");
        std::string parent = args.size() >= 3 && args[2].kind == Value::Kind::Str &&
                                     !args[2].s.empty()
                                 ? guiId(args[2], "gui_pack parent") : "";
        std::string path = (parent.empty() ? "." : "." + parent + ".") + id;
        std::string opts = args.size() >= 2 && args[1].kind == Value::Kind::Str
                               ? args[1].s : "padx 8 pady 4";
        for (char c : opts)
            if (!std::isalnum((unsigned char)c) && c != ' ' && c != '-' && c != '_')
                throw RuntimeError(0, "gui_pack options must be plain words like \"side left padx 8\"");
        guiEval("pack " + path + " " + opts);
        return Value::Bool(true);
    });
    def("gui_style", [this, guiEval, guiId, guiPath](std::vector<Value>& args) -> Value {
        // gui_style(id, %{bg: "#fff", fg: "black", font_size: 14, ...})
        // id "." styles the window itself. Only known style words are
        // accepted, and every value travels through a Tcl variable, so
        // style text can never become a command.
        if (args.size() < 2 || args[1].kind != Value::Kind::Map || !args[1].map)
            throw RuntimeError(0, "gui_style expects (id, style map) like "
                                  "gui_style(\"ok\", %{bg: \"#ff8fab\"})");
        std::string path = ".";
        if (!(args[0].kind == Value::Kind::Str && args[0].s == "."))
            path = guiPath(guiId(args[0], "gui_style"));
        static const std::map<std::string, std::string> options = {
            {"bg", "-background"}, {"fg", "-foreground"},
            {"active_bg", "-activebackground"}, {"active_fg", "-activeforeground"},
            {"relief", "-relief"}, {"border", "-borderwidth"},
            {"padx", "-padx"}, {"pady", "-pady"},
            {"width", "-width"}, {"height", "-height"},
            {"highlight", "-highlightthickness"},
            {"highlight_bg", "-highlightbackground"},
            {"highlight_color", "-highlightcolor"},
            {"insert_bg", "-insertbackground"},
            {"select_bg", "-selectbackground"},
            {"trough", "-troughcolor"}, {"anchor", "-anchor"},
            {"justify", "-justify"}, {"cursor", "-cursor"},
            {"state", "-state"}, {"disabled_fg", "-disabledforeground"},
            {"select_color", "-selectcolor"}, {"length", "-length"},
            {"show_value", "-showvalue"}, {"resolution", "-resolution"},
            {"slider_length", "-sliderlength"}, {"orient", "-orient"},
        };
        std::string fontFamily, fontSize, fontWeight;
        for (auto& [key, value] : *args[1].map) {
            if (key == "font_family") { fontFamily = value.toString(false); continue; }
            if (key == "font_size") { fontSize = value.toString(false); continue; }
            if (key == "font_weight") { fontWeight = value.toString(false); continue; }
            auto it = options.find(key);
            if (it == options.end())
                throw RuntimeError(0, "gui_style: unknown style word '" + key +
                    "' (bg, fg, font_family, font_size, font_weight, relief, "
                    "border, padx, pady, width, height, anchor, justify, ...)");
            std::string var = "::vela_style_" + key;
            guiApi.setVar(guiInterp, var.c_str(), value.toString(false).c_str(), 0);
            guiEval(path + " configure " + it->second + " $" + var);
        }
        if (!fontFamily.empty() || !fontSize.empty() || !fontWeight.empty()) {
            if (fontFamily.empty()) fontFamily = "Helvetica";
            if (fontSize.empty()) fontSize = "12";
            std::string font = "{" + fontFamily + "} " + fontSize +
                               (fontWeight.empty() ? "" : " " + fontWeight);
            guiApi.setVar(guiInterp, "::vela_style_font", font.c_str(), 0);
            guiEval(path + " configure -font $::vela_style_font");
        }
        return Value::Bool(true);
    });
    def("gui_set_text", [this, guiEval, guiId, guiPath](std::vector<Value>& args) -> Value {
        if (args.size() < 2) throw RuntimeError(0, "gui_set_text expects (id, text)");
        std::string id = guiId(args[0], "gui_set_text");
        std::string path = guiPath(id);
        std::string kind = guiEval("winfo class " + path);
        std::string var = "::vela_text_" + id;
        guiApi.setVar(guiInterp, var.c_str(), args[1].toString(false).c_str(), 0);
        if (kind == "Entry") {
            guiEval(path + " delete 0 end");
            guiEval(path + " insert 0 $" + var);
        } else {
            guiEval(path + " configure -text $" + var);
        }
        return Value::Bool(true);
    });
    def("gui_get_text", [guiEval, guiId, guiPath](std::vector<Value>& args) -> Value {
        if (args.empty()) throw RuntimeError(0, "gui_get_text expects a widget id");
        std::string id = guiId(args[0], "gui_get_text");
        std::string path = guiPath(id);
        std::string kind = guiEval("winfo class " + path);
        if (kind == "Entry") return Value::Str(guiEval(path + " get"));
        return Value::Str(guiEval(path + " cget -text"));
    });
    def("gui_get_value", [this, guiId](std::vector<Value>& args) -> Value {
        if (args.empty()) throw RuntimeError(0, "gui_get_value expects a widget id");
        std::string id = guiId(args[0], "gui_get_value");
        if (!guiInterp) throw RuntimeError(0, "no GUI window yet — call gui_open(title) first");
        const char* v = guiApi.getVar(guiInterp, ("::vela_var_" + id).c_str(), 0);
        if (!v) throw RuntimeError(0, "gui_get_value: '" + id + "' has no value (checkbox/slider only)");
        return Value::Num(std::strtod(v, nullptr));
    });
    def("gui_set_value", [this, guiEval, guiId, guiPath](std::vector<Value>& args) -> Value {
        if (args.size() < 2) throw RuntimeError(0, "gui_set_value expects (id, value)");
        std::string id = guiId(args[0], "gui_set_value");
        std::string path = guiPath(id);
        std::string kind = guiEval("winfo class " + path);
        if (kind == "Scale") guiEval(path + " set " + numToString(args[1].n));
        else guiApi.setVar(guiInterp, ("::vela_var_" + id).c_str(),
                           args[1].kind == Value::Kind::Bool
                               ? (args[1].b ? "1" : "0")
                               : numToString(args[1].n).c_str(), 0);
        return Value::Bool(true);
    });
    def("gui_click", [guiEval, guiId, guiPath](std::vector<Value>& args) -> Value {
        if (args.empty()) throw RuntimeError(0, "gui_click expects a widget id");
        std::string id = guiId(args[0], "gui_click");
        guiEval(guiPath(id) + " invoke");
        return Value::Bool(true);
    });
    def("gui_canvas_draw", [guiEval, guiId, guiPath](std::vector<Value>& args) -> Value {
        // gui_canvas_draw(id, shape, coords_array, color)
        if (args.size() < 3) throw RuntimeError(0, "gui_canvas_draw expects (id, shape, coords, color)");
        std::string id = guiId(args[0], "gui_canvas_draw");
        std::string shape = args[1].s;
        if (shape != "line" && shape != "rectangle" && shape != "oval" &&
            shape != "polygon")
            throw RuntimeError(0, "gui_canvas_draw shape must be line, rectangle, oval or polygon (gui_canvas_text draws text)");
        std::string coords;
        if (args[2].kind == Value::Kind::Arr)
            for (auto& c : *args[2].arr) coords += " " + numToString(c.n);
        std::string color = args.size() >= 4 && args[3].kind == Value::Kind::Str
                                ? args[3].s : "black";
        for (char c : color)
            if (!std::isalnum((unsigned char)c) && c != '#' && c != ' ')
                throw RuntimeError(0, "gui_canvas_draw color must be a name like \"red\" or \"#ff8800\"");
        double width = args.size() >= 5 && args[4].kind == Value::Kind::Num
                           ? args[4].n : 2;
        std::string outline = args.size() >= 6 &&
                args[5].kind == Value::Kind::Str && !args[5].s.empty()
            ? args[5].s : color;
        for (char c : outline)
            if (!std::isalnum((unsigned char)c) && c != '#' && c != ' ')
                throw RuntimeError(0, "gui_canvas_draw outline must be a color");
        if (shape == "line") {
            guiEval(guiPath(id) + " create line" + coords + " -fill " + color +
                    " -width " + numToString(width) + " -capstyle round");
        } else {
            guiEval(guiPath(id) + " create " + shape + coords +
                    " -outline " + outline + " -fill " + color +
                    " -width " + numToString(width));
        }
        return Value::Bool(true);
    });
    def("gui_canvas_text", [this, guiEval, guiId, guiPath](std::vector<Value>& args) -> Value {
        if (args.size() < 4) throw RuntimeError(0, "gui_canvas_text expects (id, x, y, text)");
        std::string id = guiId(args[0], "gui_canvas_text");
        guiApi.setVar(guiInterp, "::vela_canvas_text", args[3].toString(false).c_str(), 0);
        std::string color = args.size() >= 5 && args[4].kind == Value::Kind::Str
                                ? args[4].s : "black";
        for (char c : color)
            if (!std::isalnum((unsigned char)c) && c != '#' && c != ' ')
                throw RuntimeError(0, "gui_canvas_text color must be a color");
        double size = args.size() >= 6 && args[5].kind == Value::Kind::Num
                          ? args[5].n : 12;
        std::string anchor = args.size() >= 7 && args[6].kind == Value::Kind::Str
                                 ? args[6].s : "center";
        if (anchor != "center" && anchor != "w" && anchor != "e" &&
            anchor != "n" && anchor != "s" && anchor != "nw" &&
            anchor != "ne" && anchor != "sw" && anchor != "se")
            throw RuntimeError(0, "gui_canvas_text anchor must be center, w, e, n, s, nw, ne, sw or se");
        std::string family = args.size() >= 8 && args[7].kind == Value::Kind::Str
                                 ? args[7].s : "Helvetica";
        std::string weight = args.size() >= 9 && args[8].kind == Value::Kind::Str
                                 ? args[8].s : "";
        for (char c : family + weight)
            if (!std::isalnum((unsigned char)c) && c != ' ' && c != '-')
                throw RuntimeError(0, "gui_canvas_text font must be plain words");
        std::string font = "{" + family + "} " + numToString(size) +
                           (weight.empty() ? "" : " " + weight);
        guiApi.setVar(guiInterp, "::vela_canvas_font", font.c_str(), 0);
        guiEval(guiPath(id) + " create text " + numToString(args[1].n) + " " +
                numToString(args[2].n) + " -text $::vela_canvas_text" +
                " -fill " + color + " -anchor " + anchor +
                " -font $::vela_canvas_font");
        return Value::Bool(true);
    });
    def("gui_canvas_clear", [guiEval, guiId, guiPath](std::vector<Value>& args) -> Value {
        if (args.empty()) throw RuntimeError(0, "gui_canvas_clear expects a widget id");
        std::string id = guiId(args[0], "gui_canvas_clear");
        guiEval(guiPath(id) + " delete all");
        return Value::Bool(true);
    });
    def("gui_after", [this, guiEval, guiRegisterCallback](std::vector<Value>& args) -> Value {
        if (args.size() < 2) throw RuntimeError(0, "gui_after expects (milliseconds, function)");
        std::string cmd = guiRegisterCallback(args[1]);
        guiEval("after " + std::to_string((long long)args[0].n) + " " + cmd);
        return Value::Bool(true);
    });
    def("gui_update", [this](std::vector<Value>&) -> Value {
        if (!guiInterp) throw RuntimeError(0, "no GUI window yet — call gui_open(title) first");
        int n = 0;
        while (n < 1000 && guiApi.doOneEvent(2 /* TCL_DONT_WAIT */)) n++;
        return Value::Num(n);
    });
    def("gui_mainloop", [this](std::vector<Value>&) -> Value {
        if (!guiInterp) throw RuntimeError(0, "no GUI window yet — call gui_open(title) first");
        guiApi.mainLoop();
        return Value::Bool(true);
    });
    def("gui_close", [guiEval](std::vector<Value>&) -> Value {
        guiEval("destroy .");
        return Value::Bool(true);
    });
    def("gui_exists", [guiEval, guiId](std::vector<Value>& args) -> Value {
        if (args.empty()) throw RuntimeError(0, "gui_exists expects a widget id");
        std::string id = guiId(args[0], "gui_exists");
        return Value::Bool(guiEval("winfo exists ." + id) == "1");
    });

    def("re_find", [reCompile, reSlice](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Str || args[1].kind != Value::Kind::Str)
            throw RuntimeError(0, "re_find expects (pattern, string)");
        auto re = reCompile(args[0].s);
        auto caps = re.search(args[1].s);
        if (caps.empty()) return Value::Nil();
        auto m = gcMake<std::map<std::string, Value>>(GcKind::Map);
        (*m)["text"] = Value::Str(reSlice(args[1].s, caps[0], caps[1]));
        (*m)["start"] = Value::Num(caps[0]);
        (*m)["end"] = Value::Num(caps[1]);
        auto gs = gcMake<std::vector<Value>>(GcKind::Arr);
        for (int g = 1; g <= re.groups; g++) {
            int a = caps[2*g], b = caps[2*g+1];
            gs->push_back(a < 0 ? Value::Nil()
                                : Value::Str(reSlice(args[1].s, a, b)));
        }
        (*m)["groups"] = Value::Arr(gs);
        return Value::Map(m);
    });
    def("re_groups", [reCompile, reSlice](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Str || args[1].kind != Value::Kind::Str)
            throw RuntimeError(0, "re_groups expects (pattern, string)");
        auto re = reCompile(args[0].s);
        auto caps = re.search(args[1].s);
        if (caps.empty()) return Value::Nil();
        auto out = gcMake<std::vector<Value>>(GcKind::Arr);
        for (int g = 0; g <= re.groups; g++) {
            int a = caps[2*g], b = caps[2*g+1];
            out->push_back(a < 0 ? Value::Nil()
                                 : Value::Str(reSlice(args[1].s, a, b)));
        }
        return Value::Arr(out);
    });
    def("re_find_all", [reCompile, reSlice, reCharLen](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Str || args[1].kind != Value::Kind::Str)
            throw RuntimeError(0, "re_find_all expects (pattern, string)");
        auto re = reCompile(args[0].s);
        auto out = gcMake<std::vector<Value>>(GcKind::Arr);
        int pos = 0, n = reCharLen(args[1].s);
        while (pos <= n) {
            auto caps = re.search(args[1].s, pos);
            if (caps.empty()) break;
            out->push_back(Value::Str(reSlice(args[1].s, caps[0], caps[1])));
            pos = caps[1] > caps[0] ? caps[1] : caps[1] + 1;
        }
        return Value::Arr(out);
    });
    def("re_split", [reCompile, reSlice, reCharLen](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Str || args[1].kind != Value::Kind::Str)
            throw RuntimeError(0, "re_split expects (pattern, string)");
        auto re = reCompile(args[0].s);
        auto out = gcMake<std::vector<Value>>(GcKind::Arr);
        int pos = 0, n = reCharLen(args[1].s);
        while (pos <= n) {
            auto caps = re.search(args[1].s, pos);
            if (caps.empty()) break;
            if (caps[1] == caps[0]) { // empty match: skip one char, no split
                if (caps[0] >= n) break;
                pos = caps[0] + 1; continue;
            }
            out->push_back(Value::Str(reSlice(args[1].s, pos, caps[0])));
            pos = caps[1];
        }
        out->push_back(Value::Str(reSlice(args[1].s, pos, n)));
        return Value::Arr(out);
    });
    def("re_replace", [reCompile, reSlice, reCharLen](std::vector<Value>& args) -> Value {
        if (args.size() != 3 || args[0].kind != Value::Kind::Str ||
            args[1].kind != Value::Kind::Str || args[2].kind != Value::Kind::Str)
            throw RuntimeError(0, "re_replace expects (pattern, string, replacement)");
        auto re = reCompile(args[0].s);
        const std::string& text = args[1].s;
        const std::string& rep = args[2].s;
        std::string out;
        int pos = 0, n = reCharLen(text);
        while (pos <= n) {
            auto caps = re.search(text, pos);
            if (caps.empty()) break;
            out += reSlice(text, pos, caps[0]);
            for (size_t i = 0; i < rep.size(); i++) {
                if (rep[i] == '$' && i + 1 < rep.size()) {
                    char c = rep[i+1];
                    if (c == '$') { out += '$'; i++; continue; }
                    if (c == '&') { out += reSlice(text, caps[0], caps[1]); i++; continue; }
                    if (c >= '0' && c <= '9') {
                        int g = c - '0'; i++;
                        if (g <= re.groups && caps[2*g] >= 0)
                            out += reSlice(text, caps[2*g], caps[2*g+1]);
                        continue;
                    }
                }
                out += rep[i];
            }
            if (caps[1] == caps[0]) {
                if (caps[0] < n) { out += reSlice(text, caps[0], caps[0] + 1); pos = caps[0] + 1; }
                else break;
            } else pos = caps[1];
        }
        out += reSlice(text, pos, n);
        return Value::Str(out);
    });

    // --- Tensors / AI ---------------------------------------------------
    // Creation. Every creator accepts an optional device string:
    // zeros([32, 10]) is CPU, zeros([32, 10], "gpu") is GPU or a
    // clean error when no GPU answered. Never a silent fake.
    auto deviceArg = [](std::vector<Value>& args, size_t i, const std::string& what) {
        if (args.size() <= i) return std::string("cpu");
        if (args[i].kind != Value::Kind::Str)
            throw RuntimeError(0, what + " device must be \"cpu\" or \"gpu\"");
        requireDevice(args[i].s, 0);
        return args[i].s;
    };
    def("tensor", [deviceArg](std::vector<Value>& args) -> Value {
        if (args.empty() || args.size() > 2)
            throw RuntimeError(0, "tensor expects data and an optional device — example: tensor([[1, 2], [3, 4]])");
        return tensorFromValue(args[0], deviceArg(args, 1, "tensor"), 0);
    });
    auto filledTensor = [deviceArg](const std::string& what, double fill) {
        return [deviceArg, what, fill](std::vector<Value>& args) -> Value {
            if (args.empty() || args.size() > 2)
                throw RuntimeError(0, what + " expects a shape — example: " + what + "([32, 10])");
            auto shape = parseShapeArg(args[0], what, 0);
            for (long long d : shape)
                if (d < 0) throw RuntimeError(0, what + " shape cannot contain -1");
            return makeTensor(shape,
                              std::vector<double>(static_cast<size_t>(tensorNumel(shape)), fill),
                              deviceArg(args, 1, what));
        };
    };
    def("zeros", filledTensor("zeros", 0.0));
    def("ones", filledTensor("ones", 1.0));
    def("full", [deviceArg](std::vector<Value>& args) -> Value {
        if (args.size() < 2 || args.size() > 3 || args[1].kind != Value::Kind::Num)
            throw RuntimeError(0, "full expects (shape, value) — example: full([2, 3], 7)");
        auto shape = parseShapeArg(args[0], "full", 0);
        for (long long d : shape)
            if (d < 0) throw RuntimeError(0, "full shape cannot contain -1");
        return makeTensor(shape,
                          std::vector<double>(static_cast<size_t>(tensorNumel(shape)), args[1].n),
                          deviceArg(args, 2, "full"));
    });
    def("eye", [deviceArg](std::vector<Value>& args) -> Value {
        if (args.empty() || args.size() > 2 || args[0].kind != Value::Kind::Num ||
            args[0].n < 0 || args[0].n != std::floor(args[0].n))
            throw RuntimeError(0, "eye expects a whole size — example: eye(3)");
        long long n = static_cast<long long>(args[0].n);
        std::vector<double> data(static_cast<size_t>(n * n), 0.0);
        for (long long i = 0; i < n; i++) data[static_cast<size_t>(i * n + i)] = 1.0;
        return makeTensor({n, n}, std::move(data), deviceArg(args, 1, "eye"));
    });
    def("arange", [deviceArg](std::vector<Value>& args) -> Value {
        double start = 0, end = 0, step = 1;
        size_t devIdx = 99;
        if (args.size() >= 1 && args[0].kind == Value::Kind::Num) {
            if (args.size() == 1 || (args.size() == 2 && args[1].kind == Value::Kind::Str)) {
                end = args[0].n; devIdx = 1;
            } else if (args.size() >= 2 && args[1].kind == Value::Kind::Num) {
                start = args[0].n; end = args[1].n; devIdx = 2;
                if (args.size() >= 3 && args[2].kind == Value::Kind::Num) {
                    step = args[2].n; devIdx = 3;
                }
            }
        }
        if (devIdx == 99 || step == 0 || !std::isfinite(start) ||
            !std::isfinite(end) || !std::isfinite(step))
            throw RuntimeError(0, "arange expects arange(end), arange(start, end), or arange(start, end, step)");
        std::vector<double> data;
        if (step > 0) { for (double x = start; x < end; x += step) data.push_back(x); }
        else { for (double x = start; x > end; x += step) data.push_back(x); }
        long long n = static_cast<long long>(data.size());
        return makeTensor({n}, std::move(data), deviceArg(args, devIdx, "arange"));
    });
    def("linspace", [deviceArg](std::vector<Value>& args) -> Value {
        if (args.size() < 3 || args[0].kind != Value::Kind::Num ||
            args[1].kind != Value::Kind::Num || args[2].kind != Value::Kind::Num ||
            args[2].n < 0 || args[2].n != std::floor(args[2].n))
            throw RuntimeError(0, "linspace expects (start, end, count) — example: linspace(0, 1, 5)");
        long long n = static_cast<long long>(args[2].n);
        std::vector<double> data;
        for (long long i = 0; i < n; i++)
            data.push_back(n == 1 ? args[0].n
                                  : args[0].n + (args[1].n - args[0].n) *
                                                    static_cast<double>(i) /
                                                    static_cast<double>(n - 1));
        return makeTensor({n}, std::move(data), deviceArg(args, 3, "linspace"));
    });
    def("set_seed", [this](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Num ||
            !std::isfinite(args[0].n))
            throw RuntimeError(0, "set_seed expects a number — example: set_seed(42)");
        rng.seed(static_cast<std::mt19937_64::result_type>(
            static_cast<long long>(args[0].n)));
        return Value::Nil();
    });
    def("rand_tensor", [this, deviceArg](std::vector<Value>& args) -> Value {
        if (args.empty() || args.size() > 2)
            throw RuntimeError(0, "rand_tensor expects a shape — example: rand_tensor([32, 10])");
        auto shape = parseShapeArg(args[0], "rand_tensor", 0);
        for (long long d : shape)
            if (d < 0) throw RuntimeError(0, "rand_tensor shape cannot contain -1");
        std::uniform_real_distribution<double> dist(0.0, 1.0);
        std::vector<double> data(static_cast<size_t>(tensorNumel(shape)));
        for (double& d : data) d = dist(rng);
        return makeTensor(shape, std::move(data), deviceArg(args, 1, "rand_tensor"));
    });
    def("randn", [this, deviceArg](std::vector<Value>& args) -> Value {
        if (args.empty() || args.size() > 2)
            throw RuntimeError(0, "randn expects a shape — example: randn([32, 10])");
        auto shape = parseShapeArg(args[0], "randn", 0);
        for (long long d : shape)
            if (d < 0) throw RuntimeError(0, "randn shape cannot contain -1");
        std::normal_distribution<double> dist(0.0, 1.0);
        std::vector<double> data(static_cast<size_t>(tensorNumel(shape)));
        for (double& d : data) d = dist(rng);
        return makeTensor(shape, std::move(data), deviceArg(args, 1, "randn"));
    });

    // Shape / inspection
    def("shape", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1) throw RuntimeError(0, "shape expects 1 tensor");
        const TensorData& t = needTensor(args[0], "shape", 0);
        auto arr = gcMake<std::vector<Value>>(GcKind::Arr);
        for (long long d : t.shape) arr->push_back(Value::Num(static_cast<double>(d)));
        return Value::Arr(arr);
    });
    def("ndim", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1) throw RuntimeError(0, "ndim expects 1 tensor");
        return Value::Num(static_cast<double>(needTensor(args[0], "ndim", 0).shape.size()));
    });
    def("numel", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1) throw RuntimeError(0, "numel expects 1 tensor");
        return Value::Num(static_cast<double>(tensorNumel(needTensor(args[0], "numel", 0).shape)));
    });
    def("reshape", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2) throw RuntimeError(0, "reshape expects (tensor, shape)");
        const TensorData& t = needTensor(args[0], "reshape", 0);
        auto shape = parseShapeArg(args[1], "reshape", 0);
        long long known = 1, inferAt = -1;
        for (size_t i = 0; i < shape.size(); i++) {
            if (shape[i] == -1) {
                if (inferAt >= 0)
                    throw RuntimeError(0, "reshape can infer only one dimension with -1");
                inferAt = static_cast<long long>(i);
            } else known *= shape[i];
        }
        long long total = tensorNumel(t.shape);
        if (inferAt >= 0) {
            if (known == 0 || total % known != 0)
                throw RuntimeError(0, "reshape cannot turn shape " + tensorShapeText(t.shape) +
                                          " (" + std::to_string(total) + " numbers) into " +
                                          tensorShapeText(shape));
            shape[static_cast<size_t>(inferAt)] = total / known;
        } else if (known != total) {
            throw RuntimeError(0, "reshape cannot turn shape " + tensorShapeText(t.shape) +
                                      " (" + std::to_string(total) + " numbers) into " +
                                      tensorShapeText(shape) + " (" +
                                      std::to_string(known) + " numbers)");
        }
        return makeTensor(shape, t.data, t.device);
    });
    def("transpose", [](std::vector<Value>& args) -> Value {
        if (args.empty() || args.size() > 3)
            throw RuntimeError(0, "transpose expects (tensor) or (tensor, axis_a, axis_b)");
        const TensorData& t = needTensor(args[0], "transpose", 0);
        if (t.shape.size() < 2)
            throw RuntimeError(0, "transpose needs at least a 2-D tensor, got shape " +
                                      tensorShapeText(t.shape));
        long long a = static_cast<long long>(t.shape.size()) - 2;
        long long b = static_cast<long long>(t.shape.size()) - 1;
        if (args.size() == 3) {
            if (args[1].kind != Value::Kind::Num || args[2].kind != Value::Kind::Num)
                throw RuntimeError(0, "transpose axes must be numbers");
            a = normalizeAxis(static_cast<long long>(args[1].n), t.shape.size(), "transpose", 0);
            b = normalizeAxis(static_cast<long long>(args[2].n), t.shape.size(), "transpose", 0);
        } else if (args.size() == 2) {
            throw RuntimeError(0, "transpose expects (tensor) or (tensor, axis_a, axis_b)");
        }
        std::vector<long long> oshape = t.shape;
        std::swap(oshape[static_cast<size_t>(a)], oshape[static_cast<size_t>(b)]);
        std::vector<double> out(t.data.size());
        if (t.device == "gpu" && t.shape.size() == 2 && a == 0 && b == 1) {
            if (!vela_gpu::transpose2d(t, out))
                throw RuntimeError(0, "GPU transpose could not run on the GPU backend");
            return makeTensor(oshape, std::move(out), t.device);
        }
        if (t.device == "gpu")
            throw RuntimeError(0, "this transpose on GPU is not supported yet — "
                                      "only 2-D transpose runs on GPU; move to \"cpu\" for other axes");
        auto istr = tensorStrides(t.shape), ostr = tensorStrides(oshape);
        std::vector<long long> coord(t.shape.size(), 0);
        long long total = tensorNumel(t.shape);
        for (long long flat = 0; flat < total; flat++) {
            long long tmp = flat;
            for (long long d = static_cast<long long>(t.shape.size()) - 1; d >= 0; d--) {
                coord[static_cast<size_t>(d)] = t.shape[static_cast<size_t>(d)] == 0
                    ? 0 : tmp % t.shape[static_cast<size_t>(d)];
                if (t.shape[static_cast<size_t>(d)] != 0) tmp /= t.shape[static_cast<size_t>(d)];
            }
            std::swap(coord[static_cast<size_t>(a)], coord[static_cast<size_t>(b)]);
            long long oo = 0;
            for (size_t d = 0; d < t.shape.size(); d++) oo += coord[d] * ostr[d];
            (void)istr;
            out[static_cast<size_t>(oo)] = t.data[static_cast<size_t>(flat)];
        }
        return makeTensor(oshape, std::move(out), t.device);
    });
    def("squeeze", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1) throw RuntimeError(0, "squeeze expects 1 tensor");
        const TensorData& t = needTensor(args[0], "squeeze", 0);
        std::vector<long long> shape;
        for (long long d : t.shape) if (d != 1) shape.push_back(d);
        return makeTensor(shape, t.data, t.device);
    });
    def("unsqueeze", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[1].kind != Value::Kind::Num)
            throw RuntimeError(0, "unsqueeze expects (tensor, axis)");
        const TensorData& t = needTensor(args[0], "unsqueeze", 0);
        long long nd = static_cast<long long>(t.shape.size()) + 1;
        long long ax = static_cast<long long>(args[1].n);
        if (ax < 0) ax += nd;
        if (ax < 0 || ax >= nd)
            throw RuntimeError(0, "unsqueeze axis out of range for shape " +
                                      tensorShapeText(t.shape));
        std::vector<long long> shape = t.shape;
        shape.insert(shape.begin() + ax, 1);
        return makeTensor(shape, t.data, t.device);
    });
    def("broadcast_to", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2) throw RuntimeError(0, "broadcast_to expects (tensor, shape)");
        const TensorData& t = needTensor(args[0], "broadcast_to", 0);
        auto shape = parseShapeArg(args[1], "broadcast_to", 0);
        for (long long d : shape)
            if (d < 0) throw RuntimeError(0, "broadcast_to shape cannot contain -1");
        auto got = broadcastShape(t.shape, shape, "broadcast_to", 0);
        if (got != shape)
            throw RuntimeError(0, "cannot broadcast shape " + tensorShapeText(t.shape) +
                                      " to " + tensorShapeText(shape));
        Value zerosT = makeTensor(shape,
                                  std::vector<double>(static_cast<size_t>(tensorNumel(shape)), 0.0),
                                  t.device);
        return tensorBinary("+", args[0], zerosT, 0);
    });

    // Math
    def("matmul", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2) throw RuntimeError(0, "matmul expects 2 tensors — or use a @ b");
        return tensorMatmul(args[0], args[1], 0);
    });
    def("outer", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2) throw RuntimeError(0, "outer expects 2 tensors");
        const TensorData& a = needTensor(args[0], "outer", 0);
        const TensorData& b = needTensor(args[1], "outer", 0);
        if (a.shape.size() != 1 || b.shape.size() != 1)
            throw RuntimeError(0, "outer expects two 1-D tensors");
        std::vector<double> out(a.data.size() * b.data.size());
        for (size_t i = 0; i < a.data.size(); i++)
            for (size_t j = 0; j < b.data.size(); j++)
                out[i * b.data.size() + j] = a.data[i] * b.data[j];
        return makeTensor({static_cast<long long>(a.data.size()),
                           static_cast<long long>(b.data.size())},
                          std::move(out), a.device);
    });
    def("mean", [](std::vector<Value>& args) -> Value {
        if (args.empty() || args[0].kind != Value::Kind::Tensor)
            throw RuntimeError(0, "mean expects a tensor — example: mean(x) or mean(x, 0)");
        const TensorData& t = *args[0].tensor;
        if (args.size() == 1) {
            double total = 0;
            for (double d : t.data) total += d;
            if (t.data.empty())
                throw RuntimeError(0, "mean of an empty tensor — there is nothing to average");
            return Value::Num(total / static_cast<double>(t.data.size()));
        }
        if (args.size() >= 2 && args[1].kind == Value::Kind::Num) {
            bool keep = args.size() >= 3 && truthy(args[2]);
            return tensorReduce(t, static_cast<long long>(args[1].n), keep, true, 0);
        }
        throw RuntimeError(0, "mean(tensor) or mean(tensor, axis)");
    });
    auto tensorExtreme = [](const std::string& what, bool wantMax, bool wantIndex) {
        return [what, wantMax, wantIndex](std::vector<Value>& args) -> Value {
            if (args.empty() || args[0].kind != Value::Kind::Tensor)
                throw RuntimeError(0, what + " expects a tensor");
            const TensorData& t = *args[0].tensor;
            if (t.data.empty()) throw RuntimeError(0, what + " of an empty tensor");
            if (args.size() == 1) {
                size_t best = 0;
                for (size_t i = 1; i < t.data.size(); i++)
                    if (wantMax ? t.data[i] > t.data[best] : t.data[i] < t.data[best]) best = i;
                return Value::Num(wantIndex ? static_cast<double>(best) : t.data[best]);
            }
            if (args[1].kind != Value::Kind::Num)
                throw RuntimeError(0, what + " axis must be a number");
            bool keep = args.size() >= 3 && truthy(args[2]);
            long long ax = normalizeAxis(static_cast<long long>(args[1].n),
                                         t.shape.size(), what, 0);
            std::vector<long long> oshape = t.shape;
            oshape[static_cast<size_t>(ax)] = 1;
            std::vector<double> out(static_cast<size_t>(tensorNumel(oshape)), 0.0);
            auto ostr = tensorStrides(oshape);
            std::vector<char> seen(out.size(), 0);
            std::vector<long long> coord(t.shape.size(), 0);
            long long total = tensorNumel(t.shape);
            for (long long flat = 0; flat < total; flat++) {
                long long tmp = flat;
                for (long long d = static_cast<long long>(t.shape.size()) - 1; d >= 0; d--) {
                    coord[static_cast<size_t>(d)] = t.shape[static_cast<size_t>(d)] == 0
                        ? 0 : tmp % t.shape[static_cast<size_t>(d)];
                    if (t.shape[static_cast<size_t>(d)] != 0) tmp /= t.shape[static_cast<size_t>(d)];
                }
                long long oo = 0;
                for (size_t d = 0; d < t.shape.size(); d++)
                    if (static_cast<long long>(d) != ax) oo += coord[d] * ostr[d];
                double cand = wantIndex ? static_cast<double>(coord[static_cast<size_t>(ax)])
                                        : t.data[static_cast<size_t>(flat)];
                if (!seen[static_cast<size_t>(oo)]) {
                    seen[static_cast<size_t>(oo)] = 1;
                    out[static_cast<size_t>(oo)] = cand;
                    // remember best value separately via a second pass marker:
                    // store value in a parallel map through out when wantIndex
                    if (wantIndex) {
                        // encode: keep best value in a static thread_local map is
                        // overkill; recompute below with a value array instead.
                    }
                }
            }
            if (wantIndex) {
                // Second, clear pass for indices (first pass above only sized out).
                std::vector<double> bestVal(out.size(), 0.0);
                std::vector<char> have(out.size(), 0);
                for (long long flat = 0; flat < total; flat++) {
                    long long tmp = flat;
                    for (long long d = static_cast<long long>(t.shape.size()) - 1; d >= 0; d--) {
                        coord[static_cast<size_t>(d)] = t.shape[static_cast<size_t>(d)] == 0
                            ? 0 : tmp % t.shape[static_cast<size_t>(d)];
                        if (t.shape[static_cast<size_t>(d)] != 0) tmp /= t.shape[static_cast<size_t>(d)];
                    }
                    long long oo = 0;
                    for (size_t d = 0; d < t.shape.size(); d++)
                        if (static_cast<long long>(d) != ax) oo += coord[d] * ostr[d];
                    double v = t.data[static_cast<size_t>(flat)];
                    if (!have[static_cast<size_t>(oo)] ||
                        (wantMax ? v > bestVal[static_cast<size_t>(oo)]
                                 : v < bestVal[static_cast<size_t>(oo)])) {
                        have[static_cast<size_t>(oo)] = 1;
                        bestVal[static_cast<size_t>(oo)] = v;
                        out[static_cast<size_t>(oo)] =
                            static_cast<double>(coord[static_cast<size_t>(ax)]);
                    }
                }
            } else {
                std::vector<char> have(out.size(), 0);
                for (long long flat = 0; flat < total; flat++) {
                    long long tmp = flat;
                    for (long long d = static_cast<long long>(t.shape.size()) - 1; d >= 0; d--) {
                        coord[static_cast<size_t>(d)] = t.shape[static_cast<size_t>(d)] == 0
                            ? 0 : tmp % t.shape[static_cast<size_t>(d)];
                        if (t.shape[static_cast<size_t>(d)] != 0) tmp /= t.shape[static_cast<size_t>(d)];
                    }
                    long long oo = 0;
                    for (size_t d = 0; d < t.shape.size(); d++)
                        if (static_cast<long long>(d) != ax) oo += coord[d] * ostr[d];
                    double v = t.data[static_cast<size_t>(flat)];
                    if (!have[static_cast<size_t>(oo)] ||
                        (wantMax ? v > out[static_cast<size_t>(oo)]
                                 : v < out[static_cast<size_t>(oo)])) {
                        have[static_cast<size_t>(oo)] = 1;
                        out[static_cast<size_t>(oo)] = v;
                    }
                }
            }
            if (!keep) oshape.erase(oshape.begin() + ax);
            return makeTensor(oshape, std::move(out), t.device);
        };
    };
    def("tensor_max", tensorExtreme("tensor_max", true, false));
    def("tensor_min", tensorExtreme("tensor_min", false, false));
    def("argmax", tensorExtreme("argmax", true, true));
    def("argmin", tensorExtreme("argmin", false, true));
    def("relu", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1) throw RuntimeError(0, "relu expects 1 tensor or number");
        if (args[0].kind == Value::Kind::Num)
            return Value::Num(args[0].n > 0 ? args[0].n : 0);
        return tensorUnary(needTensor(args[0], "relu", 0), 1,
                           [](double x) { return x > 0 ? x : 0.0; });
    });
    def("sigmoid", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1) throw RuntimeError(0, "sigmoid expects 1 tensor or number");
        auto f = [](double x) {
            if (x >= 0) return 1.0 / (1.0 + std::exp(-x));
            double e = std::exp(x);
            return e / (1.0 + e);
        };
        if (args[0].kind == Value::Kind::Num) return Value::Num(f(args[0].n));
        return tensorUnary(needTensor(args[0], "sigmoid", 0), 2, f);
    });
    def("softmax", [tensorExtreme](std::vector<Value>& args) -> Value {
        if (args.empty() || args.size() > 2)
            throw RuntimeError(0, "softmax expects (tensor, axis) — example: softmax(logits, 1)");
        const TensorData& t = needTensor(args[0], "softmax", 0);
        long long axis = static_cast<long long>(t.shape.size()) - 1;
        if (args.size() == 2) {
            if (args[1].kind != Value::Kind::Num)
                throw RuntimeError(0, "softmax axis must be a number");
            axis = normalizeAxis(static_cast<long long>(args[1].n), t.shape.size(), "softmax", 0);
        }
        if (t.shape.empty() || t.shape[static_cast<size_t>(axis)] == 0)
            throw RuntimeError(0, "softmax of an empty tensor — there are no scores to turn into probabilities");
        // Numerically stable: subtract the max along the axis first.
        std::vector<Value> mxArgs{args[0], Value::Num(static_cast<double>(axis)),
                                  Value::Bool(true)};
        Value mx = tensorExtreme("tensor_max", true, false)(mxArgs);
        Value shifted = tensorBinary("-", args[0], mx, 0);
        Value ex = tensorUnary(*shifted.tensor, 4, [](double x) { return std::exp(x); });
        Value denom = tensorReduce(*ex.tensor, axis, true, false, 0);
        return tensorBinary("/", ex, denom, 0);
    });
    def("clip", [](std::vector<Value>& args) -> Value {
        if (args.size() != 3 || args[1].kind != Value::Kind::Num ||
            args[2].kind != Value::Kind::Num)
            throw RuntimeError(0, "clip expects (tensor, low, high)");
        if (args[1].n > args[2].n)
            throw RuntimeError(0, "clip low must not be greater than high");
        double lo = args[1].n, hi = args[2].n;
        if (args[0].kind == Value::Kind::Num)
            return Value::Num(std::min(hi, std::max(lo, args[0].n)));
        const TensorData& t = needTensor(args[0], "clip", 0);
        if (t.device == "gpu")
            throw RuntimeError(0, "clip on a GPU tensor is not supported yet — move to \"cpu\" first");
        return tensorUnary(t, -1, [lo, hi](double x) { return std::min(hi, std::max(lo, x)); });
    });
    def("to_list", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1) throw RuntimeError(0, "to_list expects 1 tensor");
        return tensorToList(needTensor(args[0], "to_list", 0));
    });
    def("item", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1) throw RuntimeError(0, "item expects 1 tensor");
        const TensorData& t = needTensor(args[0], "item", 0);
        if (t.data.size() != 1)
            throw RuntimeError(0, "item expects a tensor with exactly 1 number, got shape " +
                                      tensorShapeText(t.shape));
        return Value::Num(t.data[0]);
    });

    // Devices
    def("device", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1) throw RuntimeError(0, "device expects 1 tensor");
        return Value::Str(needTensor(args[0], "device", 0).device);
    });
    def("to_device", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[1].kind != Value::Kind::Str)
            throw RuntimeError(0, "to_device expects (tensor, \"cpu\") or (tensor, \"gpu\")");
        const TensorData& t = needTensor(args[0], "to_device", 0);
        requireDevice(args[1].s, 0);
        return makeTensor(t.shape, t.data, args[1].s);
    });
    def("gpu_available", [](std::vector<Value>& args) -> Value {
        if (!args.empty()) throw RuntimeError(0, "gpu_available expects no arguments");
        return Value::Bool(vela_gpu::tryInit());
    });
    def("gpu_info", [](std::vector<Value>& args) -> Value {
        if (!args.empty()) throw RuntimeError(0, "gpu_info expects no arguments");
        bool ok = vela_gpu::tryInit();
        const auto& i = vela_gpu::info();
        auto m = gcMake<std::map<std::string, Value>>(GcKind::Map);
        (*m)["available"] = Value::Bool(ok);
        (*m)["backend"] = Value::Str(ok ? i.backend : "cpu");
        (*m)["name"] = Value::Str(i.name);
        (*m)["vendor"] = Value::Str(i.vendor);
        (*m)["fp64"] = Value::Bool(i.fp64);
        (*m)["max_work_group"] = Value::Num(static_cast<double>(i.maxWorkGroup));
        (*m)["reason"] = Value::Str(i.reason);
        return Value::Map(m);
    });


    // ---- Cooperative tasks + channels ----
    // One task executes Vela at a time (turn token), so there are no
    // data races on interpreter state by construction. yield_task and
    // blocking channel operations hand the turn to the next task.
    def("spawn_task", [this](std::vector<Value>& args) -> Value {
        if (g_currentFlow)
            throw RuntimeError(0, "spawn_task inside a flow is not supported — spawn the task outside and give its results");
        if (args.empty() || (args[0].kind != Value::Kind::Func && args[0].kind != Value::Kind::Native))
            throw RuntimeError(0, "spawn_task expects a function, then its arguments");
        auto st = std::make_shared<TaskState>();
        st->fn = args[0];
        st->args.assign(args.begin() + 1, args.end());
        int id = (int)tasks.size();
        tasks.push_back(st);
        Interpreter* self = this;
        st->th = std::thread([self, st, id]() {
            g_activeInterp = self;
            {
                std::unique_lock<std::mutex> lk(*self->taskMutex);
                self->taskCv->wait(lk, [&] { return self->taskTurn == id || self->taskAbort; });
                if (self->taskAbort && self->taskTurn != id) {
                    st->done = true;
                    st->error = "task stopped before it ran";
                    lk.unlock();
                    self->taskCv->notify_all();
                    return;
                }
            }
            try {
                std::vector<Value> a = st->args;
                st->result = self->call(st->fn, a, 0);
            } catch (const RuntimeError& e) {
                  st->error = e.what();
                  if (!self->errorStack.empty())
                      st->error += "\n" + self->formatErrorStack();
                  self->errorStackLive = false;
              }
              catch (const ErrorSignal& e) {
                  st->error = e.value.toString(false);
                  if (!self->errorStack.empty())
                      st->error += "\n" + self->formatErrorStack();
                  self->errorStackLive = false;
              }
              catch (const std::exception& e) { st->error = e.what(); }
              catch (...) { st->error = "unknown task error"; }
            {
                std::lock_guard<std::mutex> lk(*self->taskMutex);
                st->done = true;
                // hand turn to next runnable task, else main
                int nxt = -1;
                for (size_t k = 1; k <= self->tasks.size(); k++) {
                    size_t j = (id + k) % self->tasks.size();
                    if (!self->tasks[j]->done && !self->tasks[j]->blocked) { nxt = (int)j; break; }
                }
                self->taskTurn = nxt;
            }
            self->taskCv->notify_all();
        });
        return Value::Num(id);
    });
    def("yield_task", [this](std::vector<Value>&) -> Value {
        if (g_currentFlow)
            throw RuntimeError(0, "yield_task inside a flow is not supported — give a value to hand control back instead");
        // Find current task by turn token (only the turn holder runs).
        int id = taskTurn;
        if (id < 0) throw RuntimeError(0, "yield_task only works inside a spawned task");
        {
            std::lock_guard<std::mutex> lk(*taskMutex);
            int nxt = -1;
            for (size_t k = 1; k <= tasks.size(); k++) {
                size_t j = (id + k) % tasks.size();
                if ((int)j != id && !tasks[j]->done && !tasks[j]->blocked) { nxt = (int)j; break; }
            }
            if (nxt < 0) return Value::Nil(); // alone: keep running
            taskTurn = nxt;
        }
        taskCv->notify_all();
        std::unique_lock<std::mutex> lk(*taskMutex);
        taskCv->wait(lk, [&] { return taskTurn == id || taskAbort; });
        if (taskAbort) throw RuntimeError(0, "task stopped — the program ended while it was waiting");
        return Value::Nil();
    });
    def("run_tasks", [this](std::vector<Value>&) -> Value {
        if (g_currentFlow)
            throw RuntimeError(0, "run_tasks inside a flow is not supported — run tasks outside the flow");
        if (taskTurn >= 0) throw RuntimeError(0, "run_tasks cannot be called from inside a task");
        {
            std::lock_guard<std::mutex> lk(*taskMutex);
            int first = -1;
            for (size_t j = 0; j < tasks.size(); j++)
                if (!tasks[j]->done && !tasks[j]->blocked) { first = (int)j; break; }
            if (first < 0) {
                bool anyLeft = false;
                for (auto& t : tasks) if (!t->done) anyLeft = true;
                if (anyLeft) throw RuntimeError(0, "tasks are deadlocked — every remaining task is blocked on a channel");
                return Value::Nil();
            }
            taskTurn = first;
        }
        taskCv->notify_all();
        std::unique_lock<std::mutex> lk(*taskMutex);
        while (true) {
            bool allDone = true, anyRunnable = false;
            for (auto& t : tasks) {
                if (!t->done) { allDone = false; if (!t->blocked) anyRunnable = true; }
            }
            if (allDone) break;
            if (taskTurn == -1 && !anyRunnable)
                throw RuntimeError(0, "tasks are deadlocked — every remaining task is blocked on a channel");
            taskCv->wait(lk);
        }
        taskTurn = -1;
        return Value::Nil();
    });
    def("task_done", [this](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Num)
            throw RuntimeError(0, "task_done expects a task id from spawn_task");
        long long id = (long long)args[0].n;
        if (id < 0 || id >= (long long)tasks.size()) throw RuntimeError(0, "task_done: no such task");
        return Value::Bool(tasks[(size_t)id]->done);
    });
    def("task_result", [this](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Num)
            throw RuntimeError(0, "task_result expects a task id from spawn_task");
        long long id = (long long)args[0].n;
        if (id < 0 || id >= (long long)tasks.size()) throw RuntimeError(0, "task_result: no such task");
        auto& t = tasks[(size_t)id];
        if (!t->done) throw RuntimeError(0, "task_result: task is not done yet — call run_tasks() first");
        if (!t->error.empty()) throw RuntimeError(0, "task failed: " + t->error);
        return t->result;
    });
    def("channel", [this](std::vector<Value>& args) -> Value {
        size_t cap = 0;
        if (!args.empty()) {
            if (args[0].kind != Value::Kind::Num || args[0].n < 0 || args[0].n != std::floor(args[0].n))
                throw RuntimeError(0, "channel capacity must be a whole number >= 0 (0 = unbounded)");
            cap = (size_t)args[0].n;
        }
        long long id = nextChannelId++;
        auto cs = std::make_shared<ChannelState>(); cs->cap = cap;
        channels[id] = cs;
        auto m = gcMake<std::map<std::string, Value>>(GcKind::Map);
        (*m)["__channel"] = Value::Num((double)id);
        return Value::Map(m);
    });
    auto chanOf = [this](const Value& v, const char* what) -> std::shared_ptr<ChannelState> {
        if (v.kind != Value::Kind::Map || !v.map->count("__channel") ||
            v.map->at("__channel").kind != Value::Kind::Num)
            throw RuntimeError(0, std::string(what) + " expects a channel from channel()");
        auto it = channels.find((long long)v.map->at("__channel").n);
        if (it == channels.end()) throw RuntimeError(0, std::string(what) + ": unknown channel");
        return it->second;
    };
    // Wake one blocked task (called with taskMutex held by caller paths
    // that then notify). Returns true if a task was unblocked.
    def("chan_send", [this, chanOf](std::vector<Value>& args) -> Value {
        if (g_currentFlow)
            throw RuntimeError(0, "chan_send inside a flow is not supported — give values to the consumer instead");
        if (args.size() != 2) throw RuntimeError(0, "chan_send expects a channel and a value");
        auto cs = chanOf(args[0], "chan_send");
        int id = taskTurn;
        while (cs->cap > 0 && cs->q.size() >= cs->cap) {
            if (id < 0) throw RuntimeError(0, "chan_send: channel is full and the main thread cannot block — send from a task or use a bigger capacity");
            {
                std::lock_guard<std::mutex> lk(*taskMutex);
                tasks[(size_t)id]->blocked = true;
                int nxt = -1;
                for (size_t k = 1; k <= tasks.size(); k++) {
                    size_t j = (id + k) % tasks.size();
                    if ((int)j != id && !tasks[j]->done && !tasks[j]->blocked) { nxt = (int)j; break; }
                }
                taskTurn = nxt;
            }
            taskCv->notify_all();
            std::unique_lock<std::mutex> lk(*taskMutex);
            taskCv->wait(lk, [&] { return taskTurn == id || taskAbort; });
            tasks[(size_t)id]->blocked = false;
            if (taskAbort) throw RuntimeError(0, "task stopped — the program ended while it was waiting");
        }
        cs->q.push_back(args[1]);
        {
            std::lock_guard<std::mutex> lk(*taskMutex);
            for (auto& t : tasks) if (t->blocked && !t->done) { t->blocked = false; break; }
        }
        taskCv->notify_all();
        return Value::Nil();
    });
    def("chan_recv", [this, chanOf](std::vector<Value>& args) -> Value {
        if (g_currentFlow)
            throw RuntimeError(0, "chan_recv inside a flow is not supported — receive outside and pass values in");
        if (args.size() != 1) throw RuntimeError(0, "chan_recv expects a channel");
        auto cs = chanOf(args[0], "chan_recv");
        int id = taskTurn;
        while (cs->q.empty()) {
            if (id < 0) throw RuntimeError(0, "chan_recv: channel is empty and the main thread cannot block — receive from a task");
            {
                std::lock_guard<std::mutex> lk(*taskMutex);
                tasks[(size_t)id]->blocked = true;
                int nxt = -1;
                for (size_t k = 1; k <= tasks.size(); k++) {
                    size_t j = (id + k) % tasks.size();
                    if ((int)j != id && !tasks[j]->done && !tasks[j]->blocked) { nxt = (int)j; break; }
                }
                taskTurn = nxt;
            }
            taskCv->notify_all();
            std::unique_lock<std::mutex> lk(*taskMutex);
            taskCv->wait(lk, [&] { return taskTurn == id || taskAbort; });
            tasks[(size_t)id]->blocked = false;
            if (taskAbort) throw RuntimeError(0, "task stopped — the program ended while it was waiting");
        }
        Value v = cs->q.front(); cs->q.pop_front();
        {
            std::lock_guard<std::mutex> lk(*taskMutex);
            for (auto& t : tasks) if (t->blocked && !t->done) { t->blocked = false; break; }
        }
        taskCv->notify_all();
        return v;
    });
    def("chan_len", [this, chanOf](std::vector<Value>& args) -> Value {
        if (args.size() != 1) throw RuntimeError(0, "chan_len expects a channel");
        return Value::Num((double)chanOf(args[0], "chan_len")->q.size());
    });

    // ---- Profiler ----
    def("gc_collect", [](std::vector<Value>&) -> Value {
        return Value::Num((double)gcCollect());
    });
    def("gc_stats", [](std::vector<Value>&) -> Value {
        auto m = gcMake<std::map<std::string, Value>>(GcKind::Map);
        long long live = 0;
        for (auto& e : gcRegistry()) if (!e.weak.expired()) live++;
        (*m)["registered"] = Value::Num((double)live);
        (*m)["collections"] = Value::Num((double)gcCollections);
        (*m)["collected"] = Value::Num((double)gcCollectedTotal);
        (*m)["allocations"] = Value::Num((double)gcAllocTotal);
        return Value::Map(m);
    });
    def("profile_start", [this](std::vector<Value>&) -> Value {
        profiling = true; profile.clear(); return Value::Nil();
    });
    def("profile_stop", [this](std::vector<Value>&) -> Value {
        profiling = false;
        auto out = gcMake<std::vector<Value>>(GcKind::Arr);
        std::vector<std::pair<std::string, std::pair<long long, double>>> rows(profile.begin(), profile.end());
        std::sort(rows.begin(), rows.end(), [](auto& a, auto& b) { return a.second.second > b.second.second; });
        for (auto& r : rows) {
            auto m = gcMake<std::map<std::string, Value>>(GcKind::Map);
            (*m)["name"] = Value::Str(r.first);
            (*m)["calls"] = Value::Num((double)r.second.first);
            (*m)["seconds"] = Value::Num(r.second.second);
            out->push_back(Value::Map(m));
        }
        return Value::Arr(out);
    });

    // ---- Event loop: timers + run_loop (async without threads) ----
    def("after", [this](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || !isNumeric(args[0]) ||
            (args[1].kind != Value::Kind::Func && args[1].kind != Value::Kind::Native))
            throw RuntimeError(0, "after expects (milliseconds, function) — example: after(100, () ==> print(\"hi\"));");
        double ms = numericToDouble(args[0]);
        if (ms < 0 || !std::isfinite(ms))
            throw RuntimeError(0, "after milliseconds must be a finite number >= 0");
        long long id = nextTimerId++;
        timers.push_back(Timer{id, std::chrono::steady_clock::now() +
            std::chrono::milliseconds((long long)ms), 0, args[1], false});
        return Value::Num((double)id);
    });
    def("every", [this](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || !isNumeric(args[0]) ||
            (args[1].kind != Value::Kind::Func && args[1].kind != Value::Kind::Native))
            throw RuntimeError(0, "every expects (milliseconds, function) — example: every(1000, tick);");
        double ms = numericToDouble(args[0]);
        if (ms < 1 || !std::isfinite(ms))
            throw RuntimeError(0, "every milliseconds must be a finite number >= 1");
        long long id = nextTimerId++;
        timers.push_back(Timer{id, std::chrono::steady_clock::now() +
            std::chrono::milliseconds((long long)ms),
            (long long)ms, args[1], false});
        return Value::Num((double)id);
    });
    def("cancel_timer", [this](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || !isNumeric(args[0]))
            throw RuntimeError(0, "cancel_timer expects a timer id from after/every");
        long long wantId = 0;
        if (!numericTruncClamped(args[0], wantId)) return Value::Bool(false);
        for (auto& t : timers)
            if (t.id == wantId && !t.cancelled) {
                t.cancelled = true; return Value::Bool(true);
            }
        return Value::Bool(false);
    });
    def("loop_stop", [this](std::vector<Value>&) -> Value {
        loopStopped = true; return Value::Nil();
    });
    def("run_loop", [this](std::vector<Value>&) -> Value {
        loopStopped = false;
        while (!loopStopped) {
            timers.erase(std::remove_if(timers.begin(), timers.end(),
                [](const Timer& t) { return t.cancelled; }), timers.end());
            if (timers.empty()) break;
            auto now = std::chrono::steady_clock::now();
            size_t best = 0;
            for (size_t i = 1; i < timers.size(); i++)
                if (timers[i].due < timers[best].due) best = i;
            if (timers[best].due > now) {
                std::this_thread::sleep_for(timers[best].due - now);
                continue;
            }
            Timer t = timers[best];
            timers.erase(timers.begin() + (long)best);
            if (t.repeatMs > 0) {
                Timer again = t;
                again.due = std::chrono::steady_clock::now() +
                            std::chrono::milliseconds(t.repeatMs);
                timers.push_back(again);
            }
            std::vector<Value> noArgs;
            call(t.fn, noArgs, 0);
        }
        return Value::Nil();
    });

    // ---- SQLite via dlopen (no link dependency; honest error if absent) ----
    def("sqlite_open", [this](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Str)
            throw RuntimeError(0, "sqlite_open expects a database file path (or \":memory:\")");
#if defined(_WIN32) || defined(VELA_NO_GPU)
        throw RuntimeError(0, "sqlite_open: SQLite is not available in this build");
#else
        static void* lib = nullptr;
        static int (*p_open)(const char*, void**) = nullptr;
        if (!lib) {
            const char* names[] = {"libsqlite3.so.0", "libsqlite3.so", "libsqlite3.dylib", nullptr};
            for (int i = 0; names[i] && !lib; i++) lib = dlopen(names[i], RTLD_NOW);
            if (!lib) throw RuntimeError(0, "sqlite_open: libsqlite3 was not found on this system — install SQLite or use std/store.vel");
            p_open = (int (*)(const char*, void**))dlsym(lib, "sqlite3_open");
            if (!p_open) throw RuntimeError(0, "sqlite_open: libsqlite3 is missing sqlite3_open");
        }
        void* db = nullptr;
        int rc = p_open(args[0].s.c_str(), &db);
        if (rc != 0 || !db) throw RuntimeError(0, "sqlite_open: cannot open '" + args[0].s + "'");
        long long id = nextSqliteId++;
        sqliteDbs[id] = db;
        auto m = gcMake<std::map<std::string, Value>>(GcKind::Map);
        (*m)["__sqlite"] = Value::Num((double)id);
        (*m)["path"] = args[0];
        return Value::Map(m);
#endif
    });
    def("sqlite_exec", [this](std::vector<Value>& args) -> Value {
        if (args.size() < 2 || args[0].kind != Value::Kind::Map || !args[0].map->count("__sqlite") ||
            args[1].kind != Value::Kind::Str)
            throw RuntimeError(0, "sqlite_exec expects a database from sqlite_open, SQL text, and optional parameter array");
#if defined(_WIN32) || defined(VELA_NO_GPU)
        throw RuntimeError(0, "sqlite_exec: SQLite is not available in this build");
#else
        auto dit = sqliteDbs.find((long long)args[0].map->at("__sqlite").n);
        if (dit == sqliteDbs.end()) throw RuntimeError(0, "sqlite_exec: database is closed or unknown");
        void* db = dit->second;
        static void* lib = nullptr;
        if (!lib) {
            const char* names[] = {"libsqlite3.so.0", "libsqlite3.so", "libsqlite3.dylib", nullptr};
            for (int i = 0; names[i] && !lib; i++) lib = dlopen(names[i], RTLD_NOW);
            if (!lib) throw RuntimeError(0, "sqlite_exec: libsqlite3 was not found");
        }
        using Prepare = int (*)(void*, const char*, int, void**, const char**);
        using BindText = int (*)(void*, int, const char*, int, void*);
        using BindDouble = int (*)(void*, int, double);
        using BindNull = int (*)(void*, int);
        using Step = int (*)(void*);
        using ColCount = int (*)(void*);
        using ColName = const char* (*)(void*, int);
        using ColType = int (*)(void*, int);
        using ColDouble = double (*)(void*, int);
        using BindInt64 = int (*)(void*, int, long long);
        using ColInt64 = long long (*)(void*, int);
        using ParamCount = int (*)(void*);
        using ColText = const unsigned char* (*)(void*, int);
        using Finalize = int (*)(void*);
        using ErrMsg = const char* (*)(void*);
        auto prepare = (Prepare)dlsym(lib, "sqlite3_prepare_v2");
        auto bindText = (BindText)dlsym(lib, "sqlite3_bind_text");
        auto bindDouble = (BindDouble)dlsym(lib, "sqlite3_bind_double");
        auto bindNull = (BindNull)dlsym(lib, "sqlite3_bind_null");
        auto step = (Step)dlsym(lib, "sqlite3_step");
        auto colCount = (ColCount)dlsym(lib, "sqlite3_column_count");
        auto colName = (ColName)dlsym(lib, "sqlite3_column_name");
        auto colType = (ColType)dlsym(lib, "sqlite3_column_type");
        auto colDouble = (ColDouble)dlsym(lib, "sqlite3_column_double");
        auto bindInt64 = (BindInt64)dlsym(lib, "sqlite3_bind_int64");
        auto colInt64 = (ColInt64)dlsym(lib, "sqlite3_column_int64");
        auto paramCount = (ParamCount)dlsym(lib, "sqlite3_bind_parameter_count");
        auto colText = (ColText)dlsym(lib, "sqlite3_column_text");
        auto finalize = (Finalize)dlsym(lib, "sqlite3_finalize");
        auto errmsg = (ErrMsg)dlsym(lib, "sqlite3_errmsg");
        if (!prepare || !step || !finalize) throw RuntimeError(0, "sqlite_exec: libsqlite3 is incomplete");
        std::vector<Value> params;
        if (args.size() >= 3) {
            if (args[2].kind != Value::Kind::Arr)
                throw RuntimeError(0, "sqlite_exec parameters must be an array, e.g. [1, \"ada\"] for ? placeholders");
            params = *args[2].arr;
        }
        auto rows = gcMake<std::vector<Value>>(GcKind::Arr);
        size_t paramOffset = 0;
        const char* tail = args[1].s.c_str();
        if (!params.empty()) {
            // With ? parameters, exactly one statement may run: a second
            // statement smuggled after ';' is how concatenated SQL turns
            // into "insert ...; drop table ...". Check before executing
            // anything, so a rejected call has no side effects. Without
            // parameters, several statements remain allowed (documented
            // in std/sqlite.vel) for schema setup scripts.
            void* probe = nullptr;
            const char* probeTail = nullptr;
            int prc = prepare(db, tail, -1, &probe, &probeTail);
            if (prc == 0 && probe) {
                bool extra = false;
                for (const char* t = probeTail; t && *t; t++)
                    if (*t != ' ' && *t != '\t' && *t != '\r' && *t != '\n' &&
                        *t != ';') { extra = true; break; }
                finalize(probe);
                if (extra)
                    throw RuntimeError(0, "sqlite_exec: with ? parameters only "
                        "one SQL statement may run — split the statements "
                        "into separate calls (this stops a smuggled second "
                        "statement after ';')");
            } else if (probe) finalize(probe);
        }
        while (tail && *tail) {
            void* stmt = nullptr;
            const char* next = nullptr;
            int rc = prepare(db, tail, -1, &stmt, &next);
            if (rc != 0) {
                std::string msg = errmsg ? errmsg(db) : "unknown error";
                if (stmt) finalize(stmt);
                throw RuntimeError(0, "sqlite_exec: " + msg + " (SQL: " + args[1].s + ")");
            }
            tail = next;
            if (!stmt) continue; // whitespace/comment only
            // Parameters are consumed in order across statements: each
            // statement takes as many as it has ? placeholders.
            int want = paramCount ? paramCount(stmt) : (int)(params.size() - paramOffset);
            if (want < 0) want = 0;
            if (paramOffset + (size_t)want > params.size()) {
                finalize(stmt);
                throw RuntimeError(0, "sqlite_exec: not enough parameters — the SQL needs " +
                    std::to_string(paramOffset + (size_t)want) + " values for its ? placeholders, got " +
                    std::to_string(params.size()));
            }
            for (int i = 0; i < want; i++) {
                int idx = i + 1;
                const Value& pv = params[paramOffset + (size_t)i];
                if (pv.kind == Value::Kind::Num) {
                    if (bindInt64 && pv.n == std::floor(pv.n) && std::abs(pv.n) < 9.0e18)
                        bindInt64(stmt, idx, (long long)pv.n);
                    else bindDouble(stmt, idx, pv.n);
                }
                else if (pv.kind == Value::Kind::Big) {
                    double d = bigToDouble(*pv.big);
                    if (bindInt64 && std::abs(d) < 9.0e18 &&
                        bigCmp(*pv.big, [&]{ bool ok=false; return bigFromDouble(d, ok); }()) == 0)
                        bindInt64(stmt, idx, (long long)d);
                    else {
                        std::string t = bigToString(*pv.big);
                        bindText(stmt, idx, t.c_str(), (int)t.size(), (void*)-1);
                    }
                }
                else if (pv.kind == Value::Kind::Str) bindText(stmt, idx, pv.s.c_str(), (int)pv.s.size(), (void*)-1);
                else if (pv.kind == Value::Kind::Bool) bindDouble(stmt, idx, pv.b ? 1 : 0);
                else if (pv.isNil()) bindNull(stmt, idx);
                else { finalize(stmt); throw RuntimeError(0, "sqlite_exec parameters must be numbers, strings, bools or nil"); }
            }
            paramOffset += (size_t)want;
            while (true) {
                rc = step(stmt);
                if (rc == 100) { // SQLITE_ROW
                    auto row = gcMake<std::map<std::string, Value>>(GcKind::Map);
                    int n = colCount(stmt);
                    for (int c = 0; c < n; c++) {
                        std::string name = colName(stmt, c) ? colName(stmt, c) : std::to_string(c);
                        int t = colType(stmt, c);
                        if (t == 5) (*row)[name] = Value::Nil();
                        else if (t == 1 && colInt64) {
                            long long iv = colInt64(stmt, c);
                            // Integers a double cannot hold exactly
                            // come back as bigint, never rounded.
                            if (iv > 9007199254740992LL || iv < -9007199254740992LL) {
                                bool ok = false;
                                (*row)[name] = Value::Big(bigFromString(std::to_string(iv), ok));
                            } else (*row)[name] = Value::Num((double)iv);
                        }
                        else if (t == 1 || t == 2) (*row)[name] = Value::Num(colDouble(stmt, c));
                        else {
                            const unsigned char* txt = colText(stmt, c);
                            (*row)[name] = Value::Str(txt ? (const char*)txt : "");
                        }
                    }
                    rows->push_back(Value::Map(row));
                } else if (rc == 101) break; // SQLITE_DONE
                else {
                    std::string msg = errmsg ? errmsg(db) : "unknown error";
                    finalize(stmt);
                    throw RuntimeError(0, "sqlite_exec: " + msg);
                }
            }
            finalize(stmt);
        }
        if (paramOffset < params.size())
            throw RuntimeError(0, "sqlite_exec: too many parameters — the SQL used " +
                std::to_string(paramOffset) + " of " + std::to_string(params.size()) +
                " values (one per ? placeholder)");
        return Value::Arr(rows);
#endif
    });
    def("sqlite_close", [this](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Map || !args[0].map->count("__sqlite"))
            throw RuntimeError(0, "sqlite_close expects a database from sqlite_open");
#if defined(_WIN32) || defined(VELA_NO_GPU)
        return Value::Bool(false);
#else
        auto dit = sqliteDbs.find((long long)args[0].map->at("__sqlite").n);
        if (dit == sqliteDbs.end()) return Value::Bool(false);
        void* lib = nullptr;
        const char* names[] = {"libsqlite3.so.0", "libsqlite3.so", "libsqlite3.dylib", nullptr};
        for (int i = 0; names[i] && !lib; i++) lib = dlopen(names[i], RTLD_NOW);
        if (lib) {
            auto closeFn = (int (*)(void*))dlsym(lib, "sqlite3_close");
            if (closeFn) closeFn(dit->second);
        }
        sqliteDbs.erase(dit);
        return Value::Bool(true);
#endif
    });

    builtins->define("PI",  Value::Num(3.14159265358979323846), true);
    builtins->define("E",   Value::Num(2.71828182845904523536), true);
    builtins->define("TAU", Value::Num(6.28318530717958647692), true);
    builtins->define("INF", Value::Num(std::numeric_limits<double>::infinity()), true);
}

// ---------------------------------------------------------------------------
// Parser
// ---------------------------------------------------------------------------
class Parser {
public:
    explicit Parser(std::vector<Token> t) : toks(std::move(t)) {}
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
    bool match(Tok t) { if (check(t)) { pos++; return true; } return false; }

    Token advance() {
        Token t = peek();
        if (pos < toks.size()) pos++;
        return t;
    }

    int prevLine() const { return pos > 0 ? toks[pos - 1].line : 1; }

    // Rebuild readable source text for a token range — peek(expr)
    // prints the expression as written (spacing normalized).
    std::string tokenText(size_t begin, size_t end) const {
        std::string out;
        for (size_t i = begin; i < end && i < toks.size(); i++) {
            const Token& t = toks[i];
            std::string text;
            if (t.type == Tok::String) text = quoteString(t.str);
            else if (t.type == Tok::Number) text = t.lexeme + (t.big ? "n" : t.dec ? "d" : "");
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
        if (!check(t)) throw ParseError(peek().line, msg);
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
    void parseContracts(std::vector<ContractClause>& needs,
                        std::vector<ContractClause>& promises) {
        while (peekIdent("needs") || peekIdent("promises")) {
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
        expect(Tok::LBrace, "expected '{' to start a block — example: when cond { ... }");
        std::vector<StmtPtr> stmts;
        while (!check(Tok::RBrace) && !check(Tok::Eof)) {
            if (check(Tok::Semi)) { advance(); continue; }
            stmts.push_back(statement());
        }
        expect(Tok::RBrace, "expected '}' to close the block — every { needs a matching }");
        return std::make_shared<BlockStmt>(std::move(stmts), l);
    }

    StmtPtr statement() {
        DepthGuard guard(stmtDepth, 512, peek().line);
        return statementInner();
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
            parseContracts(needs, promises);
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
                parseContracts(mNeeds, mPromises);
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
                parseContracts(tNeeds, tPromises);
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
                parseContracts(mNeeds, mPromises);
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
        parseContracts(needs, promises);
        if (!check(Tok::DefineFunc)) {
            if (!needs.empty() || !promises.empty())
                throw ParseError(peek().line,
                    "expected '==>' after needs/promises — example: withdraw(balance, amount) needs amount > 0 promises answer == balance - amount ==> balance - amount;");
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
                throw ParseError(op.line, "invalid assignment target");
            }
            return std::make_shared<AssignExpr>(e, op.lexeme, v, op.line);
        }
        return e;
    }

    ExprPtr ternary() {
        DepthGuard guard(exprDepth, 2048, peek().line);
        ExprPtr c = nullCoal();
        if (match(Tok::Question)) {
            int l = prevLine();
            ExprPtr t = expression();
            expect(Tok::Colon, "expected ':' in ternary expression");
            ExprPtr e = ternary();
            return std::make_shared<TernaryExpr>(c, t, e, l);
        }
        return c;
    }

    ExprPtr nullCoal() {
        ExprPtr e = rangeOp();
        int chain = 0;
        while (match(Tok::NullCoal)) {
            checkChain(chain, peek().line);
            int l = prevLine();
            ExprPtr r = rangeOp();
            e = std::make_shared<BinaryExpr>("??", e, r, l);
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
            return std::make_shared<RangeExpr>(e, r, inc, st, e->line);
        }
        return e;
    }

    ExprPtr logicOr() {
        ExprPtr e = logicAnd();
        int chain = 0;
        while (match(Tok::OrOr)) {
            checkChain(chain, peek().line);
            int l = prevLine();
            ExprPtr r = logicAnd();
            e = std::make_shared<BinaryExpr>("||", e, r, l);
        }
        return e;
    }

    ExprPtr logicAnd() {
        ExprPtr e = bitOr();
        int chain = 0;
        while (match(Tok::AndAnd)) {
            checkChain(chain, peek().line);
            int l = prevLine();
            ExprPtr r = bitOr();
            e = std::make_shared<BinaryExpr>("&&", e, r, l);
        }
        return e;
    }

    ExprPtr bitOr() {
        ExprPtr e = bitXor();
        int chain = 0;
        while (match(Tok::Pipe)) {
            checkChain(chain, peek().line);
            int l = prevLine();
            ExprPtr r = bitXor();
            e = std::make_shared<BinaryExpr>("|", e, r, l);
        }
        return e;
    }

    ExprPtr bitXor() {
        ExprPtr e = bitAnd();
        int chain = 0;
        while (match(Tok::Caret)) {
            checkChain(chain, peek().line);
            int l = prevLine();
            ExprPtr r = bitAnd();
            e = std::make_shared<BinaryExpr>("^", e, r, l);
        }
        return e;
    }

    ExprPtr bitAnd() {
        ExprPtr e = equality();
        int chain = 0;
        while (match(Tok::Amp)) {
            checkChain(chain, peek().line);
            int l = prevLine();
            ExprPtr r = equality();
            e = std::make_shared<BinaryExpr>("&", e, r, l);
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
            e = std::make_shared<BinaryExpr>(op.lexeme, e, r, op.line);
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
            ExprPtr r = comparison();
            // x |> peek and x |> peek("label") are the debug form:
            // the piped value is peeked, then flows on unchanged.
            if (auto ve = dynamic_cast<VarExpr*>(r.get()); ve && ve->name == "peek") {
                auto pk = std::make_shared<PeekExpr>(
                    std::vector<CallArg>{}, tokenText(leftStart, leftEnd), l);
                pk->pipeValue = e;
                e = pk;
            } else if (auto pk = dynamic_cast<PeekExpr*>(r.get())) {
                pk->pipeValue = e;
                pk->text = tokenText(leftStart, leftEnd);
                pk->line = l;
                e = r;
            } else {
                e = std::make_shared<PipeExpr>(e, r, l);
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
            e = std::make_shared<BinaryExpr>(op.lexeme, e, r, op.line);
        }
        // membership: 3 in nums, "a" in "cat"
        if (match(Tok::In)) {
            int ln = prevLine();
            ExprPtr r = isLevel();
            e = std::make_shared<BinaryExpr>("in", e, r, ln);
        }
        return e;
    }

    ExprPtr isLevel() {
        ExprPtr e = shift();
        while (match(Tok::Is)) {
            std::string tn;
            int ln = peek().line;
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
            e = std::make_shared<IsExpr>(e, tn, ln);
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
            e = std::make_shared<BinaryExpr>(op.lexeme, e, r, op.line);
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
            e = std::make_shared<BinaryExpr>(op.lexeme, e, r, op.line);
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
            e = std::make_shared<BinaryExpr>(op.lexeme, e, r, op.line);
        }
        return e;
    }

    ExprPtr unary() {
        DepthGuard guard(exprDepth, 2048, peek().line);
        if (check(Tok::Minus) || check(Tok::Bang) || check(Tok::Tilde)) {
            Token op = advance();
            ExprPtr e = unary();
            return std::make_shared<UnaryExpr>(op.lexeme, e, op.line);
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
                int l = advance().line;
                // must must f() unwraps a double-wrapped result.
                ExprPtr operand = peekIdent("must") ? unary() : postfix();
                return std::make_shared<MustExpr>(operand, l);
            }
        }
        return power();
    }

    ExprPtr power() {
        ExprPtr e = postfix();
        if (match(Tok::StarStar)) {
            int l = prevLine();
            ExprPtr r = unary();
            return std::make_shared<BinaryExpr>("**", e, r, l);
        }
        return e;
    }

    ExprPtr postfix() {
        ExprPtr e = primary();
        while (true) {
            if (check(Tok::LBracket)) {
                int l = advance().line;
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
                    e = std::make_shared<SliceExpr>(e, nullptr, endE, stepE, l);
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
                        e = std::make_shared<SliceExpr>(e, idx, endE, stepE, l);
                    } else {
                        expect(Tok::RBracket, "expected ']' after index");
                        e = std::make_shared<IndexExpr>(e, idx, l);
                    }
                }
            } else if (check(Tok::Dot)) {
                int l = advance().line;
                // `next` is the skip keyword, but after a dot it is a
                // field name: flow.next() pulls one value.
                if (check(Tok::Skip) && peek().lexeme == "next") {
                    advance();
                    e = std::make_shared<FieldExpr>(e, "next", false, l);
                } else {
                    Token name = expect(Tok::Ident, "expected field name after '.'");
                    e = std::make_shared<FieldExpr>(e, name.lexeme, false, l);
                }
            } else if (check(Tok::OptDot)) {
                int l = advance().line;
                if (check(Tok::Skip) && peek().lexeme == "next") {
                    advance();
                    e = std::make_shared<FieldExpr>(e, "next", true, l);
                } else {
                    Token name = expect(Tok::Ident, "expected field name after '?.'");
                    e = std::make_shared<FieldExpr>(e, name.lexeme, true, l);
                }
            } else if (check(Tok::LParen)) {
                int l = advance().line;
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
                    e = std::make_shared<PeekExpr>(
                        std::move(args), argTexts.empty() ? "" : argTexts[0], l);
                } else {
                    e = std::make_shared<CallExpr>(e, std::move(args), l);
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
                return std::make_shared<LiteralExpr>(Value::Dec(dv), t.line);
            }
            if (t.big) {
                bool ok = false;
                BigInt bv = bigFromString(t.lexeme, ok);
                if (!ok) throw ParseError(t.line, "bigint literal is too large (over 100000 digits)");
                return std::make_shared<LiteralExpr>(Value::Big(std::move(bv)), t.line);
            }
            return std::make_shared<LiteralExpr>(Value::Num(t.num), t.line);
        }
        if (check(Tok::String)) {
            Token t = advance();
            if (t.str.find("${") == std::string::npos) {
                return std::make_shared<LiteralExpr>(Value::Str(t.str), t.line);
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
            return std::make_shared<StringInterpExpr>(std::move(parts), t.line);
        }
        if (check(Tok::True)) {
            int l = advance().line;
            return std::make_shared<LiteralExpr>(Value::Bool(true), l);
        }
        if (check(Tok::False)) {
            int l = advance().line;
            return std::make_shared<LiteralExpr>(Value::Bool(false), l);
        }
        if (check(Tok::Nil)) {
            int l = advance().line;
            return std::make_shared<LiteralExpr>(Value::Nil(), l);
        }
        if (check(Tok::Match)) { advance(); return matchExpr(); }
        if (check(Tok::New)) {
            int l = advance().line;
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
                            std::make_shared<VarExpr>(fname.lexeme, fname.line)});
                    }
                }
                if (!match(Tok::Comma)) break;
            }
            expect(Tok::RBrace, "expected '}' after record fields");
            auto rc = std::make_shared<RecordConstructExpr>(tname.lexeme, std::move(fields), l);
            rc->spreads = std::move(spreads);
            rc->qualifier = qualifier;
            return rc;
        }
        if (check(Tok::Ident)) {
            Token t = advance();
            return std::make_shared<VarExpr>(t.lexeme, t.line);
        }
        if (check(Tok::LParen)) return parenOrLambda();
        if (check(Tok::LBracket)) return arrayLiteral();
        if (check(Tok::MapOpen)) return mapLiteral();
        if (check(Tok::SetOpen)) return setLiteral();
        {
            std::string got = "end of input";
            if (!check(Tok::Eof)) got = "'" + peek().lexeme + "'";
            throw ParseError(peek().line,
                "expected a value here (number, string, name, call, [...], %{...}) but got " + got);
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
        expect(Tok::SetOpen, "expected '#{'");
        std::vector<ArrayExpr::Elem> elems;
        if (!check(Tok::RBrace)) {
            ExprPtr first = expression();
            if (check(Tok::Repeat)) {
                auto clauses = compClauses();
                expect(Tok::RBrace, "expected '}' after set comprehension");
                return std::make_shared<CompExpr>(2, nullptr, first, std::move(clauses), l);
            }
            elems.push_back({first, false});
            while (match(Tok::Comma) && !check(Tok::RBrace))
                elems.push_back({expression(), false});
        }
        expect(Tok::RBrace, "expected '}' to close the block — every { needs a matching }");
        std::vector<ExprPtr> args;
        for (auto& e : elems) args.push_back(e.expr);
        return std::make_shared<SetLiteralExpr>(std::move(args), l);
    }

    ExprPtr parenOrLambda() {
        size_t save = pos;
        int l = peek().line;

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
                            peekIdent("promises")) {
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
                if (check(Tok::DefineFunc) || peekIdent("needs") || peekIdent("promises"))
                    parseContracts(needs, promises);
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
                    auto lam = std::make_shared<LambdaExpr>(std::move(ps), blk, rt, l);
                    lam->needs = std::move(needs);
                    lam->promises = std::move(promises);
                    return lam;
                }
                if (hasRt || !needs.empty() || !promises.empty())
                    throw ParseError(peek().line,
                        "expected '==>' after lambda needs/promises — example: (x) needs x > 0 ==> x * 2");
            }
        }

        pos = save;
        advance(); // (
        if (check(Tok::RParen)) {
            advance();
            // empty tuple ()
            return std::make_shared<ArrayExpr>(std::vector<ArrayExpr::Elem>{}, l, true);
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
            return std::make_shared<ArrayExpr>(std::move(elems), l, true);
        }
        expect(Tok::RParen, "expected ')'");
        return e;
    }

    ExprPtr arrayLiteral() {
        int l = peek().line;
        expect(Tok::LBracket, "expected '['");
        std::vector<ArrayExpr::Elem> elems;
        if (!check(Tok::RBracket)) {
            bool spread = false;
            if (check(Tok::DotDotDot)) { advance(); spread = true; }
            ExprPtr first = expression();
            if (!spread && check(Tok::Repeat)) {
                auto clauses = compClauses();
                expect(Tok::RBracket, "expected ']' after list comprehension");
                return std::make_shared<CompExpr>(0, nullptr, first, std::move(clauses), l);
            }
            elems.push_back({first, spread});
            while (match(Tok::Comma) && !check(Tok::RBracket)) {
                bool sp = false;
                if (check(Tok::DotDotDot)) { advance(); sp = true; }
                elems.push_back({expression(), sp});
            }
        }
        expect(Tok::RBracket, "expected ']'");
        return std::make_shared<ArrayExpr>(std::move(elems), l);
    }

    ExprPtr mapLiteral() {
        int l = peek().line;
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
                    key = std::make_shared<LiteralExpr>(Value::Str(id.lexeme), id.line);
                    return MapExpr::Entry{key,
                        std::make_shared<VarExpr>(id.lexeme, id.line), false};
                }
                if (check(Tok::Ident) && pos + 1 < toks.size() && toks[pos + 1].type == Tok::Colon) {
                    Token id = advance();
                    key = std::make_shared<LiteralExpr>(Value::Str(id.lexeme), id.line);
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
                return std::make_shared<CompExpr>(1, first.key, first.value,
                                                  std::move(clauses), l);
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
        return std::make_shared<MapExpr>(std::move(entries), l);
    }

    ExprPtr matchExpr() {
        int l = prevLine();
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
        return std::make_shared<MatchExpr>(subject, std::move(arms), l, condStyle);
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
            p.literal = Value::Str(t.str);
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
                else throw ParseError(peek().line, "map pattern key must be string or ident");
                expect(Tok::Colon, "expected ':' in map pattern");
                p.mapEntries.push_back({key, parsePattern()});
                if (!match(Tok::Comma)) break;
            }
            expect(Tok::RBrace, "expected '}' in map pattern");
            return p;
        }
        throw ParseError(peek().line, "expected pattern");
    }
};

// ---------------------------------------------------------------------------
// Module loading (after Parser is defined)
// ---------------------------------------------------------------------------
// Directory containing the vela executable, set in main(). Imports fall
// back to it last, so the std/ folder that sits beside the binary works
// from any project folder — no copying std/ or running from the repo root.
static std::string g_exeDir;
static std::map<std::string, std::string> g_embeddedFiles;
static std::string g_embeddedMain;

static bool isRegularFile(const std::string& p) {
    struct stat st;
    return ::stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

static std::string canonicalPath(const std::string& p) {
    char* rp = realpath(p.c_str(), nullptr);
    if (!rp) return p;
    std::string out = rp;
    free(rp);
    return out;
}

EnvPtr Interpreter::loadModule(const std::string& path, int line) {
    // Resolution order for a relative import (absolute paths are used as-is):
    //   1. the importing file's folder   (existing behaviour, preserved)
    //   2. the current working directory (existing behaviour, preserved)
    //   3. each folder in VELA_PATH (colon-separated, like PATH)
    //   4. the folder containing the vela executable (finds std/ anywhere)
    std::vector<std::string> candidates;
    auto addCandidate = [&](const std::string& c) {
        if (std::find(candidates.begin(), candidates.end(), c) == candidates.end())
            candidates.push_back(c);
    };
    bool isStdPath = path.rfind("std/", 0) == 0;
    if (!path.empty() && path[0] == '/') {
        addCandidate(path);
    } else {
        if (!dirStack.empty()) addCandidate(dirStack.back() + "/" + path);
        // A std/ import must never be shadowed by a std/ folder that
        // merely happens to sit in the current working directory:
        // running a trusted script inside an untrusted checkout would
        // otherwise run the checkout's code as the standard library.
        // So for std/ the cwd is tried LAST, after the importing
        // file's folder, VELA_PATH and the folder beside the vela
        // executable (the real std/ wins whenever it exists there).
        if (!isStdPath) addCandidate(path);
        if (const char* vp = std::getenv("VELA_PATH")) {
            std::string rest = vp;
            while (!rest.empty()) {
                size_t colon = rest.find(':');
                std::string dir = rest.substr(0, colon);
                if (!dir.empty()) addCandidate(dir + "/" + path);
                if (colon == std::string::npos) break;
                rest = rest.substr(colon + 1);
            }
        }
        if (!g_exeDir.empty()) addCandidate(g_exeDir + "/" + path);
        if (isStdPath) addCandidate(path); // cwd last for std/ (above)
        // Short std import: import "money" as Money finds std/money.vel
        // beside the program, in the cwd, or beside the executable.
        if (path.find('/') == std::string::npos &&
            path.find('.') == std::string::npos) {
            std::string stdPath = "std/" + path + ".vel";
            if (!dirStack.empty()) addCandidate(dirStack.back() + "/" + stdPath);
            // cwd candidate goes last here too (see isStdPath above).
            if (const char* vp = std::getenv("VELA_PATH")) {
                std::string rest = vp;
                while (!rest.empty()) {
                    size_t colon = rest.find(':');
                    std::string dir = rest.substr(0, colon);
                    if (!dir.empty()) addCandidate(dir + "/" + stdPath);
                    if (colon == std::string::npos) break;
                    rest = rest.substr(colon + 1);
                }
            }
            if (!g_exeDir.empty()) addCandidate(g_exeDir + "/" + stdPath);
            addCandidate(stdPath);
        }
        // Local packages: packages/<path>, plus vela.toml dependencies
        // (name = "local/path" under [dependencies]).
        if (!isStdPath) addCandidate("packages/" + path);
        {
            std::vector<std::string> manifests = {"vela.toml"};
            if (!dirStack.empty()) manifests.push_back(dirStack.back() + "/vela.toml");
            for (const std::string& mf : manifests) {
                std::ifstream in(mf);
                if (!in) continue;
                std::string base = mf == "vela.toml" ? "." : dirStack.back();
                std::string line; bool inDeps = false;
                while (std::getline(in, line)) {
                    std::string t = line;
                    size_t a = t.find_first_not_of(" \t\r");
                    if (a == std::string::npos) continue;
                    t = t.substr(a);
                    if (!t.empty() && t[0] == '[') { inDeps = (t.rfind("[dependencies]", 0) == 0); continue; }
                    if (!inDeps) continue;
                    size_t eq = t.find('=');
                    if (eq == std::string::npos) continue;
                    std::string name = t.substr(0, eq);
                    size_t ne = name.find_last_not_of(" \t");
                    if (ne != std::string::npos) name = name.substr(0, ne + 1);
                    size_t q1 = t.find('"', eq), q2 = q1 == std::string::npos ? q1 : t.find('"', q1 + 1);
                    if (q1 == std::string::npos || q2 == std::string::npos) continue;
                    std::string depPath = t.substr(q1 + 1, q2 - q1 - 1);
                    std::string prefix = name + "/";
                    if (path.rfind(prefix, 0) == 0) {
                        addCandidate(base + "/" + depPath + "/" + path.substr(prefix.size()));
                        addCandidate(base + "/" + depPath + "/" + path);
                    }
                    addCandidate(base + "/" + depPath + "/" + path);
                }
            }
        }
    }

    // Standalone apps carry their modules inside the executable.
    if (g_embeddedFiles.count(path)) {
        auto cached = moduleCache.find(path);
        if (cached != moduleCache.end()) return cached->second;
        if (loadingModules.count(path))
            throw RuntimeError(line, "circular import of module '" + path + "'");
        EnvPtr modEnv = makeEnv(builtins);
        dirStack.push_back(".");
        fileStack.push_back(path);
        loadingModules.insert(path);
        try {
            Lexer lex(g_embeddedFiles[path]);
            Parser parser(lex.scan());
            auto prog = parser.parseProgram();
            size_t deferMark = defers.size();
            size_t checkMark = pendingChecks.size();
            try {
                for (auto& st : prog) st->exec(modEnv, *this);
            } catch (...) {
                // Module top-level defer: plain + when-failed run.
                std::exception_ptr orig = std::current_exception();
                pendingChecks.resize(checkMark);
                rethrowWithDefer(orig, runDefers(deferMark, true));
            }
            if (auto e = runDefers(deferMark, false)) std::rethrow_exception(e);
        } catch (...) {
            dirStack.pop_back(); fileStack.pop_back();
            loadingModules.erase(path);
            throw;
        }
        dirStack.pop_back(); fileStack.pop_back();
        loadingModules.erase(path);
        moduleCache[path] = modEnv;
        modulePaths[modEnv.get()] = path;
        return modEnv;
    }

    std::string full;
    for (const std::string& c : candidates) {
        if (!isRegularFile(c)) continue; // a folder is not a module
        full = canonicalPath(c);
        break;
    }
    if (full.empty()) {
        std::string searched;
        for (size_t i = 0; i < candidates.size(); i++) {
            if (i) searched += ", ";
            searched += candidates[i];
        }
        throw RuntimeError(line, "cannot open module '" + path +
                           "' (searched: " + searched + ")");
    }

    auto it = moduleCache.find(full);
    if (it != moduleCache.end()) return it->second;
    if (loadingModules.count(full))
        throw RuntimeError(line, "circular import of module '" + path + "'");

    std::string src;
    {
        // Close the file before executing the module: holding it open
        // while nested imports run leaked one fd per import level, so
        // deep chains died with a misleading "cannot open module".
        std::ifstream in(full, std::ios::binary);
        if (!in) throw RuntimeError(line, "cannot open module '" + path + "'");
        std::stringstream ss; ss << in.rdbuf();
        src = ss.str();
    }

    std::string dir = ".";
    size_t slash = full.find_last_of('/');
    if (slash != std::string::npos && slash > 0) dir = full.substr(0, slash);
    else if (slash == 0) dir = "/";

    EnvPtr modEnv = makeEnv(builtins);
    dirStack.push_back(dir);
    fileStack.push_back(full);
    loadingModules.insert(full);
    try {
        Lexer lex(src);
        Parser parser(lex.scan());
        auto prog = parser.parseProgram();
        {
            size_t deferMark = defers.size();
            size_t checkMark = pendingChecks.size();
            try {
                for (auto& s : prog) {
                    s->exec(modEnv, *this);
                    if (returning) { returning = false; throw ReturnSignal{returnValue}; }
                }
            } catch (...) {
                // Module top-level defer: plain + when-failed run; a
                // failed module's check blocks are dropped.
                std::exception_ptr orig = std::current_exception();
                pendingChecks.resize(checkMark);
                rethrowWithDefer(orig, runDefers(deferMark, true));
            }
            if (auto e = runDefers(deferMark, false)) std::rethrow_exception(e);
        }
    } catch (const ParseError& e) {
        loadingModules.erase(full);
        dirStack.pop_back();
        fileStack.pop_back();
        // A syntax error in a module is a runtime failure of the import:
        // name the module and its line, and let try/catch catch it.
        throw RuntimeError(line, "in module '" + path + "' line " +
                           std::to_string(e.line) + ": " + e.what());
    } catch (const RuntimeError& e) {
        loadingModules.erase(full);
        dirStack.pop_back();
        fileStack.pop_back();
        if (std::string(e.what()).rfind("in module '", 0) == 0) throw;
        throw RuntimeError(line, "in module '" + path + "' line " +
                           std::to_string(e.line) + ": " + e.what());
    } catch (...) {
        loadingModules.erase(full);
        dirStack.pop_back();
        fileStack.pop_back();
        throw;
    }
    loadingModules.erase(full);
    dirStack.pop_back();
    fileStack.pop_back();
    moduleCache[full] = modEnv;
    modulePaths[modEnv.get()] = full;
    return modEnv;
}

// ---------------------------------------------------------------------------
// CLI
// ---------------------------------------------------------------------------
static std::vector<std::string> g_sourceLines;

// Plain-language "how to fix" hints for the most common errors, so the
// output teaches instead of just failing.
static std::string hintFor(const std::string& msg) {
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
    if (has("has no field") || has("has no variant"))
        return "Check the spelling against the record/enum definition — the message lists the real fields/variants. For a maybe-missing value use ?. which gives nil.";
    if (has("fields use dot access"))
        return "Records and enum values use dot access for their fixed fields:  p.x  and  p.x <- 5;  (maps use m[\"key\"]).";
    if (has("unknown type") && has("'is' check"))
        return "Vela types are num, str, bool, arr, map, set, range, fn, nil — or a record/enum name you declared. type(x) shows a value's type.";
    if (has("json_stringify:") || has("json:"))
        return "JSON can hold nil, bool, finite numbers, strings, arrays and maps. Convert sets/records are handled; functions, ranges, enum values, nan and inf must be replaced with plain data first.";
    if ((has("min expects") || has("max expects")) && has("numbers"))
        return "min(a, b) and max(a, b) take exactly two numbers. For a whole list use the std/stats helpers or fold with reduce.";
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

static void reportError(const std::string& kind, int line, const std::string& msg) {
    bool isParse = kind.find("parse") != std::string::npos;
    std::cerr << "\n  " << (isParse ? "Syntax error" : (kind == "thrown error" ? "Your program threw an error" : "Runtime error"));
    bool lineInFile = line > 0 && line <= static_cast<int>(g_sourceLines.size());
    if (lineInFile) std::cerr << " on line " << line;
    else if (line > 0) std::cerr << " (inside a library function)";
    std::cerr << "\n\n";
    if (line > 0 && line <= static_cast<int>(g_sourceLines.size())) {
        const std::string& srcLine = g_sourceLines[static_cast<size_t>(line - 1)];
        std::cerr << "    " << line << " | " << srcLine << "\n";
        size_t col = 0;
        while (col < srcLine.size() && (srcLine[col] == ' ' || srcLine[col] == '\t')) col++;
        std::cerr << "    " << std::string(std::to_string(line).size(), ' ')
                  << " | " << std::string(col, ' ') << "^\n\n";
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
    auto printProfile = [&]() {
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
        reportError("parse error", e.line, e.what());
    } catch (const RuntimeError& e) {
        reportError("runtime error", e.line, e.what());
        printProfile();
    } catch (const ErrorSignal& e) {
        reportError("thrown error", e.line, e.value.toString(false));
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
        reportError("parse error", e.line, e.what());
    } catch (const RuntimeError& e) {
        reportError("runtime error", e.line, e.what());
    } catch (const ErrorSignal& e) {
        reportError("thrown error", e.line, e.value.toString(false));
    } catch (const std::exception& e) {
        reportError("error", 0, e.what());
    }
    return 1;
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
        if (!std::getline(std::cin, line)) break;
        if (pending.empty()) {
            if (line == "exit" || line == "quit") break;
            if (line == ".help") {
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

        int braces = 0;
        bool inStr = false;
        bool esc = false;
        for (char c : pending) {
            if (inStr) {
                if (esc) esc = false;
                else if (c == '\\') esc = true;
                else if (c == '"') inStr = false;
            } else {
                if (c == '"') inStr = true;
                else if (c == '{') braces++;
                else if (c == '}') braces--;
            }
        }
        if (braces > 0 || inStr) continue;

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
        if (c == ';') { out += ';'; i++; continue; }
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
                   ((t.rfind("needs ", 0) == 0 || t.rfind("promises ", 0) == 0) &&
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
                     codeOnly.rfind("promises ", 0) == 0) &&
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

// ---------------------------------------------------------------------------
// Standalone apps: `vela build app.vel --name MyApp [--icon icon.png]`
// copies this executable and appends a bundle holding the program and
// every file it imports (imports rewritten to bundle keys). Running
// the copy finds the bundle in its own tail and runs the program —
// no Vela install, no std/ folder, works from any folder.
// ---------------------------------------------------------------------------
static std::string readWholeFile(const std::string& path, bool& ok) {
    std::ifstream in(path, std::ios::binary);
    if (!in) { ok = false; return ""; }
    std::stringstream ss; ss << in.rdbuf();
    ok = true;
    return ss.str();
}

// If this executable carries an app bundle, load it and return true.
static bool loadEmbeddedApp(const std::string& exePath) {
    bool ok = false;
    std::string bytes = readWholeFile(exePath, ok);
    if (!ok || bytes.size() < 32) return false;
    const std::string marker = "\nVELA-APP-END ";
    size_t at = bytes.rfind(marker);
    if (at == std::string::npos) return false;
    long long payloadLen = std::atoll(bytes.c_str() + at + marker.size());
    if (payloadLen <= 0 || (size_t)payloadLen > at) return false;
    std::string payload = bytes.substr(at - (size_t)payloadLen, (size_t)payloadLen);
    if (payload.rfind("VELAAPP1\n", 0) != 0) return false;
    size_t pos = 9;
    while (pos < payload.size()) {
        size_t nl = payload.find('\n', pos);
        if (nl == std::string::npos) break;
        std::string header = payload.substr(pos, nl - pos);
        pos = nl + 1;
        if (header.rfind("main ", 0) == 0) {
            g_embeddedMain = header.substr(5);
        } else if (header.rfind("file ", 0) == 0) {
            size_t sp = header.rfind(' ');
            if (sp == std::string::npos) return false;
            std::string key = header.substr(5, sp - 5);
            long long len = std::atoll(header.c_str() + sp + 1);
            if (len < 0 || pos + (size_t)len > payload.size()) return false;
            g_embeddedFiles[key] = payload.substr(pos, (size_t)len);
            pos += (size_t)len;
            if (pos < payload.size() && payload[pos] == '\n') pos++;
        } else {
            return false;
        }
    }
    return !g_embeddedMain.empty() &&
           g_embeddedFiles.count(g_embeddedMain) > 0;
}

static std::vector<std::string> importPathsIn(const std::string& src) {
    std::vector<std::string> out;
    try {
        Lexer lex(stripShebangLine(src));
        auto toks = lex.scan();
        for (size_t i = 0; i < toks.size(); i++) {
            if (toks[i].type != Tok::Import) continue;
            // TOOL-02: scan to the terminating ';' — a selective
            // import can name any number of members before the path.
            for (size_t j = i + 1; j < toks.size(); j++) {
                if (toks[j].type == Tok::String) { out.push_back(toks[j].str); break; }
                if (toks[j].type == Tok::Semi) break;
            }
        }
    } catch (const ParseError&) {
        // The build step reports the parse error itself.
    }
    return out;
}

static int buildApp(int argc, char** argv) {
    // vela build <app.vel> [--name Name] [--icon icon.png] [-o path]
    std::string appPath, name, icon, outPath;
    for (int i = 2; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--name" && i + 1 < argc) name = argv[++i];
        else if (a == "--icon" && i + 1 < argc) icon = argv[++i];
        else if (a == "-o" && i + 1 < argc) outPath = argv[++i];
        else if (appPath.empty()) appPath = a;
        else {
            std::cerr << "error: unexpected argument '" << a << "'\n";
            return 1;
        }
    }
    if (appPath.empty()) {
        std::cerr << "error: vela build needs a program: "
                     "vela build app.vel --name MyApp [--icon icon.png]\n";
        return 1;
    }
    {
        struct stat ast;
        if (::stat(appPath.c_str(), &ast) == 0 && S_ISDIR(ast.st_mode)) {
            std::cerr << "error: " << appPath << " is a folder, not a program file\n";
            return 1;
        }
    }
    bool ok = false;
    std::string mainSrc = readWholeFile(appPath, ok);
    if (!ok) {
        std::cerr << "error: cannot open " << appPath << "\n";
        return 1;
    }
    if (!name.empty()) {
        // --name names the app (and the default output file); it is
        // not a path. Use -o for a path. Control characters would
        // also break/inject lines into the .desktop file.
        bool badName = name == "." || name == "..";
        for (unsigned char c : name)
            if (c == '/' || c == '\\' || c < 0x20 || c == 0x7f) badName = true;
        if (badName) {
            std::cerr << "error: --name '" << name
                      << "' must be a plain app name (no slashes or "
                         "control characters) — use -o <path> for a path\n";
            return 1;
        }
    }
    if (!icon.empty()) {
        // Validate the icon up front: a missing icon must not leave
        // a half-finished build behind after printing "built".
        bool iconOk = false;
        readWholeFile(icon, iconOk);
        struct stat ist;
        if (!iconOk || (::stat(icon.c_str(), &ist) == 0 && S_ISDIR(ist.st_mode))) {
            std::cerr << "error: cannot open icon " << icon << "\n";
            return 1;
        }
    }
    if (name.empty()) {
        std::string base = appPath;
        size_t slash = base.find_last_of("/\\");
        if (slash != std::string::npos) base = base.substr(slash + 1);
        size_t dot = base.rfind('.');
        if (dot != std::string::npos) base = base.substr(0, dot);
        name = base;
    }
    if (outPath.empty()) outPath = name;
    // Never overwrite the source (or any bundled import, or the vela
    // executable itself): an extensionless script's default output name
    // IS the script, and -o can point anywhere. Compare file identity,
    // not spellings, so links and ./ spellings are caught too.
    auto sameFile = [](const std::string& a, const std::string& b) {
        struct stat sa, sb;
        if (::stat(a.c_str(), &sa) == 0 && ::stat(b.c_str(), &sb) == 0)
            return sa.st_dev == sb.st_dev && sa.st_ino == sb.st_ino;
        return canonicalPath(a) == canonicalPath(b);
    };
    if (sameFile(appPath, outPath)) {
        std::cerr << "error: output '" << outPath
                  << "' would overwrite the source '" << appPath
                  << "' — pass -o <other name>\n";
        return 1;
    }
#if defined(_WIN32)
    if (outPath.size() < 4 || outPath.substr(outPath.size() - 4) != ".exe")
        outPath += ".exe";
#endif

    // Collect the program and everything it imports, transitively.
    // Each file gets a bundle key; import lines are rewritten to it.
    std::map<std::string, std::string> bundle;       // key -> source
    std::map<std::string, std::string> keyForFile;   // canonical -> key
    std::vector<std::pair<std::string, std::string>> queue; // file, dir
    auto dirOf = [](const std::string& p) {
        size_t slash = p.find_last_of('/');
        return slash == std::string::npos ? std::string(".")
                                          : p.substr(0, slash);
    };
    std::string mainFull = canonicalPath(appPath);
    keyForFile[mainFull] = "bundle/main.vel";
    queue.push_back({mainFull, dirOf(mainFull)});
    size_t nextKey = 0;
    while (!queue.empty()) {
        auto [file, dir] = queue.back();
        queue.pop_back();
        std::string key = keyForFile[file];
        if (bundle.count(key)) continue;
        bool readOk = false;
        std::string src = readWholeFile(file, readOk);
        if (!readOk) {
            std::cerr << "error: cannot read " << file << "\n";
            return 1;
        }
        // Parse-check every bundled file before shipping it.
        try {
            // TOOL-03: shebang scripts build like they run.
            Lexer lex(stripShebangLine(src));
            Parser parser(lex.scan()); parser.parseProgram();
        } catch (const ParseError& e) {
            std::cerr << "error: " << file << " line " << e.line << ": "
                      << e.what() << "\n";
            return 1;
        }
        for (const std::string& imp : importPathsIn(src)) {
            std::vector<std::string> candidates;
            if (!imp.empty() && imp[0] == '/') candidates.push_back(imp);
            else {
                candidates.push_back(dir + "/" + imp);
                if (imp.rfind("std/", 0) != 0) candidates.push_back(imp);
                // Short std import: import "money" as Money;
                if (imp.find('/') == std::string::npos &&
                    imp.find('.') == std::string::npos) {
                    candidates.push_back(dir + "/std/" + imp + ".vel");
                    candidates.push_back("std/" + imp + ".vel");
                    if (!g_exeDir.empty())
                        candidates.push_back(g_exeDir + "/std/" + imp + ".vel");
                }
                if (const char* vp = std::getenv("VELA_PATH")) {
                    std::string rest = vp;
                    while (!rest.empty()) {
                        size_t colon = rest.find(':');
                        std::string d = rest.substr(0, colon);
                        if (!d.empty()) candidates.push_back(d + "/" + imp);
                        if (colon == std::string::npos) break;
                        rest = rest.substr(colon + 1);
                    }
                }
                if (!g_exeDir.empty()) candidates.push_back(g_exeDir + "/" + imp);
                if (imp.rfind("std/", 0) == 0) candidates.push_back(imp);
                candidates.push_back("packages/" + imp);
            }
            std::string found;
            for (auto& c : candidates)
                if (isRegularFile(c)) { found = canonicalPath(c); break; }
            if (found.empty()) {
                std::cerr << "error: " << file << " imports '" << imp
                          << "' but that file was not found\n";
                return 1;
            }
            if (!keyForFile.count(found)) {
                keyForFile[found] =
                    "bundle/mod" + std::to_string(nextKey++) + ".vel";
                queue.push_back({found, dirOf(found)});
            }
            // Rewrite this import line to the bundle key.
            std::string quoted = "\"" + imp + "\"";
            std::string replacement = "\"" + keyForFile[found] + "\"";
            size_t pos = 0;
            while ((pos = src.find(quoted, pos)) != std::string::npos) {
                size_t lineStart = src.rfind('\n', pos);
                std::string line = src.substr(
                    lineStart == std::string::npos ? 0 : lineStart + 1,
                    pos - (lineStart == std::string::npos ? 0 : lineStart + 1));
                if (line.find("import") != std::string::npos) {
                    src.replace(pos, quoted.size(), replacement);
                    pos += replacement.size();
                } else {
                    pos += quoted.size();
                }
            }
        }
        bundle[key] = src;
    }

    for (auto& kv : keyForFile)
        if (sameFile(kv.first, outPath)) {
            std::cerr << "error: output '" << outPath
                      << "' would overwrite bundled file '" << kv.first
                      << "' — pass -o <other name>\n";
            return 1;
        }
    if (!icon.empty() && sameFile(icon, outPath)) {
        std::cerr << "error: output '" << outPath
                  << "' would overwrite the icon '" << icon
                  << "' — pass -o <other name>\n";
        return 1;
    }

    std::string payload = "VELAAPP1\nmain bundle/main.vel\n";
    for (auto& kv : bundle) {
        payload += "file " + kv.first + " " +
                   std::to_string(kv.second.size()) + "\n";
        payload += kv.second;
        payload += "\n";
    }

    // Copy this executable (minus any bundle it already carries).
    std::string selfPath = argv[0] ? argv[0] : "vela";
#if defined(__linux__)
    { char buf[4096]; ssize_t n = ::readlink("/proc/self/exe", buf, sizeof(buf) - 1);
      if (n > 0) { buf[n] = '\0'; selfPath = buf; } }
#endif
    bool selfOk = false;
    std::string selfBytes = readWholeFile(selfPath, selfOk);
    if (!selfOk) {
        std::cerr << "error: cannot read the vela executable at " << selfPath << "\n";
        return 1;
    }
    {
        const std::string marker = "\nVELA-APP-END ";
        size_t at = selfBytes.rfind(marker);
        if (at != std::string::npos) {
            long long len = std::atoll(selfBytes.c_str() + at + marker.size());
            if (len > 0 && (size_t)len <= at &&
                selfBytes.compare(at - (size_t)len, 9, "VELAAPP1\n") == 0)
                selfBytes = selfBytes.substr(0, at - (size_t)len);
        }
    }
    if (sameFile(selfPath, outPath)) {
        std::cerr << "error: output '" << outPath
                  << "' would overwrite the vela executable itself"
                     " — pass -o <other name>\n";
        return 1;
    }
    {
        // Write beside the target, then rename over it: an interrupted
        // or failed build never leaves a truncated app (or source).
        std::string tmpPath = outPath + ".vela-build-tmp";
        {
            std::ofstream out(tmpPath, std::ios::binary);
            if (!out) {
                std::cerr << "error: cannot write " << outPath << "\n";
                return 1;
            }
            out << selfBytes << payload
                << "\nVELA-APP-END " << payload.size() << "\n";
            out.flush();
            if (!out) {
                std::cerr << "error: writing " << outPath << " failed\n";
                std::remove(tmpPath.c_str());
                return 1;
            }
        }
#if !defined(_WIN32)
        ::chmod(tmpPath.c_str(), 0755);
#endif
        if (std::rename(tmpPath.c_str(), outPath.c_str()) != 0) {
            std::cerr << "error: cannot move the built app to " << outPath
                      << ": " << std::strerror(errno) << "\n";
            std::remove(tmpPath.c_str());
            return 1;
        }
    }
    std::cout << "built " << outPath << " (" << bundle.size()
              << " Vela files inside, runs without a Vela install)\n";

    if (!icon.empty()) {
        bool iconOk = false;
        std::string iconBytes = readWholeFile(icon, iconOk);
        if (!iconOk) {
            std::cerr << "error: cannot open icon " << icon << "\n";
            return 1;
        }
#if defined(__linux__)
        std::string iconOut = outPath + ".png";
        { std::ofstream o(iconOut, std::ios::binary); o << iconBytes; }
        std::string absOut = canonicalPath(outPath);
        std::string absIcon = canonicalPath(iconOut);
        std::string desktopPath = outPath + ".desktop";
        std::ofstream desk(desktopPath);
        desk << "[Desktop Entry]\nType=Application\nName=" << name
             << "\nExec=" << absOut << "\nIcon=" << absIcon
             << "\nTerminal=false\nCategories=Utility;\n";
        ::chmod(desktopPath.c_str(), 0755);
        std::cout << "icon: " << iconOut << " + " << desktopPath
                  << " (double-click the .desktop file; move both "
                     "together if you move the app)\n";
#elif defined(_WIN32)
        std::cout << "icon note: Windows .exe icons are set with a "
                     "resource editor (e.g. Resource Hacker) or at "
                     "compile time with windres; the app itself is "
                     "ready. See docs.\n";
#else
        std::cout << "icon note: on macOS, wrap the app in a .app "
                     "folder with Contents/Resources and an "
                     "Info.plist naming the icon. See docs.\n";
#endif
    }
#if !defined(_WIN32)
    if (outPath.size() >= 4 && outPath.substr(outPath.size() - 4) == ".exe")
        std::cout << "note: this is a " 
#if defined(__APPLE__)
                  << "macOS"
#else
                  << "Linux"
#endif
                  << " program with an .exe name — it will not run on "
                     "Windows. Build on Windows (or cross-compile "
                     "vela.cpp with mingw-w64) for a real Windows .exe; "
                     "then `vela build` there makes Windows apps.\n";
#endif
    return 0;
}

// ---------------------------------------------------------------------------
// Language server: `vela lsp` speaks LSP over stdio for editors.
// Diagnostics (parse errors with the same plain hints), completion
// (keywords, builtins, names in the file, std module members after
// "Alias."), document symbols, formatting, hover. Full-document sync.
// ---------------------------------------------------------------------------
struct LspJson {
    enum Kind { Null, Bool, Num, Str, Arr, Obj } kind = Null;
    bool b = false;
    double n = 0;
    std::string s;
    std::vector<LspJson> arr;
    std::vector<std::pair<std::string, LspJson>> obj;
    static LspJson str(const std::string& v) { LspJson j; j.kind = Str; j.s = v; return j; }
    static LspJson num(double v) { LspJson j; j.kind = Num; j.n = v; return j; }
    static LspJson boolean(bool v) { LspJson j; j.kind = Bool; j.b = v; return j; }
    static LspJson array() { LspJson j; j.kind = Arr; return j; }
    static LspJson object() { LspJson j; j.kind = Obj; return j; }
    const LspJson* get(const std::string& key) const {
        if (kind != Obj) return nullptr;
        for (auto& kv : obj) if (kv.first == key) return &kv.second;
        return nullptr;
    }
    std::string getStr(const std::string& key, const std::string& fallback = "") const {
        const LspJson* v = get(key);
        return v && v->kind == Str ? v->s : fallback;
    }
    void set(const std::string& key, LspJson value) {
        obj.push_back({key, std::move(value)});
    }
};

static void lspWriteJson(std::string& out, const LspJson& j) {
    switch (j.kind) {
        case LspJson::Null: out += "null"; break;
        case LspJson::Bool: out += j.b ? "true" : "false"; break;
        case LspJson::Num: {
            if (j.n == std::floor(j.n) && std::abs(j.n) < 1e15)
                out += std::to_string((long long)j.n);
            else out += numToString(j.n);
            break;
        }
        case LspJson::Str: {
            out += '"';
            for (unsigned char c : j.s) {
                switch (c) {
                    case '"': out += "\\\""; break;
                    case '\\': out += "\\\\"; break;
                    case '\n': out += "\\n"; break;
                    case '\r': out += "\\r"; break;
                    case '\t': out += "\\t"; break;
                    default:
                        if (c < 0x20) {
                            char buf[8];
                            std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                            out += buf;
                        } else out += (char)c;
                }
            }
            out += '"';
            break;
        }
        case LspJson::Arr: {
            out += '[';
            for (size_t i = 0; i < j.arr.size(); i++) {
                if (i) out += ',';
                lspWriteJson(out, j.arr[i]);
            }
            out += ']';
            break;
        }
        case LspJson::Obj: {
            out += '{';
            for (size_t i = 0; i < j.obj.size(); i++) {
                if (i) out += ',';
                lspWriteJson(out, LspJson::str(j.obj[i].first));
                out += ':';
                lspWriteJson(out, j.obj[i].second);
            }
            out += '}';
            break;
        }
    }
}

struct LspParser {
    const std::string& s;
    size_t pos = 0;
    int depth = 0;
    bool error = false;
    explicit LspParser(const std::string& text) : s(text) {}
    void ws() { while (pos < s.size() && std::isspace((unsigned char)s[pos])) pos++; }
    bool eat(char c) {
        ws();
        if (pos < s.size() && s[pos] == c) { pos++; return true; }
        return false;
    }
    std::string parseString() {
        std::string out;
        if (!eat('"')) return out;
        while (pos < s.size() && s[pos] != '"') {
            char c = s[pos++];
            if (c == '\\' && pos < s.size()) {
                char e = s[pos++];
                switch (e) {
                    case 'n': out += '\n'; break;
                    case 't': out += '\t'; break;
                    case 'r': out += '\r'; break;
                    case 'b': out += '\b'; break;
                    case 'f': out += '\f'; break;
                    case 'u': {
                        unsigned code = 0;
                        for (int i = 0; i < 4 && pos < s.size(); i++) {
                            char h = s[pos++];
                            code *= 16;
                            if (h >= '0' && h <= '9') code += h - '0';
                            else if (h >= 'a' && h <= 'f') code += h - 'a' + 10;
                            else if (h >= 'A' && h <= 'F') code += h - 'A' + 10;
                        }
                        if (code >= 0xD800 && code <= 0xDBFF &&
                            pos + 6 <= s.size() && s[pos] == '\\' && s[pos + 1] == 'u') {
                            pos += 2;
                            unsigned low = 0;
                            for (int i = 0; i < 4 && pos < s.size(); i++) {
                                char h = s[pos++];
                                low *= 16;
                                if (h >= '0' && h <= '9') low += h - '0';
                                else if (h >= 'a' && h <= 'f') low += h - 'a' + 10;
                                else if (h >= 'A' && h <= 'F') low += h - 'A' + 10;
                            }
                            code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
                        }
                        if (code < 0x80) out += (char)code;
                        else if (code < 0x800) {
                            out += (char)(0xC0 | (code >> 6));
                            out += (char)(0x80 | (code & 0x3F));
                        } else if (code < 0x10000) {
                            out += (char)(0xE0 | (code >> 12));
                            out += (char)(0x80 | ((code >> 6) & 0x3F));
                            out += (char)(0x80 | (code & 0x3F));
                        } else {
                            out += (char)(0xF0 | (code >> 18));
                            out += (char)(0x80 | ((code >> 12) & 0x3F));
                            out += (char)(0x80 | ((code >> 6) & 0x3F));
                            out += (char)(0x80 | (code & 0x3F));
                        }
                        break;
                    }
                    default: out += e; break;
                }
            } else out += c;
        }
        if (pos < s.size()) pos++; // closing quote
        return out;
    }
    LspJson parse() {
        ws();
        if (pos >= s.size()) { error = true; return LspJson(); }
        if (++depth > 200) { error = true; depth--; return LspJson(); }
        struct DepthDec { int& d; ~DepthDec() { d--; } } dec{depth};
        char c = s[pos];
        if (c == '{') {
            pos++;
            LspJson j = LspJson::object();
            if (eat('}')) return j;
            while (true) {
                size_t before = pos;
                std::string key = parseString();
                if (!eat(':')) { error = true; break; }
                j.set(key, parse());
                if (eat('}')) break;
                if (!eat(',')) { error = true; break; }
                if (pos == before) { error = true; break; }
            }
            return j;
        }
        if (c == '[') {
            pos++;
            LspJson j = LspJson::array();
            if (eat(']')) return j;
            while (true) {
                size_t before = pos;
                j.arr.push_back(parse());
                if (eat(']')) break;
                if (!eat(',')) { error = true; break; }
                if (pos == before) { error = true; break; }
            }
            return j;
        }
        if (c == '"') return LspJson::str(parseString());
        if (s.compare(pos, 4, "true") == 0) { pos += 4; return LspJson::boolean(true); }
        if (s.compare(pos, 5, "false") == 0) { pos += 5; return LspJson::boolean(false); }
        if (s.compare(pos, 4, "null") == 0) { pos += 4; return LspJson(); }
        const char* begin = s.c_str() + pos;
        char* end = nullptr;
        double v = std::strtod(begin, &end);
        if (!end || end == begin) { error = true; return LspJson(); }
        pos += (size_t)(end - begin);
        return LspJson::num(v);
    }
};

static void lspSend(const LspJson& j) {
    std::string body;
    lspWriteJson(body, j);
    std::cout << "Content-Length: " << body.size() << "\r\n\r\n" << body;
    std::cout.flush();
}

static std::vector<std::string> lspLines(const std::string& text) {
    std::vector<std::string> lines;
    std::string cur;
    for (char c : text) {
        if (c == '\n') { lines.push_back(cur); cur.clear(); }
        else if (c != '\r') cur += c;
    }
    lines.push_back(cur);
    return lines;
}

// Top-level names a file declares: name(args) ==>, name :=, name <-,
// record/enum/trait Name. Line-based on purpose: works mid-typing.
static std::vector<std::pair<std::string, int>> lspDeclaredNames(
        const std::string& text) {
    std::vector<std::pair<std::string, int>> out;
    auto lines = lspLines(text);
    for (size_t i = 0; i < lines.size(); i++) {
        const std::string& line = lines[i];
        if (line.empty() || line[0] == ' ' || line[0] == '\t') continue;
        size_t p = 0;
        auto word = [&]() {
            size_t start = p;
            while (p < line.size() &&
                   (std::isalnum((unsigned char)line[p]) || line[p] == '_')) p++;
            return line.substr(start, p - start);
        };
        std::string first = word();
        if (first.empty()) continue;
        if (first == "record" || first == "enum" || first == "trait") {
            while (p < line.size() && line[p] == ' ') p++;
            std::string name = word();
            if (!name.empty()) out.push_back({name, (int)i});
            continue;
        }
        std::string rest = p < line.size() ? line.substr(p) : "";
        size_t q = rest.find_first_not_of(" \t");
        std::string tail = q == std::string::npos ? "" : rest.substr(q);
        if (tail.rfind("(", 0) == 0 || tail.rfind(":=", 0) == 0 ||
            tail.rfind("<-", 0) == 0)
            out.push_back({first, (int)i});
    }
    return out;
}

static int runLsp() {
    std::map<std::string, std::string> docs; // uri -> text
    bool shutdown = false;

    auto publishDiagnostics = [&](const std::string& uri) {
        LspJson note = LspJson::object();
        note.set("jsonrpc", LspJson::str("2.0"));
        note.set("method", LspJson::str("textDocument/publishDiagnostics"));
        LspJson params = LspJson::object();
        params.set("uri", LspJson::str(uri));
        LspJson diags = LspJson::array();
        auto it = docs.find(uri);
        if (it != docs.end()) {
            try {
                Lexer lex(it->second);
                Parser parser(lex.scan());
                parser.parseProgram();
            } catch (const ParseError& e) {
                auto lines = lspLines(it->second);
                int lineNo = std::max(0, e.line - 1);
                int lineLen = lineNo < (int)lines.size()
                                  ? (int)lines[lineNo].size() : 0;
                LspJson range = LspJson::object();
                LspJson start = LspJson::object();
                start.set("line", LspJson::num(lineNo));
                start.set("character", LspJson::num(0));
                LspJson end = LspJson::object();
                end.set("line", LspJson::num(lineNo));
                end.set("character", LspJson::num(lineLen));
                range.set("start", start);
                range.set("end", end);
                std::string message = e.what();
                std::string hint = hintFor(message);
                if (!hint.empty()) message += "\nHow to fix: " + hint;
                LspJson diag = LspJson::object();
                diag.set("range", range);
                diag.set("severity", LspJson::num(1));
                diag.set("source", LspJson::str("vela"));
                diag.set("message", LspJson::str(message));
                diags.arr.push_back(diag);
            }
        }
        params.set("diagnostics", diags);
        note.set("params", params);
        lspSend(note);
    };

    std::string headerLine;
    while (true) {
        long long contentLength = -1;
        while (std::getline(std::cin, headerLine)) {
            if (!headerLine.empty() && headerLine.back() == '\r')
                headerLine.pop_back();
            if (headerLine.empty()) break;
            if (headerLine.rfind("Content-Length:", 0) == 0)
                contentLength = std::atoll(headerLine.c_str() + 15);
        }
        if (std::cin.eof() || contentLength < 0) return shutdown ? 0 : 1;
        if (contentLength > 16 * 1024 * 1024) return 1; // refuse absurd frames
        std::string body((size_t)contentLength, '\0');
        std::cin.read(&body[0], contentLength);
        if (std::cin.gcount() < contentLength) return 1;
        LspParser parser(body);
        LspJson msg = parser.parse();
        parser.ws();
        if (parser.error || parser.pos < body.size()) {
            LspJson r = LspJson::object();
            r.set("jsonrpc", LspJson::str("2.0"));
            r.set("id", LspJson());
            LspJson err = LspJson::object();
            err.set("code", LspJson::num(-32700));
            err.set("message", LspJson::str("parse error"));
            r.set("error", err);
            lspSend(r);
            continue;
        }
        std::string method = msg.getStr("method");
        const LspJson* id = msg.get("id");
        const LspJson* params = msg.get("params");

        auto reply = [&](LspJson result) {
            if (!id) return;
            LspJson r = LspJson::object();
            r.set("jsonrpc", LspJson::str("2.0"));
            r.set("id", *id);
            r.set("result", std::move(result));
            lspSend(r);
        };
        auto replyError = [&](int code, const std::string& message) {
            if (!id) return;
            LspJson r = LspJson::object();
            r.set("jsonrpc", LspJson::str("2.0"));
            r.set("id", *id);
            LspJson err = LspJson::object();
            err.set("code", LspJson::num(code));
            err.set("message", LspJson::str(message));
            r.set("error", err);
            lspSend(r);
        };

        if (method == "initialize") {
            LspJson caps = LspJson::object();
            caps.set("textDocumentSync", LspJson::num(1)); // full
            LspJson completion = LspJson::object();
            LspJson triggers = LspJson::array();
            triggers.arr.push_back(LspJson::str("."));
            completion.set("triggerCharacters", triggers);
            caps.set("completionProvider", completion);
            caps.set("documentSymbolProvider", LspJson::boolean(true));
            caps.set("documentFormattingProvider", LspJson::boolean(true));
            caps.set("hoverProvider", LspJson::boolean(true));
            LspJson serverInfo = LspJson::object();
            serverInfo.set("name", LspJson::str("vela lsp"));
            serverInfo.set("version", LspJson::str("1.4.0"));
            LspJson result = LspJson::object();
            result.set("capabilities", caps);
            result.set("serverInfo", serverInfo);
            reply(result);
        } else if (method == "initialized" || method == "$/cancelRequest") {
            // no reply
        } else if (method == "shutdown") {
            shutdown = true;
            reply(LspJson());
        } else if (method == "exit") {
            return shutdown ? 0 : 1;
        } else if (method == "textDocument/didOpen" ||
                   method == "textDocument/didChange" ||
                   method == "textDocument/didSave") {
            if (params) {
                const LspJson* doc = params->get("textDocument");
                std::string uri = doc ? doc->getStr("uri") : "";
                std::string text = doc ? doc->getStr("text") : "";
                if (method == "textDocument/didChange") {
                    const LspJson* changes = params->get("contentChanges");
                    if (changes && !changes->arr.empty())
                        text = changes->arr.back().getStr("text");
                }
                if (!uri.empty() && !(method == "textDocument/didSave" &&
                                      text.empty())) {
                    docs[uri] = text;
                    publishDiagnostics(uri);
                } else if (!uri.empty()) {
                    publishDiagnostics(uri);
                }
            }
        } else if (method == "textDocument/didClose") {
            if (params) {
                const LspJson* doc = params->get("textDocument");
                std::string uri = doc ? doc->getStr("uri") : "";
                docs.erase(uri);
                publishDiagnostics(uri);
            }
        } else if (method == "textDocument/completion") {
            LspJson items = LspJson::array();
            std::string uri, prefixLine;
            int lineNo = 0, character = 0;
            if (params) {
                const LspJson* doc = params->get("textDocument");
                uri = doc ? doc->getStr("uri") : "";
                const LspJson* pos = params->get("position");
                if (pos) {
                    const LspJson* l = pos->get("line");
                    const LspJson* c = pos->get("character");
                    if (l) lineNo = (int)l->n;
                    if (c) character = (int)c->n;
                }
            }
            std::string text = docs.count(uri) ? docs[uri] : "";
            auto lines = lspLines(text);
            if (lineNo >= 0 && lineNo < (int)lines.size())
                prefixLine = lines[lineNo].substr(
                    0, std::max(0, std::min(character, (int)lines[lineNo].size())));
            auto addItem = [&](const std::string& label, int kind,
                               const std::string& detail) {
                LspJson item = LspJson::object();
                item.set("label", LspJson::str(label));
                item.set("kind", LspJson::num(kind));
                if (!detail.empty()) item.set("detail", LspJson::str(detail));
                items.arr.push_back(item);
            };
            // "Alias." completes that module's exported names.
            std::string alias;
            {
                size_t dot = prefixLine.rfind('.');
                if (dot != std::string::npos && dot > 0) {
                    size_t start = dot;
                    while (start > 0 &&
                           (std::isalnum((unsigned char)prefixLine[start - 1]) ||
                            prefixLine[start - 1] == '_')) start--;
                    alias = prefixLine.substr(start, dot - start);
                }
            }
            bool aliasDone = false;
            if (!alias.empty()) {
                // Find: import "path" as Alias;
                for (auto& line : lines) {
                    size_t asAt = line.find(" as " + alias);
                    size_t q1 = line.find('"');
                    size_t q2 = q1 == std::string::npos
                                    ? q1 : line.find('"', q1 + 1);
                    if (asAt == std::string::npos || q2 == std::string::npos)
                        continue;
                    std::string path = line.substr(q1 + 1, q2 - q1 - 1);
                    std::vector<std::string> candidates = {
                        path, g_exeDir + "/" + path};
                    // uri folder + path
                    std::string uriPath = uri;
                    if (uriPath.rfind("file://", 0) == 0)
                        uriPath = uriPath.substr(7);
                    size_t slash = uriPath.rfind('/');
                    if (slash != std::string::npos)
                        candidates.push_back(uriPath.substr(0, slash) + "/" + path);
                    for (auto& cand : candidates) {
                        bool ok = false;
                        std::string modText = readWholeFile(cand, ok);
                        if (!ok) continue;
                        for (auto& decl : lspDeclaredNames(modText))
                            if (decl.first.empty() || decl.first[0] != '_')
                                addItem(decl.first, 3, path);
                        aliasDone = true;
                        break;
                    }
                    break;
                }
            }
            if (!aliasDone) {
                static const char* keywords[] = {
                    "when", "else", "loop", "repeat", "from", "to",
                    "through", "in", "bail", "skip", "assert", "is",
                    "throw", "try", "catch", "record", "new", "match",
                    "import", "as", "enum", "defer", "by", "until",
                    "needs", "promises", "always", "check", "answer",
                    "flow", "give", "must",
                    "unless", "trait", "impl", "for", "draw", "true",
                    "false", "nil", "and", "or", "not", nullptr};
                for (int i = 0; keywords[i]; i++)
                    addItem(keywords[i], 14, "keyword");
                Interpreter interp;
                for (auto& entry : interp.builtins->vars.entries)
                    addItem(entry.first, 3, "builtin");
                for (auto& decl : lspDeclaredNames(text))
                    addItem(decl.first, 6, "this file");
            }
            reply(items);
        } else if (method == "textDocument/documentSymbol") {
            LspJson symbols = LspJson::array();
            std::string uri;
            if (params) {
                const LspJson* doc = params->get("textDocument");
                uri = doc ? doc->getStr("uri") : "";
            }
            std::string text = docs.count(uri) ? docs[uri] : "";
            auto lines = lspLines(text);
            for (auto& decl : lspDeclaredNames(text)) {
                LspJson range = LspJson::object();
                LspJson start = LspJson::object();
                start.set("line", LspJson::num(decl.second));
                start.set("character", LspJson::num(0));
                LspJson end = LspJson::object();
                end.set("line", LspJson::num(decl.second));
                end.set("character", LspJson::num(
                    decl.second < (int)lines.size()
                        ? (int)lines[decl.second].size() : 0));
                range.set("start", start);
                range.set("end", end);
                LspJson sym = LspJson::object();
                sym.set("name", LspJson::str(decl.first));
                sym.set("kind", LspJson::num(12));
                sym.set("range", range);
                sym.set("selectionRange", range);
                symbols.arr.push_back(sym);
            }
            reply(symbols);
        } else if (method == "textDocument/formatting") {
            std::string uri;
            if (params) {
                const LspJson* doc = params->get("textDocument");
                uri = doc ? doc->getStr("uri") : "";
            }
            std::string text = docs.count(uri) ? docs[uri] : "";
            std::string formatted = formatSource(text);
            LspJson edits = LspJson::array();
            if (formatted != text) {
                auto lines = lspLines(text);
                LspJson range = LspJson::object();
                LspJson start = LspJson::object();
                start.set("line", LspJson::num(0));
                start.set("character", LspJson::num(0));
                LspJson end = LspJson::object();
                end.set("line", LspJson::num((int)lines.size()));
                end.set("character", LspJson::num(0));
                range.set("start", start);
                range.set("end", end);
                LspJson edit = LspJson::object();
                edit.set("range", range);
                edit.set("newText", LspJson::str(formatted));
                edits.arr.push_back(edit);
            }
            reply(edits);
        } else if (method == "textDocument/hover") {
            std::string uri;
            int lineNo = 0, character = 0;
            if (params) {
                const LspJson* doc = params->get("textDocument");
                uri = doc ? doc->getStr("uri") : "";
                const LspJson* pos = params->get("position");
                if (pos) {
                    const LspJson* l = pos->get("line");
                    const LspJson* c = pos->get("character");
                    if (l) lineNo = (int)l->n;
                    if (c) character = (int)c->n;
                }
            }
            std::string text = docs.count(uri) ? docs[uri] : "";
            auto lines = lspLines(text);
            std::string word;
            if (lineNo >= 0 && lineNo < (int)lines.size()) {
                const std::string& line = lines[lineNo];
                int start = std::max(0, std::min(character, (int)line.size()));
                while (start > 0 &&
                       (std::isalnum((unsigned char)line[start - 1]) ||
                        line[start - 1] == '_')) start--;
                int end = start;
                while (end < (int)line.size() &&
                       (std::isalnum((unsigned char)line[end]) ||
                        line[end] == '_')) end++;
                word = line.substr(start, end - start);
            }
            if (word.empty()) {
                reply(LspJson());
            } else {
                std::string detail = "Vela name";
                Interpreter interp;
                bool isBuiltin = false;
                for (auto& entry : interp.builtins->vars.entries)
                    if (entry.first == word) isBuiltin = true;
                if (isBuiltin) detail = "Vela builtin function";
                for (auto& decl : lspDeclaredNames(text))
                    if (decl.first == word)
                        detail = "declared in this file, line " +
                                 std::to_string(decl.second + 1);
                LspJson contents = LspJson::object();
                contents.set("kind", LspJson::str("markdown"));
                contents.set("value", LspJson::str(
                    "**" + word + "** — " + detail));
                LspJson result = LspJson::object();
                result.set("contents", contents);
                reply(result);
            }
        } else if (id) {
            replyError(-32601, "method not supported by vela lsp: " + method);
        }
    }
}

int main(int argc, char** argv) {
#if !defined(_WIN32)
    // A client that resets a connection (or a child that closes its
    // stdin) must never kill the interpreter with SIGPIPE; writes to
    // dead sockets/pipes fail with EPIPE and are handled as errors.
    std::signal(SIGPIPE, SIG_IGN);
#endif
    {
        // Folder containing this executable, for the import fallback above.
        std::string exe;
#if defined(__linux__)
        char buf[4096];
        ssize_t n = ::readlink("/proc/self/exe", buf, sizeof(buf) - 1);
        if (n > 0) { buf[n] = '\0'; exe = buf; }
#elif defined(__APPLE__)
        char buf[4096];
        uint32_t size = sizeof(buf);
        if (_NSGetExecutablePath(buf, &size) == 0) exe = buf;
#endif
        if (exe.empty() && argc > 0 && argv[0]) exe = argv[0];
        size_t slash = exe.find_last_of('/');
        if (slash != std::string::npos)
            g_exeDir = slash == 0 ? "/" : exe.substr(0, slash);
    }
    // A standalone app (vela build) runs its bundled program; any
    // arguments belong to the program.
    {
        std::string selfPath = argv[0] ? argv[0] : "";
#if defined(__linux__)
        char buf[4096];
        ssize_t n = ::readlink("/proc/self/exe", buf, sizeof(buf) - 1);
        if (n > 0) { buf[n] = '\0'; selfPath = buf; }
#endif
        if (!selfPath.empty() && loadEmbeddedApp(selfPath)) {
            for (int i = 1; i < argc; i++) g_programArgs.push_back(argv[i]);
            return runSource(g_embeddedFiles[g_embeddedMain], false,
                             g_exeDir.empty() ? "." : g_exeDir,
                             g_embeddedMain);
        }
    }
    // Verbs: check / test / -e / - (stdin)
    if (argc >= 2) {
        std::string verb = argv[1];
        auto readFile = [](const std::string& p, std::string& out) -> bool {
            struct stat rst;
            if (::stat(p.c_str(), &rst) == 0 && S_ISDIR(rst.st_mode))
                return false; // a folder is not a program file
            std::ifstream in(p);
            if (!in) return false;
            std::stringstream ss; ss << in.rdbuf(); out = ss.str(); return true;
        };
        if (verb == "debug") {
            std::string file;
            for (int i = 2; i < argc; i++) {
                std::string a = argv[i];
                if (a == "--break" || a.rfind("--break=", 0) == 0) {
                    std::string numText;
                    if (a == "--break") {
                        if (i + 1 >= argc) { std::cerr << "error: --break needs a line number above 0\n"; return 1; }
                        numText = argv[++i];
                    } else numText = a.substr(8);
                    char* endp = nullptr;
                    long n = std::strtol(numText.c_str(), &endp, 10);
                    if (!endp || *endp != '\0' || n <= 0 || n > 100000000) {
                        std::cerr << "error: --break needs a line number above 0\n"; return 1;
                    }
                    g_debugBreaks.insert((int)n);
                }
                else if (file.empty()) file = a;
                else g_programArgs.push_back(a);
            }
            if (file.empty()) { std::cerr << "error: vela debug needs a file: vela debug program.vel --break 5\n"; return 1; }
            std::string src;
            if (!readFile(file, src)) { std::cerr << "error: cannot open " << file << "\n"; return 1; }
            g_debug = true;
            if (g_debugBreaks.empty()) g_debugBreaks.insert(1);
            std::string dir = ".";
            auto slash = file.find_last_of("/\\");
            if (slash != std::string::npos) dir = file.substr(0, slash);
            return runSource(src, false, dir, file);
        }
        if (verb == "build") return buildApp(argc, argv);
        if (verb == "lsp") {
            if (argc > 2) {
                std::cerr << "error: vela lsp takes no arguments (it speaks LSP on stdin/stdout)\n";
                return 1;
            }
            return runLsp();
        }
        if (verb == "fmt") {
            bool checkOnly = false;
            std::vector<std::string> files;
            for (int i = 2; i < argc; i++) {
                std::string a = argv[i];
                if (a == "--check") checkOnly = true;
                else if (a.size() > 1 && a[0] == '-') {
                    std::cerr << "error: unknown option '" << a
                              << "' for vela fmt (only --check)\n"; return 1;
                }
                else files.push_back(a);
            }
            if (files.empty()) { std::cerr << "error: vela fmt needs a file: vela fmt program.vel [--check]\n"; return 1; }
            int bad = 0;
            for (auto& f : files) {
                std::string src;
                if (f == "-") { std::stringstream ss; ss << std::cin.rdbuf(); src = ss.str(); }
                else if (!readFile(f, src)) { std::cerr << "error: cannot open " << f << "\n"; bad++; continue; }
                // Validate syntax first: never format a broken program.
                std::string probe = src;
                if (probe.rfind("#!", 0) == 0) {
                    size_t nl = probe.find('\n');
                    probe = nl == std::string::npos ? std::string() : "\n" + probe.substr(nl + 1);
                }
                try {
                    Lexer lex(probe); Parser parser(lex.scan()); parser.parseProgram();
                } catch (const ParseError& e) {
                    std::cerr << f << ": "; setSource(probe); reportError("parse error", e.line, e.what());
                    bad++; continue;
                }
                std::string formatted = formatSource(src);
                if (f == "-") { std::cout << formatted; continue; }
                if (checkOnly) {
                    if (formatted != src) { std::cout << "needs formatting: " << f << "\n"; bad++; }
                    else std::cout << "ok " << f << "\n";
                } else if (formatted != src) {
                    // Format through a symlink: renaming over the link
                    // would replace it with a plain file and leave the
                    // real target unformatted.
                    std::string target = f;
                    {
                        struct stat lst;
                        if (::lstat(f.c_str(), &lst) == 0 && S_ISLNK(lst.st_mode)) {
                            char resolved[PATH_MAX];
                            if (realpath(f.c_str(), resolved)) target = resolved;
                        }
                    }
                    // TOOL-07: write a temp file beside the target,
                    // check it, then rename over — an interruption
                    // or full disk never truncates the source.
                    std::string tmp = target + ".vela-fmt-tmp-" +
                                      std::to_string((long long)::getpid());
                    bool wrote = false;
                    {
                        std::ofstream out(tmp, std::ios::binary);
                        out << formatted;
                        out.flush();
                        wrote = out.good();
                    }
                    struct stat st;
                    if (wrote && ::stat(target.c_str(), &st) == 0)
                        ::chmod(tmp.c_str(), st.st_mode & 0777);
                    if (!wrote || std::rename(tmp.c_str(), target.c_str()) != 0) {
                        std::remove(tmp.c_str());
                        std::cerr << "error: could not write " << f << "\n";
                        bad++; continue;
                    }
                    std::cout << "formatted " << f << "\n";
                } else {
                    std::cout << "ok " << f << "\n";
                }
            }
            return bad ? 1 : 0;
        }
        if (verb == "pkg") {
            // Packages: fetch code from outside into packages/, like
            // pip/npm do — but there is no central Vela registry yet,
            // so you give the address (a git repo or a .zip/.tar.gz
            // file). vela.lock records exactly what was fetched.
            std::string sub = argc >= 3 ? argv[2] : "";
            {
                int maxArgs = -1;
                if (sub == "list") maxArgs = 3;
                else if (sub == "init" || sub == "search" ||
                         sub == "remove" || sub == "update") maxArgs = 4;
                else if (sub == "add") maxArgs = 5;
                if (maxArgs >= 0 && argc > maxArgs) {
                    std::cerr << "error: unexpected argument '" << argv[maxArgs]
                              << "' for vela pkg " << sub << "\n";
                    return 1;
                }
            }
            auto shellQuote = [](const std::string& s) {
                std::string out = "'";
                for (char c : s) {
                    if (c == '\'') out += "'\\''";
                    else out += c;
                }
                return out + "'";
            };
            auto runCmd = [&](const std::string& cmd) {
                return std::system(cmd.c_str());
            };
            // Package names become paths under packages/, so a name is
            // one path component and nothing else: no slashes, no "..",
            // no leading dot or dash (which tools read as options).
            // Every name is checked — typed, from a registry index,
            // from a dependency list, and from vela.lock (SEC-05).
            auto validPkgName = [](const std::string& n) {
                if (n.empty() || n.size() > 128) return false;
                if (!std::isalnum((unsigned char)n[0])) return false;
                if (n.find("..") != std::string::npos) return false;
                if (n.back() == '.') return false;
                for (unsigned char c : n)
                    if (!std::isalnum(c) && c != '_' && c != '-' && c != '.')
                        return false;
                return true;
            };
            auto badName = [&](const std::string& n) {
                std::cerr << "error: bad package name '" << n
                          << "' — names use letters, digits, - _ . and "
                             "must start with a letter or digit\n";
                return 1;
            };
            // Remote sources must be authenticated transport: https or
            // ssh-style git@. Plain http:// is refused (SEC-11).
            auto insecureSource = [](const std::string& src) {
                return src.rfind("http://", 0) == 0;
            };
            auto lockAppend = [&](const std::string& name,
                                  const std::string& source,
                                  const std::string& revision) {
                std::string lock;
                readFile("vela.lock", lock);
                std::string kept;
                std::istringstream in(lock);
                std::string line;
                while (std::getline(in, line))
                    if (line.rfind(name + " ", 0) != 0) kept += line + "\n";
                kept += name + " " + source + " " + revision + "\n";
                std::ofstream out("vela.lock");
                out << kept;
            };

            // Local registry: an index.txt (VELA_REGISTRY dir, else
            // ~/.vela/registry — never a ./registry in the project,
            // which a cloned repo could plant) with lines:
            //   name version source [dep@constraint,dep2@constraint]
            // source is a local folder or git/https address. This is
            // the design a hosted registry would serve; no central
            // registry exists yet and none is faked.
            struct RegEntry { std::string name, version, source, deps; };
            auto registryEntries = [&]() {
                std::vector<RegEntry> out;
                std::vector<std::string> dirs;
                // Only a registry the user named: a ./registry folder
                // inside a cloned repo must not silently become the
                // package source (SEC-05/11).
                if (const char* e = std::getenv("VELA_REGISTRY")) dirs.push_back(e);
                if (const char* h = std::getenv("HOME"))
                    dirs.push_back(std::string(h) + "/.vela/registry");
                for (auto& d : dirs) {
                    std::string text;
                    if (!readFile(d + "/index.txt", text)) continue;
                    std::istringstream in(text);
                    std::string line;
                    while (std::getline(in, line)) {
                        if (line.empty() || line[0] == '#') continue;
                        std::istringstream parts(line);
                        RegEntry e;
                        if (parts >> e.name >> e.version >> e.source) {
                            parts >> e.deps;
                            out.push_back(e);
                        }
                    }
                    if (!out.empty()) break;
                }
                return out;
            };
            auto parseVer = [](const std::string& v, long long out[3]) {
                out[0] = out[1] = out[2] = 0;
                std::istringstream in(v);
                std::string part; int i = 0;
                while (std::getline(in, part, '.') && i < 3)
                    out[i++] = std::atoll(part.c_str());
            };
            auto verCmp = [&](const std::string& a, const std::string& b) {
                long long x[3], y[3]; parseVer(a, x); parseVer(b, y);
                for (int i = 0; i < 3; i++)
                    if (x[i] != y[i]) return x[i] < y[i] ? -1 : 1;
                return 0;
            };
            std::function<bool(const std::string&, const std::string&)> satisfies =
                [&](const std::string& version, const std::string& con) {
                if (con.empty() || con == "*") return true;
                if (con.rfind("^", 0) == 0) {
                    std::string base = con.substr(1);
                    long long b[3]; parseVer(base, b);
                    std::string hi = b[0] > 0
                        ? std::to_string(b[0] + 1) + ".0.0"
                        : "0." + std::to_string(b[1] + 1) + ".0";
                    return verCmp(version, base) >= 0 && verCmp(version, hi) < 0;
                }
                if (con.rfind("~", 0) == 0) {
                    std::string base = con.substr(1);
                    long long b[3]; parseVer(base, b);
                    std::string hi = std::to_string(b[0]) + "." +
                                     std::to_string(b[1] + 1) + ".0";
                    return verCmp(version, base) >= 0 && verCmp(version, hi) < 0;
                }
                for (const char* op : {">=", "<=", ">", "<", "="}) {
                    size_t n = std::strlen(op);
                    if (con.rfind(op, 0) == 0) {
                        int c = verCmp(version, con.substr(n));
                        std::string o = op;
                        if (o == ">=") return c >= 0;
                        if (o == "<=") return c <= 0;
                        if (o == ">") return c > 0;
                        if (o == "<") return c < 0;
                        return c == 0;
                    }
                }
                return verCmp(version, con) == 0;
            };
            if (sub == "search") {
                auto entries = registryEntries();
                if (entries.empty()) {
                    std::cerr << "error: no registry index found — set VELA_REGISTRY "
                                 "to a folder holding index.txt (see SPEC)\n";
                    return 1;
                }
                std::string term = argc >= 4 ? argv[3] : "";
                for (auto& e : entries)
                    if (term.empty() || e.name.find(term) != std::string::npos)
                        std::cout << e.name << " " << e.version << "  " << e.source << "\n";
                return 0;
            }
            if (sub == "init") {
                std::string name = argc >= 4 ? argv[3] : "my-vela-project";
                if (!validPkgName(name)) return badName(name);
                if (isRegularFile("vela.toml")) { std::cerr << "error: vela.toml already exists\n"; return 1; }
                std::ofstream out("vela.toml");
                out << "[package]\nname = \"" << name << "\"\nversion = \"0.1.0\"\n\n[dependencies]\n";
                std::cout << "created vela.toml for " << name << "\n";
                return 0;
            }
            if (sub == "add") {
                // vela pkg add <git-url|https://...zip> [name]
                // vela pkg add <name> <local-path>
                if (argc < 4) {
                    std::cerr << "error: vela pkg add <git-url> [name]\n"
                                 "       vela pkg add <name> <local-path>\n";
                    return 1;
                }
                std::string first = argv[3];
                bool looksLikeUrl =
                    first.rfind("http://", 0) == 0 ||
                    first.rfind("https://", 0) == 0 ||
                    first.rfind("git@", 0) == 0 ||
                    first.rfind("file://", 0) == 0 ||
                    (first.size() > 4 &&
                     first.substr(first.size() - 4) == ".git");

                bool registryForm = !looksLikeUrl &&
                    first.find('@') != std::string::npos && argc < 5;
                if (registryForm) {
                    auto entries = registryEntries();
                    if (entries.empty()) {
                        std::cerr << "error: no registry index found — set VELA_REGISTRY "
                                     "to a folder holding index.txt (see SPEC)\n";
                        return 1;
                    }
                    // Solve: collect constraints per name, pick the
                    // highest version satisfying all, repeat until the
                    // dependency closure is stable or conflicts.
                    std::map<std::string, std::vector<std::string>> wants;
                    std::string badDep;
                    auto addWant = [&](const std::string& spec) {
                        size_t at = spec.rfind('@');
                        std::string n = at == std::string::npos ? spec : spec.substr(0, at);
                        std::string c = at == std::string::npos ? "*" : spec.substr(at + 1);
                        if (!validPkgName(n)) { badDep = n; return; }
                        wants[n].push_back(c);
                    };
                    addWant(first);
                    if (!badDep.empty()) return badName(badDep);
                    std::map<std::string, RegEntry> chosen;
                    for (int round = 0; round < 64; round++) {
                        bool changed = false;
                        for (auto& kv : wants) {
                            const RegEntry* best = nullptr;
                            for (auto& e : entries) {
                                if (e.name != kv.first) continue;
                                bool ok = true;
                                for (auto& c : kv.second)
                                    if (!satisfies(e.version, c)) ok = false;
                                if (ok && (!best || verCmp(e.version, best->version) > 0))
                                    best = &e;
                            }
                            if (!best) {
                                std::cerr << "error: no version of " << kv.first
                                          << " satisfies";
                                for (auto& c : kv.second) std::cerr << " " << c;
                                std::cerr << " in the registry index\n";
                                return 1;
                            }
                            if (!chosen.count(kv.first) ||
                                chosen[kv.first].version != best->version) {
                                chosen[kv.first] = *best;
                                changed = true;
                                if (!best->deps.empty() && best->deps != "-") {
                                    std::istringstream din(best->deps);
                                    std::string dep;
                                    while (std::getline(din, dep, ','))
                                        if (!dep.empty()) addWant(dep);
                                    if (!badDep.empty()) return badName(badDep);
                                }
                            }
                        }
                        if (!changed) break;
                    }
                    runCmd("mkdir -p packages");
                    for (auto& kv : chosen) {
                        if (!validPkgName(kv.first)) return badName(kv.first);
                        if (insecureSource(kv.second.source)) {
                            std::cerr << "error: registry source for "
                                      << kv.first << " uses plain http:// — "
                                         "refusing; use https:// or git@\n";
                            return 1;
                        }
                        if (kv.second.source.find("::") != std::string::npos ||
                            (!kv.second.source.empty() &&
                             kv.second.source[0] == '-')) {
                            std::cerr << "error: registry source for "
                                      << kv.first << " uses a transport "
                                         "Vela refuses\n";
                            return 1;
                        }
                        std::string dest = "packages/" + kv.first;
                        struct stat st2;
                        if (::stat(dest.c_str(), &st2) == 0) {
                            std::cout << kv.first << " " << kv.second.version
                                      << " already in packages/\n";
                            continue;
                        }
                        std::string src = kv.second.source;
                        int rc;
                        if (src.rfind("http://", 0) == 0 ||
                            src.rfind("https://", 0) == 0 ||
                            src.rfind("git@", 0) == 0 ||
                            (src.size() > 4 && src.substr(src.size() - 4) == ".git"))
                            rc = runCmd("git clone --depth 1 -- " + shellQuote(src) +
                                        " " + shellQuote(dest));
                        else
                            rc = runCmd("cp -r " + shellQuote(src) + " " + shellQuote(dest));
                        if (rc != 0) {
                            std::error_code ec;
                            std::filesystem::remove_all(dest, ec);
                            std::cerr << "error: fetching " << kv.first
                                      << " from " << src << " failed\n";
                            return 1;
                        }
                        lockAppend(kv.first, src, kv.second.version);
                        std::cout << "fetched " << kv.first << " "
                                  << kv.second.version << " into " << dest << "\n";
                    }
                    return 0;
                }
                if (!looksLikeUrl) {
                    if (argc < 5) {
                        std::cerr << "error: vela pkg add <name> <local-path> "
                                     "(or give a git/https address)\n";
                        return 1;
                    }
                    if (!validPkgName(argv[3])) return badName(argv[3]);
                    if (std::string(argv[4]).find_first_of("\"\n\r") !=
                            std::string::npos) {
                        std::cerr << "error: dependency path must not contain "
                                     "quotes or line breaks\n";
                        return 1;
                    }
                    std::string manifest;
                    if (!readFile("vela.toml", manifest)) {
                        std::cerr << "error: no vela.toml here — run: vela pkg init\n";
                        return 1;
                    }
                    struct stat st;
                    if (::stat(argv[4], &st) != 0) {
                        std::cerr << "error: dependency path does not exist: " << argv[4] << "\n";
                        return 1;
                    }
                    if (manifest.find("[dependencies]") == std::string::npos)
                        manifest += "\n[dependencies]\n";
                    {
                        // Re-adding a name replaces its line instead of
                        // stacking duplicate keys in vela.toml.
                        std::string kept, line;
                        std::istringstream min(manifest);
                        std::string prefix = std::string(argv[3]) + " = ";
                        while (std::getline(min, line))
                            if (line.rfind(prefix, 0) != 0) kept += line + "\n";
                        manifest = kept;
                    }
                    manifest += std::string(argv[3]) + " = \"" + argv[4] + "\"\n";
                    std::ofstream out("vela.toml"); out << manifest;
                    std::cout << "added " << argv[3] << " = " << argv[4] << "\n";
                    return 0;
                }
                if (insecureSource(first)) {
                    std::cerr << "error: plain http:// package sources are "
                                 "refused — use https:// or git@ so the "
                                 "download cannot be tampered with\n";
                    return 1;
                }
                {
                    // Only transports that fetch code: https, ssh
                    // (git@ / ssh://), an explicit file://, or a local
                    // path. git's ext::/fd:: transports run arbitrary
                    // commands and are never a package source.
                    bool okScheme =
                        first.rfind("https://", 0) == 0 ||
                        first.rfind("git@", 0) == 0 ||
                        first.rfind("ssh://", 0) == 0 ||
                        first.rfind("file://", 0) == 0 ||
                        (first.find("::") == std::string::npos &&
                            first.find("://") == std::string::npos);
                    if (!okScheme) {
                        std::cerr << "error: package source '" << first
                                  << "' uses a transport Vela refuses — "
                                     "use https://, git@, ssh:// or file://\n";
                        return 1;
                    }
                }
                if (!first.empty() && first[0] == '-') {
                    std::cerr << "error: package source must not start with '-'\n";
                    return 1;
                }
                std::string name = argc >= 5 ? argv[4] : "";
                if (name.empty()) {
                    std::string base = first;
                    while (!base.empty() && base.back() == '/') base.pop_back();
                    size_t slash = base.find_last_of("/:");
                    if (slash != std::string::npos) base = base.substr(slash + 1);
                    for (const char* suffix : {".git", ".tar.gz", ".tgz", ".zip"})
                        if (base.size() > std::strlen(suffix) &&
                            base.substr(base.size() - std::strlen(suffix)) == suffix)
                            base = base.substr(0, base.size() - std::strlen(suffix));
                    name = base;
                }
                if (!validPkgName(name)) return badName(name);
                std::string dest = "packages/" + name;
                struct stat st;
                if (::stat(dest.c_str(), &st) == 0) {
                    std::cerr << "error: " << dest << " already exists — "
                                 "vela pkg remove " << name << " first, or "
                                 "vela pkg update " << name << "\n";
                    return 1;
                }
                runCmd("mkdir -p packages");
                auto endsWith = [](const std::string& x, const char* suf) {
                    size_t n = std::strlen(suf);
                    return x.size() > n && x.compare(x.size() - n, n, suf) == 0;
                };
                bool isArchive = endsWith(first, ".zip") ||
                                 endsWith(first, ".tar.gz") ||
                                 endsWith(first, ".tgz");
                std::string revision = "-";
                if (isArchive) {
                    std::string archive = "packages/" + name + ".download";
                    // https only over the network; an explicit file://
                    // archive the user named themselves is local already.
                    std::string fetch = std::string("curl -fL --proto '") +
                        (first.rfind("file://", 0) == 0 ? "=https,file"
                                                        : "=https") +
                        "' --proto-redir '=https' --output " +
                                        shellQuote(archive) + " " +
                                        shellQuote(first);
                    if (runCmd(fetch) != 0) {
                        std::remove(archive.c_str());
                        std::cerr << "error: downloading " << first
                                  << " failed (needs curl and network)\n";
                        return 1;
                    }
                    runCmd("mkdir -p " + shellQuote(dest));
                    std::string unpack = first.size() > 4 &&
                            first.substr(first.size() - 4) == ".zip"
                        ? "unzip -q -o " + shellQuote(archive) + " -d " + shellQuote(dest)
                        : "tar -xzf " + shellQuote(archive) + " -C " + shellQuote(dest);
                    if (runCmd(unpack) != 0) {
                        // No half-installed package, no leftover download.
                        std::error_code ec;
                        std::filesystem::remove_all(dest, ec);
                        std::remove(archive.c_str());
                        std::cerr << "error: unpacking " << first
                                  << " failed (needs unzip/tar)\n";
                        return 1;
                    }
                    {
                        // Strip symlinks the archive planted: a package
                        // must not point outside its own folder.
                        std::error_code ec;
                        for (auto it = std::filesystem::recursive_directory_iterator(
                                 dest, std::filesystem::directory_options::skip_permission_denied, ec);
                             !ec && it != std::filesystem::recursive_directory_iterator();
                             it.increment(ec)) {
                            if (it->is_symlink(ec)) {
                                std::filesystem::remove(it->path(), ec);
                                ec.clear();
                            }
                        }
                    }
                    // Record the archive fingerprint in vela.lock so a
                    // later reinstall can be checked against it.
                    std::string bytes;
                    if (readFile(archive, bytes))
                        revision = "sha256:" +
                            vela_sha::hex(vela_sha::digest(bytes));
                    std::remove(archive.c_str());
                } else {
                    std::string clone = "git clone --depth 1 -- " +
                                        shellQuote(first) + " " + shellQuote(dest);
                    if (runCmd(clone) != 0) {
                        std::error_code ec;
                        std::filesystem::remove_all(dest, ec);
                        std::cerr << "error: git clone of " << first
                                  << " failed (needs git and network)\n";
                        return 1;
                    }
                    std::string revFile = dest + "/.vela-revision";
                    runCmd("git -C " + shellQuote(dest) +
                           " rev-parse HEAD > " + shellQuote(revFile) + " 2>/dev/null");
                    std::string rev;
                    if (readFile(revFile, rev)) {
                        size_t nl = rev.find('\n');
                        revision = rev.substr(0, nl);
                    }
                    std::remove(revFile.c_str());
                }
                lockAppend(name, first, revision);
                std::cout << "fetched " << name << " into " << dest
                          << " (recorded in vela.lock)\n"
                          << "use it: import \"packages/" << name
                          << "/<file>.vel\" as " << name << ";\n";
                return 0;
            }
            if (sub == "remove") {
                if (argc < 4) { std::cerr << "error: vela pkg remove <name>\n"; return 1; }
                std::string name = argv[3];
                if (!validPkgName(name)) return badName(name);
                std::string dest = "packages/" + name;
                struct stat st;
                if (::lstat(dest.c_str(), &st) != 0) {
                    std::cerr << "error: no package at " << dest << "\n";
                    return 1;
                }
                {
                    std::error_code ec;
                    std::filesystem::remove_all(dest, ec);
                    if (ec || ::lstat(dest.c_str(), &st) == 0) {
                        std::cerr << "error: could not remove " << dest << "\n";
                        return 1;
                    }
                }
                std::string lock;
                if (readFile("vela.lock", lock)) {
                    std::string kept;
                    std::istringstream in(lock);
                    std::string line;
                    while (std::getline(in, line))
                        if (line.rfind(name + " ", 0) != 0) kept += line + "\n";
                    std::ofstream out("vela.lock");
                    out << kept;
                }
                std::cout << "removed " << name << "\n";
                return 0;
            }
            if (sub == "update") {
                std::string only = argc >= 4 ? argv[3] : "";
                std::string lock;
                if (!readFile("vela.lock", lock) || lock.empty()) {
                    std::cerr << "error: nothing in vela.lock to update\n";
                    return 1;
                }
                std::istringstream in(lock);
                std::string line;
                int updated = 0, failed = 0;
                while (std::getline(in, line)) {
                    std::istringstream parts(line);
                    std::string name, source, revision;
                    if (!(parts >> name >> source >> revision)) continue;
                    if (!validPkgName(name)) {
                        std::cerr << "error: bad package name '" << name
                                  << "' in vela.lock — refusing\n";
                        failed++;
                        continue;
                    }
                    if (!only.empty() && only != name) continue;
                    std::string dest = "packages/" + name;
                    struct stat st;
                    if (::stat((dest + "/.git").c_str(), &st) != 0) {
                        std::cout << name << ": not a git package, "
                                     "remove and add it again to update\n";
                        continue;
                    }
                    if (runCmd("git -C " + shellQuote(dest) + " pull --ff-only") == 0) {
                        std::string revFile = dest + "/.vela-revision";
                        runCmd("git -C " + shellQuote(dest) +
                               " rev-parse HEAD > " + shellQuote(revFile) + " 2>/dev/null");
                        std::string rev;
                        if (readFile(revFile, rev))
                            lockAppend(name, source, rev.substr(0, rev.find('\n')));
                        std::remove(revFile.c_str());
                        updated++;
                    } else {
                        std::cerr << "error: updating " << name << " failed\n";
                        failed++;
                    }
                }
                std::cout << updated << " updated, " << failed << " failed\n";
                return failed ? 1 : 0;
            }
            if (sub == "list") {
                std::string lock;
                bool any = false;
                if (readFile("vela.lock", lock) && !lock.empty()) {
                    std::cout << "fetched packages (vela.lock):\n" << lock;
                    any = true;
                }
                std::string manifest;
                if (readFile("vela.toml", manifest)) {
                    std::cout << manifest;
                    any = true;
                }
                if (!any)
                    std::cout << "no packages yet — vela pkg add <git-url>\n";
                return 0;
            }
            std::cerr << "error: vela pkg init [name]\n"
                         "       vela pkg add <git-url|archive-url> [name]\n"
                         "       vela pkg add <name> <local-path>\n"
                         "       vela pkg add <name>@<constraint>  (local registry index)\n"
                         "       vela pkg search [term] | list | update [name] | remove <name>\n";
            return 1;
        }
        if (verb == "check") {
            bool withChecks = false;
            std::vector<std::string> checkFiles;
            for (int i = 2; i < argc; i++) {
                std::string a = argv[i];
                if (a == "--checks") withChecks = true;
                else if (a.size() > 1 && a[0] == '-') {
                    std::cerr << "error: unknown option '" << a
                              << "' for vela check (only --checks)\n"; return 1;
                }
                else checkFiles.push_back(a);
            }
            if (checkFiles.empty()) { std::cerr << "error: vela check needs a file: vela check program.vel [--checks]\n"; return 1; }
            int bad = 0;
            for (const std::string& checkFile : checkFiles) {
                std::string src;
                if (!readFile(checkFile, src)) {
                    std::cerr << "error: cannot open " << checkFile << "\n"; bad++; continue;
                }
                if (src.rfind("#!", 0) == 0) {
                    size_t nl = src.find('\n');
                    src = nl == std::string::npos ? std::string() : "\n" + src.substr(nl + 1);
                }
                if (withChecks) {
                    // check --checks runs the program, then its
                    // check "name" { } blocks (skipped on a normal
                    // run). Exit 1 if any check fails.
                    g_runChecks = true;
                    int rc = runSource(src, false, dirOf(checkFile), "", checkFile);
                    g_runChecks = false;
                    if (rc != 0) bad++;
                    else std::cout << "ok " << checkFile << "\n";
                    continue;
                }
                setSource(src);
                try {
                    Lexer lex(src);
                    Parser parser(lex.scan());
                    parser.parseProgram();
                    // Static match diagnostics: non-exhaustive enum/bool
                    // matches (naming missing variants) and unreachable
                    // arms. Either makes check fail; the program is not run.
                    if (!parser.checkDiagnostics.empty()) {
                        for (const auto& d : parser.checkDiagnostics)
                            std::cerr << checkFile << ":" << d.first << ": " << d.second << "\n";
                        bad++;
                    } else {
                        std::cout << "ok " << checkFile << "\n";
                    }
                } catch (const ParseError& e) {
                    std::cerr << checkFile << ": ";
                    reportError("parse error", e.line, e.what());
                    bad++;
                } catch (const std::exception& e) {
                    std::cerr << checkFile << ": error: " << e.what() << "\n"; bad++;
                }
            }
            return bad ? 1 : 0;
        }
        if (verb == "test") {
            if (argc > 3) {
                std::cerr << "error: vela test takes one directory or file, not '"
                          << argv[3] << "'\n"; return 1;
            }
            std::string dir = argc >= 3 ? argv[2] : ".";
            std::vector<std::string> files;
            if (DIR* d = opendir(dir.c_str())) {
                while (auto* e = readdir(d)) {
                    std::string name = e->d_name;
                    bool isTest = (name.size() > 9 && name.substr(name.size() - 9) == "_test.vel") ||
                                  (name.rfind("test_", 0) == 0 && name.size() > 4 &&
                                   name.substr(name.size() - 4) == ".vel");
                    // A plain .vel file with top-level check blocks
                    // is a test file too: its checks live beside the
                    // code. Parsed, not text-searched, so a string or
                    // comment mentioning check "x" does not count.
                    if (!isTest && name.size() > 4 &&
                        name.substr(name.size() - 4) == ".vel") {
                        std::string src;
                        if (readFile(dir + "/" + name, src)) {
                            if (src.rfind("#!", 0) == 0) {
                                size_t nl = src.find('\n');
                                src = nl == std::string::npos ? std::string()
                                                              : "\n" + src.substr(nl + 1);
                            }
                            try {
                                Lexer lex(src);
                                Parser parser(lex.scan());
                                for (const auto& st : parser.parseProgram())
                                    if (dynamic_cast<CheckStmt*>(st.get())) { isTest = true; break; }
                            } catch (...) {}
                        }
                    }
                    if (isTest) files.push_back(dir + "/" + name);
                }
                closedir(d);
            } else if (dir.size() > 4 && dir.substr(dir.size() - 4) == ".vel") {
                files.push_back(dir); // vela test one_file.vel
            } else {
                std::cerr << "error: cannot open directory " << dir << "\n"; return 1;
            }
            std::sort(files.begin(), files.end());
            if (files.empty()) {
                std::cout << "no tests found in " << dir
                          << " (looking for *_test.vel, test_*.vel, and .vel files with check blocks)\n";
                return 1;
            }
            std::string self = argc > 0 && argv[0] ? argv[0] : "vela";
#if defined(__linux__)
            { char buf[4096]; ssize_t n = ::readlink("/proc/self/exe", buf, sizeof(buf)-1);
              if (n > 0) { buf[n] = '\0'; self = buf; } }
#endif
            int passed = 0, failed = 0;
            for (auto& f : files) {
                pid_t pid = fork();
                if (pid == 0) {
                    // --checks: check "name" { } blocks run too.
                    execl(self.c_str(), self.c_str(), "--checks", f.c_str(), (char*)nullptr);
                    _exit(127);
                }
                int status = 0; waitpid(pid, &status, 0);
                bool ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
                std::cout << (ok ? "PASS " : "FAIL ") << f << "\n";
                ok ? passed++ : failed++;
            }
            std::cout << passed << " passed, " << failed << " failed, "
                      << files.size() << " total\n";
            return failed ? 1 : 0;
        }
        if (verb == "--checks") {
            if (argc < 3) { std::cerr << "error: vela --checks needs a file: vela --checks program.vel\n"; return 1; }
            g_runChecks = true;
            if (std::string(argv[2]) == "-e") {
                if (argc < 4) { std::cerr << "error: vela --checks -e needs code\n"; return 1; }
                for (int i = 4; i < argc; i++) g_programArgs.push_back(argv[i]);
                return runSource(argv[3], false, ".", "", "<command line>");
            }
            std::string src;
            if (!readFile(argv[2], src)) {
                std::cerr << "error: cannot open " << argv[2] << "\n"; return 1;
            }
            for (int i = 3; i < argc; i++) g_programArgs.push_back(argv[i]);
            return runSource(src, false, dirOf(argv[2]), "", argv[2]);
        }
        if (verb == "--profile" && argc >= 4 && std::string(argv[2]) == "-e") {
            g_profile = true;
            for (int i = 4; i < argc; i++) g_programArgs.push_back(argv[i]);
            return runSource(argv[3], false, ".", "", "<command line>");
        }
        if (verb == "-e") {
            if (argc < 3) { std::cerr << "error: vela -e needs code: vela -e \"print(1);\"\n"; return 1; }
            for (int i = 3; i < argc; i++) g_programArgs.push_back(argv[i]);
            return runSource(argv[2], false, ".", "", "<command line>");
        }
        if (verb == "-") {
            for (int i = 2; i < argc; i++) g_programArgs.push_back(argv[i]);
            std::stringstream ss; ss << std::cin.rdbuf();
            return runSource(ss.str(), false, ".", "", "<stdin>");
        }
    }
    std::string path;
    bool dumpTokens = false;

    bool argsOnly = false;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (argsOnly) {
            if (path.empty()) path = a;
            else g_programArgs.push_back(a);
        } else if (a == "--") {
            argsOnly = true;
        } else if (a == "--profile") {
            g_profile = true;
        } else if (a == "--tokens") {
            dumpTokens = true;
        } else if (a == "--version" || a == "-V") {
            std::cout << "Vela 1.4.0\n";
            return 0;
        } else if (a == "--help" || a == "-h") {
            std::cout << "Vela — interpreted programming language\n"
                      << "  vela                 start the REPL\n"
                      << "  vela <file.vel> [args...]  run a Vela program (args() reads the rest)\n"
                      << "  vela check <file.vel>      parse + match diagnostics (exhaustiveness, unreachable arms), do not run\n"
                      << "  vela check <file.vel> --checks  run the file and its check blocks\n"
                      << "  vela test [dir|file.vel]   run *_test.vel / test_*.vel / check-block files, checks on\n"
                      << "  vela -e \"code\"             run code from the command line\n"
                      << "  vela -                     run a program read from stdin\n"
                      << "  vela fmt <file.vel> [--check]  format in place (idempotent)\n"
                      << "  vela pkg init|add|search|list|update|remove  packages (vela.toml + vela.lock)\n"
                      << "  vela build app.vel --name MyApp [--icon icon.png]  standalone app\n"
                      << "  vela lsp                   language server for editors (stdio)\n"
                      << "  vela debug <file.vel> --break N  debugger (step/next/locals/stack)\n"
                      << "  --profile                  print per-function calls/seconds after running\n"
                      << "  --tokens             dump lexer tokens and exit\n"
                      << "  --version            print version and exit\n"
                      << "  --help               show this help\n";
            return 0;
        } else if (!a.empty() && (a[0] != '-' || !path.empty())) {
            if (path.empty()) path = a;
            else g_programArgs.push_back(a);
        } else {
            std::cerr << "error: unknown option '" << a << "'\n";
            return 1;
        }
    }

    if (path.empty()) {
        if (g_profile || dumpTokens || argsOnly) {
            std::cerr << "error: "
                      << (dumpTokens ? "--tokens" : g_profile ? "--profile" : "--")
                      << " needs a program file: vela "
                      << (dumpTokens ? "--tokens " : g_profile ? "--profile " : "-- ")
                      << "program.vel\n";
            return 1;
        }
        repl(); return 0;
    }
    {
        struct stat pst;
        if (::stat(path.c_str(), &pst) == 0 && S_ISDIR(pst.st_mode)) {
            std::cerr << "error: " << path << " is a folder, not a program file\n";
            return 1;
        }
    }
    std::ifstream in(path);
    if (!in) {
        std::cerr << "error: cannot open " << path << "\n";
        return 1;
    }
    std::stringstream ss;
    ss << in.rdbuf();
    std::string src = ss.str();

    if (dumpTokens) {
        setSource(src);
        try {
            Lexer lex(src);
            auto toks = lex.scan();
            for (const auto& tok : toks) {
                std::cout << tok.line << "\t" << tok.lexeme << "\n";
            }
        } catch (const ParseError& e) {
            reportError("parse error", e.line, e.what());
            return 1;
        }
        return 0;
    }

    // base directory for imports
    std::string dir = ".";
    auto slash = path.find_last_of("/\\");
    if (slash != std::string::npos) dir = path.substr(0, slash);

    std::string mainFull = path;
    {
        char* rp = realpath(path.c_str(), nullptr);
        if (rp) { mainFull = rp; free(rp); }
    }
    return runSource(src, false, dir, mainFull, path);
}

