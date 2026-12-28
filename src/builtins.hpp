Interpreter::Interpreter() : rng(std::random_device{}()) {
    if (const char* e = std::getenv("VELA_VM")) {
        std::string v = e;
        if (v == "0" || v == "off" || v == "false" || v == "no") vmOn = false;
        else if (v == "1" || v == "on" || v == "true" || v == "yes") vmOn = true;
    }
    builtins = makeEnv();
    global = makeEnv(builtins);

    auto def = [&](const std::string& name,
                   std::function<Value(std::vector<Value>&)> f) {
        auto nf = std::make_shared<NativeFunction>();
        nf->fn = std::move(f);
        nf->nativeName = name;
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

    // Whole-number argument rule (§13): an argument that names a
    // count, size, width, index, axis or seed must be whole — a
    // fraction throws instead of silently truncating, everywhere.
    auto wholeAxis = [](const Value& v, const std::string& what) -> long long {
        long long out = 0;
        if (!numericWholeClamped(v, out))
            throw RuntimeError(0, what + " axis must be a whole number — round first with floor(...) or round(...)");
        return out;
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
        if (v.kind == Value::Kind::Str) return Value::Num(static_cast<double>(utf8CharCount(v, false)));
        if (v.kind == Value::Kind::Bytes) return Value::Num(static_cast<double>(v.s.size()));
        if (v.kind == Value::Kind::Arr) return Value::Num(static_cast<double>(v.arr->size()));
        if (v.kind == Value::Kind::Map) {
            Value vv = v;
            if (g_activeInterp) syncModuleMap(vv, *g_activeInterp);
            bool shaped = isShapedMap(vv);
            bool hasTag = vv.map->count("__tag") > 0;
            size_t n = 0;
            for (const auto& kv : *vv.map) {
                if (shaped && isInternalKey(kv.first)) continue;
                // enum payloads store fields twice (number + name)
                if (hasTag && !kv.first.empty() &&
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
        throw RuntimeError(0, "len expects a string, bytes, array, map, set, range, or tensor");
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
        if (args.size() != 1 ||
            (args[0].kind != Value::Kind::Str && args[0].kind != Value::Kind::Bytes))
            throw RuntimeError(0, "byte_len expects a string or bytes");
        return Value::Num((double)args[0].s.size());
    });
    // bytes: raw byte values (0-255), for files, hashing, HTTP bodies
    // and native calls — where text (UTF-8 str) is the wrong shape.
    def("bytes", [](std::vector<Value>& args) -> Value {
        if (args.empty()) return Value::Bytes("");
        if (args.size() != 1)
            throw RuntimeError(0, "bytes expects one value: bytes([104, 105]), bytes(\"hi\"), or bytes() for empty");
        const Value& v = args[0];
        if (v.kind == Value::Kind::Bytes) return v;
        if (v.kind == Value::Kind::Str) return Value::Bytes(v.s);
        if (v.kind == Value::Kind::Arr) {
            std::string out;
            out.reserve(v.arr->size());
            for (size_t i = 0; i < v.arr->size(); i++) {
                long long b = 0;
                if (!numericWholeClamped((*v.arr)[i], b) || b < 0 || b > 255)
                    throw RuntimeError(0, "bytes([...]) expects whole byte values from 0 to 255 — element " +
                                              std::to_string(i) + " is " + (*v.arr)[i].toString(false));
                out += static_cast<char>(b);
            }
            return Value::Bytes(out);
        }
        throw RuntimeError(0, "bytes expects a list of byte values or text — examples: bytes([104, 105]), bytes(\"hi\"), bytes\"hi\"");
    });
    def("from_text", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Str)
            throw RuntimeError(0, "from_text expects a string — example: from_text(\"hi\") is bytes\"hi\"");
        return Value::Bytes(args[0].s);
    });
    def("to_text", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Bytes)
            throw RuntimeError(0, "to_text expects bytes — example: to_text(bytes\"hi\") is \"hi\"");
        size_t badAt = 0;
        if (!validUtf8(args[0].s, badAt))
            throw RuntimeError(0, "to_text: these bytes are not valid UTF-8 text (bad byte at position " +
                                      std::to_string(badAt) + ") — keep them as bytes, or use bytes_hex(data) / bytes_base64(data) to show them");
        return Value::Str(args[0].s);
    });
    def("bytes_hex", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Bytes)
            throw RuntimeError(0, "bytes_hex expects bytes — example: bytes_hex(bytes\"Hi\") is \"4869\"");
        return Value::Str(bytesToHex(args[0].s));
    });
    def("bytes_from_hex", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Str)
            throw RuntimeError(0, "bytes_from_hex expects hex text — example: bytes_from_hex(\"4869\") is bytes\"Hi\"");
        return Value::Bytes(hexToBytesRaw(args[0].s, "bytes_from_hex"));
    });
    def("bytes_base64", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Bytes)
            throw RuntimeError(0, "bytes_base64 expects bytes — example: bytes_base64(bytes\"Hi\") is \"SGk=\"");
        return Value::Str(bytesToBase64(args[0].s));
    });
    def("bytes_from_base64", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Str)
            throw RuntimeError(0, "bytes_from_base64 expects base64 text — example: bytes_from_base64(\"SGk=\") is bytes\"Hi\"");
        return Value::Bytes(base64ToBytesRaw(args[0].s, "bytes_from_base64"));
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

    def("call_depth", [](std::vector<Value>& args) -> Value {
        if (!args.empty()) throw RuntimeError(0, "call_depth expects no arguments");
        // User-function frames only: 0 at top level, 1 inside one
        // user function. (The internal depth counter also charges
        // natives, which leaked wrapper frames into the answer.)
        return Value::Num(static_cast<double>(Interpreter::funcDepth));
    });
    def("set_max_depth", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || !isNumeric(args[0]))
            throw RuntimeError(0, "set_max_depth expects a number");
        if (!g_activeInterp) return Value::Nil();
        long long want = 0;
        if (!numericWholeClamped(args[0], want))
            throw RuntimeError(0, "set_max_depth expects a whole number — round first with floor(...) or round(...)");
        // Clamp to a stack-safe maximum: each Vela frame is several
        // C++ frames, so an unbounded limit segfaults instead of
        // erroring. The ceiling is documented in SPEC §6.5; the
        // returned value is the limit actually in force.
        const long long kMaxDepthCap = 4000;
        int d = want < 8 ? 8
                : (want > kMaxDepthCap ? static_cast<int>(kMaxDepthCap)
                                       : static_cast<int>(want));
        g_activeInterp->maxDepth = d;
        return Value::Num(static_cast<double>(d));
    });
    def("mem_usage", [](std::vector<Value>& args) -> Value {
        if (!args.empty()) throw RuntimeError(0, "mem_usage expects no arguments");
        std::ifstream in("/proc/self/status");
        std::string key; long kb = 0;
        while (in >> key) {
            if (key == "VmRSS:") { in >> kb; break; }
            std::string rest; std::getline(in, rest);
        }
        return Value::Num(static_cast<double>(kb * 1024L));
    });
    def("cpu_time", [](std::vector<Value>& args) -> Value {
        if (!args.empty()) throw RuntimeError(0, "cpu_time expects no arguments");
        return Value::Num(static_cast<double>(std::clock()) / double(CLOCKS_PER_SEC));
    });
    def("stack_trace", [](std::vector<Value>& args) -> Value {
        if (!args.empty()) throw RuntimeError(0, "stack_trace expects no arguments");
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
        checkAnnotationMutation(args[0], args[1], 0, "push");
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
        // Hoisted: isSetMap/count are map lookups and used to run
        // once per element.
        bool isSet = isSetMap(v);
        bool hasTag = v.map->count("__tag") > 0;
        auto out = gcMake<std::vector<Value>>(GcKind::Arr);
        out->reserve(v.map->size());
        for (const auto& kv : *v.map) {
            if (shaped && isInternalKey(kv.first)) continue;
            if (hasTag && !kv.first.empty() &&
                kv.first[0] >= '0' && kv.first[0] <= '9') continue;
            // A set's keys are its members, never the internal encoding.
            out->push_back(isSet ? snapshotValue(kv.second)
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
        bool hasTag = v.map->count("__tag") > 0;
        auto out = gcMake<std::vector<Value>>(GcKind::Arr);
        out->reserve(v.map->size());
        for (const auto& kv : *v.map) {
            if (shaped && isInternalKey(kv.first)) continue;
            if (hasTag && !kv.first.empty() &&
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

    // map_delete(m, "key") — remove a key in place; true when a key
    // was removed, false when it was not there (deleting twice is
    // harmless). Before this, the only way to drop a key was
    // rebuilding the whole map (std/map omit), which also broke
    // aliasing: every other name holding the map kept the old key.
    def("map_delete", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Map ||
            args[1].kind != Value::Kind::Str)
            throw RuntimeError(0, "map_delete expects (map, \"key\") — example: map_delete(user, \"age\")");
        if (isSetMap(args[0]))
            throw RuntimeError(0, "map_delete: a set has no keys to delete — use set_remove(s, value)");
        if (isShapedMap(args[0]))
            throw RuntimeError(0, "map_delete: records, enums, modules and handles have a fixed shape and cannot lose keys — copy the fields you need into a plain map first");
        return Value::Bool(args[0].map->erase(args[1].s) > 0);
    });

    def("sum", [this, arrOrFlow](std::vector<Value>& args) -> Value {
        if (!args.empty() && args[0].kind == Value::Kind::Tensor) {
            const TensorData& t = *args[0].tensor;
            if (args.size() == 1) {
                double total = 0;
                for (double d : t.data) total += d;
                return Value::Num(total);
            }
            if (args.size() >= 2 && args.size() <= 3 && args[1].kind == Value::Kind::Num) {
                bool keep = args.size() >= 3 && truthy(args[2]);
                long long axis = 0;
                if (!numericWholeClamped(args[1], axis))
                    throw RuntimeError(0, "sum axis must be a whole number");
                return tensorReduce(t, axis, keep, false, 0);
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
            // Walk offsets directly: utf8Chars built a throwaway
            // vector<string> only to copy each char again.
            out->reserve(utf8Len(s));
            for (size_t i = 0; i < s.size();) {
                size_t len = utf8Step(s, i);
                out->push_back(Value::Str(s.substr(i, len)));
                i += len;
            }
            return Value::Arr(out);
        }
        // Upper bound on pieces; capped so a 1-char separator on a
        // huge string does not over-reserve wildly.
        out->reserve(std::min(s.size() / (sep.size() + 1) + 1, size_t(1) << 20));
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
        // toString per element is unavoidable, but the result
        // string need not regrow through every append.
        size_t total = args[0].arr->empty() ? 0
            : args[1].s.size() * (args[0].arr->size() - 1);
        for (const auto& v : *args[0].arr)
            if (v.kind == Value::Kind::Str) total += v.s.size();
        std::string r;
        r.reserve(total);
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
        // Character offsets come from the string's lazy index cache:
        // the first substr on a large string scans it once, later
        // calls are O(1) instead of rebuilding every character.
        long long n = static_cast<long long>(utf8CharCount(args[0], true));
        if (start < 0) start += n;
        if (start < 0) start = 0;
        if (start > n) start = n;
        if (len < 0) len = 0;
        if (start + len > n) len = n - start;
        return Value::Str(utf8SubstrChars(args[0], static_cast<size_t>(start),
                                          static_cast<size_t>(len)));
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
            if (args.size() != 1)
                throw RuntimeError(0, nm + " expects 1 argument, got " +
                    std::to_string(args.size()) + " — example: " + nm + "(x)" +
                    (nm == "round"
                        ? "; for decimal places use Math.round_to(x, 2) from std/math.vel"
                        : ""));
            if (args[0].kind == Value::Kind::Tensor) {
                if (args[0].tensor->device == "gpu" && gpuCode < 0)
                    throw RuntimeError(0, nm + " on a GPU tensor is not supported yet — "
                                               "move it with to_device(t, \"cpu\") first");
                return tensorUnary(*args[0].tensor, gpuCode, fn);
            }
            if (!isNumeric(args[0]))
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

    // min/max: two numbers as always, plus the forms people reach
    // for from other languages — many numbers, or one list of them:
    // max(a, b), max(a, b, c), max([a, b, c]). Exact comparison,
    // winning value keeps its kind (money stays decimal); a nan
    // anywhere in the fold propagates, as the binary form did.
    auto minMax = [](std::vector<Value>& args, bool wantMax,
                     const char* name) -> Value {
        const std::vector<Value>* xs = &args;
        if (args.size() == 1 && args[0].kind == Value::Kind::Arr)
            xs = args[0].arr.get();
        if (xs->empty())
            throw RuntimeError(0, std::string(name) +
                (args.size() == 1
                    ? " of an empty list — there is no " +
                      std::string(wantMax ? "largest" : "smallest") +
                      " value; check len(xs) > 0 first (std/stats " +
                      name + "_of returns nil for an empty list)"
                    : " expects numbers — write " + std::string(name) +
                      "(a, b), " + name + "(a, b, c), or " + name +
                      "([a, b, c])"));
        for (size_t i = 0; i < xs->size(); i++) {
            if (!isNumeric((*xs)[i]))
                throw RuntimeError(0, std::string(name) +
                    " expects numbers — " +
                    (xs == &args ? "argument " : "element ") +
                    std::to_string(i + 1) + " is " +
                    typeName((*xs)[i]) +
                    "; write " + name + "(a, b), " + name +
                    "(a, b, c), or " + name + "([a, b, c])");
        }
        Value best = (*xs)[0];
        for (size_t i = 0; i < xs->size(); i++) {
            const Value& v = (*xs)[i];
            if (v.kind == Value::Kind::Num && std::isnan(v.n)) return v;
            if (i > 0) {
                int cmp = numericCmp(v, best);
                if (wantMax ? cmp > 0 : cmp < 0) best = v;
            }
        }
        return best;
    };
    def("min", [minMax](std::vector<Value>& args) -> Value {
        return minMax(args, false, "min");
    });
    def("max", [minMax](std::vector<Value>& args) -> Value {
        return minMax(args, true, "max");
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
        if (args[0].kind == Value::Kind::Bytes)
            return applyBinary("in", args[1], args[0], 0);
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
        throw RuntimeError(0, "contains expects an array, string, bytes, map, set, range, or tensor");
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
                    v.kind != Value::Kind::Bytes &&
                    v.kind != Value::Kind::Big && v.kind != Value::Kind::Dec)
                    throw RuntimeError(0, "sorted expects all numbers, all strings, or all bytes (got " + typeName(v) + ") — pass a compare function for other values");
                int vGroup = v.kind == Value::Kind::Str ? 1 : v.kind == Value::Kind::Bytes ? 2 : 0;
                int firstGroup = (*out)[0].kind == Value::Kind::Str ? 1
                               : (*out)[0].kind == Value::Kind::Bytes ? 2 : 0;
                if (vGroup != firstGroup)
                    throw RuntimeError(0, "sorted cannot mix numbers, strings and bytes — pass a compare function to define the order");
            }
            std::sort(out->begin(), out->end(), [](const Value& a, const Value& b) {
                if (a.kind == Value::Kind::Str || a.kind == Value::Kind::Bytes) return a.s < b.s;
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
        if (args.size() == 1 && args[0].kind == Value::Kind::Bytes) {
            std::string out = args[0].s;
            std::reverse(out.begin(), out.end());
            return Value::Bytes(out);
        }
        if (args.size() == 1 && args[0].kind == Value::Kind::Str) {
            // Collect character offsets, then append slices back to
            // front — no per-character string allocation.
            const std::string& s = args[0].s;
            std::vector<size_t> starts;
            starts.reserve(utf8Len(s));
            for (size_t i = 0; i < s.size(); i += utf8Step(s, i))
                starts.push_back(i);
            std::string out;
            out.reserve(s.size());
            for (size_t k = starts.size(); k-- > 0;) {
                size_t end = k + 1 < starts.size() ? starts[k + 1] : s.size();
                out.append(s, starts[k], end - starts[k]);
            }
            return Value::Str(out);
        }
        if (args.size() != 1 || args[0].kind != Value::Kind::Arr)
            throw RuntimeError(0, "reverse expects an array, string, or bytes");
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
        out->reserve(n);
        for (size_t i = 0; i < n; i++) {
            auto pair = gcMake<std::vector<Value>>(GcKind::Arr,
                std::vector<Value>{(*args[0].arr)[i], (*args[1].arr)[i]});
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
        out->reserve(utf8Len(args[0].s));
        for (size_t i = 0; i < args[0].s.size();) {
            size_t len = utf8Step(args[0].s, i);
            out->push_back(Value::Str(args[0].s.substr(i, len)));
            i += len;
        }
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
        // Unicode whitespace (White_Space, like regex \s), not just
        // ASCII: NBSP, ideographic space and friends strip too.
        return Value::Str(trimUnicodeWhitespace(args[0].s));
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
        if (args.size() == 2 && args[0].kind == Value::Kind::Bytes &&
            args[1].kind == Value::Kind::Bytes) {
            auto p = args[0].s.find(args[1].s);
            return Value::Num(p == std::string::npos ? -1.0 : static_cast<double>(p));
        }
        if (args.size() != 2 || args[0].kind != Value::Kind::Str || args[1].kind != Value::Kind::Str)
            throw RuntimeError(0, "index_of expects (string, substring), (bytes, part), or (array, value)");
        auto p = args[0].s.find(args[1].s);
        if (p == std::string::npos) return Value::Num(-1);
        return Value::Num(static_cast<double>(utf8Len(args[0].s.substr(0, p))));
    });
    def("pad_left", [](std::vector<Value>& args) -> Value {
        if (args.size() < 2 || args.size() > 3 ||
            args[0].kind != Value::Kind::Str || !isNumeric(args[1]))
            throw RuntimeError(0, "pad_left expects (string, width, [fill])");
        long long width = 0;
        if (!numericWholeClamped(args[1], width) || width > 10000000)
            throw RuntimeError(0, "pad_left width must be a whole number up to 10000000 — round first with floor(...) or round(...)");
        std::string s = args[0].s;
        size_t w = static_cast<size_t>(width > 0 ? width : 0);
        std::string fill = " ";
        if (args.size() == 3) {
            if (args[2].kind != Value::Kind::Str || args[2].s.empty())
                throw RuntimeError(0, "pad_left fill must be a non-empty string");
            fill = utf8Chars(args[2].s)[0];
        }
        if (utf8Len(s) >= w) return Value::Str(s);
        std::string pad;
        for (size_t i = utf8Len(s); i < w; i++) pad += fill;
        return Value::Str(pad + s);
    });
    def("pad_right", [](std::vector<Value>& args) -> Value {
        if (args.size() < 2 || args.size() > 3 ||
            args[0].kind != Value::Kind::Str || !isNumeric(args[1]))
            throw RuntimeError(0, "pad_right expects (string, width, [fill])");
        long long width = 0;
        if (!numericWholeClamped(args[1], width) || width > 10000000)
            throw RuntimeError(0, "pad_right width must be a whole number up to 10000000 — round first with floor(...) or round(...)");
        std::string s = args[0].s;
        size_t w = static_cast<size_t>(width > 0 ? width : 0);
        std::string fill = " ";
        if (args.size() == 3) {
            if (args[2].kind != Value::Kind::Str || args[2].s.empty())
                throw RuntimeError(0, "pad_right fill must be a non-empty string");
            fill = utf8Chars(args[2].s)[0];
        }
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
            checkSetMember(a, 0);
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
        checkAnnotationMutation(args[0], args[1], 0, "set_add");
        checkSetMember(args[1], 0);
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

    def("read_bytes", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Str)
            throw RuntimeError(0, "read_bytes expects a path string");
        struct stat st {};
        if (::stat(args[0].s.c_str(), &st) == 0 && S_ISDIR(st.st_mode))
            throw RuntimeError(0, "read_bytes: '" + args[0].s +
                                  "' is a folder, not a file — use list_dir to see inside it");
        std::ifstream in(args[0].s, std::ios::binary);
        if (!in) throw RuntimeError(0, "cannot open file '" + args[0].s + "'");
        std::stringstream ss; ss << in.rdbuf();
        return Value::Bytes(ss.str());
    });

    def("write_bytes", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Str ||
            args[1].kind != Value::Kind::Bytes)
            throw RuntimeError(0, "write_bytes expects (path, bytes) — example: write_bytes(\"data.bin\", bytes\"hi\")");
        std::ofstream out(args[0].s, std::ios::binary);
        if (!out) throw RuntimeError(0, "cannot write file '" + args[0].s + "'");
        out.write(args[1].s.data(), static_cast<std::streamsize>(args[1].s.size()));
        out.flush();
        if (!out) throw RuntimeError(0, "failed writing file '" + args[0].s + "'");
        return Value::Nil();
    });


    // ---- Archive + gzip natives behind std/archive.vel ----
    def("archive_zip", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Map)
            throw RuntimeError(0, "archive_zip expects a map of name -> text/bytes");
        std::vector<std::pair<std::string, std::string>> files;
        for (auto& kv : *args[0].map) {
            if (kv.first.rfind("__", 0) == 0)
                throw RuntimeError(0, "archive_zip: '" + kv.first + "' is not a file name");
            std::string why;
            if (!vela_archive::safeName(kv.first, why))
                throw RuntimeError(0, "archive_zip: unsafe entry name '" + kv.first + "' (" + why + ")");
            if (kv.second.kind != Value::Kind::Str && kv.second.kind != Value::Kind::Bytes)
                throw RuntimeError(0, "archive_zip: entry '" + kv.first + "' must be text or bytes");
            if (!kv.first.empty() && kv.first.back() == '/' && !kv.second.s.empty())
                throw RuntimeError(0, "archive_zip: directory entry '" + kv.first + "' must be empty");
            files.push_back({kv.first, kv.second.s});
        }
        std::sort(files.begin(), files.end(),
                  [](const auto& a, const auto& b) { return a.first < b.first; });
        return Value::Bytes(vela_archive::zipMake(files));
    });
    def("archive_list", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || (args[0].kind != Value::Kind::Bytes && args[0].kind != Value::Kind::Str))
            throw RuntimeError(0, "archive_list expects zip bytes");
        std::vector<vela_archive::ZipEntry> entries; std::string err;
        if (!vela_archive::zipParse(args[0].s, entries, err))
            throw RuntimeError(0, "archive_list: " + err);
        auto out = gcMake<std::vector<Value>>(GcKind::Arr);
        for (auto& e : entries) {
            auto m = gcMake<std::map<std::string, Value>>(GcKind::Map);
            (*m)["name"] = Value::Str(e.name);
            (*m)["size"] = Value::Num((double)e.size);
            (*m)["compressed_size"] = Value::Num((double)e.compSize);
            (*m)["method"] = Value::Num(e.method);
            (*m)["is_dir"] = Value::Bool(e.isDir());
            out->push_back(Value::Map(m));
        }
        return Value::Arr(out);
    });
    def("archive_read", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || (args[0].kind != Value::Kind::Bytes && args[0].kind != Value::Kind::Str) ||
            args[1].kind != Value::Kind::Str)
            throw RuntimeError(0, "archive_read expects (zip bytes, entry name)");
        std::vector<vela_archive::ZipEntry> entries; std::string err;
        if (!vela_archive::zipParse(args[0].s, entries, err))
            throw RuntimeError(0, "archive_read: " + err);
        for (auto& e : entries) {
            if (e.name != args[1].s) continue;
            if (e.isDir()) throw RuntimeError(0, "archive_read: '" + e.name + "' is a directory");
            std::string data;
            if (!vela_archive::zipEntryData(args[0].s, e, data, err))
                throw RuntimeError(0, "archive_read: " + err);
            return Value::Bytes(data);
        }
        throw RuntimeError(0, "archive_read: no entry '" + args[1].s + "' in this archive");
    });
    def("archive_extract", [](std::vector<Value>& args) -> Value {
        if (args.size() < 2 || args.size() > 3 ||
            (args[0].kind != Value::Kind::Bytes && args[0].kind != Value::Kind::Str) ||
            args[1].kind != Value::Kind::Str ||
            (args.size() == 3 && args[2].kind != Value::Kind::Bool))
            throw RuntimeError(0, "archive_extract expects (zip bytes, folder[, overwrite])");
        bool overwrite = args.size() == 3 && args[2].b;
        std::vector<vela_archive::ZipEntry> entries; std::string err;
        if (!vela_archive::zipParse(args[0].s, entries, err))
            throw RuntimeError(0, "archive_extract: " + err);
        // Decode everything first: a corrupt entry must not leave a
        // half-extracted tree behind.
        std::vector<std::string> datas(entries.size());
        for (size_t i = 0; i < entries.size(); i++)
            if (!entries[i].isDir() &&
                !vela_archive::zipEntryData(args[0].s, entries[i], datas[i], err))
                throw RuntimeError(0, "archive_extract: " + err);
        std::error_code ec;
        std::filesystem::path root = args[1].s;
        if (root.empty()) throw RuntimeError(0, "archive_extract: folder must not be empty");
        // The root itself may be a symlink the user chose; components
        // the archive creates below it may not be.
        std::filesystem::create_directories(root, ec);
        if (!std::filesystem::is_directory(root))
            throw RuntimeError(0, "archive_extract: '" + args[1].s + "' is not a folder");
        auto ensureDirs = [&](const std::filesystem::path& rel) {
            std::filesystem::path cur = root;
            for (auto& part : rel) {
                if (part.empty() || part == ".") continue;
                cur /= part;
                struct stat st {};
                if (::lstat(cur.c_str(), &st) == 0) {
                    if (S_ISLNK(st.st_mode))
                        throw RuntimeError(0, "archive_extract: refusing to write through symlink '" +
                                              cur.string() + "'");
                    if (!S_ISDIR(st.st_mode))
                        throw RuntimeError(0, "archive_extract: '" + cur.string() +
                                              "' exists and is not a folder");
                } else if (::mkdir(cur.c_str(), 0755) != 0 && errno != EEXIST) {
                    throw RuntimeError(0, "archive_extract: cannot create folder '" +
                                          cur.string() + "': " + std::strerror(errno));
                }
            }
        };
        auto out = gcMake<std::vector<Value>>(GcKind::Arr);
        for (size_t i = 0; i < entries.size(); i++) {
            std::filesystem::path rel = entries[i].name;
            if (entries[i].isDir()) { ensureDirs(rel); continue; }
            ensureDirs(rel.parent_path());
            std::filesystem::path dest = root / rel;
            struct stat st {};
            bool exists = ::lstat(dest.c_str(), &st) == 0;
            if (exists && S_ISLNK(st.st_mode))
                throw RuntimeError(0, "archive_extract: refusing to overwrite symlink '" +
                                      dest.string() + "'");
            if (exists && !S_ISREG(st.st_mode))
                throw RuntimeError(0, "archive_extract: '" + dest.string() +
                                      "' exists and is not a regular file");
            if (exists && !overwrite)
                throw RuntimeError(0, "archive_extract: '" + dest.string() +
                                      "' already exists — pass overwrite true to replace it");
            // Write to a temp name in the same folder, then rename, so
            // a failure never leaves a truncated destination file.
            std::filesystem::path tmp = dest;
            tmp += ".vela-extract-tmp";
            {
                std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
                if (!f) throw RuntimeError(0, "archive_extract: cannot write '" + dest.string() + "'");
                f.write(datas[i].data(), (std::streamsize)datas[i].size());
                f.flush();
                if (!f) { std::filesystem::remove(tmp, ec);
                          throw RuntimeError(0, "archive_extract: failed writing '" + dest.string() + "'"); }
            }
            std::filesystem::rename(tmp, dest, ec);
            if (ec) { std::filesystem::remove(tmp, ec);
                      throw RuntimeError(0, "archive_extract: cannot place '" + dest.string() + "'"); }
            out->push_back(Value::Str(entries[i].name));
        }
        return Value::Arr(out);
    });
    def("gzip_bytes", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || (args[0].kind != Value::Kind::Bytes && args[0].kind != Value::Kind::Str))
            throw RuntimeError(0, "gzip_bytes expects bytes or text");
        return Value::Bytes(vela_archive::gzipMake(args[0].s));
    });
    def("gunzip_bytes", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || (args[0].kind != Value::Kind::Bytes && args[0].kind != Value::Kind::Str))
            throw RuntimeError(0, "gunzip_bytes expects gzip bytes");
        std::string out, err;
        if (!vela_archive::gzipRead(args[0].s, vela_archive::kMaxTotal, out, err))
            throw RuntimeError(0, "gunzip_bytes: " + err);
        return Value::Bytes(out);
    });
    def("write_file", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Str ||
            (args[1].kind != Value::Kind::Str && args[1].kind != Value::Kind::Bytes))
            throw RuntimeError(0, "write_file expects (path, content)");
        std::ofstream out(args[0].s, std::ios::binary);
        if (!out) throw RuntimeError(0, "cannot write file '" + args[0].s + "'");
        out << args[1].s;
        return Value::Nil();
    });

    def("append_file", [](std::vector<Value>& args) -> Value {
        if (args.size() != 2 || args[0].kind != Value::Kind::Str ||
            (args[1].kind != Value::Kind::Str && args[1].kind != Value::Kind::Bytes))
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
        if (args.size() != 1 ||
            (args[0].kind != Value::Kind::Str && args[0].kind != Value::Kind::Bytes))
            throw RuntimeError(0, "base64_encode expects a string or bytes");
        return Value::Str(bytesToBase64(args[0].s));
    });

    def("hex_encode", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1 ||
            (args[0].kind != Value::Kind::Str && args[0].kind != Value::Kind::Bytes))
            throw RuntimeError(0, "hex_encode expects a string or bytes");
        return Value::Str(bytesToHex(args[0].s));
    });

    // ---- JSON (minimal) ----
    def("json_stringify", [](std::vector<Value>& args) -> Value {
        if (args.size() != 1) throw RuntimeError(0, "json_stringify expects exactly 1 value — example: json_stringify(%{a: 1})");
        // Append into one output string. Returning a fresh string
        // per node copied every nested result at every level, so a
        // depth-180 value cost quadratic copying in its own size.
        std::string out;
        std::function<void(const Value&, int)> ser;
        auto serString = [&](const std::string& str) {
            out += '"';
            // Invalid UTF-8 bytes would emit invalid JSON;
            // replace each bad byte with U+FFFD. Single pass:
            // validate, escape and append together.
            for (size_t i = 0; i < str.size();) {
                unsigned char c = static_cast<unsigned char>(str[i]);
                if (c == '"') { out += "\\\""; i++; continue; }
                if (c == '\\') { out += "\\\\"; i++; continue; }
                if (c == '\n') { out += "\\n"; i++; continue; }
                if (c == '\t') { out += "\\t"; i++; continue; }
                if (c == '\r') { out += "\\r"; i++; continue; }
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf; i++; continue;
                }
                size_t n = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 :
                           (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 0;
                bool ok = n > 0 && i + n <= str.size();
                if (ok) for (size_t j = 1; j < n; j++)
                    if ((static_cast<unsigned char>(str[i + j]) & 0xC0) != 0x80) ok = false;
                if (ok) { out.append(str, i, n); i += n; }
                else { out += "\xef\xbf\xbd"; i++; }
            }
            out += '"';
        };
        ser = [&](const Value& v, int depth) {
            if (depth > 200) throw RuntimeError(0, "json_stringify: value is nested too deeply or contains a cycle");
            switch (v.kind) {
                case Value::Kind::Nil: out += "null"; return;
                case Value::Kind::Bool: out += v.b ? "true" : "false"; return;
                case Value::Kind::Big: out += bigToString(*v.big); return;
                case Value::Kind::Dec: out += decToString(decOf(v)); return;
                case Value::Kind::Num: {
                    // JSON has no nan/inf; writing null silently changed
                    // the data. Fail loudly instead.
                    if (!std::isfinite(v.n))
                        throw RuntimeError(0, "json_stringify: " + numToString(v.n) +
                                                  " has no JSON form — replace it with a finite number or nil first");
                    std::ostringstream o; o << std::setprecision(17) << v.n;
                    out += o.str();
                    return;
                }
                case Value::Kind::Str: serString(v.s); return;
                case Value::Kind::Arr: {
                    out += '[';
                    for (size_t i = 0; i < v.arr->size(); i++) {
                        if (i) out += ',';
                        ser((*v.arr)[i], depth + 1);
                    }
                    out += ']';
                    return;
                }
                case Value::Kind::Map: {
                    // Shaped values must not leak their internal markers:
                    // a set used to encode as {"num\u001f1":1,...} and an
                    // enum payload as {"0":2,"r":2}. A set is a JSON array
                    // of its members; a record is an object of its fields
                    // (methods skipped); enum values have no JSON form.
                    if (isSetMap(v)) {
                        out += '[';
                        bool first = true;
                        for (const auto& kv : *v.map) {
                            if (kv.first == "__set") continue;
                            if (!first) out += ',';
                            first = false;
                            ser(kv.second, depth + 1);
                        }
                        out += ']';
                        return;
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
                    out += '{';
                    bool first = true;
                    for (const auto& kv : *v.map) {
                        if (kv.first == "__record" || kv.first == "__record_id" || kv.first == "__record_token") continue;
                        if (kv.first == "__module" || kv.first == "__channel" || kv.first == "__sqlite")
                            throw RuntimeError(0, "json_stringify: a module/channel/database handle has no JSON form");
                        if (isRecord && (kv.second.kind == Value::Kind::Func ||
                                         kv.second.kind == Value::Kind::Native)) continue;
                        if (!first) out += ',';
                        first = false;
                        serString(kv.first);
                        out += ':';
                        ser(kv.second, depth + 1);
                    }
                    out += '}';
                    return;
                }
                case Value::Kind::Tensor:
                    ser(tensorToList(*v.tensor), depth + 1);
                    return;
                case Value::Kind::Range:
                    throw RuntimeError(0, "json_stringify: a range has no JSON form — convert it with range(...) values in an array first");
                case Value::Kind::Func:
                case Value::Kind::Native:
                    throw RuntimeError(0, "json_stringify: a function has no JSON form — remove it or replace it with data first");
                case Value::Kind::Flow:
                    throw RuntimeError(0, "json_stringify: a flow has no JSON form — spread it first: json_stringify([...flow])");
                case Value::Kind::Bytes:
                    throw RuntimeError(0, "json_stringify: bytes have no JSON form — encode them first: bytes_base64(data) or bytes_hex(data)");
            }
            out += "null";
        };
        ser(args[0], 0);
        return Value::Str(out);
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
                    if (m->count(k.s))
                        throw RuntimeError(0, "json: duplicate key '" + k.s +
                            "' in object — keep one of them");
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
        size_t total = 0;
        for (const auto& v : *args[0].arr)
            total += v.kind == Value::Kind::Arr ? v.arr->size() : 1;
        auto out = gcMake<std::vector<Value>>(GcKind::Arr);
        out->reserve(total);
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
        out->reserve(args[0].arr->size());
        std::unordered_set<std::string> seen;
        seen.reserve(args[0].arr->size() * 2);
        for (const auto& v : *args[0].arr) {
            // A value containing nan is not equal to itself, so it
            // is never a duplicate of anything: unique keeps each.
            if (containsNan(v)) { out->push_back(v); continue; }
            std::string k = setKey(v);
            if (seen.insert(k).second) out->push_back(v);
        }
        return Value::Arr(out);
    });

    def("concat", [wholeAxis](std::vector<Value>& args) -> Value {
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
                axis = normalizeAxis(wholeAxis(args[1], "concat"),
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
        size_t total = 0;
        for (auto& a : args)
            total += a.kind == Value::Kind::Arr ? a.arr->size() : 1;
        auto out = gcMake<std::vector<Value>>(GcKind::Arr);
        out->reserve(total);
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
        out->reserve(args[0].arr->size());
        for (size_t i = 0; i < args[0].arr->size(); i++) {
            auto pair = gcMake<std::vector<Value>>(GcKind::Arr,
                std::vector<Value>{Value::Num(static_cast<double>(i)),
                                   (*args[0].arr)[i]});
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
        size_t len = args[0].arr->size();
        auto out = gcMake<std::vector<Value>>(GcKind::Arr);
        out->reserve((len + n - 1) / n);
        for (size_t i = 0; i < len; i += n) {
            size_t take = std::min(n, len - i);
            auto chunk = gcMake<std::vector<Value>>(GcKind::Arr,
                std::vector<Value>(args[0].arr->begin() + (long)i,
                                   args[0].arr->begin() + (long)(i + take)));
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
        if (args.size() > 1) throw RuntimeError(0, "readline expects at most 1 argument (the prompt)");
        if (!args.empty()) std::cout << args[0].toString(false) << std::flush;
        std::string line;
        if (!std::getline(std::cin, line)) return Value::Nil();
        return Value::Str(line);
    });
    // ask — same as readline (clearer word for prompts)
    def("ask", [](std::vector<Value>& args) -> Value {
        if (args.size() > 1) throw RuntimeError(0, "ask expects at most 1 argument (the prompt)");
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
    def("no_ink", [](std::vector<Value>& args) -> Value {
        if (!args.empty()) throw RuntimeError(0, "no_ink expects no arguments");
        vela_art::g.doFill = false;
        return Value::Nil();
    });
    def("no_edge", [](std::vector<Value>& args) -> Value {
        if (!args.empty()) throw RuntimeError(0, "no_edge expects no arguments");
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
    def("art_width", [](std::vector<Value>& args) -> Value {
        if (!args.empty()) throw RuntimeError(0, "art_width expects no arguments");
        vela_art::g.ensure();
        return Value::Num(vela_art::g.w);
    });
    def("art_height", [](std::vector<Value>& args) -> Value {
        if (!args.empty()) throw RuntimeError(0, "art_height expects no arguments");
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
    def("args", [](std::vector<Value>& args) -> Value {
        if (!args.empty()) throw RuntimeError(0, "args expects no arguments");
        auto arr = gcMake<std::vector<Value>>(GcKind::Arr);
        for (const auto& a : g_programArgs) arr->push_back(Value::Str(a));
        return Value::Arr(arr);
    });
    def("cwd", [](std::vector<Value>& args) -> Value {
        if (!args.empty()) throw RuntimeError(0, "cwd expects no arguments");
        char buf[PATH_MAX];
        if (!getcwd(buf, sizeof(buf))) throw RuntimeError(0, "cwd failed");
        return Value::Str(buf);
    });
    def("script_dir", [](std::vector<Value>& args) -> Value {
        if (!args.empty()) throw RuntimeError(0, "script_dir expects no arguments");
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
    def("platform", [](std::vector<Value>& args) -> Value {
        if (!args.empty()) throw RuntimeError(0, "platform expects no arguments");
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
        if (!args.empty()) throw RuntimeError(0, "now expects no arguments");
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
        long long len = static_cast<long long>(args[0].arr->size());
        auto out = gcMake<std::vector<Value>>(GcKind::Arr);
        if (len >= n) out->reserve(static_cast<size_t>(len - n + 1));
        for (long long i = 0; i + n <= len; i++) {
            auto w = gcMake<std::vector<Value>>(GcKind::Arr,
                std::vector<Value>(args[0].arr->begin() + (long)i,
                                   args[0].arr->begin() + (long)(i + n)));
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
        // An invalid UTF-8 byte is a single character (SPEC section
        // 2.3), so ord answers its byte value (0-255) instead of
        // throwing — ord(s[i]) then works for every i in any string.
        uint32_t cp = 0;
        size_t len = 1;
        utf8DecodeStrictAt(args[0].s, 0, cp, len);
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
        if (args.size() != 1 ||
            (args[0].kind != Value::Kind::Str && args[0].kind != Value::Kind::Bytes))
            throw RuntimeError(0, "sha256 expects a string or bytes");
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
        auto textOrBytes = [](const Value& v) {
            return v.kind == Value::Kind::Str || v.kind == Value::Kind::Bytes;
        };
        if (args.size() != 2 || !textOrBytes(args[0]) || !textOrBytes(args[1]))
            throw RuntimeError(0, "hmac_sha256 expects (key, message) as strings or bytes");
        return Value::Str(vela_sha::hex(vela_sha::hmac(args[0].s, args[1].s)));
    });
    def("pbkdf2_sha256", [](std::vector<Value>& args) -> Value {
        if (args.size() != 3 ||
            (args[0].kind != Value::Kind::Str && args[0].kind != Value::Kind::Bytes) ||
            (args[1].kind != Value::Kind::Str && args[1].kind != Value::Kind::Bytes) ||
            args[2].kind != Value::Kind::Num ||
            args[2].n < 1 || args[2].n != std::floor(args[2].n) || args[2].n > 10000000)
            throw RuntimeError(0, "pbkdf2_sha256 expects (password, salt, rounds 1..10000000) — password and salt may be strings or bytes");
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
        bool hasBody = args.size() >= 3 &&
                       (args[2].kind == Value::Kind::Str ||
                        args[2].kind == Value::Kind::Bytes);
        if (args.size() >= 3 && !args[2].isNil() && !hasBody)
            throw RuntimeError(0, "http_request: body must be a string, bytes, or nil — got " + typeName(args[2]));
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
#if defined(_WIN32)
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
        (*m)["body_bytes"] = Value::Bytes(respBody);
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
                {413, "Payload Too Large"},
                {431, "Request Header Fields Too Large"},
                {500, "Internal Server Error"}};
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
            bool drainOnClose = false; // oversized: drain before close
            std::chrono::steady_clock::time_point deadline;
        };
        std::vector<Client> clients;
        long long served = 0;
        auto finishClient = [&](size_t i) {
            if (clients[i].drainOnClose) {
                // Closing with unread request bytes in the kernel
                // buffer sends RST and can destroy the 431/413
                // response before the client reads it. Half-close,
                // then drain briefly so the response lands.
                ::shutdown(clients[i].fd, SHUT_WR);
                struct timeval tv{0, 200000};
                setsockopt(clients[i].fd, SOL_SOCKET, SO_RCVTIMEO,
                           &tv, sizeof(tv));
                char sink[8192];
                size_t drained = 0;
                while (drained < 4 * 1024 * 1024) {
                    ssize_t r = recv(clients[i].fd, sink, sizeof(sink), 0);
                    if (r <= 0) break;
                    drained += (size_t)r;
                }
            }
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
            if (c.headEnd > 64 * 1024) {
                c.drainOnClose = true;
                // Header block cap (64 KiB): a giant header is refused
                // whole, never handed to the handler (S10).
                respond(client, 431, "text/plain; charset=utf-8",
                        "request headers too large", nullptr, false);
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
            (*req)["body_bytes"] = Value::Bytes(reqBody);
            (*req)["port"] = Value::Num(port);
            try {
                std::vector<Value> hargs = {Value::Map(req)};
                Value out = call(handler, hargs, 0);
                if (out.isNil()) {
                    respond(client, 404, "text/plain; charset=utf-8",
                            "not found: " + path, nullptr, headOnly);
                } else if (out.kind == Value::Kind::Str ||
                           out.kind == Value::Kind::Bytes) {
                    respond(client, 200,
                            out.kind == Value::Kind::Bytes
                                ? "application/octet-stream"
                                : "text/html; charset=utf-8",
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
                    if (bit != out.map->end() &&
                        (bit->second.kind == Value::Kind::Str ||
                         bit->second.kind == Value::Kind::Bytes))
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
                                 "a string, bytes, a response map, or nil\n";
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
                            -1, false, false, false,
                            now + std::chrono::seconds(10)});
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
                bool headTooLarge =
                    (c.headEnd == std::string::npos && c.raw.size() > 64 * 1024) ||
                    (c.headEnd != std::string::npos && c.headEnd > 64 * 1024);
                if (headTooLarge && c.headEnd == std::string::npos) {
                    c.drainOnClose = true;
                    respond(c.fd, 431, "text/plain; charset=utf-8",
                            "request headers too large", nullptr, false);
                    finishClient((size_t)i);
                    continue;
                }
                bool complete = c.headEnd != std::string::npos &&
                    (headTooLarge || c.chunked || c.badLength || c.contentLength > 16 * 1024 * 1024 ||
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
#if defined(_WIN32)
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
    def("gui_update", [this](std::vector<Value>& args) -> Value {
        if (!args.empty()) throw RuntimeError(0, "gui_update expects no arguments");
        if (!guiInterp) throw RuntimeError(0, "no GUI window yet — call gui_open(title) first");
        int n = 0;
        while (n < 1000 && guiApi.doOneEvent(2 /* TCL_DONT_WAIT */)) n++;
        return Value::Num(n);
    });
    def("gui_mainloop", [this](std::vector<Value>& args) -> Value {
        if (!args.empty()) throw RuntimeError(0, "gui_mainloop expects no arguments");
        if (!guiInterp) throw RuntimeError(0, "no GUI window yet — call gui_open(title) first");
        guiApi.mainLoop();
        return Value::Bool(true);
    });
    def("gui_close", [guiEval](std::vector<Value>& args) -> Value {
        if (!args.empty()) throw RuntimeError(0, "gui_close expects no arguments");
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
        if (args.size() < 3 || args.size() > 4 || args[0].kind != Value::Kind::Num ||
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
        long long seed = 0;
        if (args.size() != 1 || !isNumeric(args[0]) ||
            !numericWholeClamped(args[0], seed))
            throw RuntimeError(0, "set_seed expects a whole number — example: set_seed(42)");
        rng.seed(static_cast<std::mt19937_64::result_type>(seed));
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
    def("transpose", [wholeAxis](std::vector<Value>& args) -> Value {
        if (args.empty() || args.size() > 3)
            throw RuntimeError(0, "transpose expects (tensor) or (tensor, axis_a, axis_b)");
        const TensorData& t = needTensor(args[0], "transpose", 0);
        if (t.shape.size() < 2)
            throw RuntimeError(0, "transpose needs at least a 2-D tensor, got shape " +
                                      tensorShapeText(t.shape));
        long long a = static_cast<long long>(t.shape.size()) - 2;
        long long b = static_cast<long long>(t.shape.size()) - 1;
        if (args.size() == 3) {
            a = normalizeAxis(wholeAxis(args[1], "transpose"), t.shape.size(), "transpose", 0);
            b = normalizeAxis(wholeAxis(args[2], "transpose"), t.shape.size(), "transpose", 0);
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
        if (args.size() >= 2 && args.size() <= 3 && args[1].kind == Value::Kind::Num) {
            bool keep = args.size() >= 3 && truthy(args[2]);
            long long axis = 0;
            if (!numericWholeClamped(args[1], axis))
                throw RuntimeError(0, "mean axis must be a whole number");
            return tensorReduce(t, axis, keep, true, 0);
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
            if (args.size() > 3)
                throw RuntimeError(0, what + " expects (tensor[, axis[, keep]]) — example: " + what + "(x, 0)");
            bool keep = args.size() >= 3 && truthy(args[2]);
            long long rawAxis = 0;
            if (!numericWholeClamped(args[1], rawAxis))
                throw RuntimeError(0, what + " axis must be a whole number — round first with floor(...) or round(...)");
            long long ax = normalizeAxis(rawAxis, t.shape.size(), what, 0);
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
    def("softmax", [tensorExtreme, wholeAxis](std::vector<Value>& args) -> Value {
        if (args.empty() || args.size() > 2)
            throw RuntimeError(0, "softmax expects (tensor, axis) — example: softmax(logits, 1)");
        const TensorData& t = needTensor(args[0], "softmax", 0);
        long long axis = static_cast<long long>(t.shape.size()) - 1;
        if (args.size() == 2) {
            axis = normalizeAxis(wholeAxis(args[1], "softmax"), t.shape.size(), "softmax", 0);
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
        st->th.start([self, st, id]() {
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

    def("parallel_together", [this](std::vector<Value>& args) -> Value {
        if (g_currentFlow)
            throw RuntimeError(0, "parallel_together inside a flow is not supported");
        if (taskTurn >= 0)
            throw RuntimeError(0, "parallel_together inside a cooperative task is not supported — call it from the main program");
        if (args.empty() || args.size() > 3 || args[0].kind != Value::Kind::Arr)
            throw RuntimeError(0, "parallel_together expects (jobs[, workers[, timeout_ms]])");
        long long workers = 4;
        long long timeoutMs = 0;
        if (args.size() >= 2) {
            if (args[1].kind != Value::Kind::Num || args[1].n != std::floor(args[1].n) ||
                args[1].n < 1 || args[1].n > 32)
                throw RuntimeError(0, "parallel_together workers must be a whole number from 1 to 32");
            workers = (long long)args[1].n;
        }
        if (args.size() == 3) {
            if (args[2].kind != Value::Kind::Num || args[2].n != std::floor(args[2].n) ||
                args[2].n < 0 || args[2].n > 3600000)
                throw RuntimeError(0, "parallel_together timeout_ms must be a whole number from 0 (none) to 3600000");
            timeoutMs = (long long)args[2].n;
        }
        struct Job { Value fn; std::vector<Value> callArgs; };
        std::vector<Job> jobs;
        for (auto& j : *args[0].arr) {
            if (j.kind != Value::Kind::Arr || j.arr->empty() ||
                ((*j.arr)[0].kind != Value::Kind::Func && (*j.arr)[0].kind != Value::Kind::Native))
                throw RuntimeError(0, "parallel_together jobs must be [function, args...] lists");
            Job job; job.fn = (*j.arr)[0];
            job.callArgs.assign(j.arr->begin() + 1, j.arr->end());
            jobs.push_back(job);
        }
        struct Running {
            size_t index; pid_t pid; int outFd; int resFd;
            std::string out, res; bool outOpen = true, resOpen = true;
            std::chrono::steady_clock::time_point started;
            bool timedOut = false;
            // waitpid may reap the worker before its pipes reach
            // EOF. The status must be remembered: completion needs
            // reaped AND drained, in whichever order they happen.
            // (Checking `done == pid && pipes closed` in one pass
            // lost the reap and spun forever — the S1 hang.)
            bool reaped = false; int status = 0;
        };
        std::vector<std::string> stdouts(jobs.size()), errors(jobs.size());
        std::vector<Value> results(jobs.size());
        std::vector<char> have(jobs.size(), 0);
        std::vector<Running> running;
        size_t next = 0;
        std::cout.flush(); std::cerr.flush();
        auto launch = [&](size_t index) {
            int outPipe[2], resPipe[2];
            if (::pipe(outPipe) != 0 || ::pipe(resPipe) != 0)
                throw RuntimeError(0, "parallel_together: cannot create worker pipes");
            pid_t pid = ::fork();
            if (pid < 0) throw RuntimeError(0, "parallel_together: cannot fork a worker");
            if (pid == 0) {
                // Child: isolated copy of the interpreter. stdout goes
                // to its capture pipe; the result frame to the other.
                // Close siblings' pipe ends inherited across fork so
                // EOF means exactly this worker finished.
                // Only still-open sibling ends: a closed sibling fd
                // number may have been reused by this worker's own
                // pipes, and closing it would cut its result pipe.
                for (auto& sib : running) {
                    if (sib.outOpen) ::close(sib.outFd);
                    if (sib.resOpen) ::close(sib.resFd);
                }
                ::close(outPipe[0]); ::close(resPipe[0]);
                ::dup2(outPipe[1], STDOUT_FILENO);
                ::close(outPipe[1]);
                std::string frame;
                try {
                    std::vector<Value> a = jobs[index].callArgs;
                    Value r = this->call(jobs[index].fn, a, 0);
                    std::string err;
                    std::unordered_set<const void*> seen;
                    std::string body;
                    if (vela_parallel::encode(r, body, err, 0, seen)) {
                        frame = "OK";
                        vela_parallel::putLen(frame, body.size());
                        frame += body;
                    } else {
                        frame = "ER";
                        std::string msg = "result cannot cross back from a worker (" + err +
                                          ") — return plain data";
                        vela_parallel::putLen(frame, msg.size());
                        frame += msg;
                    }
                } catch (const std::exception& e) {
                    frame = "ER";
                    std::string msg = e.what();
                    vela_parallel::putLen(frame, msg.size());
                    frame += msg;
                } catch (...) {
                    frame = "ER";
                    std::string msg = "unknown worker error";
                    vela_parallel::putLen(frame, msg.size());
                    frame += msg;
                }
                std::cout.flush();
                const char* p = frame.data();
                size_t left = frame.size();
                while (left > 0) {
                    ssize_t w = ::write(resPipe[1], p, left);
                    if (w <= 0) break;
                    p += w; left -= (size_t)w;
                }
                ::close(resPipe[1]);
                ::_exit(0);
            }
            ::close(outPipe[1]); ::close(resPipe[1]);
            for (int fd : {outPipe[0], resPipe[0]}) {
                int flags = ::fcntl(fd, F_GETFL, 0);
                ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
            }
            running.push_back({index, pid, outPipe[0], resPipe[0], "", "",
                               true, true, std::chrono::steady_clock::now(), false,
                               false, 0});
        };
        while (next < jobs.size() || !running.empty()) {
            while (next < jobs.size() && (long long)running.size() < workers)
                launch(next++);
            std::vector<pollfd> fds;
            std::vector<std::pair<size_t, bool>> owners; // running idx, isResult
            for (size_t i = 0; i < running.size(); i++) {
                if (running[i].outOpen) { fds.push_back({running[i].outFd, POLLIN, 0}); owners.push_back({i, false}); }
                if (running[i].resOpen) { fds.push_back({running[i].resFd, POLLIN, 0}); owners.push_back({i, true}); }
            }
            int pr = fds.empty() ? (::usleep(5000), 0)
                                 : ::poll(fds.data(), fds.size(), 20);
            if (pr > 0) {
                for (size_t k = 0; k < fds.size(); k++) {
                    if (!(fds[k].revents & (POLLIN | POLLHUP | POLLERR))) continue;
                    Running& r = running[owners[k].first];
                    char buf[65536];
                    ssize_t n = ::read(fds[k].fd, buf, sizeof(buf));
                    if (n > 0) (owners[k].second ? r.res : r.out).append(buf, (size_t)n);
                    else if (n == 0) {
                        ::close(fds[k].fd);
                        if (owners[k].second) { r.resOpen = false; r.resFd = -1; }
                        else { r.outOpen = false; r.outFd = -1; }
                    }
                }
            }
            auto now = std::chrono::steady_clock::now();
            for (size_t i = 0; i < running.size();) {
                Running& r = running[i];
                if (timeoutMs > 0 && !r.timedOut &&
                    std::chrono::duration_cast<std::chrono::milliseconds>(now - r.started).count() > timeoutMs) {
                    ::kill(r.pid, SIGKILL);
                    r.timedOut = true;
                }
                if (!r.reaped) {
                    int status = 0;
                    if (::waitpid(r.pid, &status, WNOHANG) == r.pid) {
                        r.reaped = true; r.status = status;
                        // The worker is gone; everything it wrote is
                        // already in the pipe buffers. Drain what is
                        // there and close, instead of waiting for an
                        // EOF a grandchild holding stdout could delay
                        // forever.
                        for (int which = 0; which < 2; which++) {
                            bool& open = which ? r.resOpen : r.outOpen;
                            int fd = which ? r.resFd : r.outFd;
                            if (!open) continue;
                            char buf[65536];
                            while (true) {
                                ssize_t n = ::read(fd, buf, sizeof(buf));
                                if (n > 0)
                                    (which ? r.res : r.out).append(buf, (size_t)n);
                                else break;
                            }
                            ::close(fd);
                            if (which) r.resFd = -1; else r.outFd = -1;
                            open = false;
                        }
                    }
                }
                int status = r.status;
                if (r.reaped && !r.outOpen && !r.resOpen) {
                    stdouts[r.index] = r.out;
                    if (r.timedOut) {
                        errors[r.index] = "worker timed out after " +
                                          std::to_string(timeoutMs) + " ms";
                    } else if (r.res.size() < 10) {
                        errors[r.index] = WIFSIGNALED(status)
                            ? "worker was killed by signal " + std::to_string(WTERMSIG(status))
                            : "worker exited without a result";
                    } else {
                        std::string tag = r.res.substr(0, 2);
                        size_t at = 2, len = 0;
                        if (!vela_parallel::getLen(r.res, at, len) || at + len > r.res.size()) {
                            errors[r.index] = "worker sent a corrupt result";
                        } else if (tag == "ER") {
                            errors[r.index] = r.res.substr(at, len);
                        } else if (tag == "OK") {
                            std::string body = r.res.substr(at, len);
                            size_t bat = 0;
                            if (vela_parallel::decode(body, bat, results[r.index], 0) &&
                                bat == body.size())
                                have[r.index] = 1;
                            else errors[r.index] = "worker sent a corrupt result";
                        } else errors[r.index] = "worker sent a corrupt result";
                    }
                    running.erase(running.begin() + (long)i);
                } else i++;
            }
        }
        // Deterministic: captured stdout replays in job order, then
        // the lowest-index failure (if any) is the one thrown.
        for (auto& s : stdouts) std::cout << s;
        std::cout.flush();
        for (size_t i = 0; i < jobs.size(); i++)
            if (!errors[i].empty())
                throw RuntimeError(0, "parallel job " + std::to_string(i + 1) +
                                      " failed: " + errors[i]);
        auto out = gcMake<std::vector<Value>>(GcKind::Arr);
        for (size_t i = 0; i < jobs.size(); i++) out->push_back(results[i]);
        return Value::Arr(out);
    });
    def("yield_task", [this](std::vector<Value>& args) -> Value {
        if (!args.empty()) throw RuntimeError(0, "yield_task expects no arguments");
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
    def("run_tasks", [this](std::vector<Value>& args) -> Value {
        if (!args.empty()) throw RuntimeError(0, "run_tasks expects no arguments");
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
        if (args.size() > 1) throw RuntimeError(0, "channel expects at most 1 argument (the capacity)");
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
    def("gc_collect", [](std::vector<Value>& args) -> Value {
        if (!args.empty()) throw RuntimeError(0, "gc_collect expects no arguments");
        return Value::Num((double)gcCollect());
    });
    def("gc_stats", [](std::vector<Value>& args) -> Value {
        if (!args.empty()) throw RuntimeError(0, "gc_stats expects no arguments");
        auto m = gcMake<std::map<std::string, Value>>(GcKind::Map);
        long long live = 0;
        for (auto& e : gcRegistry()) if (!e.weak.expired()) live++;
        (*m)["registered"] = Value::Num((double)live);
        (*m)["collections"] = Value::Num((double)gcCollections);
        (*m)["collected"] = Value::Num((double)gcCollectedTotal);
        (*m)["allocations"] = Value::Num((double)gcAllocTotal);
        return Value::Map(m);
    });
    def("profile_start", [this](std::vector<Value>& args) -> Value {
        if (!args.empty()) throw RuntimeError(0, "profile_start expects no arguments");
        profiling = true; profile.clear(); return Value::Nil();
    });
    def("profile_stop", [this](std::vector<Value>& args) -> Value {
        if (!args.empty()) throw RuntimeError(0, "profile_stop expects no arguments");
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
    def("loop_stop", [this](std::vector<Value>& args) -> Value {
        if (!args.empty()) throw RuntimeError(0, "loop_stop expects no arguments");
        loopStopped = true; return Value::Nil();
    });
    def("run_loop", [this](std::vector<Value>& args) -> Value {
        if (!args.empty()) throw RuntimeError(0, "run_loop expects no arguments");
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

    // ---- Networking behind std/net.vel: TCP, UDP, DNS, WebSocket ----
    // Handles are maps carrying only an id; fds and TLS sessions live
    // in netStates, so a forged map cannot invent a socket. Every
    // operation takes an explicit timeout in milliseconds (0 waits
    // forever); a timeout is a plain error, never a silent empty
    // answer. wss:// verifies certificate chain and hostname through
    // dlopen'd OpenSSL, the same no-link-dependency pattern as https.
    {
        auto netFail = [](const std::string& what, const std::string& why) {
            return RuntimeError(0, what + ": " + why);
        };
        auto netWhole = [&](const Value& v, const std::string& what,
                            long long lo, long long hi) -> long long {
            long long out = 0;
            if (!numericWholeClamped(v, out) || out < lo || out > hi)
                throw netFail(what, "expected a whole number from " +
                              std::to_string(lo) + " to " + std::to_string(hi) +
                              ", got " + v.toString(true));
            return out;
        };
        auto netHandle = [this](long long id, const std::shared_ptr<NetState>& st) {
            auto m = gcMake<std::map<std::string, Value>>(GcKind::Map);
            (*m)["__net"] = Value::Num((double)id);
            (*m)["kind"] = Value::Str(st->kind == 1 ? "listener"
                                      : st->kind == 2 ? "udp"
                                      : st->kind == 3 ? "websocket" : "tcp");
            (*m)["host"] = Value::Str(st->host);
            (*m)["port"] = Value::Num(st->port);
            return Value::Map(m);
        };
        auto netOf = [this, netFail](const Value& v, const std::string& what,
                                     bool allowClosed = false)
            -> std::pair<long long, std::shared_ptr<NetState>> {
            if (v.kind != Value::Kind::Map || !v.map->count("__net") ||
                v.map->at("__net").kind != Value::Kind::Num ||
                v.map->at("__net").n != std::floor(v.map->at("__net").n))
                throw netFail(what, "expected a connection from std/net.vel "
                              "(Net.connect, Net.listen, Net.udp_open, Net.websocket)");
            long long id = (long long)v.map->at("__net").n;
            auto it = netStates.find(id);
            if (it == netStates.end())
                throw netFail(what, "unknown connection — it was not opened "
                              "by this program, or its handle was forged");
            if (it->second->closed && !allowClosed)
                throw netFail(what, "this connection is already closed");
            return {id, it->second};
        };
        auto netAddrText = [](const struct sockaddr* sa, std::string& host,
                              int& port) {
            char buf[INET6_ADDRSTRLEN] = {0};
            if (sa->sa_family == AF_INET) {
                auto* sin = (const struct sockaddr_in*)sa;
                inet_ntop(AF_INET, &sin->sin_addr, buf, sizeof(buf));
                port = ntohs(sin->sin_port);
            } else if (sa->sa_family == AF_INET6) {
                auto* sin = (const struct sockaddr_in6*)sa;
                inet_ntop(AF_INET6, &sin->sin6_addr, buf, sizeof(buf));
                port = ntohs(sin->sin6_port);
            } else {
                host = "?"; port = 0; return;
            }
            host = buf;
        };
        // Resolve host:port; caller frees with freeaddrinfo.
        auto netResolve = [netFail](const std::string& what,
                                    const std::string& host, int port,
                                    int socktype, bool passive)
            -> struct addrinfo* {
            struct addrinfo hints{}, *res = nullptr;
            hints.ai_family = AF_UNSPEC;
            hints.ai_socktype = socktype;
            if (passive) hints.ai_flags = AI_PASSIVE;
            const char* node = host.empty() ? nullptr : host.c_str();
            int rc = getaddrinfo(node, std::to_string(port).c_str(), &hints, &res);
            if (rc != 0 || !res)
                throw netFail(what, "could not look up '" +
                              (host.empty() ? std::string("(any address)") : host) +
                              "' — check the name and your network/DNS");
            return res;
        };
        auto netWait = [netFail](int fd, short events, long long timeoutMs,
                                 const std::string& what,
                                 const std::string& doing) -> bool {
            // true = ready, false = timed out (only when timeoutMs > 0)
            auto deadline = std::chrono::steady_clock::now() +
                            std::chrono::milliseconds(timeoutMs);
            while (true) {
                long long waitMs = -1;
                if (timeoutMs > 0) {
                    auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                        deadline - std::chrono::steady_clock::now()).count();
                    if (left <= 0) return false;
                    waitMs = left;
                }
                struct pollfd pfd{fd, events, 0};
                int rc = poll(&pfd, 1, (int)waitMs);
                if (rc > 0) return true;
                if (rc == 0) return false;
                if (errno == EINTR) continue;
                throw netFail(what, "failed while " + doing + " (" +
                              std::strerror(errno) + ")");
            }
        };
        // TLS via dlopen'd OpenSSL (wss://). Function pointers are
        // stored on the state so close/shutdown can release them.
        struct NetTlsApi {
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
            int (*sslPending)(void*) = nullptr;
            int (*sslShutdown)(void*) = nullptr;
            void (*sslFree)(void*) = nullptr;
            void (*ctxFree)(void*) = nullptr;
            long (*sslVerifyResult)(void*) = nullptr;
            bool tried = false; bool ok = false;
        };
        static NetTlsApi netTls;
        auto netTlsLoad = []() -> bool {
#if defined(_WIN32)
            return false;
#else
            if (netTls.tried) return netTls.ok;
            netTls.tried = true;
            const char* sslNames[] = {"libssl.so.3", "libssl.so", "libssl.dylib", nullptr};
            const char* cryptoNames[] = {"libcrypto.so.3", "libcrypto.so", "libcrypto.dylib", nullptr};
            for (int i = 0; sslNames[i] && !netTls.sslLib; i++)
                netTls.sslLib = dlopen(sslNames[i], RTLD_NOW);
            for (int i = 0; cryptoNames[i] && !netTls.cryptoLib; i++)
                netTls.cryptoLib = dlopen(cryptoNames[i], RTLD_NOW);
            if (!netTls.sslLib || !netTls.cryptoLib) return false;
            auto sym = [](void* lib, const char* n) { return dlsym(lib, n); };
            netTls.clientMethod = (const void* (*)())sym(netTls.sslLib, "TLS_client_method");
            netTls.ctxNew = (void* (*)(const void*))sym(netTls.sslLib, "SSL_CTX_new");
            netTls.ctxDefaultPaths = (int (*)(void*))sym(netTls.sslLib, "SSL_CTX_set_default_verify_paths");
            netTls.ctxSetVerify = (void (*)(void*, int, void*))sym(netTls.sslLib, "SSL_CTX_set_verify");
            netTls.sslNew = (void* (*)(void*))sym(netTls.sslLib, "SSL_new");
            netTls.sslSetFd = (int (*)(void*, int))sym(netTls.sslLib, "SSL_set_fd");
            netTls.sslSet1Host = (int (*)(void*, const char*))sym(netTls.sslLib, "SSL_set1_host");
            netTls.sslCtrl = (long (*)(void*, int, long, void*))sym(netTls.sslLib, "SSL_ctrl");
            netTls.sslConnect = (int (*)(void*))sym(netTls.sslLib, "SSL_connect");
            netTls.sslWrite = (int (*)(void*, const void*, int))sym(netTls.sslLib, "SSL_write");
            netTls.sslRead = (int (*)(void*, void*, int))sym(netTls.sslLib, "SSL_read");
            netTls.sslPending = (int (*)(void*))sym(netTls.sslLib, "SSL_pending");
            netTls.sslShutdown = (int (*)(void*))sym(netTls.sslLib, "SSL_shutdown");
            netTls.sslFree = (void (*)(void*))sym(netTls.sslLib, "SSL_free");
            netTls.ctxFree = (void (*)(void*))sym(netTls.sslLib, "SSL_CTX_free");
            netTls.sslVerifyResult = (long (*)(void*))sym(netTls.sslLib, "SSL_get_verify_result");
            netTls.ok = netTls.clientMethod && netTls.ctxNew && netTls.ctxDefaultPaths &&
                        netTls.ctxSetVerify && netTls.sslNew && netTls.sslSetFd &&
                        netTls.sslSet1Host && netTls.sslCtrl && netTls.sslConnect &&
                        netTls.sslWrite && netTls.sslRead && netTls.sslShutdown &&
                        netTls.sslFree && netTls.ctxFree && netTls.sslVerifyResult;
            return netTls.ok;
#endif
        };
        auto netCloseState = [](const std::shared_ptr<NetState>& st) {
            if (st->closed) return;
            st->closed = true;
            if (st->ssl) {
                if (st->sslShutdownFn) st->sslShutdownFn(st->ssl);
                if (st->sslFreeFn) st->sslFreeFn(st->ssl);
                st->ssl = nullptr;
            }
            if (st->sslCtx) {
                if (st->ctxFreeFn) st->ctxFreeFn(st->sslCtx);
                st->sslCtx = nullptr;
            }
            if (st->fd >= 0) { close(st->fd); st->fd = -1; }
        };
        auto netSendAll = [netFail](const std::shared_ptr<NetState>& st,
                                    const std::string& data,
                                    const std::string& what) {
            size_t sent = 0;
            while (sent < data.size()) {
                ssize_t w;
                if (st->ssl) {
                    w = netTls.sslWrite(st->ssl, data.data() + sent,
                                        (int)std::min<size_t>(data.size() - sent, 1 << 20));
                } else {
#ifdef MSG_NOSIGNAL
                    w = send(st->fd, data.data() + sent, data.size() - sent, MSG_NOSIGNAL);
#else
                    w = send(st->fd, data.data() + sent, data.size() - sent, 0);
#endif
                }
                if (w < 0 && errno == EINTR && !st->ssl) continue;
                if (w <= 0)
                    throw netFail(what, "the connection broke while sending (" +
                                  std::to_string(sent) + " of " +
                                  std::to_string(data.size()) + " bytes sent)");
                sent += (size_t)w;
            }
        };
        // One raw read. Returns >0 bytes, 0 = peer closed cleanly.
        // Throws on timeout / breakage. timeoutMs 0 waits forever.
        auto netRecvSome = [netFail, netWait](
                const std::shared_ptr<NetState>& st, char* buf, size_t cap,
                long long timeoutMs, const std::string& what) -> ssize_t {
            bool tlsBuffered = st->ssl && netTls.sslPending &&
                               netTls.sslPending(st->ssl) > 0;
            if (!tlsBuffered &&
                !netWait(st->fd, POLLIN, timeoutMs, what, "waiting to receive"))
                throw netFail(what, "timed out after " +
                              std::to_string(timeoutMs) +
                              " ms waiting for data — the other side sent "
                              "nothing (raise timeout_ms, or 0 to wait forever)");
            while (true) {
                ssize_t r = st->ssl
                    ? netTls.sslRead(st->ssl, buf, (int)cap)
                    : recv(st->fd, buf, cap, 0);
                if (r < 0 && errno == EINTR && !st->ssl) continue;
                if (r < 0)
                    throw netFail(what, "the connection broke while receiving (" +
                                  std::string(st->ssl ? "TLS read failed"
                                                      : std::strerror(errno)) + ")");
                return r;
            }
        };
        auto netConnectFd = [netFail, netResolve, netWait](
                const std::string& what, const std::string& host, int port,
                long long timeoutMs) -> int {
            struct addrinfo* res = netResolve(what, host, port, SOCK_STREAM, false);
            int sock = -1;
            std::string lastWhy = "connection refused";
            for (auto* rp = res; rp; rp = rp->ai_next) {
                sock = socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
                if (sock < 0) continue;
                int flags = fcntl(sock, F_GETFL, 0);
                fcntl(sock, F_SETFL, flags | O_NONBLOCK);
                int rc = connect(sock, rp->ai_addr, rp->ai_addrlen);
                bool ok = rc == 0;
                if (!ok && errno == EINPROGRESS) {
                    if (netWait(sock, POLLOUT, timeoutMs, what, "connecting")) {
                        int err = 0; socklen_t elen = sizeof(err);
                        getsockopt(sock, SOL_SOCKET, SO_ERROR, &err, &elen);
                        ok = err == 0;
                        if (!ok) lastWhy = std::strerror(err);
                    } else {
                        lastWhy = "timed out after " + std::to_string(timeoutMs) + " ms";
                    }
                } else if (!ok) {
                    lastWhy = std::strerror(errno);
                }
                fcntl(sock, F_SETFL, flags);
                if (ok) break;
                close(sock); sock = -1;
            }
            freeaddrinfo(res);
            if (sock < 0)
                throw netFail(what, "could not connect to " + host + ":" +
                              std::to_string(port) + " — " + lastWhy +
                              ". Is the server running and reachable?");
            return sock;
        };
        auto netBindFd = [netFail, netResolve, netAddrText](
                const std::string& what, const std::string& host, int port,
                int socktype, std::string& boundHost, int& boundPort) -> int {
            struct addrinfo* res = netResolve(what, host, port, socktype, true);
            int sock = -1;
            std::string lastWhy = "address in use";
            for (auto* rp = res; rp; rp = rp->ai_next) {
                sock = socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
                if (sock < 0) continue;
                int yes = 1;
                setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
                if (bind(sock, rp->ai_addr, rp->ai_addrlen) == 0) break;
                lastWhy = std::strerror(errno);
                close(sock); sock = -1;
            }
            freeaddrinfo(res);
            if (sock < 0)
                throw netFail(what, "could not bind " +
                              (host.empty() ? std::string("any address") : host) +
                              ":" + std::to_string(port) + " — " + lastWhy +
                              " (is another program already using that port?)");
            struct sockaddr_storage ss{}; socklen_t slen = sizeof(ss);
            if (getsockname(sock, (struct sockaddr*)&ss, &slen) == 0)
                netAddrText((struct sockaddr*)&ss, boundHost, boundPort);
            else { boundHost = host; boundPort = port; }
            return sock;
        };
        auto netNewState = [this, netHandle](int kind, int fd,
                                             const std::string& host, int port) {
            auto st = std::make_shared<NetState>();
            st->kind = kind; st->fd = fd; st->host = host; st->port = port;
            long long id = nextNetId++;
            netStates[id] = st;
            return std::pair<Value, std::shared_ptr<NetState>>(
                netHandle(id, st), st);
        };

        def("net_lookup", [netFail, netAddrText](std::vector<Value>& args) -> Value {
            if (args.size() != 1 || args[0].kind != Value::Kind::Str ||
                args[0].s.empty())
                throw netFail("net_lookup", "expected a host name like \"localhost\"");
            struct addrinfo hints{}, *res = nullptr;
            hints.ai_family = AF_UNSPEC; hints.ai_socktype = SOCK_STREAM;
            if (getaddrinfo(args[0].s.c_str(), nullptr, &hints, &res) != 0 || !res)
                throw netFail("net_lookup", "could not look up '" + args[0].s +
                              "' — check the name and your network/DNS");
            auto out = gcMake<std::vector<Value>>(GcKind::Arr);
            for (auto* rp = res; rp; rp = rp->ai_next) {
                std::string host; int port = 0;
                netAddrText(rp->ai_addr, host, port);
                bool seen = false;
                for (auto& v : *out) if (v.s == host) seen = true;
                if (!seen) out->push_back(Value::Str(host));
            }
            freeaddrinfo(res);
            return Value::Arr(out);
        });
        def("net_listen", [this, netFail, netWhole, netBindFd, netNewState](
                std::vector<Value>& args) -> Value {
            if (args.size() != 2 || args[0].kind != Value::Kind::Str)
                throw netFail("net_listen", "expected (host, port)");
            int port = (int)netWhole(args[1], "net_listen port", 0, 65535);
            std::string boundHost; int boundPort = 0;
            int fd = netBindFd("net_listen", args[0].s, port, SOCK_STREAM,
                               boundHost, boundPort);
            if (listen(fd, 128) != 0) {
                std::string why = std::strerror(errno);
                close(fd);
                throw netFail("net_listen", "could not listen on " + boundHost +
                              ":" + std::to_string(boundPort) + " — " + why);
            }
            return netNewState(1, fd, boundHost, boundPort).first;
        });
        def("net_accept", [this, netFail, netWhole, netOf, netWait,
                           netAddrText, netNewState](
                std::vector<Value>& args) -> Value {
            if (args.size() != 2)
                throw netFail("net_accept", "expected (listener, timeout_ms)");
            auto st = netOf(args[0], "net_accept").second;
            if (st->kind != 1)
                throw netFail("net_accept", "expected a listener from Net.listen");
            long long timeoutMs = netWhole(args[1], "net_accept timeout_ms",
                                           0, 3600000);
            if (!netWait(st->fd, POLLIN, timeoutMs, "net_accept",
                         "waiting for a connection"))
                return Value::Nil(); // nobody came in time; not an error
            struct sockaddr_storage ss{}; socklen_t slen = sizeof(ss);
            int fd = accept(st->fd, (struct sockaddr*)&ss, &slen);
            if (fd < 0)
                throw netFail("net_accept", std::string("accept failed (") +
                              std::strerror(errno) + ")");
            std::string host; int port = 0;
            netAddrText((struct sockaddr*)&ss, host, port);
            return netNewState(0, fd, host, port).first;
        });
        def("net_connect", [netFail, netWhole, netConnectFd, netNewState](
                std::vector<Value>& args) -> Value {
            if (args.size() != 3 || args[0].kind != Value::Kind::Str ||
                args[0].s.empty())
                throw netFail("net_connect", "expected (host, port, timeout_ms)");
            int port = (int)netWhole(args[1], "net_connect port", 1, 65535);
            long long timeoutMs = netWhole(args[2], "net_connect timeout_ms",
                                           0, 3600000);
            int fd = netConnectFd("net_connect", args[0].s, port, timeoutMs);
            return netNewState(0, fd, args[0].s, port).first;
        });
        def("net_send", [netFail, netOf, netSendAll](std::vector<Value>& args) -> Value {
            if (args.size() != 2 || args[1].kind != Value::Kind::Str)
                throw netFail("net_send", "expected (connection, text)");
            auto st = netOf(args[0], "net_send").second;
            if (st->kind != 0)
                throw netFail("net_send", "expected a TCP connection — use "
                              "Net.udp_send for UDP, Net.ws_send for websockets");
            netSendAll(st, args[1].s, "net_send");
            return Value::Num((double)args[1].s.size());
        });
        def("net_recv", [netFail, netWhole, netOf, netRecvSome](
                std::vector<Value>& args) -> Value {
            if (args.size() != 3)
                throw netFail("net_recv", "expected (connection, max_bytes, timeout_ms)");
            auto st = netOf(args[0], "net_recv").second;
            if (st->kind != 0)
                throw netFail("net_recv", "expected a TCP connection — use "
                              "Net.udp_recv for UDP, Net.ws_recv for websockets");
            long long cap = netWhole(args[1], "net_recv max_bytes", 1, 16777216);
            long long timeoutMs = netWhole(args[2], "net_recv timeout_ms",
                                           0, 3600000);
            std::string buf((size_t)cap, '\0');
            ssize_t r = netRecvSome(st, buf.data(), buf.size(), timeoutMs,
                                    "net_recv");
            if (r == 0) return Value::Nil(); // peer closed cleanly
            buf.resize((size_t)r);
            return Value::Str(buf);
        });
        def("net_ready", [netFail, netWhole, netOf, netWait](
                std::vector<Value>& args) -> Value {
            if (args.size() != 2)
                throw netFail("net_ready", "expected (connection, timeout_ms)");
            auto st = netOf(args[0], "net_ready").second;
            long long timeoutMs = netWhole(args[1], "net_ready timeout_ms",
                                           0, 3600000);
            if (!st->buffer.empty()) return Value::Bool(true);
            if (st->ssl && netTls.sslPending && netTls.sslPending(st->ssl) > 0)
                return Value::Bool(true);
            if (timeoutMs == 0) {
                struct pollfd pfd{st->fd, POLLIN, 0};
                return Value::Bool(poll(&pfd, 1, 0) > 0);
            }
            return Value::Bool(netWait(st->fd, POLLIN, timeoutMs, "net_ready",
                                       "waiting"));
        });
        def("net_close", [netFail, netOf, netCloseState](
                std::vector<Value>& args) -> Value {
            if (args.size() != 1)
                throw netFail("net_close", "expected (connection)");
            auto st = netOf(args[0], "net_close", true).second;
            bool wasOpen = !st->closed;
            netCloseState(st);
            return Value::Bool(wasOpen);
        });
        def("net_port", [netFail, netOf, netAddrText](
                std::vector<Value>& args) -> Value {
            if (args.size() != 1)
                throw netFail("net_port", "expected (connection)");
            auto st = netOf(args[0], "net_port").second;
            struct sockaddr_storage ss{}; socklen_t slen = sizeof(ss);
            std::string host; int port = st->port;
            if (getsockname(st->fd, (struct sockaddr*)&ss, &slen) == 0)
                netAddrText((struct sockaddr*)&ss, host, port);
            return Value::Num(port);
        });
        def("net_peer", [netFail, netOf, netAddrText](
                std::vector<Value>& args) -> Value {
            if (args.size() != 1)
                throw netFail("net_peer", "expected (connection)");
            auto st = netOf(args[0], "net_peer").second;
            struct sockaddr_storage ss{}; socklen_t slen = sizeof(ss);
            if (getpeername(st->fd, (struct sockaddr*)&ss, &slen) != 0)
                return Value::Nil(); // listener / unconnected UDP
            std::string host; int port = 0;
            netAddrText((struct sockaddr*)&ss, host, port);
            auto m = gcMake<std::map<std::string, Value>>(GcKind::Map);
            (*m)["host"] = Value::Str(host);
            (*m)["port"] = Value::Num(port);
            return Value::Map(m);
        });
        def("net_udp_open", [netFail, netWhole, netBindFd, netNewState](
                std::vector<Value>& args) -> Value {
            if (args.size() != 2 || args[0].kind != Value::Kind::Str)
                throw netFail("net_udp_open", "expected (host, port)");
            int port = (int)netWhole(args[1], "net_udp_open port", 0, 65535);
            std::string boundHost; int boundPort = 0;
            int fd = netBindFd("net_udp_open", args[0].s, port, SOCK_DGRAM,
                               boundHost, boundPort);
            return netNewState(2, fd, boundHost, boundPort).first;
        });
        def("net_udp_send", [netFail, netWhole, netOf, netResolve](
                std::vector<Value>& args) -> Value {
            if (args.size() != 4 || args[1].kind != Value::Kind::Str ||
                args[1].s.empty() || args[3].kind != Value::Kind::Str)
                throw netFail("net_udp_send", "expected (socket, host, port, text)");
            auto st = netOf(args[0], "net_udp_send").second;
            if (st->kind != 2)
                throw netFail("net_udp_send", "expected a UDP socket from Net.udp_open");
            int port = (int)netWhole(args[2], "net_udp_send port", 1, 65535);
            if (args[3].s.size() > 65507)
                throw netFail("net_udp_send", "one UDP packet holds at most "
                              "65507 bytes, got " +
                              std::to_string(args[3].s.size()) +
                              " — split it, or use TCP for streams");
            struct addrinfo* res = netResolve("net_udp_send", args[1].s, port,
                                              SOCK_DGRAM, false);
            ssize_t sent = -1;
            for (auto* rp = res; rp && sent < 0; rp = rp->ai_next) {
                sent = sendto(st->fd, args[3].s.data(), args[3].s.size(), 0,
                              rp->ai_addr, rp->ai_addrlen);
                if (sent < 0 && (errno == EPERM || errno == EACCES) &&
                    connect(st->fd, rp->ai_addr, rp->ai_addrlen) == 0)
                    sent = send(st->fd, args[3].s.data(), args[3].s.size(), 0);
            }
            freeaddrinfo(res);
            if (sent < 0)
                throw netFail("net_udp_send", "could not send to " + args[1].s +
                              ":" + std::to_string(port) + " (" +
                              std::strerror(errno) + ")");
            return Value::Num((double)sent);
        });
        def("net_udp_recv", [netFail, netWhole, netOf, netWait, netAddrText](
                std::vector<Value>& args) -> Value {
            if (args.size() != 3)
                throw netFail("net_udp_recv", "expected (socket, max_bytes, timeout_ms)");
            auto st = netOf(args[0], "net_udp_recv").second;
            if (st->kind != 2)
                throw netFail("net_udp_recv", "expected a UDP socket from Net.udp_open");
            long long cap = netWhole(args[1], "net_udp_recv max_bytes", 1, 65536);
            long long timeoutMs = netWhole(args[2], "net_udp_recv timeout_ms",
                                           0, 3600000);
            if (!netWait(st->fd, POLLIN, timeoutMs, "net_udp_recv",
                         "waiting for a packet"))
                return Value::Nil(); // no packet in time; not an error
            std::string buf((size_t)cap, '\0');
            struct sockaddr_storage ss{}; socklen_t slen = sizeof(ss);
            ssize_t r = recvfrom(st->fd, buf.data(), buf.size(), 0,
                                 (struct sockaddr*)&ss, &slen);
            if (r < 0)
                throw netFail("net_udp_recv", std::string("receiving failed (") +
                              std::strerror(errno) + ")");
            buf.resize((size_t)r);
            std::string host; int port = 0;
            netAddrText((struct sockaddr*)&ss, host, port);
            auto m = gcMake<std::map<std::string, Value>>(GcKind::Map);
            (*m)["data"] = Value::Str(buf);
            (*m)["host"] = Value::Str(host);
            (*m)["port"] = Value::Num(port);
            return Value::Map(m);
        });

        // ---- WebSocket client (ws:// and wss://) ----
        auto wsSha1 = [](const std::string& data) {
            // Small SHA-1 for the handshake accept key (RFC 6455).
            uint32_t h[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE,
                             0x10325476, 0xC3D2E1F0};
            std::string msg = data;
            uint64_t bits = (uint64_t)data.size() * 8;
            msg += (char)0x80;
            while (msg.size() % 64 != 56) msg += (char)0;
            for (int i = 7; i >= 0; i--) msg += (char)((bits >> (i * 8)) & 0xff);
            auto rol = [](uint32_t x, int n) { return (x << n) | (x >> (32 - n)); };
            for (size_t off = 0; off < msg.size(); off += 64) {
                uint32_t w[80];
                for (int i = 0; i < 16; i++)
                    w[i] = ((uint32_t)(unsigned char)msg[off + 4 * i] << 24) |
                           ((uint32_t)(unsigned char)msg[off + 4 * i + 1] << 16) |
                           ((uint32_t)(unsigned char)msg[off + 4 * i + 2] << 8) |
                           (uint32_t)(unsigned char)msg[off + 4 * i + 3];
                for (int i = 16; i < 80; i++)
                    w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
                uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
                for (int i = 0; i < 80; i++) {
                    uint32_t f, k;
                    if (i < 20)      { f = (b & c) | (~b & d);          k = 0x5A827999; }
                    else if (i < 40) { f = b ^ c ^ d;                   k = 0x6ED9EBA1; }
                    else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
                    else             { f = b ^ c ^ d;                   k = 0xCA62C1D6; }
                    uint32_t tmp = rol(a, 5) + f + e + k + w[i];
                    e = d; d = c; c = rol(b, 30); b = a; a = tmp;
                }
                h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
            }
            std::string out;
            for (int i = 0; i < 5; i++)
                for (int j = 3; j >= 0; j--) out += (char)((h[i] >> (j * 8)) & 0xff);
            return out;
        };
        auto wsBase64 = [](const std::string& in) {
            static const char* T =
                "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
            std::string out;
            for (size_t i = 0; i < in.size(); i += 3) {
                size_t rem = in.size() - i;
                unsigned v = (unsigned char)in[i] << 16;
                if (rem > 1) v |= (unsigned char)in[i + 1] << 8;
                if (rem > 2) v |= (unsigned char)in[i + 2];
                out += T[(v >> 18) & 63];
                out += T[(v >> 12) & 63];
                out += rem > 1 ? T[(v >> 6) & 63] : '=';
                out += rem > 2 ? T[v & 63] : '=';
            }
            return out;
        };
        // Send one masked client frame (clients must mask, RFC 6455).
        auto wsSendFrame = [netSendAll](const std::shared_ptr<NetState>& st,
                                        int opcode, const std::string& payload,
                                        const std::string& what) {
            std::string frame;
            frame += (char)(0x80 | opcode);
            size_t len = payload.size();
            if (len < 126) {
                frame += (char)(0x80 | len);
            } else if (len <= 0xFFFF) {
                frame += (char)(0x80 | 126);
                frame += (char)((len >> 8) & 0xff);
                frame += (char)(len & 0xff);
            } else {
                frame += (char)(0x80 | 127);
                for (int i = 7; i >= 0; i--)
                    frame += (char)(((uint64_t)len >> (i * 8)) & 0xff);
            }
            unsigned char mask[4];
            std::random_device rd;
            for (int i = 0; i < 4; i++) mask[i] = (unsigned char)(rd() & 0xFF);
            frame.append((const char*)mask, 4);
            for (size_t i = 0; i < len; i++)
                frame += (char)(payload[i] ^ mask[i % 4]);
            netSendAll(st, frame, what);
        };
        def("ws_connect", [this, netFail, netWhole, netConnectFd, netNewState,
                           netSendAll, netRecvSome, netCloseState, netTlsLoad,
                           wsSha1, wsBase64](std::vector<Value>& args) -> Value {
            if (args.size() != 2 || args[0].kind != Value::Kind::Str)
                throw netFail("ws_connect", "expected (url, timeout_ms)");
            std::string url = args[0].s;
            long long timeoutMs = netWhole(args[1], "ws_connect timeout_ms",
                                           0, 3600000);
            bool tls = url.rfind("wss://", 0) == 0;
            if (!tls && url.rfind("ws://", 0) != 0)
                throw netFail("ws_connect", "url must start with ws:// or "
                              "wss:// (got '" + url + "')");
            std::string rest = url.substr(tls ? 6 : 5);
            if (rest.find('#') != std::string::npos ||
                rest.find(' ') != std::string::npos ||
                rest.find('\r') != std::string::npos ||
                rest.find('\n') != std::string::npos)
                throw netFail("ws_connect", "url must not contain spaces, "
                              "line breaks, or a #fragment");
            size_t slash = rest.find('/');
            std::string hostport = slash == std::string::npos
                                       ? rest : rest.substr(0, slash);
            std::string path = slash == std::string::npos
                                   ? "/" : rest.substr(slash);
            if (hostport.find('@') != std::string::npos)
                throw netFail("ws_connect", "urls with user:pass@ are not "
                              "supported — pass credentials in a header "
                              "your server understands, or use a token in "
                              "the path/query");
            std::string host = hostport;
            int port = tls ? 443 : 80;
            if (!hostport.empty() && hostport[0] == '[') {
                size_t closeBracket = hostport.find(']');
                if (closeBracket == std::string::npos)
                    throw netFail("ws_connect", "bad IPv6 host in url '" + url + "'");
                host = hostport.substr(1, closeBracket - 1);
                if (closeBracket + 1 < hostport.size()) {
                    if (hostport[closeBracket + 1] != ':')
                        throw netFail("ws_connect", "bad host in url '" + url + "'");
                    std::string p = hostport.substr(closeBracket + 2);
                    char* endp = nullptr;
                    long v = std::strtol(p.c_str(), &endp, 10);
                    if (endp == p.c_str() || *endp != '\0' || v < 1 || v > 65535)
                        throw netFail("ws_connect", "bad port in url '" + url + "'");
                    port = (int)v;
                }
            } else {
                size_t colon = hostport.rfind(':');
                if (colon != std::string::npos) {
                    host = hostport.substr(0, colon);
                    std::string p = hostport.substr(colon + 1);
                    char* endp = nullptr;
                    long v = std::strtol(p.c_str(), &endp, 10);
                    if (endp == p.c_str() || *endp != '\0' || v < 1 || v > 65535)
                        throw netFail("ws_connect", "bad port in url '" + url + "'");
                    port = (int)v;
                }
            }
            if (host.empty())
                throw netFail("ws_connect", "url has no host");
            int fd = netConnectFd("ws_connect", host, port, timeoutMs);
            if (timeoutMs > 0) {
                // Bound the TLS + handshake phase too, not just connect.
                struct timeval tv{(long)(timeoutMs / 1000),
                                  (long)((timeoutMs % 1000) * 1000)};
                setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
                setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
            }
            auto made = netNewState(3, fd, host, port);
            auto st = made.second;
            try {
                if (tls) {
                    if (!netTlsLoad())
                        throw netFail("ws_connect", "wss:// needs OpenSSL "
                                      "(libssl), which was not found on "
                                      "this system — use ws:// for a local "
                                      "server, or install OpenSSL");
                    st->sslCtx = netTls.ctxNew(netTls.clientMethod());
                    if (!st->sslCtx)
                        throw netFail("ws_connect", "could not create TLS context");
                    st->sslShutdownFn = netTls.sslShutdown;
                    st->sslFreeFn = netTls.sslFree;
                    st->ctxFreeFn = netTls.ctxFree;
                    netTls.ctxDefaultPaths(st->sslCtx);
                    netTls.ctxSetVerify(st->sslCtx, 1 /* SSL_VERIFY_PEER */, nullptr);
                    st->ssl = netTls.sslNew(st->sslCtx);
                    if (!st->ssl)
                        throw netFail("ws_connect", "could not create TLS session");
                    netTls.sslSetFd(st->ssl, fd);
                    netTls.sslSet1Host(st->ssl, host.c_str());
                    // SNI: SSL_CTRL_SET_TLSEXT_HOSTNAME=55
                    netTls.sslCtrl(st->ssl, 55, 0, (void*)host.c_str());
                    if (netTls.sslConnect(st->ssl) != 1)
                        throw netFail("ws_connect", "TLS handshake with " +
                                      host + " failed");
                    if (netTls.sslVerifyResult(st->ssl) != 0)
                        throw netFail("ws_connect", "certificate for " + host +
                                      " did not verify — refusing to continue");
                }
                std::string nonce;
                std::random_device rd;
                for (int i = 0; i < 16; i++) nonce += (char)(rd() & 0xFF);
                std::string key = wsBase64(nonce);
                std::string req = "GET " + path + " HTTP/1.1\r\nHost: " +
                    hostport + "\r\nUpgrade: websocket\r\n"
                    "Connection: Upgrade\r\nSec-WebSocket-Key: " + key +
                    "\r\nSec-WebSocket-Version: 13\r\n\r\n";
                netSendAll(st, req, "ws_connect");
                std::string head;
                char buf[4096];
                while (head.find("\r\n\r\n") == std::string::npos) {
                    if (head.size() > 65536)
                        throw netFail("ws_connect", host +
                                      " sent an oversized handshake reply");
                    ssize_t r = netRecvSome(st, buf, sizeof(buf), timeoutMs,
                                            "ws_connect");
                    if (r == 0)
                        throw netFail("ws_connect", host +
                                      " closed the connection during the "
                                      "websocket handshake — is it really a "
                                      "websocket server?");
                    head.append(buf, (size_t)r);
                }
                size_t headEnd = head.find("\r\n\r\n");
                st->buffer = head.substr(headEnd + 4); // early frames
                head = head.substr(0, headEnd);
                int status = 0;
                { std::istringstream hs(head); std::string ver; hs >> ver >> status; }
                if (status != 101)
                    throw netFail("ws_connect", host + " answered status " +
                                  std::to_string(status) +
                                  " to the websocket handshake (expected "
                                  "101) — check the url path");
                std::string want = wsBase64(wsSha1(
                    key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"));
                std::string lowerHead = head;
                for (auto& ch : lowerHead) ch = std::tolower((unsigned char)ch);
                size_t at = lowerHead.find("sec-websocket-accept:");
                std::string got;
                if (at != std::string::npos) {
                    size_t b = head.find_first_not_of(" \t", at + 21);
                    size_t e = head.find("\r\n", at);
                    if (b != std::string::npos)
                        got = head.substr(b, (e == std::string::npos
                                                  ? head.size() : e) - b);
                }
                if (got != want)
                    throw netFail("ws_connect", host +
                                  " sent a wrong Sec-WebSocket-Accept — "
                                  "it is not speaking websocket correctly");
            } catch (...) {
                netCloseState(st);
                throw;
            }
            return made.first;
        });
        def("ws_send", [netFail, netOf, wsSendFrame](std::vector<Value>& args) -> Value {
            if (args.size() != 3 || args[1].kind != Value::Kind::Str ||
                args[2].kind != Value::Kind::Bool)
                throw netFail("ws_send", "expected (connection, text, binary)");
            auto st = netOf(args[0], "ws_send").second;
            if (st->kind != 3)
                throw netFail("ws_send", "expected a websocket from Net.websocket");
            wsSendFrame(st, args[2].b ? 2 : 1, args[1].s, "ws_send");
            return Value::Num((double)args[1].s.size());
        });
        def("ws_recv", [netFail, netWhole, netOf, netRecvSome, wsSendFrame,
                        netCloseState](std::vector<Value>& args) -> Value {
            if (args.size() != 2)
                throw netFail("ws_recv", "expected (connection, timeout_ms)");
            auto st = netOf(args[0], "ws_recv").second;
            if (st->kind != 3)
                throw netFail("ws_recv", "expected a websocket from Net.websocket");
            long long timeoutMs = netWhole(args[1], "ws_recv timeout_ms",
                                           0, 3600000);
            auto readExact = [&](size_t n) -> std::string {
                while (st->buffer.size() < n) {
                    char buf[16384];
                    ssize_t r = netRecvSome(st, buf, sizeof(buf), timeoutMs,
                                            "ws_recv");
                    if (r == 0) return ""; // peer closed mid-frame
                    st->buffer.append(buf, (size_t)r);
                }
                std::string out = st->buffer.substr(0, n);
                st->buffer.erase(0, n);
                return out;
            };
            std::string message;
            int messageOpcode = -1;
            while (true) {
                std::string head = readExact(2);
                if (head.size() < 2) { netCloseState(st); return Value::Nil(); }
                bool fin = (unsigned char)head[0] & 0x80;
                int opcode = (unsigned char)head[0] & 0x0F;
                bool masked = (unsigned char)head[1] & 0x80;
                uint64_t len = (unsigned char)head[1] & 0x7F;
                if (len == 126) {
                    std::string ext = readExact(2);
                    if (ext.size() < 2) { netCloseState(st); return Value::Nil(); }
                    len = ((uint64_t)(unsigned char)ext[0] << 8) |
                          (unsigned char)ext[1];
                } else if (len == 127) {
                    std::string ext = readExact(8);
                    if (ext.size() < 8) { netCloseState(st); return Value::Nil(); }
                    len = 0;
                    for (int i = 0; i < 8; i++)
                        len = (len << 8) | (unsigned char)ext[i];
                }
                if (len > 16777216)
                    throw netFail("ws_recv", "the server sent a frame of " +
                                  std::to_string(len) +
                                  " bytes — over the 16 MB limit, refusing it");
                std::string maskKey;
                if (masked) {
                    maskKey = readExact(4);
                    if (maskKey.size() < 4) { netCloseState(st); return Value::Nil(); }
                }
                std::string payload = len ? readExact((size_t)len) : "";
                if (payload.size() < len) { netCloseState(st); return Value::Nil(); }
                if (masked)
                    for (size_t i = 0; i < payload.size(); i++)
                        payload[i] = (char)(payload[i] ^ maskKey[i % 4]);
                if (opcode == 9) { // ping -> pong, same payload
                    wsSendFrame(st, 10, payload, "ws_recv");
                    continue;
                }
                if (opcode == 10) continue; // pong: nothing to do
                if (opcode == 8) { // close: answer, then report closed
                    try { wsSendFrame(st, 8, payload, "ws_recv"); } catch (...) {}
                    netCloseState(st);
                    return Value::Nil();
                }
                if (opcode == 1 || opcode == 2) {
                    if (messageOpcode != -1)
                        throw netFail("ws_recv", "the server started a new "
                                      "message before finishing the last one");
                    messageOpcode = opcode;
                    message = payload;
                } else if (opcode == 0) {
                    if (messageOpcode == -1)
                        throw netFail("ws_recv", "the server sent a "
                                      "continuation frame with no message "
                                      "before it");
                    message += payload;
                    if (message.size() > 16777216)
                        throw netFail("ws_recv", "the server's message is "
                                      "over the 16 MB limit, refusing it");
                } else {
                    throw netFail("ws_recv", "the server sent unknown "
                                  "websocket opcode " +
                                  std::to_string(opcode));
                }
                if (fin) break;
            }
            auto m = gcMake<std::map<std::string, Value>>(GcKind::Map);
            (*m)["kind"] = Value::Str(messageOpcode == 2 ? "binary" : "text");
            (*m)["data"] = Value::Str(message);
            return Value::Map(m);
        });
        def("ws_close", [netFail, netOf, wsSendFrame, netCloseState](
                std::vector<Value>& args) -> Value {
            if (args.size() != 1)
                throw netFail("ws_close", "expected (connection)");
            auto st = netOf(args[0], "ws_close", true).second;
            if (st->kind != 3)
                throw netFail("ws_close", "expected a websocket from Net.websocket");
            bool wasOpen = !st->closed;
            if (wasOpen) {
                try { wsSendFrame(st, 8, "", "ws_close"); } catch (...) {}
            }
            netCloseState(st);
            return Value::Bool(wasOpen);
        });
    }

    // ---- SQLite via dlopen (no link dependency; honest error if absent) ----
    def("sqlite_open", [this](std::vector<Value>& args) -> Value {
        if (args.size() != 1 || args[0].kind != Value::Kind::Str)
            throw RuntimeError(0, "sqlite_open expects a database file path (or \":memory:\")");
#if defined(_WIN32)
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
        if (args.size() < 2 || args.size() > 3 || args[0].kind != Value::Kind::Map || !args[0].map->count("__sqlite") ||
            args[1].kind != Value::Kind::Str)
            throw RuntimeError(0, "sqlite_exec expects a database from sqlite_open, SQL text, and optional parameter array");
#if defined(_WIN32)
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
        using BindBlob = int (*)(void*, int, const void*, int, void*);
        using ColBlob = const void* (*)(void*, int);
        using ColBytes = int (*)(void*, int);
        auto bindBlob = (BindBlob)dlsym(lib, "sqlite3_bind_blob");
        auto colBlob = (ColBlob)dlsym(lib, "sqlite3_column_blob");
        auto colBytes = (ColBytes)dlsym(lib, "sqlite3_column_bytes");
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
                    if (!std::isfinite(pv.n)) {
                        finalize(stmt);
                        throw RuntimeError(0, "sqlite_exec: parameter " +
                            std::to_string(idx) + " is " + numToString(pv.n) +
                            ", which SQLite would silently store as NULL — "
                            "pass nil for NULL, or a finite number");
                    }
                    if (bindInt64 && pv.n == std::floor(pv.n) && std::abs(pv.n) < 9.0e18)
                        bindInt64(stmt, idx, (long long)pv.n);
                    else bindDouble(stmt, idx, pv.n);
                }
                else if (pv.kind == Value::Kind::Big) {
                    // Exact int64 when it fits (9007199254740993n is
                    // an INTEGER, never silently TEXT); a named error
                    // when it does not — SQLite has no wider integer.
                    const BigInt& big = *pv.big;
                    uint64_t mag = 0;
                    bool fits = big.mag.size() <= 2;
                    if (fits) {
                        mag = big.mag.empty() ? 0 : big.mag[0];
                        if (big.mag.size() == 2)
                            mag |= (uint64_t)big.mag[1] << 32;
                        uint64_t lim = big.sign < 0
                            ? (uint64_t)9223372036854775808ULL
                            : (uint64_t)9223372036854775807ULL;
                        fits = mag <= lim;
                    }
                    if (!fits || !bindInt64) {
                        finalize(stmt);
                        throw RuntimeError(0, "sqlite_exec: bigint parameter " +
                            bigToString(big) + " does not fit SQLite's 64-bit "
                            "integer (-9223372036854775808..9223372036854775807) — "
                            "store str(value) in a TEXT column if you need it exact");
                    }
                    long long iv = big.sign < 0
                        ? (mag == (uint64_t)9223372036854775808ULL
                               ? (-9223372036854775807LL - 1)
                               : -(long long)mag)
                        : (long long)mag;
                    bindInt64(stmt, idx, iv);
                }
                else if (pv.kind == Value::Kind::Dec) {
                    finalize(stmt);
                    throw RuntimeError(0, "sqlite_exec: decimal parameter " +
                        pv.toString(false) + " has no exact SQLite type (REAL "
                        "would round it) — store str(value) in a TEXT column, "
                        "or num(value) if a rounded REAL is fine");
                }
                else if (pv.kind == Value::Kind::Bytes) {
                    if (!bindBlob) {
                        finalize(stmt);
                        throw RuntimeError(0, "sqlite_exec: this libsqlite3 has no sqlite3_bind_blob");
                    }
                    bindBlob(stmt, idx, pv.s.data(), (int)pv.s.size(), (void*)-1);
                }
                else if (pv.kind == Value::Kind::Str) bindText(stmt, idx, pv.s.c_str(), (int)pv.s.size(), (void*)-1);
                else if (pv.kind == Value::Kind::Bool) {
                    if (bindInt64) bindInt64(stmt, idx, pv.b ? 1 : 0);
                    else bindDouble(stmt, idx, pv.b ? 1 : 0);
                }
                else if (pv.isNil()) bindNull(stmt, idx);
                else { finalize(stmt); throw RuntimeError(0, "sqlite_exec parameters must be numbers, bigint, strings, bytes, bools or nil, got " + typeName(pv)); }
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
                        else if (t == 4 && colBlob && colBytes) {
                            const void* blob = colBlob(stmt, c);
                            int nbytes = colBytes(stmt, c);
                            (*row)[name] = Value::Bytes(blob && nbytes > 0
                                ? std::string((const char*)blob, (size_t)nbytes)
                                : std::string());
                        }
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
#if defined(_WIN32)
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

