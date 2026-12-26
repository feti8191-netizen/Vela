// ---------------------------------------------------------------------------
// Parallel workers (std/parallel): each job runs in a forked child
// process, so a job cannot mutate the parent's (or a sibling's)
// values — isolation is the operating system's, not a promise.
// Results and captured stdout come back in input order, however the
// workers finish, so `together` is deterministic. Only plain data
// crosses back (nil/bool/number/bigint/decimal/text/bytes/list/map);
// functions, flows, tensors and records are refused by name.
// ---------------------------------------------------------------------------
namespace vela_parallel {
static void putLen(std::string& out, size_t n) {
    for (int i = 0; i < 8; i++) out += (char)((n >> (8 * i)) & 0xff);
}
static bool getLen(const std::string& s, size_t& at, size_t& n) {
    if (at + 8 > s.size()) return false;
    n = 0;
    for (int i = 0; i < 8; i++) n |= (size_t)(unsigned char)s[at + i] << (8 * i);
    at += 8;
    return true;
}
static bool encode(const Value& v, std::string& out, std::string& err,
                   int depth, std::unordered_set<const void*>& seen) {
    if (depth > 100) { err = "value nested too deeply"; return false; }
    if (out.size() > (size_t)64 * 1024 * 1024) { err = "result larger than 64 MiB"; return false; }
    switch (v.kind) {
        case Value::Kind::Nil: out += 'N'; return true;
        case Value::Kind::Bool: out += v.b ? 'T' : 'F'; return true;
        case Value::Kind::Num: {
            if (!std::isfinite(v.n)) { err = "non-finite number"; return false; }
            uint64_t bits; std::memcpy(&bits, &v.n, 8);
            out += 'D'; putLen(out, (size_t)bits); return true;
        }
        case Value::Kind::Str: case Value::Kind::Bytes:
            out += v.kind == Value::Kind::Str ? 'S' : 'B';
            putLen(out, v.s.size()); out += v.s; return true;
        case Value::Kind::Big: {
            std::string t = bigToString(*v.big);
            out += 'G'; putLen(out, t.size()); out += t; return true;
        }
        case Value::Kind::Dec: {
            std::string t = decToString(DecVal{*v.big, v.decScale});
            out += 'E'; putLen(out, t.size()); out += t; return true;
        }
        case Value::Kind::Arr: {
            if (!seen.insert(v.arr.get()).second) { err = "cyclic list"; return false; }
            out += 'A'; putLen(out, v.arr->size());
            for (auto& item : *v.arr)
                if (!encode(item, out, err, depth + 1, seen)) return false;
            seen.erase(v.arr.get());
            return true;
        }
        case Value::Kind::Map: {
            if (v.map->count("__record") || v.map->count("__set") ||
                v.map->count("__channel") || v.map->count("__tag")) {
                err = "record/set/channel/enum value"; return false;
            }
            if (!seen.insert(v.map.get()).second) { err = "cyclic map"; return false; }
            out += 'M'; putLen(out, v.map->size());
            for (auto& kv : *v.map) {
                putLen(out, kv.first.size()); out += kv.first;
                if (!encode(kv.second, out, err, depth + 1, seen)) return false;
            }
            seen.erase(v.map.get());
            return true;
        }
        default:
            err = "function/flow/tensor/range value"; return false;
    }
}
static bool decode(const std::string& s, size_t& at, Value& out, int depth) {
    if (depth > 100 || at >= s.size()) return false;
    char tag = s[at++];
    size_t n = 0;
    switch (tag) {
        case 'N': out = Value::Nil(); return true;
        case 'T': out = Value::Bool(true); return true;
        case 'F': out = Value::Bool(false); return true;
        case 'D': {
            if (!getLen(s, at, n)) return false;
            uint64_t bits = n; double d; std::memcpy(&d, &bits, 8);
            out = Value::Num(d); return true;
        }
        case 'S': case 'B': case 'G': case 'E': {
            if (!getLen(s, at, n) || at + n > s.size()) return false;
            std::string t = s.substr(at, n); at += n;
            if (tag == 'S') out = Value::Str(t);
            else if (tag == 'B') out = Value::Bytes(t);
            else if (tag == 'G') {
                bool ok = false; BigInt b = bigFromString(t, ok);
                if (!ok) return false;
                out = Value::Big(b);
            } else {
                bool ok = false; DecVal d = decParse(t, ok);
                if (!ok) return false;
                out = Value::Dec(d);
            }
            return true;
        }
        case 'A': {
            if (!getLen(s, at, n) || n > 10000000) return false;
            auto arr = gcMake<std::vector<Value>>(GcKind::Arr);
            for (size_t i = 0; i < n; i++) {
                Value item;
                if (!decode(s, at, item, depth + 1)) return false;
                arr->push_back(item);
            }
            out = Value::Arr(arr); return true;
        }
        case 'M': {
            if (!getLen(s, at, n) || n > 10000000) return false;
            auto m = gcMake<std::map<std::string, Value>>(GcKind::Map);
            for (size_t i = 0; i < n; i++) {
                size_t klen = 0;
                if (!getLen(s, at, klen) || at + klen > s.size()) return false;
                std::string key = s.substr(at, klen); at += klen;
                Value item;
                if (!decode(s, at, item, depth + 1)) return false;
                (*m)[key] = item;
            }
            out = Value::Map(m); return true;
        }
        default: return false;
    }
}
} // namespace vela_parallel

