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

int runLsp() {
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
                auto program = parser.parseProgram();
                // Name + match diagnostics too (S8): an undefined
                // variable is flagged in the editor, not only at run
                // time. Errors severity 1, warnings severity 2.
                auto lines = lspLines(it->second);
                std::vector<std::pair<int, std::string>> all =
                    parser.checkDiagnostics;
                for (auto& d : checkNames(program)) all.push_back(d);
                for (const auto& d : all) {
                    int lineNo = std::max(0, d.first - 1);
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
                    LspJson diag = LspJson::object();
                    diag.set("range", range);
                    diag.set("severity", LspJson::num(
                        d.second.rfind("warning:", 0) == 0 ? 2 : 1));
                    diag.set("source", LspJson::str("vela"));
                    diag.set("message", LspJson::str(d.second));
                    diags.arr.push_back(diag);
                }
            } catch (const ParseError& e) {
                auto lines = lspLines(it->second);
                int lineNo = std::max(0, e.line - 1);
                int lineLen = lineNo < (int)lines.size()
                                  ? (int)lines[lineNo].size() : 0;
                int startChar = e.col > 0
                    ? std::min(e.col - 1, lineLen) : 0;
                LspJson range = LspJson::object();
                LspJson start = LspJson::object();
                start.set("line", LspJson::num(lineNo));
                start.set("character", LspJson::num(startChar));
                LspJson end = LspJson::object();
                end.set("line", LspJson::num(lineNo));
                end.set("character",
                        LspJson::num(std::min(lineLen, startChar + 1)));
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
            serverInfo.set("version", LspJson::str("1.10.0"));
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
                    "touches", "files", "net", "nothing",
                    "flow", "give", "must", "borrow",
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


