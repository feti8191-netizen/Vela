// ---------------------------------------------------------------------------
// FFI: borrow "m" as M { sqrt(x: num): num; }
//
// The signature is the whole contract. Vela has no pointer value, so
// nothing here can name, store, or do arithmetic on an address:
//   num   -> C double
//   int   -> C signed 64-bit integer (int64_t / long / size_t on
//            64-bit platforms; NOT C int, which is 32-bit)
//   str   -> const char* in (NUL-terminated copy), char* out copied
//            up to its NUL; the C side keeps ownership, Vela never frees
//   bytes -> const unsigned char* in (buffer plus a trailing NUL, so
//            C string functions also work; pass len(data) as an int
//            parameter when the C function needs the length),
//            unsigned char* out copied up to its NUL
//   void  -> return only, answers nil
//   int32 -> C int (32-bit), for signatures like div/qsort compare
//   arr<int|int32|num> -> C array copied in and back out (qsort)
//   shape { quot: int32, rem: int32 } -> C struct by value, as a
//            Vela map; div/ldiv are the small proof cases, glibc's
//            mallinfo2 (80 bytes back) and fopencookie (a 32-byte
//            struct in) are the large ones. At most 128 bytes.
//            Nested structs and arrays inside a struct join the
//            field path with __: shape { origin__x: int,
//            origin__y: int, tags__0: int32, tags__1: int32 } is
//            the Vela map %{origin: %{x: ..., y: ...},
//            tags: [..., ...]} and lays out exactly like the C
//            struct { struct { long x, y; } origin; int tags[2]; },
//            including nested trailing padding and array stride.
//   fn(*int, *int): int32 -> callback: C calls your Vela function
//            during the borrowed call (*int = address in C, value
//            in Vela); stored/later callbacks are not supported
//   rest: -> variadic tail. A parameter named `rest` starts the
//            "..." arguments of a C variadic function, and it and
//            every parameter after it declare one tail argument
//            each, with its exact type:
//              snprintf(buf: bytes, size: int, fmt: str,
//                       rest: int32, ratio: num, word: str): int32;
//            is printf-family "%d %f %s". A call passes the fixed
//            parameters plus any prefix of the declared tail
//            (omitting trailing tail arguments is fine); passing
//            more than declared is refused, because Vela will not
//            guess a tail argument's C type — declare it, in this
//            signature or in another borrow block for the same
//            function under another name. `rest` is a reserved
//            parameter name in borrow signatures.
//
// At most 8 named parameters, but a shape carries as many fields
// as it needs, so a signature can pass far more than 8 register /
// stack slots (at most 64 eightbytes of arguments in total).
//
// Calling on x86-64 (System V and Windows) uses a small assembly
// dispatcher that loads the argument registers, the stack area,
// and — for variadic calls — %al / the duplicated Windows GP slot
// exactly as the platform C ABI requires, so large shapes, stack
// arguments and struct returns through a hidden pointer all follow
// the real rules instead of an approximation. Other platforms keep
// the exact-prototype cast per argument shape (double vs 64-bit
// word per position) and refuse variadic tails, shapes over 16
// bytes, and signatures over 8 slots by name rather than passing
// them wrong. Windows borrow needs the 64-bit MinGW build
// (LoadLibraryA/GetProcAddress); other Windows builds refuse by
// name. A wrong signature is still the caller's fault, exactly as
// in C: borrow is explicit trust in a native library, so only
// borrow libraries and signatures you have checked.
// ---------------------------------------------------------------------------
#if defined(_WIN32) && defined(__x86_64__) && defined(__GNUC__)
#define VELA_FFI_WIN64 1
#elif !defined(_WIN32) && defined(__x86_64__) && \
      (defined(__GNUC__) || defined(__clang__))
#define VELA_FFI_SYSV64 1
#endif

namespace vela_ffi {
struct Arg {
    bool isDouble = false;
    double d = 0;
    uint64_t u = 0;
};
// Fallback dispatcher for platforms without the assembly one:
// exact-prototype cast generated per argument shape, at most 8
// slots (enforced at borrow time there).
template <int Depth, typename R, typename... A>
R callRec(void* fn, const std::vector<Arg>& args, size_t i, A... acc) {
    if constexpr (Depth == 0) {
        auto f = reinterpret_cast<R (*)(A...)>(fn);
        if constexpr (std::is_void<R>::value) { f(acc...); return; }
        else return f(acc...);
    } else {
        if (i >= args.size()) {
            auto f = reinterpret_cast<R (*)(A...)>(fn);
            if constexpr (std::is_void<R>::value) { f(acc...); return; }
            else return f(acc...);
        }
        if (args[i].isDouble)
            return callRec<Depth - 1, R, A..., double>(fn, args, i + 1, acc..., args[i].d);
        return callRec<Depth - 1, R, A..., uint64_t>(fn, args, i + 1, acc..., args[i].u);
    }
}
inline std::vector<std::string> libraryCandidates(const std::string& name) {
    std::vector<std::string> out;
    auto add = [&](const std::string& c) {
        if (std::find(out.begin(), out.end(), c) == out.end()) out.push_back(c);
    };
    bool looksLikePath = name.find('/') != std::string::npos ||
                         name.find('\\') != std::string::npos ||
                         name.find(".so") != std::string::npos ||
                         name.find(".dylib") != std::string::npos ||
                         name.find(".dll") != std::string::npos;
    if (looksLikePath) { add(name); return out; }
#if defined(_WIN32)
    // The C library and libm both live in the Universal CRT on
    // Windows; msvcrt.dll is the older spelling of the same home.
    if (name == "c" || name == "m" || name == "libc" || name == "libm") {
        add("ucrtbase.dll");
        add("msvcrt.dll");
        return out;
    }
    add(name + ".dll");
    std::string base = name.rfind("lib", 0) == 0 ? name.substr(3) : name;
    add("lib" + base + ".dll");
    add(base + ".dll");
    add(name);
#else
    // "m" -> libm.so / libm.so.6 / libm.dylib; a name already carrying
    // the lib prefix ("libm") is tried as written too.
    std::string base = name.rfind("lib", 0) == 0 ? name : "lib" + name;
#if defined(__APPLE__)
    add(base + ".dylib");
    add("/usr/lib/" + base + ".dylib");
    add(base + ".so");
#else
    add(base + ".so");
    add(base + ".so.6");
    add(base + ".so.1");
    add(base + ".so.0");
    add(name + ".so");
#endif
    add(name);
#endif
    return out;
}
// One load/find spelling for both loaders. The library stays loaded
// for the life of the process: borrowed functions may be called at
// any later point, and unloading under a live signature would be a
// crash, not a cleanup.
inline void* loadLibrary(const std::vector<std::string>& candidates,
                         std::string& tried, std::string& lastError) {
    for (const std::string& cand : candidates) {
        if (!tried.empty()) tried += ", ";
        tried += cand;
#if defined(_WIN32)
        HMODULE lib = LoadLibraryA(cand.c_str());
        if (lib) return reinterpret_cast<void*>(lib);
        lastError = "Windows error " + std::to_string(GetLastError());
#else
        dlerror(); // clear
        void* lib = dlopen(cand.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (lib) return lib;
        const char* e = dlerror();
        if (e) lastError = e;
#endif
    }
    return nullptr;
}
inline void* findSymbol(void* lib, const std::string& name,
                        std::string& error) {
#if defined(_WIN32)
    FARPROC sym = GetProcAddress(reinterpret_cast<HMODULE>(lib), name.c_str());
    if (sym) return reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(sym));
    error = "Windows error " + std::to_string(GetLastError());
    return nullptr;
#else
    dlerror();
    void* sym = dlsym(lib, name.c_str());
    const char* e = dlerror();
    if (!sym && e) error = e;
    return sym;
#endif
}

// ---- shapes (C structs by value) and callbacks ---------------------
// A shape is a C struct: leaf fields num/int/int32 only, at most
// 128 bytes, handed over as a Vela map (nested maps and lists for
// __ paths). How it travels is the platform ABI's business, done
// exactly: System V x86-64 puts a shape of at most 16 bytes in one
// or two registers (integer eightbytes in general registers, a lone
// double eightbyte in a vector register; if either register class
// is full the whole shape goes on the stack) and a larger shape on
// the stack, with a larger return through a hidden pointer.
// Windows x64 puts a shape of at most 8 bytes in a general
// register as raw bits (a lone double included) and anything
// larger by reference to a copy, returns likewise through a
// hidden pointer. The copy lives for the call only, like arr<...>
// and str buffers: C must not keep it.
// A callback is a Vela function the C side calls DURING the
// borrowed call, on the same thread. fn(*int, *int): int32 is
// qsort's compare: C passes addresses, your function receives the
// int values. The trampoline context is cleared when the borrowed
// call returns, so a callback C stored for later (atexit-style)
// becomes a harmless no-op answering 0 instead of a dangling call
// into freed state — stored callbacks are not supported. An error
// thrown inside a callback cannot unwind through C: it is latched,
// further callback invocations answer 0 without running Vela code,
// and the error is rethrown in Vela when the borrowed call returns.
constexpr int kMaxShapeBytes = 128;
constexpr int kMaxArgEightbytes = 64;
struct ShapeNode {
    enum class Kind { Undecided, Leaf, Map, List };
    Kind kind = Kind::Undecided;
    std::string name; // map key, or list index as written
    std::string type; // leaf only: num / int / int32
    std::vector<ShapeNode> children;
    int offset = 0, size = 0, align = 1;
};
struct ShapeLeaf {
    std::string path; // origin.x, tags[1], items[0].x
    std::string type;
    int offset = 0, size = 0;
};
struct Shape {
    ShapeNode root;
    std::vector<std::pair<std::string, std::string>> declared;
    std::vector<ShapeLeaf> leaves;
    int size = 0, align = 1;
    int slots = 1; // eightbytes, rounded up
    bool slotDouble[2] = {false, false}; // System V class, <=16 bytes
};
struct CallbackSig {
    std::vector<std::string> params; // "*int", "int", "str", ...
    std::string ret = "void";
};
struct Type {
    std::string kind; // num int int32 str bytes void arr shape fn
    std::string elem; // arr element type
    Shape shape;
    CallbackSig cb;
    std::string text; // encoded form from the parser
};
inline int scalarSize(const std::string& t) { return t == "int32" ? 4 : 8; }
inline std::string shapeNodeSignature(const ShapeNode& n) {
    if (n.kind == ShapeNode::Kind::Leaf) return n.type;
    std::string out = n.kind == ShapeNode::Kind::List ? "[" : "{";
    for (const auto& c : n.children) {
        if (n.kind == ShapeNode::Kind::Map) out += c.name + ":";
        out += shapeNodeSignature(c) + ",";
    }
    return out + (n.kind == ShapeNode::Kind::List ? "]" : "}");
}
inline void layoutShapeNode(ShapeNode& n, int base) {
    n.offset = base;
    if (n.kind == ShapeNode::Kind::Leaf) {
        n.size = scalarSize(n.type);
        n.align = n.size;
        return;
    }
    if (n.kind == ShapeNode::Kind::List) {
        // Array stride is the element size including its trailing
        // padding, exactly as C lays out struct items[2].
        layoutShapeNode(n.children[0], 0);
        int stride = n.children[0].size;
        n.align = n.children[0].align;
        for (size_t i = 0; i < n.children.size(); i++)
            layoutShapeNode(n.children[i], base + (int)i * stride);
        n.size = stride * (int)n.children.size();
        return;
    }
    int cursor = 0;
    n.align = 1;
    for (auto& c : n.children) {
        layoutShapeNode(c, 0);
        n.align = std::max(n.align, c.align);
        cursor = (cursor + c.align - 1) / c.align * c.align;
        layoutShapeNode(c, base + cursor);
        cursor += c.size;
    }
    n.size = (cursor + n.align - 1) / n.align * n.align;
}
inline void collectShapeLeaves(const ShapeNode& n, const std::string& path,
                               std::vector<ShapeLeaf>& out) {
    if (n.kind == ShapeNode::Kind::Leaf) {
        out.push_back({path, n.type, n.offset, scalarSize(n.type)});
        return;
    }
    for (const auto& c : n.children) {
        std::string child = n.kind == ShapeNode::Kind::List
            ? path + "[" + c.name + "]"
            : (path.empty() ? c.name : path + "." + c.name);
        collectShapeLeaves(c, child, out);
    }
}
inline Shape buildShape(std::vector<std::pair<std::string, std::string>> declared,
                        int line, const std::string& text) {
    Shape sh;
    sh.declared = declared;
    sh.root.kind = ShapeNode::Kind::Map;
    auto refuse = [&](const std::string& why) -> RuntimeError {
        return RuntimeError(line, "borrow shape " + text + ": " + why);
    };
    for (const auto& field : declared) {
        // Split the field name into its __ path.
        std::vector<std::string> segs;
        size_t at = 0;
        while (true) {
            size_t sep = field.first.find("__", at);
            segs.push_back(field.first.substr(
                at, sep == std::string::npos ? std::string::npos : sep - at));
            if (sep == std::string::npos) break;
            at = sep + 2;
        }
        for (const std::string& seg : segs) {
            if (seg.empty())
                throw refuse("field '" + field.first + "' has an empty "
                    "path part — join nested fields with one __ between "
                    "names, example origin__x, and list places with "
                    "tags__0, tags__1");
            bool digits = std::all_of(seg.begin(), seg.end(),
                [](char ch) { return ch >= '0' && ch <= '9'; });
            if (digits && seg.size() > 1 && seg[0] == '0')
                throw refuse("field '" + field.first + "' writes list "
                    "place '" + seg + "' with a leading zero — write "
                    "tags__0, tags__1, ... with no leading zeros");
            if (!digits && seg[0] >= '0' && seg[0] <= '9')
                throw refuse("field '" + field.first + "' path part '" +
                    seg + "' starts with a digit but is not a list place "
                    "— a path part is a name (origin) or a whole list "
                    "place (0, 1, 2, ...)");
            if (digits && std::stoi(seg) > 63)
                throw refuse("field '" + field.first + "' list place " +
                    seg + " is too large — a list inside a shape holds "
                    "at most 64 places");
        }
        ShapeNode* node = &sh.root;
        std::string walked;
        for (size_t depth = 0; depth < segs.size(); depth++) {
            const std::string& seg = segs[depth];
            bool digits = seg[0] >= '0' && seg[0] <= '9';
            ShapeNode::Kind want = digits ? ShapeNode::Kind::List
                                          : ShapeNode::Kind::Map;
            if (node->kind == ShapeNode::Kind::Leaf)
                throw refuse("field '" + field.first + "' goes inside '" +
                    walked + "', which is already a leaf field — rename "
                    "one of them so a name is either a leaf or a nested "
                    "map/list, never both");
            if (node->kind == ShapeNode::Kind::Undecided) node->kind = want;
            if (node->kind != want)
                throw refuse("field '" + field.first + "' mixes a " +
                    std::string(want == ShapeNode::Kind::List ? "list" : "map") +
                    " into '" + (walked.empty() ? std::string("the shape") : walked) +
                    "', which earlier fields already made a " +
                    (node->kind == ShapeNode::Kind::List ? "list" : "map") +
                    " — one path is one kind: names for a nested map, "
                    "places 0, 1, 2 for a list");
            ShapeNode* child = nullptr;
            for (auto& c : node->children)
                if (c.name == seg) child = &c;
            if (!child) {
                node->children.push_back(ShapeNode());
                child = &node->children.back();
                child->name = seg;
            }
            walked = digits ? walked + "[" + seg + "]"
                            : (walked.empty() ? seg : walked + "." + seg);
            node = child;
            if (depth + 1 == segs.size()) {
                if (node->kind != ShapeNode::Kind::Undecided)
                    throw refuse("field '" + field.first + "' is given "
                        "twice, or is both a leaf and a nested map/list "
                        "— each leaf field appears once");
                node->kind = ShapeNode::Kind::Leaf;
                node->type = field.second;
            }
        }
    }
    // Lists must be complete and uniform, like a C array.
    std::function<void(ShapeNode&, const std::string&)> check =
        [&](ShapeNode& n, const std::string& path) {
            if (n.kind == ShapeNode::Kind::List) {
                std::sort(n.children.begin(), n.children.end(),
                    [](const ShapeNode& a, const ShapeNode& b) {
                        return std::stoi(a.name) < std::stoi(b.name);
                    });
                for (size_t i = 0; i < n.children.size(); i++)
                    if (std::stoi(n.children[i].name) != (int)i)
                        throw refuse("list '" + path + "' is missing place " +
                            std::to_string(i) + " — declare every place "
                            "from 0 with no gaps, example tags__0, tags__1");
                std::string first = shapeNodeSignature(n.children[0]);
                for (size_t i = 1; i < n.children.size(); i++)
                    if (shapeNodeSignature(n.children[i]) != first)
                        throw refuse("list '" + path + "' places do not "
                            "all hold the same fields and types — a C "
                            "array holds one element type, so declare "
                            "every place alike");
            }
            for (auto& c : n.children)
                check(c, n.kind == ShapeNode::Kind::List
                             ? path + "[" + c.name + "]"
                             : (path.empty() ? c.name : path + "." + c.name));
        };
    check(sh.root, "");
    layoutShapeNode(sh.root, 0);
    sh.size = sh.root.size;
    sh.align = sh.root.align;
    if (sh.size > kMaxShapeBytes)
        throw refuse("it is " + std::to_string(sh.size) + " bytes — "
            "Vela borrow supports shapes up to " +
            std::to_string(kMaxShapeBytes) + " bytes by value; pass "
            "the fields as separate parameters, split the shape, or "
            "wrap the C function in a smaller helper library function");
    sh.slots = (sh.size + 7) / 8;
    collectShapeLeaves(sh.root, "", sh.leaves);
    for (int slot = 0; slot < std::min(sh.slots, 2); slot++) {
        // A slot is a double slot only when it holds exactly one
        // num field and nothing else (System V classification).
        int inSlot = 0;
        bool loneNum = false;
        for (const auto& f : sh.leaves)
            if (f.offset / 8 == slot) {
                inSlot++;
                loneNum = f.type == "num" && f.offset == slot * 8;
            }
        sh.slotDouble[slot] = inSlot == 1 && loneNum;
    }
#if !defined(VELA_FFI_SYSV64) && !defined(VELA_FFI_WIN64)
    if (sh.slots == 2 && sh.slotDouble[0] != sh.slotDouble[1])
        throw refuse("it mixes integer and num slots — on this "
            "platform that struct layout is not supported by borrow "
            "yet (x86-64 only); use all-integer or all-num fields, "
            "or separate parameters");
#endif
    return sh;
}
inline Type parseType(const std::string& text, int line) {
    Type t;
    t.text = text;
    if (text.rfind("arr<", 0) == 0) {
        t.kind = "arr";
        t.elem = text.substr(4, text.size() - 5);
        return t;
    }
    if (text.rfind("shape{", 0) == 0) {
        t.kind = "shape";
        std::vector<std::pair<std::string, std::string>> fields;
        std::string body = text.substr(6, text.size() - 7);
        size_t at = 0;
        while (at < body.size()) {
            size_t comma = body.find(',', at);
            std::string part = body.substr(at, comma == std::string::npos
                                               ? std::string::npos : comma - at);
            size_t colon = part.find(':');
            fields.push_back({part.substr(0, colon), part.substr(colon + 1)});
            if (comma == std::string::npos) break;
            at = comma + 1;
        }
        t.shape = buildShape(std::move(fields), line, text);
        return t;
    }
    if (text.rfind("fn(", 0) == 0) {
        t.kind = "fn";
        size_t close = text.find("):");
        std::string params = text.substr(3, close - 3);
        t.cb.ret = text.substr(close + 2);
        size_t at = 0;
        while (!params.empty() && at < params.size()) {
            size_t comma = params.find(',', at);
            t.cb.params.push_back(params.substr(at,
                comma == std::string::npos ? std::string::npos : comma - at));
            if (comma == std::string::npos) break;
            at = comma + 1;
        }
        return t;
    }
    t.kind = text;
    return t;
}
inline std::string prettyType(const std::string& text) {
    Type t;
    try { t = parseType(text, 0); } catch (...) { return text; }
    if (t.kind == "shape") {
        std::string out = "shape { ";
        for (size_t i = 0; i < t.shape.declared.size(); i++) {
            if (i) out += ", ";
            out += t.shape.declared[i].first + ": " + t.shape.declared[i].second;
        }
        return out + " }";
    }
    if (t.kind == "fn") {
        std::string out = "fn(";
        for (size_t i = 0; i < t.cb.params.size(); i++) {
            if (i) out += ", ";
            out += t.cb.params[i];
        }
        return out + "): " + t.cb.ret;
    }
    return text;
}
inline int slotCount(const Type& t) {
    return t.kind == "shape" ? t.shape.slots : 1;
}
// Whole-number conversion with an exact range check, shared by
// int/int32 parameters, arr elements and shape fields. `what`
// names the spot for the error message.
inline int64_t wholeValue(const Value& v, const std::string& type,
                          const std::string& what, int line) {
    int64_t lo = type == "int32" ? -2147483648LL
                                 : (-9223372036854775807LL - 1);
    int64_t hi = type == "int32" ? 2147483647LL : 9223372036854775807LL;
    std::string cName = type == "int32" ? "C int" : "C 64-bit integer";
    if (v.kind == Value::Kind::Big) {
        const BigInt& big = *v.big;
        uint64_t mag = 0;
        bool fits = big.mag.size() <= 2;
        if (fits) {
            mag = big.mag.empty() ? 0 : big.mag[0];
            if (big.mag.size() == 2) mag |= (uint64_t)big.mag[1] << 32;
            uint64_t lim = type == "int32"
                ? (big.sign < 0 ? 2147483648ULL : 2147483647ULL)
                : (big.sign < 0 ? 9223372036854775808ULL
                                : 9223372036854775807ULL);
            fits = mag <= lim;
        }
        if (!fits)
            throw RuntimeError(line, what + " is " + type + " (" + cName +
                ") but " + v.toString(false) + " is outside its range " +
                std::to_string(lo) + ".." + std::to_string(hi) +
                " — pass a whole number inside that range");
        if (big.sign < 0)
            return mag == (uint64_t)9223372036854775808ULL
                       ? lo : -(int64_t)mag;
        return (int64_t)mag;
    }
    long long iv = 0;
    if (!isNumeric(v) || !numericWholeClamped(v, iv) ||
        (v.kind == Value::Kind::Num && std::fabs(v.n) > 9223372036854775807.0))
        throw RuntimeError(line, what + " is " + type + " (" + cName +
            "), got " + v.toString(false) + " — pass a whole number");
    if (iv < lo || iv > hi)
        throw RuntimeError(line, what + " is " + type + " (" + cName +
            ") but " + v.toString(false) + " is outside its range " +
            std::to_string(lo) + ".." + std::to_string(hi) +
            " — pass a whole number inside that range");
    return iv;
}
inline Value int64Value(int64_t iv) {
    if (iv > 9007199254740992LL || iv < -9007199254740992LL) {
        bool ok = false;
        BigInt big = bigFromString(std::to_string(iv), ok);
        if (ok) return Value::Big(big);
    }
    return Value::Num((double)iv);
}
// Pack a Vela map into shape bytes; `what` names the parameter.
inline void packShapeNode(const ShapeNode& n, const Value& v,
                          const std::string& what, const std::string& path,
                          int line, char* base) {
    std::string here = path.empty() ? what : what + " field '" + path + "'";
    if (n.kind == ShapeNode::Kind::Leaf) {
        if (n.type == "num") {
            if (!isNumeric(v))
                throw RuntimeError(line, here + " is num (C double), got " +
                    typeName(v) + " — pass a number");
            double d = numericToDouble(v);
            std::memcpy(base + n.offset, &d, 8);
        } else {
            int64_t iv = wholeValue(v, n.type, here, line);
            if (scalarSize(n.type) == 4) {
                int32_t v32 = (int32_t)iv;
                std::memcpy(base + n.offset, &v32, 4);
            } else {
                std::memcpy(base + n.offset, &iv, 8);
            }
        }
        return;
    }
    if (n.kind == ShapeNode::Kind::List) {
        if (v.kind != Value::Kind::Arr)
            throw RuntimeError(line, here + " is a list of " +
                std::to_string(n.children.size()) + " in the shape, got " +
                typeName(v) + " — pass a list like [" +
                std::string(n.children.empty() ? "" : "...") + "]");
        if (v.arr->size() != n.children.size())
            throw RuntimeError(line, here + " is a list of " +
                std::to_string(n.children.size()) + " in the shape, got a "
                "list of " + std::to_string(v.arr->size()) +
                " — pass exactly " + std::to_string(n.children.size()) +
                " values, one per declared place");
        for (size_t i = 0; i < n.children.size(); i++)
            packShapeNode(n.children[i], (*v.arr)[i], what,
                          path + "[" + std::to_string(i) + "]", line, base);
        return;
    }
    if (v.kind != Value::Kind::Map || isSetMap(v) ||
        v.map->count("__record") || v.map->count("__module"))
        throw RuntimeError(line, here + " is a shape — pass a map like %{" +
            (n.children.empty() ? std::string()
                                : n.children[0].name + ": ...") +
            "}, got " + typeName(v));
    std::string known;
    for (size_t i = 0; i < n.children.size(); i++) {
        if (i) known += ", ";
        known += n.children[i].name;
    }
    for (const auto& kv : *v.map) {
        bool isKnown = false;
        for (const auto& c : n.children) if (c.name == kv.first) isKnown = true;
        if (!isKnown)
            throw RuntimeError(line, here + " shape has no field '" +
                kv.first + "' — its fields are " + known +
                "; remove '" + kv.first + "' or declare it in the shape");
    }
    for (const auto& c : n.children) {
        auto it = v.map->find(c.name);
        if (it == v.map->end())
            throw RuntimeError(line, here + " shape is missing field '" +
                c.name + "' — pass every field, example %{" + c.name +
                ": 0, ...}");
        packShapeNode(c, it->second, what,
                      path.empty() ? c.name : path + "." + c.name, line, base);
    }
}
inline void packShape(const Value& v, const Shape& sh,
                      const std::string& what, int line, char* base) {
    std::memset(base, 0, (size_t)sh.size);
    packShapeNode(sh.root, v, what, "", line, base);
}
inline Value unpackShapeNode(const ShapeNode& n, const char* base) {
    if (n.kind == ShapeNode::Kind::Leaf) {
        if (n.type == "num") {
            double d;
            std::memcpy(&d, base + n.offset, 8);
            return Value::Num(d);
        }
        if (n.type == "int32") {
            int32_t v32;
            std::memcpy(&v32, base + n.offset, 4);
            return Value::Num((double)v32);
        }
        int64_t iv;
        std::memcpy(&iv, base + n.offset, 8);
        return int64Value(iv);
    }
    if (n.kind == ShapeNode::Kind::List) {
        auto arr = gcMake<std::vector<Value>>(GcKind::Arr);
        for (const auto& c : n.children) arr->push_back(unpackShapeNode(c, base));
        return Value::Arr(arr);
    }
    auto m = gcMake<std::map<std::string, Value>>(GcKind::Map);
    for (const auto& c : n.children) (*m)[c.name] = unpackShapeNode(c, base);
    return Value::Map(m);
}
inline Value unpackShape(const char* base, const Shape& sh) {
    return unpackShapeNode(sh.root, base);
}
struct RetII { uint64_t a, b; };
struct RetID { uint64_t a; double b; };
struct RetDI { double a; uint64_t b; };
struct RetDD { double a, b; };

struct CallbackCtx {
    Value fn;
    CallbackSig sig;
    Interpreter* interp = nullptr;
    std::string paramName;
    int line = 0;
    bool failed = false;
    std::string error;
};
inline thread_local CallbackCtx* callbackSlots[8] = {};
// One generic trampoline per slot and return class, not one per
// signature: on the SysV/AArch64 ABIs integer/pointer arguments
// arrive in the general-register sequence and double arguments in
// the vector-register sequence, each in order, so a trampoline
// taking (u64 x4, double x4) receives every callback shape this
// subset allows and interprets the registers by the declared
// signature. Windows x64 assigns registers by position instead, so
// it gets assembly stubs below that capture both register files
// by position and hand them to the same invoke path.
inline Value callbackArgFromGp(uint64_t raw, const std::string& kind,
                               CallbackCtx* ctx) {
    if (kind == "*int") {
        const int64_t* p = reinterpret_cast<const int64_t*>(raw);
        if (!p) throw RuntimeError(ctx->line, "callback received a null *int — the C side passed no address; check the callback signature against the header");
        return int64Value(*p);
    }
    if (kind == "*int32") {
        const int32_t* p = reinterpret_cast<const int32_t*>(raw);
        if (!p) throw RuntimeError(ctx->line, "callback received a null *int32 — the C side passed no address; check the callback signature against the header");
        return Value::Num((double)*p);
    }
    if (kind == "*num") {
        const double* p = reinterpret_cast<const double*>(raw);
        if (!p) throw RuntimeError(ctx->line, "callback received a null *num — the C side passed no address; check the callback signature against the header");
        return Value::Num(*p);
    }
    if (kind == "str") {
        const char* p = reinterpret_cast<const char*>(raw);
        if (!p) throw RuntimeError(ctx->line, "callback received a null str — the C side passed no text; check the callback signature against the header");
        return Value::Str(std::string(p));
    }
    if (kind == "bytes") {
        const unsigned char* p = reinterpret_cast<const unsigned char*>(raw);
        if (!p) throw RuntimeError(ctx->line, "callback received a null bytes — the C side passed no buffer; check the callback signature against the header");
        return Value::Bytes(std::string((const char*)p));
    }
    if (kind == "int32")
        return Value::Num((double)(int32_t)(raw & 0xFFFFFFFFULL));
    return int64Value((int64_t)raw); // int
}
inline bool callbackInvoke(CallbackCtx* ctx, const uint64_t gp[4],
                           const double fp[4], Value& result) {
    if (!ctx || ctx->failed) return false;
    try {
        std::vector<Value> vals;
        [[maybe_unused]] int gi = 0, fi = 0;
        for (size_t i = 0; i < ctx->sig.params.size(); i++) {
            const std::string& kind = ctx->sig.params[i];
#if defined(VELA_FFI_WIN64)
            // Position registers: parameter i is in GP i / XMM i.
            if (kind == "num") vals.push_back(Value::Num(fp[i]));
            else vals.push_back(callbackArgFromGp(gp[i], kind, ctx));
#else
            if (kind == "num") vals.push_back(Value::Num(fp[fi++]));
            else vals.push_back(callbackArgFromGp(gp[gi++], kind, ctx));
#endif
        }
        Interpreter* I = g_activeInterp ? g_activeInterp : ctx->interp;
        if (!I) throw RuntimeError(ctx->line, "callback has no interpreter — this is a Vela bug; report the borrowed signature that triggered it");
        result = I->call(ctx->fn, vals, ctx->line);
        // Validate the return here so a wrong type latches like any
        // other callback error instead of converting garbage.
        if (ctx->sig.ret == "num") {
            if (!isNumeric(result))
                throw RuntimeError(ctx->line,
                    "callback must return num, got " + typeName(result) +
                    " — return a number from the callback");
        } else if (ctx->sig.ret == "int" || ctx->sig.ret == "int32") {
            wholeValue(result, ctx->sig.ret, "callback return", ctx->line);
        }
        return true;
    } catch (const ErrorSignal& e) {
        ctx->failed = true;
        ctx->error = e.value.kind == Value::Kind::Str ? e.value.s
                                                      : e.value.toString(false);
        return false;
    } catch (const std::exception& e) {
        ctx->failed = true;
        ctx->error = e.what();
        return false;
    } catch (...) {
        ctx->failed = true;
        ctx->error = "unknown callback error";
        return false;
    }
}
#if defined(VELA_FFI_WIN64)
// Windows callback stubs: capture rcx/rdx/r8/r9 and xmm0-3 by
// position, call the C++ helper, answer in both rax and xmm0 so
// the C caller reads whichever its signature promised. Nothing
// throws through a stub: callbackInvoke latches every error.
extern "C" inline void vela_ffi_callback_win(int slot, const uint64_t* gp,
                                             const double* fp, uint64_t* outU,
                                             double* outD) {
    *outU = 0;
    *outD = 0;
    CallbackCtx* ctx = (slot >= 0 && slot < 8) ? callbackSlots[slot] : nullptr;
    Value result;
    if (!callbackInvoke(ctx, gp, fp, result)) return;
    try {
        if (ctx->sig.ret == "num") *outD = numericToDouble(result);
        else if (ctx->sig.ret == "int" || ctx->sig.ret == "int32")
            *outU = (uint64_t)wholeValue(result, ctx->sig.ret,
                                         "callback return", ctx->line);
    } catch (...) {
        *outU = 0;
        *outD = 0;
    }
}
extern "C" {
void vela_ffi_cb_win_0(); void vela_ffi_cb_win_1();
void vela_ffi_cb_win_2(); void vela_ffi_cb_win_3();
void vela_ffi_cb_win_4(); void vela_ffi_cb_win_5();
void vela_ffi_cb_win_6(); void vela_ffi_cb_win_7();
}
#define VELA_FFI_WIN_CB(N)                                                     \
    __asm__(".text\n"                                                          \
            ".globl vela_ffi_cb_win_" #N "\n"                                  \
            ".seh_proc vela_ffi_cb_win_" #N "\n"                               \
            "vela_ffi_cb_win_" #N ":\n"                                        \
            "push %rbp\n"                                                      \
            ".seh_pushreg %rbp\n"                                              \
            "mov %rsp, %rbp\n"                                                 \
            ".seh_setframe %rbp, 0\n"                                          \
            "sub $160, %rsp\n"                                                 \
            ".seh_stackalloc 160\n"                                            \
            ".seh_endprologue\n"                                               \
            "mov %rcx, -64(%rbp)\n"                                            \
            "mov %rdx, -56(%rbp)\n"                                            \
            "mov %r8, -48(%rbp)\n"                                             \
            "mov %r9, -40(%rbp)\n"                                             \
            "movq %xmm0, -96(%rbp)\n"                                          \
            "movq %xmm1, -88(%rbp)\n"                                          \
            "movq %xmm2, -80(%rbp)\n"                                          \
            "movq %xmm3, -72(%rbp)\n"                                          \
            "mov $" #N ", %ecx\n"                                              \
            "lea -64(%rbp), %rdx\n"                                            \
            "lea -96(%rbp), %r8\n"                                             \
            "lea -104(%rbp), %r9\n"                                            \
            "lea -112(%rbp), %rax\n"                                           \
            "mov %rax, 32(%rsp)\n"                                             \
            "call vela_ffi_callback_win\n"                                     \
            "mov -104(%rbp), %rax\n"                                           \
            "movq -112(%rbp), %xmm0\n"                                         \
            "mov %rbp, %rsp\n"                                                 \
            "pop %rbp\n"                                                       \
            "ret\n"                                                            \
            ".seh_endproc\n");
VELA_FFI_WIN_CB(0) VELA_FFI_WIN_CB(1) VELA_FFI_WIN_CB(2) VELA_FFI_WIN_CB(3)
VELA_FFI_WIN_CB(4) VELA_FFI_WIN_CB(5) VELA_FFI_WIN_CB(6) VELA_FFI_WIN_CB(7)
#undef VELA_FFI_WIN_CB
inline void* callbackPtrForSlot(int slot, const CallbackSig&) {
    switch (slot) {
        case 0: return reinterpret_cast<void*>(&vela_ffi_cb_win_0);
        case 1: return reinterpret_cast<void*>(&vela_ffi_cb_win_1);
        case 2: return reinterpret_cast<void*>(&vela_ffi_cb_win_2);
        case 3: return reinterpret_cast<void*>(&vela_ffi_cb_win_3);
        case 4: return reinterpret_cast<void*>(&vela_ffi_cb_win_4);
        case 5: return reinterpret_cast<void*>(&vela_ffi_cb_win_5);
        case 6: return reinterpret_cast<void*>(&vela_ffi_cb_win_6);
        default: return reinterpret_cast<void*>(&vela_ffi_cb_win_7);
    }
}
#else
template <int Slot>
static int64_t trampolineInt(uint64_t a, uint64_t b, uint64_t c, uint64_t d,
                             double w, double x, double y, double z) {
    uint64_t gp[4] = {a, b, c, d};
    double fp[4] = {w, x, y, z};
    CallbackCtx* ctx = callbackSlots[Slot];
    Value result;
    if (!callbackInvoke(ctx, gp, fp, result)) return 0;
    try {
        return wholeValue(result, ctx->sig.ret, "callback return", ctx->line);
    } catch (...) { return 0; }
}
template <int Slot>
static double trampolineNum(uint64_t a, uint64_t b, uint64_t c, uint64_t d,
                            double w, double x, double y, double z) {
    uint64_t gp[4] = {a, b, c, d};
    double fp[4] = {w, x, y, z};
    Value result;
    if (!callbackInvoke(callbackSlots[Slot], gp, fp, result)) return 0;
    return numericToDouble(result);
}
template <int Slot>
static void trampolineVoid(uint64_t a, uint64_t b, uint64_t c, uint64_t d,
                           double w, double x, double y, double z) {
    uint64_t gp[4] = {a, b, c, d};
    double fp[4] = {w, x, y, z};
    Value result;
    callbackInvoke(callbackSlots[Slot], gp, fp, result);
}
template <int Slot>
void* callbackPtr(const CallbackSig& sig) {
    if (sig.ret == "void")
        return reinterpret_cast<void*>(&trampolineVoid<Slot>);
    if (sig.ret == "num")
        return reinterpret_cast<void*>(&trampolineNum<Slot>);
    return reinterpret_cast<void*>(&trampolineInt<Slot>);
}
inline void* callbackPtrForSlot(int slot, const CallbackSig& sig) {
    switch (slot) {
        case 0: return callbackPtr<0>(sig);
        case 1: return callbackPtr<1>(sig);
        case 2: return callbackPtr<2>(sig);
        case 3: return callbackPtr<3>(sig);
        case 4: return callbackPtr<4>(sig);
        case 5: return callbackPtr<5>(sig);
        case 6: return callbackPtr<6>(sig);
        default: return callbackPtr<7>(sig);
    }
}
#endif

// ---- calling -------------------------------------------------------
// One converted argument. A scalar is one eightbyte (bits, with
// isDouble marking the vector class); a shape points at its packed
// bytes and lets the platform dispatcher place it by the real ABI
// rules. variadicTail matters on Windows, where a double tail
// argument travels in both register files at its position.
struct AbiItem {
    bool isShape = false;
    bool isDouble = false;
    bool variadicTail = false;
    uint64_t bits = 0;
    int shapeIndex = -1; // into the call's shape buffers
    int shapeSize = 0;
    bool slotDouble[2] = {false, false};
};
struct CallResult {
    uint64_t rax = 0, rdx = 0, xmm0 = 0, xmm1 = 0;
};
inline bool returnNeedsSret(const Type& rt) {
    if (rt.kind != "shape") return false;
#if defined(VELA_FFI_WIN64)
    return rt.shape.size > 8;
#elif defined(VELA_FFI_SYSV64)
    return rt.shape.size > 16;
#else
    return false; // larger shapes are refused at borrow time there
#endif
}
#if defined(VELA_FFI_SYSV64)
// System V x86-64: GP rdi,rsi,rdx,rcx,r8,r9; vector xmm0-7; the
// rest on the stack in argument order; %al is the vector count for
// variadic callees (ignored by fixed ones). Inputs are parked in a
// 64-byte frame first so no compiler-chosen register can be
// clobbered before it is read; %rsp is aligned to 16 explicitly
// after allocating the stack argument area, because the compiler
// prologue's pushes make its parity unknowable here.
struct SysVCall {
    void* fn;
    const uint64_t* gp;
    const uint64_t* xmm;
    const uint64_t* stack;
    uint64_t count;
    uint64_t al;
    CallResult* out;
};
inline void callSysV64(const SysVCall* in) {
    __asm__ volatile(
        "push %%rbp\n\t"
        "mov %%rsp, %%rbp\n\t"
        "sub $64, %%rsp\n\t"
        "mov %[in], %%rax\n\t"
        "mov (%%rax), %%rcx\n\t"
        "mov %%rcx, -16(%%rbp)\n\t"
        "mov 8(%%rax), %%rcx\n\t"
        "mov %%rcx, -24(%%rbp)\n\t"
        "mov 16(%%rax), %%rcx\n\t"
        "mov %%rcx, -32(%%rbp)\n\t"
        "mov 24(%%rax), %%rcx\n\t"
        "mov %%rcx, -40(%%rbp)\n\t"
        "mov 32(%%rax), %%rcx\n\t"
        "mov %%rcx, -48(%%rbp)\n\t"
        "mov 40(%%rax), %%rcx\n\t"
        "mov %%rcx, -56(%%rbp)\n\t"
        "mov 48(%%rax), %%rcx\n\t"
        "mov %%rcx, -64(%%rbp)\n\t"
        "mov -48(%%rbp), %%rax\n\t"
        "shl $3, %%rax\n\t"
        "add $15, %%rax\n\t"
        "and $-16, %%rax\n\t"
        "sub %%rax, %%rsp\n\t"
        "and $-16, %%rsp\n\t"
        "xor %%ecx, %%ecx\n\t"
        "mov -40(%%rbp), %%rsi\n\t"
        "1:\n\t"
        "cmp -48(%%rbp), %%rcx\n\t"
        "jae 2f\n\t"
        "mov (%%rsi,%%rcx,8), %%rax\n\t"
        "mov %%rax, (%%rsp,%%rcx,8)\n\t"
        "inc %%rcx\n\t"
        "jmp 1b\n\t"
        "2:\n\t"
        "mov -32(%%rbp), %%rax\n\t"
        "movq (%%rax), %%xmm0\n\t"
        "movq 8(%%rax), %%xmm1\n\t"
        "movq 16(%%rax), %%xmm2\n\t"
        "movq 24(%%rax), %%xmm3\n\t"
        "movq 32(%%rax), %%xmm4\n\t"
        "movq 40(%%rax), %%xmm5\n\t"
        "movq 48(%%rax), %%xmm6\n\t"
        "movq 56(%%rax), %%xmm7\n\t"
        "mov -24(%%rbp), %%rax\n\t"
        "mov (%%rax), %%rdi\n\t"
        "mov 8(%%rax), %%rsi\n\t"
        "mov 16(%%rax), %%rdx\n\t"
        "mov 24(%%rax), %%rcx\n\t"
        "mov 32(%%rax), %%r8\n\t"
        "mov 40(%%rax), %%r9\n\t"
        "mov -16(%%rbp), %%r10\n\t"
        "mov -56(%%rbp), %%rax\n\t"
        "call *%%r10\n\t"
        "mov -64(%%rbp), %%rcx\n\t"
        "mov %%rax, (%%rcx)\n\t"
        "mov %%rdx, 8(%%rcx)\n\t"
        "movq %%xmm0, 16(%%rcx)\n\t"
        "movq %%xmm1, 24(%%rcx)\n\t"
        "lea -64(%%rbp), %%rsp\n\t"
        "add $64, %%rsp\n\t"
        "pop %%rbp\n\t"
        :
        : [in] "r"(in)
        : "rax", "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10", "r11",
          "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7",
          "xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14",
          "xmm15", "memory", "cc");
}
inline CallResult dispatch(void* fn, const std::vector<AbiItem>& items,
                           const std::vector<std::vector<char>>& shapes,
                           char* sret, const Type&) {
    uint64_t gp[6] = {}, xmm[8] = {};
    std::vector<uint64_t> stack;
    int gpUsed = 0, xmmUsed = 0;
    if (sret) gp[gpUsed++] = reinterpret_cast<uint64_t>(sret);
    for (const AbiItem& item : items) {
        if (item.isShape) {
            const char* bytes = shapes[(size_t)item.shapeIndex].data();
            int slots = (item.shapeSize + 7) / 8;
            auto slotBits = [&](int slot) {
                uint64_t bits = 0;
                int n = std::min(8, item.shapeSize - slot * 8);
                std::memcpy(&bits, bytes + slot * 8, (size_t)n);
                return bits;
            };
            if (item.shapeSize > 16) {
                // MEMORY class: the whole shape on the stack.
                for (int slot = 0; slot < slots; slot++)
                    stack.push_back(slotBits(slot));
                continue;
            }
            int gpNeed = 0, xmmNeed = 0;
            for (int slot = 0; slot < slots; slot++)
                (item.slotDouble[slot] ? xmmNeed : gpNeed)++;
            if (gpUsed + gpNeed > 6 || xmmUsed + xmmNeed > 8) {
                // If either class is full the whole shape goes on
                // the stack, never half in registers.
                for (int slot = 0; slot < slots; slot++)
                    stack.push_back(slotBits(slot));
                continue;
            }
            for (int slot = 0; slot < slots; slot++) {
                if (item.slotDouble[slot]) xmm[xmmUsed++] = slotBits(slot);
                else gp[gpUsed++] = slotBits(slot);
            }
        } else if (item.isDouble) {
            if (xmmUsed < 8) xmm[xmmUsed++] = item.bits;
            else stack.push_back(item.bits);
        } else {
            if (gpUsed < 6) gp[gpUsed++] = item.bits;
            else stack.push_back(item.bits);
        }
    }
    CallResult result;
    SysVCall call{fn, gp, xmm, stack.data(), (uint64_t)stack.size(),
                  (uint64_t)xmmUsed, &result};
    callSysV64(&call);
    return result;
}
#elif defined(VELA_FFI_WIN64)
// Windows x64: registers by position (rcx,rdx,r8,r9 / xmm0-3),
// then stack slots after 32 bytes of shadow space. A double tail
// argument of a variadic call is duplicated into the GP register
// at its position; a fixed double travels in XMM only.
struct WinCall {
    void* fn;
    const uint64_t* gp;
    const uint64_t* xmm;
    const uint64_t* stack;
    uint64_t count;
    CallResult* out;
};
inline void callWin64(const WinCall* in) {
    __asm__ volatile(
        "push %%rbp\n\t"
        "mov %%rsp, %%rbp\n\t"
        "sub $64, %%rsp\n\t"
        "mov %[in], %%rax\n\t"
        "mov (%%rax), %%rcx\n\t"
        "mov %%rcx, -16(%%rbp)\n\t"
        "mov 8(%%rax), %%rcx\n\t"
        "mov %%rcx, -24(%%rbp)\n\t"
        "mov 16(%%rax), %%rcx\n\t"
        "mov %%rcx, -32(%%rbp)\n\t"
        "mov 24(%%rax), %%rcx\n\t"
        "mov %%rcx, -40(%%rbp)\n\t"
        "mov 32(%%rax), %%rcx\n\t"
        "mov %%rcx, -48(%%rbp)\n\t"
        "mov 40(%%rax), %%rcx\n\t"
        "mov %%rcx, -56(%%rbp)\n\t"
        "mov -48(%%rbp), %%rax\n\t"
        "shl $3, %%rax\n\t"
        "add $47, %%rax\n\t"
        "and $-16, %%rax\n\t"
        "sub %%rax, %%rsp\n\t"
        "and $-16, %%rsp\n\t"
        "xor %%ecx, %%ecx\n\t"
        "mov -40(%%rbp), %%rsi\n\t"
        "1:\n\t"
        "cmp -48(%%rbp), %%rcx\n\t"
        "jae 2f\n\t"
        "mov (%%rsi,%%rcx,8), %%rax\n\t"
        "mov %%rax, 32(%%rsp,%%rcx,8)\n\t"
        "inc %%rcx\n\t"
        "jmp 1b\n\t"
        "2:\n\t"
        "mov -32(%%rbp), %%rax\n\t"
        "movq (%%rax), %%xmm0\n\t"
        "movq 8(%%rax), %%xmm1\n\t"
        "movq 16(%%rax), %%xmm2\n\t"
        "movq 24(%%rax), %%xmm3\n\t"
        "mov -24(%%rbp), %%rax\n\t"
        "mov (%%rax), %%rcx\n\t"
        "mov 8(%%rax), %%rdx\n\t"
        "mov 16(%%rax), %%r8\n\t"
        "mov 24(%%rax), %%r9\n\t"
        "mov -16(%%rbp), %%r10\n\t"
        "call *%%r10\n\t"
        "mov -56(%%rbp), %%rcx\n\t"
        "mov %%rax, (%%rcx)\n\t"
        "movq %%xmm0, 16(%%rcx)\n\t"
        "lea -64(%%rbp), %%rsp\n\t"
        "add $64, %%rsp\n\t"
        "pop %%rbp\n\t"
        :
        : [in] "r"(in)
        : "rax", "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10", "r11",
          "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "memory", "cc");
}
inline CallResult dispatch(void* fn, const std::vector<AbiItem>& items,
                           const std::vector<std::vector<char>>& shapes,
                           char* sret, const Type&) {
    uint64_t gp[4] = {}, xmm[4] = {};
    std::vector<uint64_t> stack;
    int pos = 0;
    auto place = [&](uint64_t gpBits, uint64_t xmmBits, bool hasGp,
                     bool hasXmm) {
        if (pos < 4) {
            if (hasGp) gp[pos] = gpBits;
            if (hasXmm) xmm[pos] = xmmBits;
        } else {
            stack.push_back(hasGp ? gpBits : xmmBits);
        }
        pos++;
    };
    if (sret) place(reinterpret_cast<uint64_t>(sret), 0, true, false);
    for (const AbiItem& item : items) {
        if (item.isShape) {
            const char* bytes = shapes[(size_t)item.shapeIndex].data();
            if (item.shapeSize <= 8) {
                uint64_t bits = 0;
                std::memcpy(&bits, bytes, (size_t)item.shapeSize);
                place(bits, 0, true, false);
            } else {
                // By reference to the copy, which lives for the call.
                place(reinterpret_cast<uint64_t>(bytes), 0, true, false);
            }
        } else if (item.isDouble) {
            place(item.bits, item.bits, item.variadicTail, true);
        } else {
            place(item.bits, 0, true, false);
        }
    }
    CallResult result;
    WinCall call{fn, gp, xmm, stack.data(), (uint64_t)stack.size(),
                 &result};
    callWin64(&call);
    return result;
}
#else
inline CallResult dispatch(void* fn, const std::vector<AbiItem>& items,
                           const std::vector<std::vector<char>>& shapes,
                           char*, const Type& returnType) {
    std::vector<Arg> args;
    for (const AbiItem& item : items) {
        if (!item.isShape) {
            Arg a;
            a.isDouble = item.isDouble;
            if (a.isDouble) std::memcpy(&a.d, &item.bits, 8);
            else a.u = item.bits;
            args.push_back(a);
            continue;
        }
        const char* bytes = shapes[(size_t)item.shapeIndex].data();
        int slots = (item.shapeSize + 7) / 8;
        for (int slot = 0; slot < slots; slot++) {
            Arg a;
            uint64_t bits = 0;
            int n = std::min(8, item.shapeSize - slot * 8);
            std::memcpy(&bits, bytes + slot * 8, (size_t)n);
            a.isDouble = item.slotDouble[slot];
            if (a.isDouble) std::memcpy(&a.d, &bits, 8);
            else a.u = bits;
            args.push_back(a);
        }
    }
    CallResult result;
    const std::string& rt = returnType.kind;
    if (rt == "void") {
        callRec<8, void>(fn, args, 0);
    } else if (rt == "num") {
        double d = callRec<8, double>(fn, args, 0);
        std::memcpy(&result.xmm0, &d, 8);
    } else if (rt == "shape") {
        const Shape& sh = returnType.shape;
        if (sh.slots == 1) {
            if (sh.slotDouble[0]) {
                double d = callRec<8, double>(fn, args, 0);
                std::memcpy(&result.xmm0, &d, 8);
            } else {
                result.rax = callRec<8, uint64_t>(fn, args, 0);
            }
        } else if (!sh.slotDouble[0] && !sh.slotDouble[1]) {
            RetII r = callRec<8, RetII>(fn, args, 0);
            result.rax = r.a; result.rdx = r.b;
        } else if (!sh.slotDouble[0] && sh.slotDouble[1]) {
            RetID r = callRec<8, RetID>(fn, args, 0);
            result.rax = r.a;
            std::memcpy(&result.xmm1, &r.b, 8);
        } else if (sh.slotDouble[0] && !sh.slotDouble[1]) {
            RetDI r = callRec<8, RetDI>(fn, args, 0);
            std::memcpy(&result.xmm0, &r.a, 8);
            result.rdx = r.b;
        } else {
            RetDD r = callRec<8, RetDD>(fn, args, 0);
            std::memcpy(&result.xmm0, &r.a, 8);
            std::memcpy(&result.xmm1, &r.b, 8);
        }
    } else {
        result.rax = callRec<8, uint64_t>(fn, args, 0);
    }
    return result;
}
#endif
} // namespace vela_ffi

Value BorrowStmt::execImpl(const EnvPtr& env, Interpreter& I) {
#if defined(_WIN32) && !defined(VELA_FFI_WIN64)
    (void)env; (void)I;
    throw RuntimeError(line,
        "borrow is not available in this Windows build — it needs the "
        "64-bit MinGW build, which loads libraries with "
        "LoadLibrary/GetProcAddress and follows the Win64 calling "
        "rules; rebuild with `make windows`, or call the library "
        "from a helper process");
#else
    std::string tried, lastError;
    void* lib = vela_ffi::loadLibrary(
        vela_ffi::libraryCandidates(library), tried, lastError);
    if (!lib)
        throw RuntimeError(line,
            "borrow: could not load library \"" + library + "\" (tried " + tried + ")" +
            (lastError.empty() ? "" : " — " + lastError) +
            ". Check the name, or give a full path: borrow \"/path/to/libfoo.so\" as Foo { ... }");
    auto ns = gcMake<std::map<std::string, Value>>(GcKind::Map);
    for (const FfiSig& sig : sigs) {
        std::string symError;
        void* sym = vela_ffi::findSymbol(lib, sig.name, symError);
        if (!sym)
            throw RuntimeError(sig.line,
                "borrow: library \"" + library + "\" has no function '" + sig.name + "'" +
                (symError.empty() ? "" : " — " + symError) +
                ". Check the spelling against the library's header");
        // Parse and validate the signature once, here: shape layout,
        // the variadic tail, callback shape, and the argument-size
        // budget are borrow-time errors, not call-time surprises.
        std::vector<vela_ffi::Type> paramTypes;
        int eightbytes = 0;
        int variadicAt = -1; // index of the `rest` parameter
        for (size_t i = 0; i < sig.params.size(); i++) {
            if (sig.params[i].first == "rest" && variadicAt < 0)
                variadicAt = (int)i;
            paramTypes.push_back(vela_ffi::parseType(sig.params[i].second, sig.line));
            eightbytes += vela_ffi::slotCount(paramTypes.back());
        }
        vela_ffi::Type returnType = vela_ffi::parseType(sig.returnType, sig.line);
        if (variadicAt == 0)
            throw RuntimeError(sig.line, "borrow signature '" + sig.name +
                "' starts with rest — a C variadic function needs at "
                "least one fixed parameter before its ... arguments; "
                "declare the fixed parameters first, then rest: and "
                "the tail types, example printf(fmt: str, rest: int32)");
        if (variadicAt > 0) {
            for (size_t i = (size_t)variadicAt; i < paramTypes.size(); i++) {
                const std::string& kind = paramTypes[i].kind;
                if (kind == "arr" || kind == "fn")
                    throw RuntimeError(sig.line, "borrow signature '" +
                        sig.name + "' declares " +
                        vela_ffi::prettyType(paramTypes[i].text) +
                        " in its rest tail — a variadic tail argument is "
                        "num, int, int32, str, bytes or shape { ... }; "
                        "move arrays and callbacks into the fixed "
                        "parameters, or wrap the C function in a helper");
            }
        }
        if (eightbytes > vela_ffi::kMaxArgEightbytes)
            throw RuntimeError(sig.line, "borrow signature '" + sig.name +
                "' passes " + std::to_string(eightbytes) + " eightbytes "
                "of arguments — Vela borrow supports at most " +
                std::to_string(vela_ffi::kMaxArgEightbytes) +
                "; split the shape, pass fewer fields, or wrap the C "
                "function in a smaller helper library function");
#if !defined(VELA_FFI_SYSV64) && !defined(VELA_FFI_WIN64)
        if (variadicAt > 0)
            throw RuntimeError(sig.line, "borrow signature '" + sig.name +
                "' is variadic (rest) — on this platform borrow cannot "
                "call variadic C functions yet (x86-64 only); declare "
                "a fixed signature for the exact call, or wrap the C "
                "function in a helper library function");
        for (const auto& t : paramTypes)
            if (t.kind == "shape" && t.shape.size > 16)
                throw RuntimeError(sig.line, "borrow signature '" +
                    sig.name + "' passes a " +
                    std::to_string(t.shape.size) + "-byte shape — on "
                    "this platform borrow supports shapes up to 16 "
                    "bytes by value (x86-64 carries larger ones); pass "
                    "the fields as separate parameters, or wrap the C "
                    "function in a helper library function");
        if (returnType.kind == "shape" && returnType.shape.size > 16)
            throw RuntimeError(sig.line, "borrow signature '" + sig.name +
                "' returns a " + std::to_string(returnType.shape.size) +
                "-byte shape — on this platform borrow supports shape "
                "returns up to 16 bytes (x86-64 carries larger ones); "
                "wrap the C function in a helper library function");
        if (eightbytes > 8)
            throw RuntimeError(sig.line, "borrow signature '" + sig.name +
                "' needs " + std::to_string(eightbytes) + " register "
                "slots — on this platform Vela borrow supports at most "
                "8 (a shape over 8 bytes counts as 2); wrap the C "
                "function in a smaller helper library function");
#endif
        auto native = std::make_shared<NativeFunction>();
        native->displayName = sig.name;
        native->nativeName = "borrow"; // touches: native code can touch files+net
        std::vector<std::string> paramNames;
        for (const auto& prm : sig.params) paramNames.push_back(prm.first);
        native->paramNames = paramNames;
        std::string libName = library;
        FfiSig sigCopy = sig;
        Interpreter* interpPtr = &I;
        native->fn = [sym, sigCopy, libName, paramTypes, returnType,
                      variadicAt, interpPtr]
                     (std::vector<Value>& args) -> Value {
            auto plain = [&](const std::string& why) -> RuntimeError {
                std::string shape = sigCopy.name + "(";
                for (size_t i = 0; i < sigCopy.params.size(); i++) {
                    if (i) shape += ", ";
                    if ((int)i == variadicAt) shape += "...";
                    shape += sigCopy.params[i].first + ": " +
                             vela_ffi::prettyType(sigCopy.params[i].second);
                }
                shape += "): " + vela_ffi::prettyType(sigCopy.returnType);
                return RuntimeError(sigCopy.line,
                    "borrowed " + shape + " from \"" + libName + "\": " + why);
            };
            size_t fixedCount = variadicAt > 0 ? (size_t)variadicAt
                                               : sigCopy.params.size();
            if (variadicAt > 0) {
                if (args.size() < fixedCount || args.size() > sigCopy.params.size())
                    throw plain("expects " + std::to_string(fixedCount) +
                        " fixed argument(s) plus up to " +
                        std::to_string(sigCopy.params.size() - fixedCount) +
                        " declared rest argument(s), got " +
                        std::to_string(args.size()) +
                        " — pass the fixed arguments and a prefix of the "
                        "declared tail; for a longer tail declare each "
                        "extra rest type in the signature (another borrow "
                        "block can hold a second tail shape for the same "
                        "function)");
            } else if (args.size() != sigCopy.params.size()) {
                throw plain("expects " + std::to_string(sigCopy.params.size()) +
                            " argument(s), got " + std::to_string(args.size()) +
                            " — pass exactly the declared parameters");
            }
            // Buffers live until the call returns; a trailing NUL is
            // appended so C string readers stop at the end.
            std::vector<std::string> buffers;
            buffers.reserve(args.size());
            struct ArrBuffer {
                Value arr;
                std::string elem;
                std::vector<char> buf;
            };
            std::vector<ArrBuffer> arrBuffers;
            std::vector<std::vector<char>> shapeBuffers;
            std::vector<std::unique_ptr<vela_ffi::CallbackCtx>> contexts;
            std::vector<std::pair<int, vela_ffi::CallbackCtx*>> savedSlots;
            std::vector<vela_ffi::AbiItem> items;
            auto restoreSlots = [&]() {
                for (auto& sv : savedSlots)
                    vela_ffi::callbackSlots[sv.first] = sv.second;
                savedSlots.clear();
            };
            try {
            for (size_t i = 0; i < args.size(); i++) {
                const vela_ffi::Type& type = paramTypes[i];
                const std::string& pname = sigCopy.params[i].first;
                const Value& v = args[i];
                vela_ffi::AbiItem item;
                item.variadicTail = variadicAt > 0 && (int)i >= variadicAt;
                if (type.kind == "num") {
                    if (!isNumeric(v))
                        throw plain("parameter '" + pname + "' is num (C double), got " + typeName(v) + " — pass a number");
                    double d = numericToDouble(v);
                    item.isDouble = true;
                    std::memcpy(&item.bits, &d, 8);
                    items.push_back(item);
                } else if (type.kind == "int" || type.kind == "int32") {
                    int64_t iv = vela_ffi::wholeValue(v, type.kind,
                        "parameter '" + pname + "'", sigCopy.line);
                    item.bits = static_cast<uint64_t>(iv);
                    items.push_back(item);
                } else if (type.kind == "str") {
                    if (v.kind != Value::Kind::Str)
                        throw plain("parameter '" + pname + "' is str (C char*), got " + typeName(v) +
                                    (v.kind == Value::Kind::Bytes
                                         ? " — declare it bytes, or convert with to_text(...)"
                                         : " — pass a string"));
                    if (v.s.find('\0') != std::string::npos)
                        throw plain("parameter '" + pname + "' contains a NUL byte, which a C string cannot hold — declare it bytes instead");
                    buffers.push_back(v.s);
                    item.bits = reinterpret_cast<uint64_t>(buffers.back().c_str());
                    items.push_back(item);
                } else if (type.kind == "bytes") {
                    if (v.kind != Value::Kind::Bytes)
                        throw plain("parameter '" + pname + "' is bytes (C unsigned char*), got " + typeName(v) +
                                    (v.kind == Value::Kind::Str
                                         ? " — declare it str, or convert with from_text(...)"
                                         : " — pass a bytes value"));
                    buffers.push_back(v.s);
                    buffers.back().push_back('\0');
                    item.bits = reinterpret_cast<uint64_t>(buffers.back().data());
                    items.push_back(item);
                } else if (type.kind == "arr") {
                    if (v.kind != Value::Kind::Arr)
                        throw plain("parameter '" + pname + "' is arr<" +
                                    type.elem + ">, got " + typeName(v) +
                                    " — pass a list of numbers; it is copied "
                                    "in and back out, so C-side changes "
                                    "(qsort) land in your list");
                    ArrBuffer ab;
                    ab.arr = v;
                    ab.elem = type.elem;
                    int esz = vela_ffi::scalarSize(type.elem);
                    ab.buf.assign(std::max<size_t>(v.arr->size() * esz, 8), 0);
                    for (size_t k = 0; k < v.arr->size(); k++) {
                        const Value& e = (*v.arr)[k];
                        if (type.elem == "num") {
                            if (!isNumeric(e))
                                throw plain("parameter '" + pname +
                                    "' element " + std::to_string(k) +
                                    " is num, got " + typeName(e) +
                                    " — pass a list of numbers");
                            double d = numericToDouble(e);
                            std::memcpy(ab.buf.data() + k * esz, &d, 8);
                        } else {
                            int64_t iv = vela_ffi::wholeValue(e, type.elem,
                                "parameter '" + pname + "' element " +
                                std::to_string(k), sigCopy.line);
                            if (esz == 4) {
                                int32_t v32 = (int32_t)iv;
                                std::memcpy(ab.buf.data() + k * esz, &v32, 4);
                            } else {
                                std::memcpy(ab.buf.data() + k * esz, &iv, 8);
                            }
                        }
                    }
                    arrBuffers.push_back(std::move(ab));
                    item.bits = reinterpret_cast<uint64_t>(arrBuffers.back().buf.data());
                    items.push_back(item);
                } else if (type.kind == "shape") {
                    shapeBuffers.emplace_back((size_t)type.shape.size, 0);
                    vela_ffi::packShape(v, type.shape,
                        "parameter '" + pname + "'", sigCopy.line,
                        shapeBuffers.back().data());
                    item.isShape = true;
                    item.shapeIndex = (int)shapeBuffers.size() - 1;
                    item.shapeSize = type.shape.size;
                    item.slotDouble[0] = type.shape.slotDouble[0];
                    item.slotDouble[1] = type.shape.slotDouble[1];
                    items.push_back(item);
                } else if (type.kind == "fn") {
                    if (v.kind != Value::Kind::Func &&
                        v.kind != Value::Kind::Native)
                        throw plain("parameter '" + pname + "' is a callback " +
                                    vela_ffi::prettyType(type.text) +
                                    ", got " + typeName(v) +
                                    " — pass a Vela function; C calls it "
                                    "during this borrowed call");
                    auto ctx = std::make_unique<vela_ffi::CallbackCtx>();
                    ctx->fn = v;
                    ctx->sig = type.cb;
                    ctx->interp = interpPtr;
                    ctx->paramName = pname;
                    ctx->line = sigCopy.line;
                    int slot = (int)i;
                    savedSlots.push_back({slot, vela_ffi::callbackSlots[slot]});
                    vela_ffi::callbackSlots[slot] = ctx.get();
                    contexts.push_back(std::move(ctx));
                    item.bits = reinterpret_cast<uint64_t>(
                        vela_ffi::callbackPtrForSlot(slot, type.cb));
                    items.push_back(item);
                }
            }
            } catch (...) {
                restoreSlots();
                throw;
            }
            std::vector<char> sretBuffer;
            char* sret = nullptr;
            if (vela_ffi::returnNeedsSret(returnType)) {
                sretBuffer.assign((size_t)returnType.shape.size, 0);
                sret = sretBuffer.data();
            }
            vela_ffi::CallResult result = vela_ffi::dispatch(
                sym, items, shapeBuffers, sret, returnType);
            // Lifetime ends here: callbacks C stored become no-ops,
            // arr<...> contents copy back into the caller's list
            // (even when a callback failed — qsort may have partly
            // sorted, and hiding that would be a lie), then a
            // latched callback error is rethrown in Vela.
            restoreSlots();
            for (auto& ab : arrBuffers) {
                int esz = vela_ffi::scalarSize(ab.elem);
                for (size_t k = 0; k < ab.arr.arr->size(); k++) {
                    if (ab.elem == "num") {
                        double d;
                        std::memcpy(&d, ab.buf.data() + k * esz, 8);
                        (*ab.arr.arr)[k] = Value::Num(d);
                    } else if (esz == 4) {
                        int32_t v32;
                        std::memcpy(&v32, ab.buf.data() + k * esz, 4);
                        (*ab.arr.arr)[k] = Value::Num((double)v32);
                    } else {
                        int64_t iv;
                        std::memcpy(&iv, ab.buf.data() + k * esz, 8);
                        (*ab.arr.arr)[k] = vela_ffi::int64Value(iv);
                    }
                }
            }
            for (auto& ctx : contexts)
                if (ctx->failed)
                    throw plain("callback '" + ctx->paramName + "' failed: " +
                                ctx->error);
            const std::string& rt = returnType.kind;
            if (rt == "void") return Value::Nil();
            if (rt == "num") {
                double d;
                std::memcpy(&d, &result.xmm0, 8);
                return Value::Num(d);
            }
            if (rt == "shape") {
                if (sret) return vela_ffi::unpackShape(sret, returnType.shape);
                // Register return: eightbyte 0 in rax/xmm0, eightbyte
                // 1 in rdx/xmm1 by class (Windows: one eightbyte in
                // rax, whatever it holds).
                std::vector<char> bytes((size_t)returnType.shape.size, 0);
                for (int slot = 0; slot < returnType.shape.slots; slot++) {
                    uint64_t bits;
#if defined(VELA_FFI_WIN64)
                    bits = result.rax;
#else
                    bits = returnType.shape.slotDouble[slot]
                        ? (slot == 0 ? result.xmm0 : result.xmm1)
                        : (slot == 0 ? result.rax : result.rdx);
#endif
                    int n = std::min(8, returnType.shape.size - slot * 8);
                    std::memcpy(bytes.data() + slot * 8, &bits, (size_t)n);
                }
                return vela_ffi::unpackShape(bytes.data(), returnType.shape);
            }
            if (rt == "int")
                return vela_ffi::int64Value(static_cast<int64_t>(result.rax));
            if (rt == "int32")
                return Value::Num((double)(int32_t)(result.rax & 0xFFFFFFFFULL));
            // str / bytes return: copy up to the NUL. The C side keeps
            // ownership; Vela never frees a borrowed pointer.
            const char* text = reinterpret_cast<const char*>(result.rax);
            if (!text)
                throw plain("returned a null pointer for " + rt +
                            " — the C function failed, or the signature's "
                            "return type is wrong; check the header and "
                            "the arguments");
            std::string copied(text);
            return rt == "str" ? Value::Str(copied) : Value::Bytes(copied);
        };
        (*ns)[sig.name] = Value::Native(native);
    }
    env->define(asName, Value::Map(ns), true);
    return Value::Nil();
#endif
}

Value ImportStmt::execImpl(const EnvPtr& env, Interpreter& I) {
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

Value RecordConstructExpr::evalImpl(const EnvPtr& env, Interpreter& I) {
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

