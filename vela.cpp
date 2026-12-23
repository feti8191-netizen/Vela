// Vela Programming Language — syntax revision
// A modern, custom, general-purpose language with first-class math support.
// Implemented from scratch in C++17.
//
// Build:  g++ -std=c++17 -O2 -Wall -Wextra -pedantic -o vela vela.cpp
// Run:    ./vela program.vel
// REPL:   ./vela

#include <algorithm>
#include <cctype>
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
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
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
struct Interpreter;
struct Env;

using ExprPtr = std::shared_ptr<Expr>;
using StmtPtr = std::shared_ptr<Stmt>;
using EnvPtr  = std::shared_ptr<Env>;

struct Param {
    std::string name;
    std::string type = "any";
    ExprPtr defaultValue; // nullptr if required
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
        std::vector<Token> out;
        while (true) {
            skipWhitespaceAndComments();
            if (pos >= src.size()) break;

            int l = line;
            char c = src[pos];

            if (std::isdigit(static_cast<unsigned char>(c))) { out.push_back(number()); continue; }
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

    Token number() {
        int l = line;
        size_t start = pos;
        while (pos < src.size() && std::isdigit(static_cast<unsigned char>(src[pos]))) pos++;
        if (pos < src.size() && src[pos] == '.' && pos + 1 < src.size() &&
            std::isdigit(static_cast<unsigned char>(src[pos + 1]))) {
            pos++;
            while (pos < src.size() && std::isdigit(static_cast<unsigned char>(src[pos]))) pos++;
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
        std::string text = src.substr(start, pos - start);
        Token t;
        t.type = Tok::Number;
        t.lexeme = text;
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
        while (pos < src.size()) {
            char c = src[pos++];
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

struct Value {
    enum class Kind { Nil, Num, Str, Bool, Arr, Map, Range, Func, Native, Tensor };

    Kind kind = Kind::Nil;
    double n = 0.0;
    bool b = false;
    std::string s;
    std::shared_ptr<std::vector<Value>> arr;
    std::shared_ptr<std::map<std::string, Value>> map;
    double rangeStart = 0.0, rangeEnd = 0.0, rangeStep = 1.0;
    bool rangeIncl = false;
    std::shared_ptr<Function> func;
    std::shared_ptr<NativeFunction> native;
    std::shared_ptr<TensorData> tensor;

    Value() = default;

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

    bool isNil() const { return kind == Kind::Nil; }
    std::string toString(bool nested = false) const;
};

Value Value::Nil() { return Value(); }
Value Value::Num(double v) { Value x; x.kind = Kind::Num; x.n = v; return x; }
Value Value::Str(std::string v) { Value x; x.kind = Kind::Str; x.s = std::move(v); return x; }
Value Value::Bool(bool v) { Value x; x.kind = Kind::Bool; x.b = v; return x; }
Value Value::Arr(std::shared_ptr<std::vector<Value>> v) {
    Value x; x.kind = Kind::Arr; x.arr = std::move(v); return x;
}
Value Value::Map(std::shared_ptr<std::map<std::string, Value>> v) {
    Value x; x.kind = Kind::Map; x.map = std::move(v); return x;
}
Value Value::Range(double a, double b, bool inc, double step) {
    Value x; x.kind = Kind::Range; x.rangeStart = a; x.rangeEnd = b; x.rangeIncl = inc; x.rangeStep = step == 0 ? 1.0 : step; return x;
}
Value Value::Func(std::shared_ptr<Function> f) {
    Value x; x.kind = Kind::Func; x.func = std::move(f); return x;
}
Value Value::Native(std::shared_ptr<NativeFunction> f) {
    Value x; x.kind = Kind::Native; x.native = std::move(f); return x;
}
Value Value::Tensor(std::shared_ptr<TensorData> t) {
    Value x; x.kind = Kind::Tensor; x.tensor = std::move(t); return x;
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
struct Env {
    EnvPtr parent;
    std::unordered_map<std::string, Value> vars;
    std::unordered_set<std::string> consts;
    // name -> "function"/"record"/"enum"/"trait" for declarations made
    // in this scope, so a declaration can replace an earlier declaration
    // of the same kind but never silently overwrite a := / <- variable.
    std::unordered_map<std::string, std::string> declKinds;

    explicit Env(EnvPtr p = nullptr) : parent(std::move(p)) {}

    void define(const std::string& name, const Value& v, bool isConst) {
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
            e = e->parent.get();
        }
        return nullptr;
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

// ---------------------------------------------------------------------------
// Control-flow signals
// ---------------------------------------------------------------------------
struct ReturnSignal   { Value value; };
struct BreakSignal    {};
struct ContinueSignal {};
struct ErrorSignal    { Value value; int line = 0; };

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

struct VarExpr : Expr {
    std::string name;
    VarExpr(std::string n, int l) : name(std::move(n)) { line = l; }
    Value eval(const EnvPtr& env, Interpreter& I) override;
};

struct AssignExpr : Expr {
    ExprPtr target;
    std::string op;
    ExprPtr value;
    AssignExpr(ExprPtr t, std::string o, ExprPtr v, int l)
        : target(std::move(t)), op(std::move(o)), value(std::move(v)) { line = l; }
    Value eval(const EnvPtr& env, Interpreter& I) override;
};

struct BinaryExpr : Expr {
    std::string op;
    ExprPtr left, right;
    BinaryExpr(std::string o, ExprPtr l, ExprPtr r, int ln)
        : op(std::move(o)), left(std::move(l)), right(std::move(r)) { line = ln; }
    Value eval(const EnvPtr& env, Interpreter& I) override;
};

struct UnaryExpr : Expr {
    std::string op;
    ExprPtr operand;
    UnaryExpr(std::string o, ExprPtr e, int l)
        : op(std::move(o)), operand(std::move(e)) { line = l; }
    Value eval(const EnvPtr& env, Interpreter& I) override;
};

struct CallArg {
    std::string name; // empty if positional
    ExprPtr expr;
};

struct CallExpr : Expr {
    ExprPtr callee;
    std::vector<CallArg> args;
    CallExpr(ExprPtr c, std::vector<CallArg> a, int l)
        : callee(std::move(c)), args(std::move(a)) { line = l; }
    // convenience for positional-only construction
    CallExpr(ExprPtr c, std::vector<ExprPtr> a, int l) : callee(std::move(c)) {
        line = l;
        for (auto& e : a) args.push_back({"", std::move(e)});
    }
    Value eval(const EnvPtr& env, Interpreter& I) override;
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
};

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
    enum class PKind { Wildcard, Binding, Literal, Array, Map, EnumData };
    PKind kind = PKind::Wildcard;
    std::string bind;
    Value literal;
    std::vector<Pattern> elems;
    std::string rest; // for [x, ...rest]
    std::vector<std::pair<std::string, Pattern>> mapEntries;
    std::string enumTag; // "Shape.Circle" for EnumData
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
    MatchExpr(ExprPtr s, std::vector<MatchArm> a, int l)
        : subject(std::move(s)), arms(std::move(a)) { line = l; }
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
    std::vector<std::pair<ExprPtr, ExprPtr>> pairs;
    MapExpr(std::vector<std::pair<ExprPtr, ExprPtr>> p, int l) : pairs(std::move(p)) { line = l; }
    Value eval(const EnvPtr& env, Interpreter& I) override;
};

struct LambdaExpr : Expr {
    std::vector<Param> params;
    std::shared_ptr<BlockStmt> body;
    std::string returnType;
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
    std::string name;
    std::vector<Param> params;
    std::string returnType;
    std::shared_ptr<BlockStmt> body;
    FuncDeclStmt(std::string n, std::vector<Param> p,
                 std::string rt, std::shared_ptr<BlockStmt> b, int l)
        : name(std::move(n)), params(std::move(p)),
          returnType(std::move(rt)), body(std::move(b)) { line = l; }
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
    DeferStmt(StmtPtr b, int l) : body(std::move(b)) { line = l; }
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

struct TraitMethodSig {
    std::string name;
    std::vector<std::string> paramNames; // excluding implicit self
    std::string returnType = "any";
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
    std::vector<std::pair<std::string, ExprPtr>> fields;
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
};

// ---------------------------------------------------------------------------
// Interpreter
// ---------------------------------------------------------------------------
struct RecordType {
    std::string name;
    long long id = 0; // unique per declaration; old instances keep theirs
    std::vector<std::pair<std::string, std::string>> fields; // name, type
    // method name -> function value template (closure filled at construct)
    std::vector<std::pair<std::string, std::shared_ptr<Function>>> methods;
};

struct Interpreter {
    // Builtins live in their own env. The main program's globals and each
    // imported module's env are children of `builtins` — never of each
    // other — so a module function's `<-` locals can never collide with
    // (or overwrite) the caller's globals, and vice versa.
    EnvPtr builtins;
    EnvPtr global;
    int depth = 0;
    int maxDepth = 2000;
    std::mt19937_64 rng;
    std::unordered_map<std::string, std::shared_ptr<RecordType>> recordTypes;
    long long nextRecordId = 1;
    // enum name -> variant name -> payload field names, for match-pattern
    // validation (a typo'd variant must error, not silently never match)
    std::unordered_map<std::string,
        std::unordered_map<std::string, std::vector<std::string>>> enumTypes;
    std::unordered_map<std::string, std::vector<TraitMethodSig>> traits;
    // trait name -> record type names with a checked `impl Trait for Type`
    std::unordered_map<std::string, std::unordered_set<std::string>> traitImpls;
    std::unordered_map<std::string, EnvPtr> moduleCache;
    std::vector<std::string> dirStack;
    std::vector<std::pair<EnvPtr, StmtPtr>> defers;
    size_t deferScope = 0;
    std::vector<std::string> callStack;
    std::vector<std::string> errorStack; // snapshot for error reporting after unwind
    std::unordered_set<std::string> loadingModules;
    std::vector<std::string> fileStack; // module files being loaded

    Interpreter();
    void run(const std::vector<StmtPtr>& program);
    Value call(const Value& callee, std::vector<Value>& args, int line);
    EnvPtr loadModule(const std::string& path, int line);
};

static thread_local Interpreter* g_activeInterp = nullptr;
static std::vector<std::string> g_programArgs;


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
    std::ostringstream oss;
    oss << std::setprecision(15) << v;
    return oss.str();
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
            case Value::Kind::Range:
                out = "<range " + std::to_string(static_cast<long long>(v.rangeStart)) +
                      (v.rangeIncl ? " through " : " to ") +
                      std::to_string(static_cast<long long>(v.rangeEnd)) + ">";
                return true;
            case Value::Kind::Func:
                out = (v.func && !v.func->name.empty() && v.func->name != "<lambda>")
                          ? ("<fn " + v.func->name + ">") : "<fn>";
                return true;
            case Value::Kind::Native: out = "<native fn>"; return true;
            case Value::Kind::Tensor: out = tensorToString(*v.tensor); return true;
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
            if (tit != v.map->end() && tit->second.kind == Value::Kind::Str) {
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
            } else if (rit != v.map->end() && rit->second.kind == Value::Kind::Str) {
                f.items.push_back(Item::Lit(rit->second.s + "{"));
                bool first = true;
                for (const auto& kv : *v.map) {
                    if (kv.first == "__record" || kv.first == "__record_id") continue;
                    if (kv.second.kind == Value::Kind::Func || kv.second.kind == Value::Kind::Native) continue;
                    if (!first) f.items.push_back(Item::Lit(", "));
                    first = false;
                    f.items.push_back(Item::Lit(kv.first + ": "));
                    f.items.push_back(Item::Val(kv.second));
                }
                f.items.push_back(Item::Lit("}"));
            } else if (v.map->count("__set")) {
                f.items.push_back(Item::Lit("#{"));
                bool first = true;
                for (const auto& kv : *v.map) {
                    if (kv.first == "__set") continue;
                    if (!first) f.items.push_back(Item::Lit(", "));
                    first = false;
                    f.items.push_back(Item::Val(kv.second));
                }
                f.items.push_back(Item::Lit("}"));
            } else {
                f.items.push_back(Item::Lit("%{"));
                bool first = true;
                for (const auto& kv : *v.map) {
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
        if (a.kind != b.kind) return false;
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
                if (a.map->size() != b.map->size()) return false;
                if (!seenPairs.insert(pairKey(a.map.get(), b.map.get())).second) break;
                for (const auto& kv : *a.map) {
                    auto it = b.map->find(kv.first);
                    if (it == b.map->end()) return false;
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
            case Value::Kind::Native: if (a.native != b.native) return false; break;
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
        case Value::Kind::Map:  return !v.map->empty();
        case Value::Kind::Tensor: return !v.tensor->data.empty();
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
            if (v.map->count("__set")) return "set";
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

static void checkType(const Value& v, const std::string& type, int line, bool isReturn = false) {
    if (type.empty() || type == "any") return;
    bool ok = false;
    if      (type == "num")  ok = v.kind == Value::Kind::Num;
    else if (type == "str")  ok = v.kind == Value::Kind::Str;
    else if (type == "bool") ok = v.kind == Value::Kind::Bool;
    else if (type == "arr" || type == "array")  ok = v.kind == Value::Kind::Arr;
    else if (type == "map")  ok = v.kind == Value::Kind::Map && !v.map->count("__set");
    else if (type == "set")  ok = v.kind == Value::Kind::Map && v.map->count("__set");
    else if (type == "range") ok = v.kind == Value::Kind::Range;
    else if (type == "fn" || type == "function")   ok = v.kind == Value::Kind::Func || v.kind == Value::Kind::Native;
    else if (type == "nil")  ok = v.kind == Value::Kind::Nil;
    else if (type == "tensor") ok = v.kind == Value::Kind::Tensor;
    else ok = (typeName(v) == type); // record / enum type names

    if (!ok) {
        throw RuntimeError(line, std::string(isReturn ? "return" : "binding") +
                                    " type mismatch: expected " + type +
                                    ", got " + typeName(v));
    }
}

static long long toIndex(double d, int line) {
    if (!std::isfinite(d)) throw RuntimeError(line, "index must be a finite number");
    if (d != std::floor(d)) throw RuntimeError(line, "index must be a whole number");
    return static_cast<long long>(d);
}

// Bitwise operands must be whole numbers in 64-bit range. Casting a
// fraction (5.5 & 3) or a huge/infinite double straight to long long
// silently truncated or was undefined behaviour.
static long long toBitwiseInt(double d, int line, const std::string& op) {
    if (!std::isfinite(d) || d != std::floor(d))
        throw RuntimeError(line, "operator '" + op + "' needs whole numbers (got " +
                                     numToString(d) + ") — round it first with floor(...), ceil(...) or round(...)");
    if (d < -9223372036854775808.0 || d >= 9223372036854775808.0)
        throw RuntimeError(line, "operator '" + op + "' operand is too large for 64-bit bitwise math");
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
        if (da == db || da == 1 || db == 1) out[i] = std::max(da, db);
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
        throw RuntimeError(line, "operator '" + op + "' with a tensor expects a tensor "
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
    if (v.kind == Value::Kind::Num) return makeTensor({}, {v.n}, device);
    if (v.kind != Value::Kind::Arr)
        throw RuntimeError(line, "tensor(...) expects a number or nested arrays of "
                                     "numbers, got " + typeName(v) +
                                     " — example: tensor([[1, 2], [3, 4]])");
    std::vector<long long> shape;
    std::vector<double> data;
    std::function<void(const Value&, size_t)> walk = [&](const Value& x, size_t depth) {
        if (x.kind == Value::Kind::Num) {
            if (depth != shape.size())
                throw RuntimeError(line, "tensor(...) arrays must be rectangular — "
                                             "every row needs the same shape");
            data.push_back(x.n);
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
        auto arr = std::make_shared<std::vector<Value>>();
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
        if (x.kind != Value::Kind::Num || x.n != std::floor(x.n) ||
            !std::isfinite(x.n) || x.n < -1 || x.n > 100000000.0)
            throw RuntimeError(line, what + " shape entries must be whole numbers "
                                          "(or -1 to infer one dimension), got " +
                                          x.toString(false));
        shape.push_back(static_cast<long long>(x.n));
    };
    if (v.kind == Value::Kind::Num) one(v);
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

static Value applyBinary(const std::string& op, const Value& a, const Value& b, int line) {
    if (op == "@") return tensorMatmul(a, b, line);
    if ((a.kind == Value::Kind::Tensor || b.kind == Value::Kind::Tensor) &&
        (op == "+" || op == "-" || op == "*" || op == "/" || op == "%" || op == "**") &&
        a.kind != Value::Kind::Str && b.kind != Value::Kind::Str)
        return tensorBinary(op, a, b, line);
    if (op == "in") {
        if (b.kind == Value::Kind::Tensor) {
            if (a.kind != Value::Kind::Num)
                throw RuntimeError(line, "'in' on a tensor expects a number on the left — example: 3 in tensor([1, 3])");
            for (double d : b.tensor->data)
                if (d == a.n) return Value::Bool(true);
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
            if (b.map->count("__set"))
                return Value::Bool(b.map->count(setKey(a)) > 0);
            if (a.kind == Value::Kind::Str)
                return Value::Bool(b.map->count(a.s) > 0);
            return Value::Bool(false);
        }
        if (b.kind == Value::Kind::Range && a.kind == Value::Kind::Num) {
            double step = b.rangeStep == 0 ? 1.0 : b.rangeStep;
            double lo = std::min(b.rangeStart, b.rangeEnd);
            double hi = std::max(b.rangeStart, b.rangeEnd);
            bool inside = b.rangeIncl ? (a.n >= lo && a.n <= hi)
                                      : (step > 0 ? (a.n >= lo && a.n < hi)
                                                  : (a.n > lo && a.n <= hi));
            if (!inside) return Value::Bool(false);
            double k = (a.n - b.rangeStart) / step;
            return Value::Bool(std::abs(k - std::round(k)) < 1e-9);
        }
        throw RuntimeError(line, "'in' expects a list, string, map, set, or range on the right — example: 3 in nums");
    }
    if (op == "+") {
        if (a.kind == Value::Kind::Nil || b.kind == Value::Kind::Nil)
            throw RuntimeError(line, "cannot use '+' with nil — check try_num(...) or make sure both sides have values");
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
        throw RuntimeError(line, "operator '+' expects numbers or strings (got " + typeName(a) + " and " + typeName(b) + ")");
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
        throw RuntimeError(line, "operator '" + op + "' expects two numbers or two strings (got " +
                                     typeName(a) + " and " + typeName(b) + ")");
    }

    if (a.kind == Value::Kind::Nil || b.kind == Value::Kind::Nil)
        throw RuntimeError(line, "cannot use '" + op + "' with nil — use try_num(...) and check for nil before math");
    if (a.kind != Value::Kind::Num || b.kind != Value::Kind::Num) {
        throw RuntimeError(line, "operator '" + op + "' expects numbers (got " + typeName(a) + " and " + typeName(b) + ")");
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
    if (obj.kind == Value::Kind::Tensor) {
        const TensorData& t = *obj.tensor;
        if (t.shape.empty())
            throw RuntimeError(line, "a scalar tensor cannot be indexed — use item(t) for its number");
        if (idx.kind != Value::Kind::Num) throw RuntimeError(line, "tensor index must be a number");
        long long i = toIndex(idx.n, line);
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
        if (idx.kind != Value::Kind::Num) throw RuntimeError(line, "array index must be a number");
        long long i = toIndex(idx.n, line);
        long long n = static_cast<long long>(obj.arr->size());
        if (i < 0) i += n;
        if (i < 0 || i >= n) throw RuntimeError(line, "array index out of bounds (valid indices are 0 .. length-1, or negative from the end)");
        return (*obj.arr)[static_cast<size_t>(i)];
    }
    if (obj.kind == Value::Kind::Str) {
        if (idx.kind != Value::Kind::Num) throw RuntimeError(line, "string index must be a number");
        long long i = toIndex(idx.n, line);
        auto chars = utf8Chars(obj.s);
        long long n = static_cast<long long>(chars.size());
        if (i < 0) i += n;
        if (i < 0 || i >= n) throw RuntimeError(line, "string index out of bounds");
        return Value::Str(chars[static_cast<size_t>(i)]);
    }
    if (obj.kind == Value::Kind::Map) {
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
        if (obj.map->count("__set"))
            throw RuntimeError(line, "a set cannot be indexed — use contains(s, x) or repeat x in s");
        auto it = obj.map->find(idx.s);
        if (it == obj.map->end()) return Value::Nil();
        return it->second;
    }
    throw RuntimeError(line, "cannot index value of type " + typeName(obj));
}

static void indexSet(Value& obj, const Value& idx, const Value& val, int line) {
    if (obj.kind == Value::Kind::Tensor) {
        TensorData& t = *obj.tensor;
        if (t.shape.empty())
            throw RuntimeError(line, "a scalar tensor cannot be index-assigned");
        if (idx.kind != Value::Kind::Num) throw RuntimeError(line, "tensor index must be a number");
        long long i = toIndex(idx.n, line);
        long long n = t.shape[0];
        if (i < 0) i += n;
        if (i < 0 || i >= n)
            throw RuntimeError(line, "tensor index out of bounds for shape " +
                                         tensorShapeText(t.shape));
        long long block = tensorNumel(t.shape) / (n == 0 ? 1 : n);
        if (t.shape.size() == 1) {
            if (val.kind != Value::Kind::Num)
                throw RuntimeError(line, "assigning into a 1-D tensor expects a number, got " +
                                             typeName(val));
            t.data[static_cast<size_t>(i)] = val.n;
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
        if (idx.kind != Value::Kind::Num) throw RuntimeError(line, "array index must be a number");
        long long i = toIndex(idx.n, line);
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
        if (obj.map->count("__set"))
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
    Value* v = env->lookup(name);
    if (!v) throw RuntimeError(line, "undefined variable '" + name + "' — create it first with := (fixed) or <- (changeable)");
    return *v;
}

Value AssignExpr::eval(const EnvPtr& env, Interpreter& I) {
    std::string bop = op.substr(0, op.size() - 1);
    if (auto ve = dynamic_cast<VarExpr*>(target.get())) {
        Env* owner = env->owner(ve->name);
        if (!owner) throw RuntimeError(line, "undefined variable '" + ve->name + "' — create it first with := (fixed) or <- (changeable)");
        if (owner->consts.count(ve->name)) {
            throw RuntimeError(line, "cannot assign to immutable variable '" + ve->name + "'");
        }
        Value rhs = value->eval(env, I);
        Value& slot = owner->vars[ve->name];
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
        slot = applyBinary(bop, slot, rhs, line);
        return slot;
    }
    if (auto ie = dynamic_cast<IndexExpr*>(target.get())) {
        Value obj = ie->object->eval(env, I);
        Value idx = ie->index->eval(env, I);
        Value cur = indexGet(obj, idx, line);
        Value rhs = value->eval(env, I);
        Value nv = applyBinary(bop, cur, rhs, line);
        indexSet(obj, idx, nv, line);
        return nv;
    }
    throw RuntimeError(line, "invalid assignment target");
}

Value BinaryExpr::eval(const EnvPtr& env, Interpreter& I) {
    if (op == "&&") {
        Value l = left->eval(env, I);
        if (!truthy(l)) return Value::Bool(false);
        return Value::Bool(truthy(right->eval(env, I)));
    }
    if (op == "||") {
        Value l = left->eval(env, I);
        if (truthy(l)) return Value::Bool(true);
        return Value::Bool(truthy(right->eval(env, I)));
    }
    if (op == "??") {
        Value l = left->eval(env, I);
        if (!l.isNil()) return l;
        return right->eval(env, I);
    }
    Value l = left->eval(env, I);
    Value r = right->eval(env, I);
    return applyBinary(op, l, r, line);
}

Value UnaryExpr::eval(const EnvPtr& env, Interpreter& I) {
    Value v = operand->eval(env, I);
    if (op == "-") {
        if (v.kind == Value::Kind::Tensor)
            return tensorUnary(*v.tensor, 0, [](double x) { return -x; });
        if (v.kind != Value::Kind::Num) throw RuntimeError(line, "unary '-' expects a number or a tensor");
        return Value::Num(-v.n);
    }
    if (op == "!") return Value::Bool(!truthy(v));
    if (op == "~") {
        if (v.kind != Value::Kind::Num) throw RuntimeError(line, "unary '~' expects a number");
        return Value::Num(static_cast<double>(~toBitwiseInt(v.n, line, "~")));
    }
    throw RuntimeError(line, "unknown unary operator '" + op + "'");
}

Value CallExpr::eval(const EnvPtr& env, Interpreter& I) {
    Value calleeVal;
    Value methodSelf;
    bool hasSelf = false;
    // Method sugar: only if first param is named "self" (so import namespaces still work)
    if (auto fe = dynamic_cast<FieldExpr*>(this->callee.get())) {
        methodSelf = fe->object->eval(env, I);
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
    // Named args: resolve against function params
    bool anyNamed = false;
    for (const auto& a : args) if (!a.name.empty()) anyNamed = true;

    if (anyNamed && callee.kind == Value::Kind::Native &&
        !callee.native->paramNames.empty()) {
        // Enum variant constructor: S.R(h := 4, w := 3) must bind by
        // name. Names used to be ignored, so reordering silently
        // swapped the fields.
        const auto& names = callee.native->paramNames;
        std::vector<Value> vals(names.size());
        std::vector<bool> filled(names.size(), false);
        size_t positional = 0;
        for (const auto& a : args) {
            Value v = a.expr->eval(env, I);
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
        return I.call(callee, vals, line);
    }

    if (anyNamed && callee.kind == Value::Kind::Func) {
        auto fn = callee.func;
        std::vector<Value> vals(fn->params.size());
        std::vector<bool> filled(fn->params.size(), false);
        size_t positional = 0;
        for (const auto& a : args) {
            Value v = a.expr->eval(env, I);
            if (a.name.empty()) {
                while (positional < fn->params.size() && filled[positional]) positional++;
                if (positional >= fn->params.size())
                    throw RuntimeError(line, "too many arguments to '" + fn->name + "'");
                vals[positional] = v;
                filled[positional] = true;
                positional++;
            } else {
                bool found = false;
                for (size_t i = 0; i < fn->params.size(); i++) {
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
        for (size_t i = 0; i < fn->params.size(); i++) {
            if (!filled[i]) {
                if (fn->params[i].defaultValue) {
                    // defaults filled inside call — pass a sentinel by using call with partial
                    // Simpler: build args list only for filled + let call handle defaults
                } else {
                    throw RuntimeError(line, "missing argument '" + fn->params[i].name + "'");
                }
            }
        }
        // Build compact args vector matching param order for filled+defaults
        std::vector<Value> ordered;
        for (size_t i = 0; i < fn->params.size(); i++) {
            if (filled[i]) ordered.push_back(vals[i]);
            else break; // rest must be defaults trailing
        }
        // If holes exist before trailing defaults, error
        for (size_t i = 0; i < fn->params.size(); i++) {
            if (!filled[i] && !fn->params[i].defaultValue)
                throw RuntimeError(line, "missing argument '" + fn->params[i].name + "'");
            if (!filled[i] && fn->params[i].defaultValue) {
                // stop ordered at first default hole — call() fills defaults
                break;
            }
        }
        // Rebuild properly: pass all filled in order, call fills trailing defaults
        ordered.clear();
        for (size_t i = 0; i < fn->params.size(); i++) {
            if (filled[i]) ordered.push_back(vals[i]);
            else if (fn->params[i].defaultValue) {
                // don't push — call will eval default
                // but call expects leading required then trailing defaults by count
                // So we need to pass values for all leading params
                break;
            }
        }
        // Final approach: evaluate defaults here for missing
        ordered.clear();
        EnvPtr tmp = std::make_shared<Env>(fn->closure);
        for (size_t i = 0; i < fn->params.size(); i++) {
            if (filled[i]) {
                ordered.push_back(vals[i]);
                tmp->define(fn->params[i].name, vals[i], false);
            } else if (fn->params[i].defaultValue) {
                Value d = fn->params[i].defaultValue->eval(tmp, I);
                ordered.push_back(d);
                tmp->define(fn->params[i].name, d, false);
            } else {
                throw RuntimeError(line, "missing argument '" + fn->params[i].name + "'");
            }
        }
        return I.call(callee, ordered, line);
    }

    std::vector<Value> vals;
    if (hasSelf) vals.push_back(methodSelf);
    vals.reserve(vals.size() + args.size());
    for (const auto& a : args) vals.push_back(a.expr->eval(env, I));
    return I.call(callee, vals, line);
}

Value IndexExpr::eval(const EnvPtr& env, Interpreter& I) {
    Value obj = object->eval(env, I);
    Value idx = index->eval(env, I);
    return indexGet(obj, idx, line);
}

Value FieldExpr::eval(const EnvPtr& env, Interpreter& I) {
    Value obj = object->eval(env, I);
    if (obj.isNil()) {
        if (optional) return Value::Nil();
        throw RuntimeError(line, "cannot access field on nil");
    }
    if (obj.kind == Value::Kind::Map) {
        // Records, enum payloads and sets have a fixed shape: reading a
        // field they do not have is a typo, not nil. (Writing such a field
        // and reading an unknown enum variant already threw; a plain map
        // still returns nil for a missing key, and ?. still returns nil.)
        auto rit = obj.map->find("__record");
        auto tit = obj.map->find("__tag");
        bool isSet = obj.map->count("__set") > 0;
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
                    if (kv.first == "__enum") continue;
                    if (!variants.empty()) variants += ", ";
                    variants += kv.first;
                }
                throw RuntimeError(line, "enum '" + eit->second.s + "' has no variant '" + field +
                                          "' (variants: " + variants + ")");
            }
            if (rit != obj.map->end() && rit->second.kind == Value::Kind::Str) {
                std::string fields;
                for (const auto& kv : *obj.map) {
                    if (kv.first == "__record" || kv.first == "__record_id") continue;
                    if (!fields.empty()) fields += ", ";
                    fields += kv.first;
                }
                throw RuntimeError(line, "record '" + rit->second.s + "' has no field '" + field +
                                          "' (fields: " + fields + ")");
            }
            if (tit != obj.map->end() && tit->second.kind == Value::Kind::Str) {
                std::string fields;
                for (const auto& kv : *obj.map) {
                    if (kv.first == "__tag") continue;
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
    if (obj.kind == Value::Kind::Tensor) {
        const TensorData& t = *obj.tensor;
        if (field == "shape") {
            auto arr = std::make_shared<std::vector<Value>>();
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
    throw RuntimeError(line, "cannot access field on type " + typeName(obj));
}

Value SliceExpr::eval(const EnvPtr& env, Interpreter& I) {
    Value obj = object->eval(env, I);
    long long stepVal = 1;
    if (step) {
        Value stv = step->eval(env, I);
        if (stv.kind != Value::Kind::Num) throw RuntimeError(line, "slice step must be number");
        if (!std::isfinite(stv.n))
            throw RuntimeError(line, "slice step must be a finite number");
        stepVal = stv.n > 4e18 ? 4000000000000000000LL
                : stv.n < -4e18 ? -4000000000000000000LL
                : static_cast<long long>(stv.n);
        if (stepVal == 0) throw RuntimeError(line, "slice step cannot be 0");
    }
    auto resolve = [&](ExprPtr& ep, long long def, long long n) -> long long {
        if (!ep) return def;
        Value v = ep->eval(env, I);
        if (v.kind != Value::Kind::Num) throw RuntimeError(line, "slice index must be number");
        if (!std::isfinite(v.n))
            throw RuntimeError(line, "slice index must be a finite number");
        // Clamp instead of casting: [1,2,3][0:1e20] is the whole list,
        // not [] from an overflowing cast.
        long long i = v.n > 4e18 ? 4000000000000000000LL
                    : v.n < -4e18 ? -4000000000000000000LL
                    : static_cast<long long>(v.n);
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
        auto out = std::make_shared<std::vector<Value>>();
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
    auto traitIt = I.traits.find(this->typeName);
    if (traitIt != I.traits.end()) {
        if (v.kind != Value::Kind::Map) return Value::Bool(false);
        auto rit = v.map->find("__record");
        if (rit == v.map->end() || rit->second.kind != Value::Kind::Str)
            return Value::Bool(false);
        auto implIt = I.traitImpls.find(this->typeName);
        if (implIt == I.traitImpls.end() || !implIt->second.count(rit->second.s))
            return Value::Bool(false);
        for (const auto& sig : traitIt->second) {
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
        auto rtIt = I.recordTypes.find(this->typeName);
        if (rtIt != I.recordTypes.end() && v.kind == Value::Kind::Map) {
            auto rit = v.map->find("__record");
            if (rit != v.map->end() && rit->second.kind == Value::Kind::Str &&
                rit->second.s == this->typeName) {
                auto idIt = v.map->find("__record_id");
                if (idIt != v.map->end() && idIt->second.kind == Value::Kind::Num &&
                    idIt->second.n != static_cast<double>(rtIt->second->id))
                    return Value::Bool(false);
            }
        }
    }

    std::string actual = ::typeName(v);
    if (actual == this->typeName) return Value::Bool(true);
    if (this->typeName == "array" && actual == "arr") return Value::Bool(true);
    if (this->typeName == "function" && actual == "fn") return Value::Bool(true);

    if (v.kind == Value::Kind::Map) {
        if (v.map->count("__set") && this->typeName == "set")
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
                                     "set", "range", "fn", "function", "nil", "any", "tensor"};
    bool known = false;
    for (const char* b : builtins) if (this->typeName == b) known = true;
    if (!known && I.recordTypes.count(this->typeName)) known = true;
    if (!known && I.traits.count(this->typeName)) known = true;
    if (!known && env->lookup(this->typeName)) known = true;
    if (!known) {
        std::string base = this->typeName.substr(0, this->typeName.find('.'));
        if (base != this->typeName && (I.recordTypes.count(base) || env->lookup(base))) known = true;
    }
    if (!known)
        throw RuntimeError(line, "unknown type '" + this->typeName + "' in 'is' check — built-in types are " +
                                     "num, str, bool, arr, map, set, range, fn, nil, tensor (or a record/enum you declared); " +
                                     "check the spelling");
    return Value::Bool(false);
}

Value StringInterpExpr::eval(const EnvPtr& env, Interpreter& I) {
    std::string out;
    for (const auto& p : parts) {
        if (p.isLiteral) out += p.text;
        else out += p.expr->eval(env, I).toString(false);
    }
    return Value::Str(out);
}

Value RangeExpr::eval(const EnvPtr& env, Interpreter& I) {
    Value s = start->eval(env, I);
    Value e = end->eval(env, I);
    if (s.kind != Value::Kind::Num || e.kind != Value::Kind::Num)
        throw RuntimeError(line, "range bounds must be numbers");
    double st = 1.0;
    if (step) {
        Value sv = step->eval(env, I);
        if (sv.kind != Value::Kind::Num) throw RuntimeError(line, "range step must be a number");
        st = sv.n;
    }
    if (st == 0.0) throw RuntimeError(line, "range step cannot be 0");
    if (!std::isfinite(s.n) || !std::isfinite(e.n) || !std::isfinite(st)) throw RuntimeError(line, "range bounds must be finite");
    return Value::Range(s.n, e.n, inclusive, st);
}

Value PipeExpr::eval(const EnvPtr& env, Interpreter& I) {
    Value leftVal = left->eval(env, I);
    // If right is a call, prepend leftVal to its arguments
    if (auto call = dynamic_cast<CallExpr*>(right.get())) {
        Value callee = call->callee->eval(env, I);
        std::vector<Value> args;
        args.push_back(leftVal);
        for (const auto& a : call->args) args.push_back(a.expr->eval(env, I));
        return I.call(callee, args, line);
    }
    // Otherwise treat right as a function and call it with leftVal
    Value fn = right->eval(env, I);
    std::vector<Value> args{leftVal};
    return I.call(fn, args, line);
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
        case PKind::Array: {
            if (v.kind != Value::Kind::Arr) return false;
            const auto& arr = *v.arr;
            if (!rest.empty()) {
                if (arr.size() < elems.size()) return false;
                for (size_t i = 0; i < elems.size(); i++) {
                    if (!elems[i].match(arr[i], binds)) return false;
                }
                auto restArr = std::make_shared<std::vector<Value>>();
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
static void validatePattern(const Pattern& p, Interpreter& I) {
    if (p.kind == Pattern::PKind::EnumData) {
        size_t dot = p.enumTag.find('.');
        std::string enumName = p.enumTag.substr(0, dot);
        std::string variant = dot == std::string::npos ? "" : p.enumTag.substr(dot + 1);
        auto eit = I.enumTypes.find(enumName);
        if (eit == I.enumTypes.end())
            throw RuntimeError(p.line, "unknown enum '" + enumName +
                               "' in match pattern '" + p.enumTag +
                               "' — declare the enum first and check the spelling");
        auto vit = eit->second.find(variant);
        if (vit == eit->second.end()) {
            std::string known;
            for (const auto& kv : eit->second) {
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
    for (const auto& e : p.elems) validatePattern(e, I);
    for (const auto& e : p.mapEntries) validatePattern(e.second, I);
}

Value MatchExpr::eval(const EnvPtr& env, Interpreter& I) {
    for (const auto& arm : arms) validatePattern(arm.pat, I);
    Value subj = subject->eval(env, I);
    for (const auto& arm : arms) {
        EnvPtr binds = std::make_shared<Env>(env);
        if (!arm.pat.match(subj, binds)) continue;
        if (arm.guard) {
            try {
                if (!truthy(arm.guard->eval(binds, I))) continue;
            } catch (const RuntimeError& e) {
                // A guard that cannot compare its value (n < 0 when n is
                // a list, examples/12) means "this arm does not match".
                // Real mistakes — an undefined name, a failed call —
                // must surface, not silently skip to the next arm.
                std::string msg = e.what();
                bool typeMismatch =
                    msg.rfind("operator ", 0) == 0 ||
                    msg.find("expects") != std::string::npos ||
                    msg.find("cannot index") != std::string::npos ||
                    msg.find("cannot access field") != std::string::npos ||
                    msg.find("cannot call") != std::string::npos ||
                    msg.find("cannot iterate") != std::string::npos ||
                    msg.find("with nil") != std::string::npos;
                if (!typeMismatch) throw;
                continue;
            }
        }
        if (arm.blockBody) return arm.blockBody->exec(binds, I);
        if (arm.body) return arm.body->eval(binds, I);
        return Value::Nil();
    }
    throw RuntimeError(line, "no matching arm in match — add a final _ => ... arm to cover remaining cases");
}

Value ArrayExpr::eval(const EnvPtr& env, Interpreter& I) {
    auto v = std::make_shared<std::vector<Value>>();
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
                for (double k = 0; k < count; k += 1)
                    v->push_back(Value::Num(val.rangeStart + k * step));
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
            } else {
                throw RuntimeError(line, "spread expects array, range or tensor");
            }
        } else {
            v->push_back(val);
        }
    }
    return Value::Arr(v);
}

Value MapExpr::eval(const EnvPtr& env, Interpreter& I) {
    auto m = std::make_shared<std::map<std::string, Value>>();
    for (const auto& p : pairs) {
        Value k = p.first->eval(env, I);
        if (k.kind != Value::Kind::Str) throw RuntimeError(line, "map keys must be strings");
        (*m)[k.s] = p.second->eval(env, I);
    }
    return Value::Map(m);
}

Value LambdaExpr::eval(const EnvPtr& env, Interpreter& I) {
    auto fn = std::make_shared<Function>();
    if (!I.fileStack.empty()) fn->sourceFile = I.fileStack.back();
    fn->name = "<lambda>";
    fn->params = params;
    fn->returnType = returnType;
    fn->body = body;
    fn->closure = env;
    return Value::Func(fn);
}

Value TernaryExpr::eval(const EnvPtr& env, Interpreter& I) {
    if (truthy(cond->eval(env, I))) return thenE->eval(env, I);
    return elseE->eval(env, I);
}

// ---------------------------------------------------------------------------
// Statement execution
// ---------------------------------------------------------------------------
Value BlockStmt::exec(const EnvPtr& env, Interpreter& I) {
    // line == -1 means flat block (destructuring) — share parent env
    if (line == -1) {
        for (const auto& s : stmts) s->exec(env, I);
        return Value::Nil();
    }
    EnvPtr child = std::make_shared<Env>(env);
    size_t deferMark = I.defers.size();
    // Run every defer (LIFO), even if one throws: a failing defer must
    // never stop the others, and its error must never vanish silently.
    // Returns the first defer error, if any, for the caller to throw.
    auto runDefers = [&]() -> std::exception_ptr {
        std::exception_ptr firstError = nullptr;
        while (I.defers.size() > deferMark) {
            auto d = I.defers.back();
            I.defers.pop_back();
            try { d.second->exec(d.first, I); }
            catch (...) { if (!firstError) firstError = std::current_exception(); }
        }
        return firstError;
    };
    try {
        for (const auto& s : stmts) s->exec(child, I);
    } catch (const ReturnSignal&) {
        // Returning is not an error: a defer error replaces the return.
        if (auto e = runDefers()) std::rethrow_exception(e);
        throw;
    } catch (const BreakSignal&) {
        if (auto e = runDefers()) std::rethrow_exception(e);
        throw;
    } catch (const ContinueSignal&) {
        if (auto e = runDefers()) std::rethrow_exception(e);
        throw;
    } catch (const RuntimeError& orig) {
        // An error is already in flight: keep it (it is the root cause),
        // but do not silently drop a defer failure either — name it.
        if (auto e = runDefers()) {
            std::string extra;
            try { std::rethrow_exception(e); }
            catch (const RuntimeError& de) { extra = de.what(); }
            catch (const ErrorSignal& de) { extra = de.value.toString(false); }
            catch (...) { extra = "unknown error"; }
            throw RuntimeError(orig.line, std::string(orig.what()) +
                               " (also, a defer failed: " + extra + ")");
        }
        throw;
    } catch (...) {
        runDefers();
        throw;
    }
    if (auto e = runDefers()) std::rethrow_exception(e);
    return Value::Nil();
}

Value ExprStmt::exec(const EnvPtr& env, Interpreter& I) {
    return expr->eval(env, I);
}

Value BindStmt::exec(const EnvPtr& env, Interpreter& I) {
    Value v = value->eval(env, I);
    checkType(v, type, line);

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
        Value obj = ie->object->eval(env, I);
        Value idx = ie->index->eval(env, I);
        indexSet(obj, idx, v, line);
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
        if (rit != obj.map->end() && rit->second.kind == Value::Kind::Str) {
            auto rt = I.recordTypes.find(rit->second.s);
            if (rt != I.recordTypes.end()) {
                bool declared = false;
                for (const auto& df : rt->second->fields) {
                    if (df.first == fe->field) { declared = true; checkType(v, df.second, line); }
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
            if (obj.map->count("__set"))
                throw RuntimeError(line, "a set has no fields to assign — use set_add(s, x) / set_remove(s, x)");
            auto eit = obj.map->find("__enum");
            if (eit != obj.map->end() && eit->second.kind == Value::Kind::Str)
                throw RuntimeError(line, "enum '" + eit->second.s + "' cannot be changed — its variants are fixed");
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
        long long s = 0, e = n;
        if (se->start) {
            Value sv = se->start->eval(env, I);
            if (sv.kind != Value::Kind::Num) throw RuntimeError(line, "slice start must be number");
            s = static_cast<long long>(sv.n);
            if (s < 0) s += n;
        }
        if (se->end) {
            Value ev = se->end->eval(env, I);
            if (ev.kind != Value::Kind::Num) throw RuntimeError(line, "slice end must be number");
            e = static_cast<long long>(ev.n);
            if (e < 0) e += n;
        }
        if (s < 0) s = 0;
        if (e > n) e = n;
        if (s > e) s = e;
        // Rebuild array: prefix + replacement + suffix
        auto out = std::make_shared<std::vector<Value>>();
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
    while (truthy(cond->eval(env, I))) {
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
    if (sv.kind != Value::Kind::Num || ev.kind != Value::Kind::Num) {
        throw RuntimeError(line, "range bounds must be numbers");
    }
    double s = sv.n, e = ev.n;
    double st = 1.0;
    if (step) {
        Value stv = step->eval(env, I);
        if (stv.kind != Value::Kind::Num) throw RuntimeError(line, "range step must be a number");
        st = stv.n;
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
        EnvPtr iter = std::make_shared<Env>(env);
        iter->define(var, Value::Num(i), false);
        try {
            body->exec(iter, I);
        } catch (const BreakSignal&) {
            break;
        } catch (const ContinueSignal&) {
            continue;
        }
    }
    return Value::Nil();
}

Value ForEachStmt::exec(const EnvPtr& env, Interpreter& I) {
    Value it = iterable->eval(env, I);

    auto runBody = [&](EnvPtr iter) {
        try {
            body->exec(iter, I);
            return true; // continue
        } catch (const BreakSignal&) {
            return false;
        } catch (const ContinueSignal&) {
            return true;
        }
    };

    if (it.kind == Value::Kind::Arr) {
        std::vector<Value> snapshot = *it.arr;
        for (const auto& v : snapshot) {
            EnvPtr iter = std::make_shared<Env>(env);
            if (!destructure.empty()) {
                if (v.kind == Value::Kind::Arr) {
                    for (size_t i = 0; i < destructure.size(); i++) {
                        Value el = (i < v.arr->size()) ? (*v.arr)[i] : Value::Nil();
                        iter->define(destructure[i], el, false);
                    }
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
    if (it.kind == Value::Kind::Map && it.map->count("__set")) {
        std::vector<Value> snapshot;
        for (const auto& kv : *it.map) {
            if (kv.first.size() >= 2 && kv.first[0] == '_' && kv.first[1] == '_') continue;
            snapshot.push_back(kv.second);
        }
        for (const auto& v : snapshot) {
            EnvPtr iter = std::make_shared<Env>(env);
            if (!destructure.empty()) {
                if (v.kind == Value::Kind::Arr) {
                    for (size_t i = 0; i < destructure.size(); i++) {
                        Value el = (i < v.arr->size()) ? (*v.arr)[i] : Value::Nil();
                        iter->define(destructure[i], el, false);
                    }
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
            snapshot.push_back(kv);
        }
        for (const auto& kv : snapshot) {
            EnvPtr iter = std::make_shared<Env>(env);
            if (!destructure.empty()) {
                if (destructure.size() >= 1) iter->define(destructure[0], Value::Str(kv.first), false);
                if (destructure.size() >= 2) iter->define(destructure[1], kv.second, false);
                for (size_t i = 2; i < destructure.size(); i++)
                    iter->define(destructure[i], Value::Nil(), false);
            } else {
                auto pair = std::make_shared<std::vector<Value>>();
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
            EnvPtr iter = std::make_shared<Env>(env);
            iter->define(var, Value::Num(it.rangeStart + k * step), false);
            try {
                body->exec(iter, I);
            } catch (const BreakSignal&) {
                break;
            } catch (const ContinueSignal&) {
                continue;
            }
        }
        return Value::Nil();
    }

    if (it.kind == Value::Kind::Str) {
        for (const auto& c : utf8Chars(it.s)) {
            EnvPtr iter = std::make_shared<Env>(env);
            iter->define(var, Value::Str(c), false);
            try {
                body->exec(iter, I);
            } catch (const BreakSignal&) {
                break;
            } catch (const ContinueSignal&) {
                continue;
            }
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
            EnvPtr iter = std::make_shared<Env>(env);
            iter->define(var, Value::Str(k), false);
            try {
                body->exec(iter, I);
            } catch (const BreakSignal&) {
                break;
            } catch (const ContinueSignal&) {
                continue;
            }
        }
        return Value::Nil();
    }

    if (it.kind == Value::Kind::Tensor) {
        const TensorData& t = *it.tensor;
        if (t.shape.empty())
            throw RuntimeError(line, "cannot iterate over a scalar tensor");
        long long n = t.shape[0];
        long long block = tensorNumel(t.shape) / (n == 0 ? 1 : n);
        for (long long i = 0; i < n; i++) {
            EnvPtr iter = std::make_shared<Env>(env);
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

    throw RuntimeError(line, "cannot iterate over value of type " + typeName(it));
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
    auto fn = std::make_shared<Function>();
    fn->name = name;
    fn->params = params;
    fn->returnType = returnType;
    fn->body = body;
    fn->closure = env;
    if (!I.fileStack.empty()) fn->sourceFile = I.fileStack.back();
    env->define(name, Value::Func(fn), true);
    env->declKinds[name] = "function";
    return Value::Nil();
}

Value ReturnStmt::exec(const EnvPtr& env, Interpreter& I) {
    Value v = value ? value->eval(env, I) : Value::Nil();
    throw ReturnSignal{v};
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
    I.defers.push_back({env, body});
    return Value::Nil();
}

Value ThrowStmt::exec(const EnvPtr& env, Interpreter& I) {
    throw ErrorSignal{value->eval(env, I), line};
}

Value TryCatchStmt::exec(const EnvPtr& env, Interpreter& I) {
    try {
        return tryBlock->exec(env, I);
    } catch (const ErrorSignal& e) {
        I.errorStack.clear();
        auto local = std::make_shared<Env>(env);
        if (!catchVar.empty()) local->define(catchVar, e.value, true);
        return catchBlock->exec(local, I);
    } catch (const RuntimeError& e) {
        I.errorStack.clear();
        auto local = std::make_shared<Env>(env);
        if (!catchVar.empty()) local->define(catchVar, Value::Str(e.what()), true);
        return catchBlock->exec(local, I);
    }
}

Value RecordDeclStmt::exec(const EnvPtr& env, Interpreter& I) {
    checkDeclaration(env, name, "record", line);
    auto rt = std::make_shared<RecordType>();
    rt->name = name;
    rt->id = I.nextRecordId++;
    rt->fields = fields;
    for (auto& fn : methods) rt->methods.push_back({fn->name, fn});
    I.recordTypes[name] = rt;
    // Redeclaring a record replaces the type, so earlier trait impls for
    // the old shape no longer count for `x is Trait`.
    for (auto& kv : I.traitImpls) kv.second.erase(name);
    env->define(name, Value::Str(name), true);
    env->declKinds[name] = "record";
    return Value::Nil();
}

Value EnumDeclStmt::exec(const EnvPtr& env, Interpreter& I) {
    checkDeclaration(env, name, "enum", line);
    auto& registry = I.enumTypes[name];
    registry.clear();
    for (const auto& vd : variants) registry[vd.name] = vd.fields;
    auto m = std::make_shared<std::map<std::string, Value>>();
    (*m)["__enum"] = Value::Str(name);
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
            nf->fn = [fieldNames, tagCopy](std::vector<Value>& args) -> Value {
                if (args.size() != fieldNames.size())
                    throw RuntimeError(0, "enum variant '" + tagCopy + "' expects " +
                        std::to_string(fieldNames.size()) + " argument(s)");
                auto mm = std::make_shared<std::map<std::string, Value>>();
                (*mm)["__tag"] = Value::Str(tagCopy);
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
    I.traits[name] = methods;
    I.traitImpls.erase(name); // redeclared trait: old impls were checked against the old shape
    env->define(name, Value::Str(name), true);
    env->declKinds[name] = "trait";
    return Value::Nil();
}

Value ImplStmt::exec(const EnvPtr& env, Interpreter& I) {
    (void)env;
    auto it = I.recordTypes.find(typeName);
    if (it == I.recordTypes.end()) {
        throw RuntimeError(line, "impl for unknown record type '" + typeName + "' — declare the record first");
    }
    if (!traitName.empty()) {
        auto tt = I.traits.find(traitName);
        if (tt == I.traits.end()) {
            throw RuntimeError(line, "unknown trait '" + traitName + "'");
        }
        // Check all trait methods are implemented
        for (const auto& sig : tt->second) {
            bool found = false;
            for (const auto& m : methods) if (m->name == sig.name) { found = true; break; }
            if (!found)
                throw RuntimeError(line, "impl " + traitName + " for " + typeName +
                    " missing method '" + sig.name + "'");
        }
    }
    for (auto& fn : methods) {
        // Ensure first param is self
        if (fn->params.empty() || fn->params[0].name != "self") {
            Param selfP; selfP.name = "self";
            fn->params.insert(fn->params.begin(), selfP);
        }
        it->second->methods.push_back({fn->name, fn});
    }
    if (!traitName.empty()) I.traitImpls[traitName].insert(typeName);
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
            env->define(n, *v, true);
        }
    } else if (!asName.empty()) {
        auto m = std::make_shared<std::map<std::string, Value>>();
        for (const auto& kv : mod->vars) {
            if (!kv.first.empty() && kv.first[0] == '_') continue;
            (*m)[kv.first] = kv.second;
        }
        env->define(asName, Value::Map(m), true);
    } else {
        for (const auto& kv : mod->vars) {
            if (!kv.first.empty() && kv.first[0] == '_') continue;
            env->define(kv.first, kv.second, true);
        }
    }
    return Value::Nil();
}

Value RecordConstructExpr::eval(const EnvPtr& env, Interpreter& I) {
    auto it = I.recordTypes.find(typeName);
    if (it == I.recordTypes.end()) {
        throw RuntimeError(line, "unknown record type '" + typeName + "'");
    }
    auto m = std::make_shared<std::map<std::string, Value>>();
    (*m)["__record"] = Value::Str(typeName);
    (*m)["__record_id"] = Value::Num(static_cast<double>(it->second->id));
    for (const auto& f : fields) {
        bool declared = false;
        for (const auto& df : it->second->fields) if (df.first == f.first) declared = true;
        if (!declared)
            throw RuntimeError(line, "record '" + typeName + "' has no field '" + f.first + "'");
        if (m->count(f.first))
            throw RuntimeError(line, "record '" + typeName + "' field '" + f.first + "' was given more than once");
        (*m)[f.first] = f.second->eval(env, I);
    }
    for (const auto& df : it->second->fields) {
        auto fit = m->find(df.first);
        if (fit == m->end())
            throw RuntimeError(line, "record '" + typeName + "' is missing field '" + df.first + "'");
        checkType(fit->second, df.second, line);
    }
    // Attach methods (shared Function objects; call uses method-self sugar when first param is self)
    for (const auto& meth : it->second->methods) {
        auto fv = std::make_shared<Function>(*meth.second);
        fv->closure = env;
        (*m)[meth.first] = Value::Func(fv);
    }
    return Value::Map(m);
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

Value Interpreter::call(const Value& callee, std::vector<Value>& args, int line) {
    if (callee.kind == Value::Kind::Native) {
        try {
            return callee.native->fn(args);
        } catch (const RuntimeError& e) {
            // Builtins do not know the caller's line; attach it here so
            // every error points at the line that caused it.
            if (e.line == 0) throw RuntimeError(line, e.what());
            throw;
        }
    }
    if (callee.kind != Value::Kind::Func) {
        throw RuntimeError(line, "cannot call a value of type " + typeName(callee) + " (need a function)");
    }

    auto fn = callee.func;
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
    {
        bool seenDefault = false;
        for (const auto& p : fn->params) {
            if (p.defaultValue) seenDefault = true;
            else if (seenDefault)
                throw RuntimeError(line, "function '" +
                    (fn->name.empty() ? std::string("<lambda>") : fn->name) +
                    "' has parameter '" + p.name + "' without a default after a parameter " +
                    "with a default — defaults must come last");
        }
    }
    // Count required (no default) params
    size_t required = 0;
    for (const auto& p : fn->params) {
        if (!p.defaultValue) required++;
        else break; // defaults must be trailing
    }
    if (args.size() < required || args.size() > fn->params.size()) {
        throw RuntimeError(line, "function '" + fn->name + "' expects " +
                                    std::to_string(required) +
                                    (required < fn->params.size() ? " to " + std::to_string(fn->params.size()) : "") +
                                    " arguments, got " + std::to_string(args.size()));
    }

    EnvPtr callEnv = std::make_shared<Env>(fn->closure);
    for (size_t i = 0; i < fn->params.size(); i++) {
        Value argVal;
        if (i < args.size()) {
            argVal = args[i];
        } else if (fn->params[i].defaultValue) {
            argVal = fn->params[i].defaultValue->eval(callEnv, *this);
        } else {
            throw RuntimeError(line, "missing argument '" + fn->params[i].name + "'");
        }
        checkType(argVal, fn->params[i].type, line);
        callEnv->define(fn->params[i].name, argVal, false);
    }

    DepthGuard guard(depth);
    if (depth > maxDepth) throw RuntimeError(line, "maximum call depth exceeded (limit " + std::to_string(maxDepth) + ")");
    callStack.push_back((fn->name.empty() ? std::string("<lambda>") : fn->name) + " (line " + std::to_string(line) + ")");

    Value result = Value::Nil();
    try {
        if (fn->body) fn->body->exec(callEnv, *this);
    } catch (const ReturnSignal& r) {
        result = r.value;
    } catch (const BreakSignal&) {
        callStack.pop_back();
        throw RuntimeError(line, "'stop'/'bail' only works inside a loop or repeat");
    } catch (const ContinueSignal&) {
        callStack.pop_back();
        throw RuntimeError(line, "'next'/'skip' only works inside a loop or repeat");
    } catch (const RuntimeError& e) {
        if (errorStack.empty()) errorStack = callStack;
        callStack.pop_back();
        // An error inside a module function used to be reported against
        // the import line in the main file. Keep the call-site line and
        // name the module file and its line in the message.
        if (!fn->sourceFile.empty() &&
            std::string(e.what()).find(fn->sourceFile) == std::string::npos)
            throw RuntimeError(line, std::string(e.what()) + " (inside " +
                               fn->sourceFile + " line " +
                               std::to_string(e.line) + ")");
        throw;
    } catch (...) {
        if (errorStack.empty()) errorStack = callStack;
        callStack.pop_back();
        throw;
    }

    callStack.pop_back();
    checkType(result, fn->returnType, line, true);
    return result;
}

void Interpreter::run(const std::vector<StmtPtr>& program) {
    try {
        for (const auto& s : program) s->exec(global, *this);
    } catch (const ReturnSignal&) {
        throw RuntimeError(0, "'->' (return) only works inside a function");
    } catch (const BreakSignal&) {
        throw RuntimeError(0, "'stop'/'bail' only works inside a loop or repeat");
    } catch (const ContinueSignal&) {
        throw RuntimeError(0, "'next'/'skip' only works inside a loop or repeat");
    }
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

Interpreter::Interpreter() : rng(std::random_device{}()) {
    builtins = std::make_shared<Env>();
    global = std::make_shared<Env>(builtins);

    auto def = [&](const std::string& name,
                   std::function<Value(std::vector<Value>&)> f) {
        auto nf = std::make_shared<NativeFunction>();
        nf->fn = std::move(f);
        builtins->define(name, Value::Native(nf), true);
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
            // Sets store a "__set" marker; records store "__record" — don't count markers
            size_t n = v.map->size();
            if (v.map->count("__set")) n--;
            if (v.map->count("__record")) n--;
            if (v.map->count("__record_id")) n--;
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
        throw RuntimeError(0, "len expects a string, array, map, set, range, or tensor");
    });

    def("type", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1) throw RuntimeError(0, "type expects 1 argument");
        const Value& v = args[0];
        if (v.kind == Value::Kind::Map && v.map->count("__set")) return Value::Str("set");
        if (v.kind == Value::Kind::Map && v.map->count("__record")) {
            auto it = v.map->find("__record");
            if (it != v.map->end() && it->second.kind == Value::Kind::Str)
                return Value::Str(it->second.s);
        }
        if (v.kind == Value::Kind::Map && v.map->count("__tag")) {
            auto it = v.map->find("__tag");
            if (it != v.map->end() && it->second.kind == Value::Kind::Str)
                return Value::Str(it->second.s);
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

    // Soft conversion: returns nil instead of throwing on failure
    def("try_num", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1) throw RuntimeError(0, "try_num expects 1 argument");
        const Value& v = args[0];
        if (v.kind == Value::Kind::Num) return v;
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
        int d = static_cast<int>(args[0].n);
        if (d < 8) d = 8;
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
        auto arr = std::make_shared<std::vector<Value>>();
        if (g_activeInterp)
            for (const auto& f : g_activeInterp->callStack)
                arr->push_back(Value::Str(f));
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
        auto out = std::make_shared<std::vector<Value>>();
        for (const auto& kv : *args[0].map) out->push_back(Value::Str(kv.first));
        return Value::Arr(out);
    });

    def("values", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Map)
            throw RuntimeError(0, "values expects a map");
        auto out = std::make_shared<std::vector<Value>>();
        for (const auto& kv : *args[0].map) out->push_back(kv.second);
        return Value::Arr(out);
    });

    def("has", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Map || args[1].kind != Value::Kind::Str)
            throw RuntimeError(0, "has expects a map and a string key");
        return Value::Bool(args[0].map->count(args[1].s) > 0);
    });

    def("sum", [](std::vector<Value>& args) -> Value {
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
        if (args.size() != 1 || args[0].kind != Value::Kind::Arr)
            throw RuntimeError(0, "sum expects an array or a tensor");
        double total = 0.0;
        for (const auto& v : *args[0].arr) {
            if (v.kind != Value::Kind::Num)
                throw RuntimeError(0, "sum expects an array of numbers");
            total += v.n;
        }
        return Value::Num(total);
    });

    def("map", [this](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Arr)
            throw RuntimeError(0, "map expects an array and a function");
        std::vector<Value> snapshot = *args[0].arr;
        auto out = std::make_shared<std::vector<Value>>();
        out->reserve(snapshot.size());
        for (auto& v : snapshot) {
            std::vector<Value> a{v};
            out->push_back(call(args[1], a, 0));
        }
        return Value::Arr(out);
    });

    def("filter", [this](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Arr)
            throw RuntimeError(0, "filter expects an array and a function");
        std::vector<Value> snapshot = *args[0].arr;
        auto out = std::make_shared<std::vector<Value>>();
        for (auto& v : snapshot) {
            std::vector<Value> a{v};
            if (truthy(call(args[1], a, 0))) out->push_back(v);
        }
        return Value::Arr(out);
    });

    def("reduce", [this](std::vector<Value>& args) -> Value {
        if (args.size() != 3 || args[0].kind != Value::Kind::Arr)
            throw RuntimeError(0, "reduce expects an array, a function, and an initial value");
        Value acc = args[2];
        std::vector<Value> snapshot = *args[0].arr;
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
        auto out = std::make_shared<std::vector<Value>>();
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
            args[1].kind != Value::Kind::Num || args[2].kind != Value::Kind::Num)
            throw RuntimeError(0, "substr expects a string, start, and length");
        if (!std::isfinite(args[1].n) || !std::isfinite(args[2].n))
            throw RuntimeError(0, "substr start and length must be finite numbers");
        auto clampLL = [](double d) {
            return d > 4e18 ? 4000000000000000000LL
                 : d < -4e18 ? -4000000000000000000LL
                 : static_cast<long long>(d);
        };
        long long start = clampLL(args[1].n);
        long long len = clampLL(args[2].n);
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
            if (args.size() != 1 || args[0].kind != Value::Kind::Num)
                throw RuntimeError(0, nm + " expects a number or a tensor");
            return Value::Num(fn(args[0].n));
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
        if (args.size() != 2 || args[0].kind != Value::Kind::Num || args[1].kind != Value::Kind::Num)
            throw RuntimeError(0, "pow expects 2 numbers");
        return Value::Num(std::pow(args[0].n, args[1].n));
    });

    def("atan2", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Num || args[1].kind != Value::Kind::Num)
            throw RuntimeError(0, "atan2 expects 2 numbers");
        return Value::Num(std::atan2(args[0].n, args[1].n));
    });

    def("min", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Num || args[1].kind != Value::Kind::Num)
            throw RuntimeError(0, "min expects 2 numbers");
        return Value::Num(std::min(args[0].n, args[1].n));
    });

    def("max", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Num || args[1].kind != Value::Kind::Num)
            throw RuntimeError(0, "max expects 2 numbers");
        return Value::Num(std::max(args[0].n, args[1].n));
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
            if (args[0].map->count("__set")) {
                return Value::Bool(args[0].map->count(setKey(args[1])) > 0);
            }
            if (args[1].kind == Value::Kind::Str)
                return Value::Bool(args[0].map->count(args[1].s) > 0);
            return Value::Bool(false);
        }
        throw RuntimeError(0, "contains expects an array, string, map, or set");
    });

    def("sorted", [this](std::vector<Value>& args) -> Value {
        if (args.empty() || args.size() > 2 || args[0].kind != Value::Kind::Arr)
            throw RuntimeError(0, "sorted expects an array and an optional compare function");
        auto out = std::make_shared<std::vector<Value>>(*args[0].arr);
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
                if (v.kind != Value::Kind::Num && v.kind != Value::Kind::Str)
                    throw RuntimeError(0, "sorted expects all numbers or all strings (got " + typeName(v) + ") — pass a compare function for other values");
                if (v.kind != (*out)[0].kind)
                    throw RuntimeError(0, "sorted cannot mix numbers and strings — pass a compare function to define the order");
            }
            std::sort(out->begin(), out->end(), [](const Value& a, const Value& b) {
                if (a.kind == Value::Kind::Num) return a.n < b.n;
                return a.s < b.s;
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
        auto out = std::make_shared<std::vector<Value>>(*args[0].arr);
        std::reverse(out->begin(), out->end());
        return Value::Arr(out);
    });

    def("any", [this](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Arr)
            throw RuntimeError(0, "any expects (array, fn)");
        for (auto& v : *args[0].arr) {
            std::vector<Value> a{v};
            if (truthy(call(args[1], a, 0))) return Value::Bool(true);
        }
        return Value::Bool(false);
    });

    def("all", [this](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Arr)
            throw RuntimeError(0, "all expects (array, fn)");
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
        auto out = std::make_shared<std::vector<Value>>();
        for (size_t i = 0; i < n; i++) {
            auto pair = std::make_shared<std::vector<Value>>();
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
        auto out = std::make_shared<std::vector<Value>>();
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
        auto m = std::make_shared<std::map<std::string, Value>>();
        (*m)["__set"] = Value::Bool(true);
        for (auto& a : args) {
            (*m)[setKey(a)] = a;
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
        (*args[0].map)[setKey(args[1])] = args[1];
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
            !args[0].map->count("__set") || !args[1].map->count("__set"))
            throw RuntimeError(0, "union expects two sets");
        auto m = std::make_shared<std::map<std::string, Value>>(*args[0].map);
        for (const auto& kv : *args[1].map) (*m)[kv.first] = kv.second;
        (*m)["__set"] = Value::Bool(true);
        return Value::Map(m);
    });
    def("intersect", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Map || args[1].kind != Value::Kind::Map ||
            !args[0].map->count("__set") || !args[1].map->count("__set"))
            throw RuntimeError(0, "intersect expects two sets");
        auto m = std::make_shared<std::map<std::string, Value>>();
        (*m)["__set"] = Value::Bool(true);
        for (const auto& kv : *args[0].map) {
            if (kv.first == "__set") continue;
            if (args[1].map->count(kv.first)) (*m)[kv.first] = kv.second;
        }
        return Value::Map(m);
    });
    def("difference", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Map || args[1].kind != Value::Kind::Map ||
            !args[0].map->count("__set") || !args[1].map->count("__set"))
            throw RuntimeError(0, "difference expects two sets");
        auto m = std::make_shared<std::map<std::string, Value>>();
        (*m)["__set"] = Value::Bool(true);
        for (const auto& kv : *args[0].map) {
            if (kv.first == "__set") continue;
            if (!args[1].map->count(kv.first)) (*m)[kv.first] = kv.second;
        }
        return Value::Map(m);
    });
    def("set_union", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Map || args[1].kind != Value::Kind::Map ||
            !args[0].map->count("__set") || !args[1].map->count("__set"))
            throw RuntimeError(0, "set_union expects two sets");
        auto m = std::make_shared<std::map<std::string, Value>>(*args[0].map);
        for (const auto& kv : *args[1].map) (*m)[kv.first] = kv.second;
        (*m)["__set"] = Value::Bool(true);
        return Value::Map(m);
    });
    def("set_intersect", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Map || args[1].kind != Value::Kind::Map ||
            !args[0].map->count("__set") || !args[1].map->count("__set"))
            throw RuntimeError(0, "set_intersect expects two sets");
        auto m = std::make_shared<std::map<std::string, Value>>();
        (*m)["__set"] = Value::Bool(true);
        for (const auto& kv : *args[0].map) {
            if (kv.first == "__set") continue;
            if (args[1].map->count(kv.first)) (*m)[kv.first] = kv.second;
        }
        return Value::Map(m);
    });
    def("set_difference", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Map || args[1].kind != Value::Kind::Map ||
            !args[0].map->count("__set") || !args[1].map->count("__set"))
            throw RuntimeError(0, "set_difference expects two sets");
        auto m = std::make_shared<std::map<std::string, Value>>();
        (*m)["__set"] = Value::Bool(true);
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
        auto out = std::make_shared<std::vector<Value>>();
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
        int val = 0, valb = -6;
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
                case Value::Kind::Num: {
                    // JSON has no nan/inf; writing null silently changed
                    // the data. Fail loudly instead.
                    if (!std::isfinite(v.n))
                        throw RuntimeError(0, "json_stringify: " + numToString(v.n) +
                                                  " has no JSON form — replace it with a finite number or nil first");
                    std::ostringstream o; o << std::setprecision(15) << v.n; return o.str();
                }
                case Value::Kind::Str: {
                    std::string r = "\"";
                    for (char c : v.s) {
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
                    if (v.map->count("__set")) {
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
                        if (kv.first == "__record" || kv.first == "__record_id") continue;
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
                auto arr = std::make_shared<std::vector<Value>>();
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
                auto m = std::make_shared<std::map<std::string, Value>>();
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
            double d = std::strtod(s.substr(start, i - start).c_str(), nullptr);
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
        auto out = std::make_shared<std::vector<Value>>();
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
        auto out = std::make_shared<std::vector<Value>>();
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
        auto out = std::make_shared<std::vector<Value>>();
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
        auto out = std::make_shared<std::vector<Value>>();
        for (size_t i = 0; i < args[0].arr->size(); i++) {
            auto pair = std::make_shared<std::vector<Value>>();
            pair->push_back(Value::Num(static_cast<double>(i)));
            pair->push_back((*args[0].arr)[i]);
            out->push_back(Value::Arr(pair));
        }
        return Value::Arr(out);
    });

    def("chunks", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Arr || args[1].kind != Value::Kind::Num)
            throw RuntimeError(0, "chunks expects (array, size)");
        if (!std::isfinite(args[1].n) || args[1].n < 1 ||
            args[1].n != std::floor(args[1].n))
            throw RuntimeError(0, "chunks size must be a whole number > 0");
        size_t n = static_cast<size_t>(args[1].n);
        auto out = std::make_shared<std::vector<Value>>();
        for (size_t i = 0; i < args[0].arr->size(); i += n) {
            auto chunk = std::make_shared<std::vector<Value>>();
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
        long double a = std::fabs(static_cast<long double>(x));
        long double b = std::fabs(static_cast<long double>(y));
        a = std::floor(a); b = std::floor(b);
        while (b != 0) { long double t = std::fmod(a, b); a = b; b = t; }
        return a;
    };
    def("gcd", [gcdImpl](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Num || args[1].kind != Value::Kind::Num)
            throw RuntimeError(0, "gcd expects two numbers");
        return Value::Num(static_cast<double>(gcdImpl(args[0].n, args[1].n, "gcd")));
    });

    def("lcm", [gcdImpl](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Num || args[1].kind != Value::Kind::Num)
            throw RuntimeError(0, "lcm expects two numbers");
        long double g = gcdImpl(args[0].n, args[1].n, "lcm");
        if (g == 0) return Value::Num(0);
        long double r = std::fabs(static_cast<long double>(args[0].n)) / g *
                        std::fabs(static_cast<long double>(args[1].n));
        if (r > static_cast<long double>(std::numeric_limits<double>::max()))
            throw RuntimeError(0, "lcm result is too large to represent");
        return Value::Num(static_cast<double>(r));
    });

    def("is_prime", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Num)
            throw RuntimeError(0, "is_prime expects a number");
        long long n = static_cast<long long>(args[0].n);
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
        auto arr = std::make_shared<std::vector<Value>>();
        for (int i = 0; i < 3; i++) {
            if (args[i].kind != Value::Kind::Num) throw RuntimeError(0, "rgb components must be numbers");
            arr->push_back(Value::Num(std::max(0.0, std::min(255.0, args[i].n))));
        }
        return Value::Arr(arr);
    });
    def("rgba", [](std::vector<Value>& args) -> Value {
        if (args.size() != 4) throw RuntimeError(0, "rgba expects (r, g, b, a) each 0..255");
        auto arr = std::make_shared<std::vector<Value>>();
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
        auto arr = std::make_shared<std::vector<Value>>();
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
        int code = 0;
        if (args.size() >= 1 && args[0].kind == Value::Kind::Num)
            code = static_cast<int>(args[0].n);
        std::exit(code);
        return Value::Nil();
    });
    def("getenv", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Str)
            throw RuntimeError(0, "getenv expects a string name");
        const char* v = std::getenv(args[0].s.c_str());
        if (!v) return Value::Nil();
        return Value::Str(v);
    });
    def("setenv", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Str || args[1].kind != Value::Kind::Str)
            throw RuntimeError(0, "setenv expects (name, value) strings");
#ifdef _WIN32
        _putenv_s(args[0].s.c_str(), args[1].s.c_str());
#else
        setenv(args[0].s.c_str(), args[1].s.c_str(), 1);
#endif
        return Value::Nil();
    });
    def("args", [](std::vector<Value>&) -> Value {
        auto arr = std::make_shared<std::vector<Value>>();
        for (const auto& a : g_programArgs) arr->push_back(Value::Str(a));
        return Value::Arr(arr);
    });
    def("cwd", [](std::vector<Value>&) -> Value {
        char buf[PATH_MAX];
        if (!getcwd(buf, sizeof(buf))) throw RuntimeError(0, "cwd failed");
        return Value::Str(buf);
    });
    def("chdir", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Str)
            throw RuntimeError(0, "chdir expects a path string");
        if (::chdir(args[0].s.c_str()) != 0)
            throw RuntimeError(0, "chdir failed: " + args[0].s);
        return Value::Nil();
    });
    def("sleep", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Num)
            throw RuntimeError(0, "sleep expects seconds (number)");
        double sec = args[0].n;
        if (sec < 0) sec = 0;
        usleep(static_cast<useconds_t>(sec * 1e6));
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
        while (fgets(buf, sizeof(buf), pipe)) out += buf;
        int st = pclose(pipe);
        int code = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
        auto m = std::make_shared<std::map<std::string, Value>>();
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
        auto yes = std::make_shared<std::vector<Value>>();
        auto no = std::make_shared<std::vector<Value>>();
        for (auto& v : *args[0].arr) {
            std::vector<Value> a{v};
            if (truthy(call(args[1], a, 0))) yes->push_back(v);
            else no->push_back(v);
        }
        auto out = std::make_shared<std::vector<Value>>();
        out->push_back(Value::Arr(yes));
        out->push_back(Value::Arr(no));
        return Value::Arr(out);
    });

    def("windows", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Arr || args[1].kind != Value::Kind::Num)
            throw RuntimeError(0, "windows expects (array, size)");
        long long n = static_cast<long long>(args[1].n);
        if (n <= 0) throw RuntimeError(0, "windows size must be > 0");
        auto out = std::make_shared<std::vector<Value>>();
        long long len = static_cast<long long>(args[0].arr->size());
        for (long long i = 0; i + n <= len; i++) {
            auto w = std::make_shared<std::vector<Value>>();
            for (long long j = 0; j < n; j++) w->push_back((*args[0].arr)[static_cast<size_t>(i + j)]);
            out->push_back(Value::Arr(w));
        }
        return Value::Arr(out);
    });

    def("group_by", [this](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Arr)
            throw RuntimeError(0, "group_by expects (array, fn)");
        auto m = std::make_shared<std::map<std::string, Value>>();
        for (auto& v : *args[0].arr) {
            std::vector<Value> a{v};
            Value key = call(args[1], a, 0);
            std::string ks = key.toString(false);
            if (!m->count(ks)) {
                (*m)[ks] = Value::Arr(std::make_shared<std::vector<Value>>());
            }
            (*m)[ks].arr->push_back(v);
        }
        return Value::Map(m);
    });

    def("re_match", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Str || args[1].kind != Value::Kind::Str)
            throw RuntimeError(0, "re_match expects (pattern, string)");
        try {
            std::regex re(args[0].s);
            return Value::Bool(std::regex_search(args[1].s, re));
        } catch (const std::regex_error& e) {
            throw RuntimeError(0, std::string("invalid regex: ") + e.what());
        }
    });

    def("re_find_all", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Str || args[1].kind != Value::Kind::Str)
            throw RuntimeError(0, "re_find_all expects (pattern, string)");
        try {
            std::regex re(args[0].s);
            auto out = std::make_shared<std::vector<Value>>();
            auto begin = std::sregex_iterator(args[1].s.begin(), args[1].s.end(), re);
            auto end = std::sregex_iterator();
            for (auto it = begin; it != end; ++it) out->push_back(Value::Str(it->str()));
            return Value::Arr(out);
        } catch (const std::regex_error& e) {
            throw RuntimeError(0, std::string("invalid regex: ") + e.what());
        }
    });

    def("re_replace", [](std::vector<Value>& args) -> Value {
        if (args.size() != 3 || args[0].kind != Value::Kind::Str ||
            args[1].kind != Value::Kind::Str || args[2].kind != Value::Kind::Str)
            throw RuntimeError(0, "re_replace expects (pattern, string, replacement)");
        try {
            std::regex re(args[0].s);
            return Value::Str(std::regex_replace(args[1].s, re, args[2].s));
        } catch (const std::regex_error& e) {
            throw RuntimeError(0, std::string("invalid regex: ") + e.what());
        }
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
        auto arr = std::make_shared<std::vector<Value>>();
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
            return Value::Num(t.data.empty() ? 0 : total / static_cast<double>(t.data.size()));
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
        auto m = std::make_shared<std::map<std::string, Value>>();
        (*m)["available"] = Value::Bool(ok);
        (*m)["backend"] = Value::Str(ok ? i.backend : "cpu");
        (*m)["name"] = Value::Str(i.name);
        (*m)["vendor"] = Value::Str(i.vendor);
        (*m)["fp64"] = Value::Bool(i.fp64);
        (*m)["max_work_group"] = Value::Num(static_cast<double>(i.maxWorkGroup));
        (*m)["reason"] = Value::Str(i.reason);
        return Value::Map(m);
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

    Token expect(Tok t, const std::string& msg) {
        if (!check(t)) throw ParseError(peek().line, msg);
        return advance();
    }

    std::string typeName() {
        Token t = expect(Tok::Ident, "expected type name");
        return t.lexeme;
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
            // defer accepts a full statement (bind or expression)
            StmtPtr body;
            if (auto bd = tryBind()) {
                body = bd;
            } else {
                ExprPtr e = expression();
                expect(Tok::Semi, "expected ';' after defer");
                body = std::make_shared<ExprStmt>(e, l);
            }
            return std::make_shared<DeferStmt>(body, l);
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
            std::vector<std::shared_ptr<Function>> methods;
            while (!check(Tok::RBrace) && !check(Tok::Eof)) {
                Token fname = expect(Tok::Ident, "expected field or method name");
                if (check(Tok::Colon)) {
                    advance();
                    Token ftype = expect(Tok::Ident, "expected field type");
                    fields.push_back({fname.lexeme, ftype.lexeme});
                    if (!match(Tok::Comma)) break;
                    continue;
                }
                // method: name(params) ==> body
                expect(Tok::LParen, "expected ':' for field or '(' for method");
                std::vector<Param> params;
                // implicit self
                Param selfP; selfP.name = "self"; params.push_back(selfP);
                if (!check(Tok::RParen)) {
                    do {
                        Param p;
                        p.name = expect(Tok::Ident, "expected param").lexeme;
                        if (match(Tok::Colon)) p.type = expect(Tok::Ident, "type").lexeme;
                        if (match(Tok::Define)) p.defaultValue = expression();
                        params.push_back(std::move(p));
                    } while (match(Tok::Comma) && !check(Tok::RParen));
                }
                expect(Tok::RParen, "expected ')' after method params");
                expect(Tok::DefineFunc, "expected '==>' after method params");
                std::shared_ptr<BlockStmt> body;
                if (check(Tok::LBrace)) body = block();
                else {
                    ExprPtr e = expression();
                    std::vector<StmtPtr> ss;
                    ss.push_back(std::make_shared<ReturnStmt>(e, fname.line));
                    body = std::make_shared<BlockStmt>(std::move(ss), fname.line);
                }
                auto fn = std::make_shared<Function>();
                fn->name = fname.lexeme;
                fn->params = std::move(params);
                fn->body = body;
                methods.push_back(fn);
                if (!match(Tok::Comma)) break;
            }
            expect(Tok::RBrace, "expected '}' after record body");
            auto stmt = std::make_shared<RecordDeclStmt>(name.lexeme, std::move(fields), l);
            stmt->methods = std::move(methods);
            return stmt;
        }

        if (check(Tok::Trait)) {
            int l = advance().line;
            Token name = expect(Tok::Ident, "expected trait name");
            expect(Tok::LBrace, "expected '{' after trait name");
            std::vector<TraitMethodSig> methods;
            while (!check(Tok::RBrace) && !check(Tok::Eof)) {
                TraitMethodSig sig;
                sig.name = expect(Tok::Ident, "expected method name in trait").lexeme;
                expect(Tok::LParen, "expected '(' after trait method name");
                if (!check(Tok::RParen)) {
                    do {
                        sig.paramNames.push_back(expect(Tok::Ident, "expected param name").lexeme);
                        if (match(Tok::Colon)) (void)expect(Tok::Ident, "expected type");
                    } while (match(Tok::Comma) && !check(Tok::RParen));
                }
                expect(Tok::RParen, "expected ')' after trait method params");
                if (match(Tok::Colon)) sig.returnType = expect(Tok::Ident, "expected return type").lexeme;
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
                        p.name = expect(Tok::Ident, "expected param").lexeme;
                        if (match(Tok::Colon)) p.type = expect(Tok::Ident, "type").lexeme;
                        if (match(Tok::Define)) p.defaultValue = expression();
                        params.push_back(std::move(p));
                    } while (match(Tok::Comma) && !check(Tok::RParen));
                }
                expect(Tok::RParen, "expected ')'");
                expect(Tok::DefineFunc, "expected '==>' after method params");
                std::shared_ptr<BlockStmt> body;
                if (check(Tok::LBrace)) body = block();
                else {
                    ExprPtr e = expression();
                    std::vector<StmtPtr> ss;
                    ss.push_back(std::make_shared<ReturnStmt>(e, mname.line));
                    body = std::make_shared<BlockStmt>(std::move(ss), mname.line);
                }
                auto fn = std::make_shared<Function>();
                fn->name = mname.lexeme;
                fn->params = std::move(params);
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
                if (!check(Tok::Ident)) { ok = false; break; }
                Token pn = advance();
                Param p;
                p.name = pn.lexeme;
                if (check(Tok::Colon)) {
                    advance();
                    if (!check(Tok::Ident)) { ok = false; break; }
                    p.type = advance().lexeme;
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
            if (!check(Tok::Ident)) { pos = save; return nullptr; }
            rt = advance().lexeme;
        }
        if (!check(Tok::DefineFunc)) { pos = save; return nullptr; }
        advance();

        if (check(Tok::LBrace)) {
            auto blk = block();
            return std::make_shared<FuncDeclStmt>(name.lexeme, std::move(params), std::move(rt), blk, name.line);
        }
        ExprPtr expr = expression();
        expect(Tok::Semi, "expected ';' after function body");
        std::vector<StmtPtr> stmts;
        stmts.push_back(std::make_shared<ReturnStmt>(expr, name.line));
        auto blk = std::make_shared<BlockStmt>(std::move(stmts), name.line);
        return std::make_shared<FuncDeclStmt>(name.lexeme, std::move(params), std::move(rt), blk, name.line);
    }

    StmtPtr tryBind() {
        size_t save = pos;

        // Array destructuring: [a, b] := arr;  [first, ...rest] := arr;
        if (check(Tok::LBracket)) {
            int l = peek().line;
            advance();
            std::vector<std::string> names;
            std::string restName;
            if (!check(Tok::RBracket)) {
                do {
                    if (check(Tok::DotDotDot)) {
                        advance();
                        restName = expect(Tok::Ident, "expected name after '...'").lexeme;
                        match(Tok::Comma);
                        break;
                    }
                    names.push_back(expect(Tok::Ident, "expected name in destructure").lexeme);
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
                auto idx = std::make_shared<LiteralExpr>(Value::Num(static_cast<double>(i)), l);
                auto access = std::make_shared<IndexExpr>(
                    std::make_shared<VarExpr>(tmp, l), idx, l);
                stmts.push_back(std::make_shared<BindStmt>(
                    std::make_shared<VarExpr>(names[i], l), "any", op.lexeme, access, l));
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
        if (check(Tok::MapOpen)) {
            int l = peek().line;
            advance();
            std::vector<std::pair<std::string, std::string>> bindings; // key -> var
            if (!check(Tok::RBrace)) {
                do {
                    std::string key;
                    if (check(Tok::String)) {
                        key = advance().str;
                    } else if (check(Tok::Ident)) {
                        key = advance().lexeme;
                    } else { pos = save; return nullptr; }
                    expect(Tok::Colon, "expected ':' in map destructure");
                    std::string var = expect(Tok::Ident, "expected variable name").lexeme;
                    bindings.push_back({key, var});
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
                auto keyLit = std::make_shared<LiteralExpr>(Value::Str(b.first), l);
                auto access = std::make_shared<IndexExpr>(
                    std::make_shared<VarExpr>(tmp, l), keyLit, l);
                stmts.push_back(std::make_shared<BindStmt>(
                    std::make_shared<VarExpr>(b.second, l), "any", op.lexeme, access, l));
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
                Token fname = expect(Tok::Ident, "expected field name");
                target = std::make_shared<FieldExpr>(target, fname.lexeme, false, name.line);
                hasIndex = true;
            } else break;
        }

        std::string type = "any";
        if (!hasIndex && check(Tok::Colon)) {
            advance();
            if (!check(Tok::Ident)) { pos = save; return nullptr; }
            type = advance().lexeme;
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
            if (numTok.num < 0 || numTok.num != std::floor(numTok.num))
                throw ParseError(numTok.line, "repeat N times needs a whole number of times — example: repeat 5 times { ... }");
            if (!(check(Tok::Ident) && peek().lexeme == "times"))
                throw ParseError(peek().line, "expected 'times' after number — example: repeat 5 times { ... }");
            advance(); // times
            auto body = block();
            auto start = std::make_shared<LiteralExpr>(Value::Num(0), l);
            auto end = std::make_shared<LiteralExpr>(Value::Num(numTok.num), l);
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
        while (match(Tok::NullCoal)) {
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
        while (match(Tok::OrOr)) {
            int l = prevLine();
            ExprPtr r = logicAnd();
            e = std::make_shared<BinaryExpr>("||", e, r, l);
        }
        return e;
    }

    ExprPtr logicAnd() {
        ExprPtr e = bitOr();
        while (match(Tok::AndAnd)) {
            int l = prevLine();
            ExprPtr r = bitOr();
            e = std::make_shared<BinaryExpr>("&&", e, r, l);
        }
        return e;
    }

    ExprPtr bitOr() {
        ExprPtr e = bitXor();
        while (match(Tok::Pipe)) {
            int l = prevLine();
            ExprPtr r = bitXor();
            e = std::make_shared<BinaryExpr>("|", e, r, l);
        }
        return e;
    }

    ExprPtr bitXor() {
        ExprPtr e = bitAnd();
        while (match(Tok::Caret)) {
            int l = prevLine();
            ExprPtr r = bitAnd();
            e = std::make_shared<BinaryExpr>("^", e, r, l);
        }
        return e;
    }

    ExprPtr bitAnd() {
        ExprPtr e = equality();
        while (match(Tok::Amp)) {
            int l = prevLine();
            ExprPtr r = equality();
            e = std::make_shared<BinaryExpr>("&", e, r, l);
        }
        return e;
    }

    ExprPtr equality() {
        ExprPtr e = pipeOp();
        while (check(Tok::EqEq) || check(Tok::BangEq)) {
            Token op = advance();
            ExprPtr r = pipeOp();
            e = std::make_shared<BinaryExpr>(op.lexeme, e, r, op.line);
        }
        return e;
    }

    // Pipe binds tighter than == so:  x |> f == y  =>  (x |> f) == y
    ExprPtr pipeOp() {
        ExprPtr e = comparison();
        while (match(Tok::PipeOp)) {
            int l = prevLine();
            ExprPtr r = comparison();
            e = std::make_shared<PipeExpr>(e, r, l);
        }
        return e;
    }

    ExprPtr comparison() {
        ExprPtr e = isLevel();
        while (check(Tok::Lt) || check(Tok::LtEq) || check(Tok::Gt) || check(Tok::GtEq)) {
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
        while (check(Tok::Shl) || check(Tok::Shr)) {
            Token op = advance();
            ExprPtr r = additive();
            e = std::make_shared<BinaryExpr>(op.lexeme, e, r, op.line);
        }
        return e;
    }

    ExprPtr additive() {
        ExprPtr e = multiplicative();
        while (check(Tok::Plus) || check(Tok::Minus)) {
            Token op = advance();
            ExprPtr r = multiplicative();
            e = std::make_shared<BinaryExpr>(op.lexeme, e, r, op.line);
        }
        return e;
    }

    ExprPtr multiplicative() {
        ExprPtr e = unary();
        while (check(Tok::Star) || check(Tok::Slash) || check(Tok::Percent) || check(Tok::At)) {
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
                Token name = expect(Tok::Ident, "expected field name after '.'");
                e = std::make_shared<FieldExpr>(e, name.lexeme, false, l);
            } else if (check(Tok::OptDot)) {
                int l = advance().line;
                Token name = expect(Tok::Ident, "expected field name after '?.'");
                e = std::make_shared<FieldExpr>(e, name.lexeme, true, l);
            } else if (check(Tok::LParen)) {
                int l = advance().line;
                std::vector<CallArg> args;
                if (!check(Tok::RParen)) {
                    do {
                        CallArg arg;
                        // named: ident := expr
                        if (check(Tok::Ident) && pos + 1 < toks.size() && toks[pos + 1].type == Tok::Define) {
                            arg.name = advance().lexeme;
                            advance(); // :=
                            arg.expr = expression();
                        } else {
                            arg.expr = expression();
                        }
                        args.push_back(std::move(arg));
                    } while (match(Tok::Comma));
                }
                expect(Tok::RParen, "expected ')' after arguments");
                e = std::make_shared<CallExpr>(e, std::move(args), l);
            } else {
                break;
            }
        }
        return e;
    }

    ExprPtr primary() {
        if (check(Tok::Number)) {
            Token t = advance();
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
                        } else {
                            if (c == '"') inStr = true;
                            else if (c == '{') depth++;
                            else if (c == '}') { depth--; if (depth == 0) break; }
                        }
                        j++;
                    }
                    if (j >= t.str.size()) throw ParseError(t.line, "unterminated interpolation");
                    if (!current.empty()) {
                        parts.push_back({true, current, nullptr});
                        current.clear();
                    }
                    std::string inner = t.str.substr(i + 2, j - i - 2);
                    Lexer innerLex(inner);
                    auto innerToks = innerLex.scan();
                    Parser innerParser(innerToks);
                    ExprPtr expr = innerParser.parseExpression();
                    parts.push_back({false, "", expr});
                    i = j + 1;
                } else {
                    current += t.str[i];
                    i++;
                }
            }
            if (!current.empty()) parts.push_back({true, current, nullptr});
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
            expect(Tok::LBrace, "expected '{' in record construction");
            std::vector<std::pair<std::string, ExprPtr>> fields;
            while (!check(Tok::RBrace) && !check(Tok::Eof)) {
                Token fname = expect(Tok::Ident, "expected field name");
                expect(Tok::Colon, "expected ':' after field name");
                ExprPtr v = expression();
                fields.push_back({fname.lexeme, v});
                if (!match(Tok::Comma)) break;
            }
            expect(Tok::RBrace, "expected '}' after record fields");
            return std::make_shared<RecordConstructExpr>(tname.lexeme, std::move(fields), l);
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

    ExprPtr setLiteral() {
        int l = peek().line;
        expect(Tok::SetOpen, "expected '#{'");
        std::vector<ArrayExpr::Elem> elems;
        if (!check(Tok::RBrace)) {
            do {
                elems.push_back({expression(), false});
            } while (match(Tok::Comma) && !check(Tok::RBrace));
        }
        expect(Tok::RBrace, "expected '}' to close the block — every { needs a matching }");
        // Build as: set(...elems) via a synthetic call would need runtime —
        // instead return an array and convert in a thin wrapper: use MapExpr-like
        // Construct a map literal with __set at eval time via ArrayExpr + native is heavy.
        // Simplest: emit a CallExpr to set(...) 
        auto callee = std::make_shared<VarExpr>("set", l);
        std::vector<ExprPtr> args;
        for (auto& e : elems) args.push_back(e.expr);
        // CallExpr currently takes vector of ExprPtr - check signature
        return std::make_shared<CallExpr>(callee, std::move(args), l);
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
                    if (!check(Tok::Ident)) { ok = false; break; }
                    Token name = advance();
                    Param p;
                    p.name = name.lexeme;
                    if (check(Tok::Colon)) {
                        advance();
                        if (!check(Tok::Ident)) { ok = false; break; }
                        p.type = advance().lexeme;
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
                if (check(Tok::DefineFunc)) {
                    advance();
                    if (check(Tok::LBrace)) {
                        auto blk = block();
                        return std::make_shared<LambdaExpr>(std::move(ps), blk, "any", l);
                    }
                    ExprPtr exprBody = expression();
                    std::vector<StmtPtr> stmts;
                    stmts.push_back(std::make_shared<ReturnStmt>(exprBody, l));
                    auto blk = std::make_shared<BlockStmt>(std::move(stmts), l);
                    return std::make_shared<LambdaExpr>(std::move(ps), blk, "any", l);
                }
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
            do {
                bool spread = false;
                if (check(Tok::DotDotDot)) { advance(); spread = true; }
                elems.push_back({expression(), spread});
            } while (match(Tok::Comma) && !check(Tok::RBracket));
        }
        expect(Tok::RBracket, "expected ']'");
        return std::make_shared<ArrayExpr>(std::move(elems), l);
    }

    ExprPtr mapLiteral() {
        int l = peek().line;
        expect(Tok::MapOpen, "expected '%{'");
        std::vector<std::pair<ExprPtr, ExprPtr>> pairs;
        if (!check(Tok::RBrace)) {
            do {
                ExprPtr key;
                // Shorthand: bare ident followed by ':' becomes string key
                if (check(Tok::Ident) && pos + 1 < toks.size() && toks[pos + 1].type == Tok::Colon) {
                    Token id = advance();
                    key = std::make_shared<LiteralExpr>(Value::Str(id.lexeme), id.line);
                } else {
                    key = expression();
                }
                expect(Tok::Colon, "expected ':' in map literal");
                ExprPtr val = expression();
                pairs.push_back({key, val});
            } while (match(Tok::Comma) && !check(Tok::RBrace));
        }
        expect(Tok::RBrace, "expected '}' to close the block — every { needs a matching }");
        return std::make_shared<MapExpr>(std::move(pairs), l);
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
        return std::make_shared<MatchExpr>(subject, std::move(arms), l);
    }

    Pattern parsePattern() {
        DepthGuard guard(exprDepth, 2048, peek().line);
        Pattern p;
        p.line = peek().line;
        if (check(Tok::Number)) {
            Token t = advance();
            p.kind = Pattern::PKind::Literal;
            p.literal = Value::Num(t.num);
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
    if (!path.empty() && path[0] == '/') {
        addCandidate(path);
    } else {
        if (!dirStack.empty()) addCandidate(dirStack.back() + "/" + path);
        addCandidate(path);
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

    EnvPtr modEnv = std::make_shared<Env>(builtins);
    dirStack.push_back(dir);
    fileStack.push_back(full);
    loadingModules.insert(full);
    try {
        Lexer lex(src);
        Parser parser(lex.scan());
        auto prog = parser.parseProgram();
        for (auto& s : prog) s->exec(modEnv, *this);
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
        return "A \" is missing its closing \". Strings cannot span lines; use \\n for a new line inside text.";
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
        const auto& frames = !g_activeInterp->errorStack.empty()
                                 ? g_activeInterp->errorStack
                                 : g_activeInterp->callStack;
        if (frames.size() > 1) {
            std::cerr << "\n  Called from (oldest first):\n";
            size_t show = frames.size();
            for (size_t i = 0; i < show; i++) {
                if (show > 12 && i == 5) {
                    std::cerr << "    ... (" << (show - 10) << " more calls) ...\n";
                    i = show - 6;
                    continue;
                }
                std::cerr << "    in " << frames[i] << "\n";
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
              const std::string& mainPath) {
    setSource(src);
    Interpreter I;
    if (!mainPath.empty()) I.loadingModules.insert(mainPath);
    g_activeInterp = &I;
    try {
        Lexer lex(src);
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
        g_activeInterp = nullptr;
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
              const std::string& mainPath = "");

// =============================================================================

int main(int argc, char** argv) {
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
    std::string path;
    bool dumpTokens = false;

    bool argsOnly = false;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (argsOnly) {
            g_programArgs.push_back(a);
        } else if (a == "--") {
            argsOnly = true;
        } else if (a == "--tokens") {
            dumpTokens = true;
        } else if (a == "--version" || a == "-V") {
            std::cout << "Vela 1.1.0\n";
            return 0;
        } else if (a == "--help" || a == "-h") {
            std::cout << "Vela — interpreted programming language\n"
                      << "  vela                 start the REPL\n"
                      << "  vela <file.vel> [args...]  run a Vela program (args() reads the rest)\n"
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
        repl(); return 0;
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
        Lexer lex(src);
        auto toks = lex.scan();
        for (const auto& tok : toks) {
            std::cout << tok.line << "\t" << tok.lexeme << "\n";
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
    return runSource(src, false, dir, mainFull);
}

