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
inline void bigNormalize(BigInt& b) {
    while (!b.mag.empty() && b.mag.back() == 0) b.mag.pop_back();
    if (b.mag.empty()) b.sign = 0;
}
inline int bigCmpMag(const BigInt& a, const BigInt& b) {
    if (a.mag.size() != b.mag.size()) return a.mag.size() < b.mag.size() ? -1 : 1;
    for (size_t i = a.mag.size(); i-- > 0;)
        if (a.mag[i] != b.mag[i]) return a.mag[i] < b.mag[i] ? -1 : 1;
    return 0;
}
inline int bigCmp(const BigInt& a, const BigInt& b) {
    if (a.sign != b.sign) return a.sign < b.sign ? -1 : 1;
    if (a.sign == 0) return 0;
    int c = bigCmpMag(a, b);
    return a.sign > 0 ? c : -c;
}
inline BigInt bigAddMag(const BigInt& a, const BigInt& b, int sign) {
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
inline BigInt bigSubMag(const BigInt& a, const BigInt& b, int sign) {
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
inline BigInt bigAdd(const BigInt& a, const BigInt& b) {
    if (a.sign == 0) return b;
    if (b.sign == 0) return a;
    if (a.sign == b.sign) return bigAddMag(a, b, a.sign);
    int c = bigCmpMag(a, b);
    if (c == 0) return BigInt{};
    return c > 0 ? bigSubMag(a, b, a.sign) : bigSubMag(b, a, b.sign);
}
inline BigInt bigNeg(BigInt a) { a.sign = -a.sign; return a; }
inline BigInt bigSub(const BigInt& a, const BigInt& b) { return bigAdd(a, bigNeg(b)); }
inline BigInt bigMul(const BigInt& a, const BigInt& b) {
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
inline size_t bigBitLen(const BigInt& a) {
    if (a.mag.empty()) return 0;
    size_t bits = (a.mag.size() - 1) * 32;
    uint32_t top = a.mag.back();
    while (top) { bits++; top >>= 1; }
    return bits;
}
inline bool bigBit(const BigInt& a, size_t i) {
    size_t limb = i / 32;
    return limb < a.mag.size() && ((a.mag[limb] >> (i % 32)) & 1u);
}
inline void bigSetBit(BigInt& a, size_t i) {
    size_t limb = i / 32;
    if (a.mag.size() <= limb) a.mag.resize(limb + 1, 0);
    a.mag[limb] |= (1u << (i % 32));
    if (a.sign == 0) a.sign = 1;
}
// Quotient/remainder on magnitudes; signs applied by caller
// (truncation toward zero, remainder takes the dividend's sign).
inline void bigDivModMag(const BigInt& a, const BigInt& b, BigInt& q, BigInt& r) {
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
inline BigInt bigFromString(const std::string& text, bool& ok) {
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
inline std::string bigToString(const BigInt& a) {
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
inline BigInt bigFromDouble(double d, bool& ok) {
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
inline double bigToDouble(const BigInt& a) {
    double v = 0;
    for (size_t i = a.mag.size(); i-- > 0;) v = v * 4294967296.0 + a.mag[i];
    return a.sign * v;
}
inline BigInt bigPow(const BigInt& base, long long exp, bool& ok) {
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
inline BigInt bigBitwise(const BigInt& a, const BigInt& b, char op) {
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
inline BigInt bigShiftLeft(const BigInt& a, long long n) {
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
inline BigInt bigShiftRight(const BigInt& a, long long n) {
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
inline BigInt bigPow10(int n) {
    bool ok = false;
    BigInt ten; ten.sign = 1; ten.mag = {10};
    return bigPow(ten, n, ok);
}
inline DecVal decParse(const std::string& text, bool& ok) {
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
inline std::string decToString(const DecVal& d) {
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
inline DecVal decAlign(const DecVal& d, int scale) {
    if (d.scale >= scale) return d;
    return DecVal{bigMul(d.coeff, bigPow10(scale - d.scale)), scale};
}
inline int decCmp(const DecVal& a, const DecVal& b) {
    int sc = std::max(a.scale, b.scale);
    return bigCmp(decAlign(a, sc).coeff, decAlign(b, sc).coeff);
}
inline DecVal decRound(const DecVal& d, int places) {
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
// Division rounded half-even to `places` decimal places (at least
// the operands' own scale is kept, trailing zeros past it trimmed).
inline DecVal decDivPlaces(const DecVal& a, const DecVal& b, int places,
                           bool& ok) {
    ok = false;
    if (b.coeff.sign == 0) return DecVal{};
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
inline DecVal decDiv(const DecVal& a, const DecVal& b, bool& ok) {
    return decDivPlaces(a, b, std::max(a.scale, b.scale) + 12, ok);
}

// Reciprocal of a decimal, for negative whole powers: 1 / (C / 10^S)
// is 10^S / C. That has a finite decimal form exactly when C, with
// every factor 2 and 5 removed, is 1 — then the answer is exact at
// whatever scale it needs (2d ** -50 is 8.88...e-16 written out,
// never the 0 the 12-place division scale used to round it to).
// Returns 1 and fills `out` when exact, 0 when the reciprocal does
// not terminate (caller divides with enough places instead), and
// -1 when the exact scale would pass `scaleCap` (caller errors
// plainly rather than printing a rounded-to-zero lie).
inline int decReciprocalExact(const DecVal& r, DecVal& out, int scaleCap) {
    if (r.coeff.sign == 0) return 0;
    BigInt m = r.coeff;
    int sign = m.sign;
    m.sign = 1;
    auto strip = [&m](uint32_t f) {
        long long n = 0;
        BigInt d; d.sign = 1; d.mag = {f};
        while (true) {
            BigInt q, rem;
            bigDivModMag(m, d, q, rem);
            if (rem.sign != 0) break;
            m = q;
            n++;
        }
        return n;
    };
    long long a = strip(2); // C = 2^a * 5^b * m, m coprime to 10
    long long b = strip(5);
    bool one = m.mag.size() == 1 && m.mag[0] == 1;
    if (!one) return 0;
    long long S = r.scale;
    long long p = a > S ? a - S : 0; // denominator 2^p * 5^q after
    long long q = b > S ? b - S : 0; // cancelling 10^S against C
    long long scale = std::max(p, q);
    if (scale > scaleCap) return -1;
    // coeff = 2^(S-a if positive) * 5^(S-b if positive)
    //         * 2^(scale-p) * 5^(scale-q), at `scale` places.
    bool ok = false;
    BigInt two; two.sign = 1; two.mag = {2};
    BigInt five; five.sign = 1; five.mag = {5};
    BigInt coeff = bigMul(bigPow(two, (S > a ? S - a : 0) + (scale - p), ok),
                          bigPow(five, (S > b ? S - b : 0) + (scale - q), ok));
    if (!ok) return -1;
    coeff.sign = coeff.mag.empty() ? 0 : sign;
    out = DecVal{coeff, static_cast<int>(scale)};
    return 1;
}

// Lazy character-index cache for a large string: byte offset of every
// character (plus a sentinel at the end), built on the first indexed
// access (s[i], substr, slice) and then O(1) per access. Without it a
// character-indexed pass over UTF-8 text is O(n^2) — each s[i] rescans
// from the start. The cache object is created (empty) with the string
// and SHARED by every copy of the Value, so filling it through one
// copy (the temporary an index expression evaluates) is visible to the
// variable the copy came from; attaching it lazily to a copy would be
// lost on the next access. Strings are immutable values, so a filled
// cache can never go stale for the text it was built from — the one
// in-place mutation, `s += ...` on a slot, detaches via
// noteStrAppended() below. Small strings get no cache: scanning at
// most kStrCacheMinBytes is already trivial, and they are created
// constantly.
struct StrIndexCache {
    std::mutex mu;
    std::vector<uint32_t> offsets; // charCount+1 entries once built
    bool built = false;
};
inline constexpr size_t kStrCacheMinBytes = 64;

struct Value {
    enum class Kind { Nil, Num, Str, Bytes, Bool, Arr, Map, Range, Func, Native, Tensor, Big, Dec, Flow };

    Kind kind = Kind::Nil;
    double n = 0.0;
    bool b = false;
    std::string s;
    // Kind::Str only, and only for strings of kStrCacheMinBytes or
    // more (see StrIndexCache). Null for everything else.
    std::shared_ptr<StrIndexCache> strCache;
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
        strCache.reset();
        kind = Kind::Nil;
    }
    void copyScalars(const Value& o) {
        kind = o.kind; n = o.n; b = o.b;
        // Only Str/Bytes carry text; copying the (empty) string for
        // every number was a measurable slice of VM loop time.
        if (kind == Kind::Str || kind == Kind::Bytes) s = o.s;
        else s.clear();
        // Copies of a string share its index cache (see StrIndexCache).
        strCache = kind == Kind::Str ? o.strCache : nullptr;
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
        kind = o.kind; n = o.n; b = o.b;
        if (kind == Kind::Str || kind == Kind::Bytes) s = std::move(o.s);
        else s.clear();
        strCache = kind == Kind::Str ? std::move(o.strCache) : nullptr;
        o.strCache.reset();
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
    static Value Bytes(std::string v); // raw bytes in s, may hold NULs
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

    // Call after appending to s in place (`slot.s += rhs.s`, the
    // amortized text-building fast path). The old cache describes the
    // old, shorter text, and other copies of that text may still hold
    // it, so this Value must not keep using it. An unbuilt cache nobody
    // else shares is still valid (it builds from whatever s holds when
    // first indexed), so the common build-in-a-loop case allocates
    // nothing; a built or shared cache is replaced with a fresh empty
    // one so the grown string stays indexable in O(1) after one scan.
    void noteStrAppended() {
        if (kind != Kind::Str) return;
        if (!strCache) {
            if (s.size() >= kStrCacheMinBytes &&
                s.size() <= 0xFFFFFFFFu)
                strCache = std::make_shared<StrIndexCache>();
            return;
        }
        bool built;
        {
            std::lock_guard<std::mutex> lock(strCache->mu);
            built = strCache->built;
            if (built && strCache.use_count() == 1) {
                // Sole owner: recycle the object for the grown text.
                strCache->offsets.clear();
                strCache->built = false;
                return;
            }
        }
        if (built || strCache.use_count() > 1)
            strCache = std::make_shared<StrIndexCache>();
        // Unbuilt and unshared: keep it; it has recorded nothing yet.
    }
};

inline Value Value::Nil() { return Value(); }
inline Value Value::Num(double v) { Value x; x.kind = Kind::Num; x.n = v; return x; }
inline Value Value::Str(std::string v) {
    Value x; x.kind = Kind::Str; x.s = std::move(v);
    if (x.s.size() >= kStrCacheMinBytes && x.s.size() <= 0xFFFFFFFFu)
        x.strCache = std::make_shared<StrIndexCache>();
    return x;
}
inline Value Value::Bytes(std::string v) { Value x; x.kind = Kind::Bytes; x.s = std::move(v); return x; }
inline Value Value::Bool(bool v) { Value x; x.kind = Kind::Bool; x.b = v; return x; }
inline Value Value::Arr(std::shared_ptr<std::vector<Value>> v) {
    Value x; x.kind = Kind::Arr; new (&x.arr) auto(std::move(v)); return x;
}
inline Value Value::Map(std::shared_ptr<std::map<std::string, Value>> v) {
    Value x; x.kind = Kind::Map; new (&x.map) auto(std::move(v)); return x;
}
inline Value Value::Range(double a, double b, bool inc, double step) {
    Value x; x.kind = Kind::Range; x.rangeStart = a; x.rangeEnd = b; x.rangeIncl = inc; x.rangeStep = step == 0 ? 1.0 : step; return x;
}
inline Value Value::Func(std::shared_ptr<Function> f) {
    Value x; x.kind = Kind::Func; new (&x.func) auto(std::move(f)); return x;
}
inline Value Value::Native(std::shared_ptr<NativeFunction> f) {
    Value x; x.kind = Kind::Native; new (&x.native) auto(std::move(f)); return x;
}
inline Value Value::Tensor(std::shared_ptr<TensorData> t) {
    Value x; x.kind = Kind::Tensor; new (&x.tensor) auto(std::move(t)); return x;
}
inline Value Value::Big(BigInt v) {
    Value x; x.kind = Kind::Big;
    new (&x.big) auto(std::make_shared<BigInt>(std::move(v)));
    return x;
}
inline Value Value::Dec(DecVal v) {
    Value x; x.kind = Kind::Dec;
    x.decScale = v.scale;
    new (&x.big) auto(std::make_shared<BigInt>(std::move(v.coeff)));
    return x;
}
inline Value Value::Flow(std::shared_ptr<FlowState> f) {
    Value x; x.kind = Kind::Flow; new (&x.flow) auto(std::move(f)); return x;
}
inline DecVal decOf(const Value& v) { return DecVal{*v.big, v.decScale}; }
inline bool toDecimal(const Value& v, DecVal& out); // defined after numToString

// Unguessable per-process proof that a set was really constructed as a
// set: a user map %{"__set": true} must not spoof the set type.
inline const std::string& setToken() {
    static std::string tok = [] {
        std::random_device rd;
        uint64_t h = ((uint64_t)rd() << 32) ^ rd();
        char buf[40];
        std::snprintf(buf, sizeof(buf), "\x1fvela-set-%016llx", (unsigned long long)h);
        return std::string(buf);
    }();
    return tok;
}
inline bool isSetMap(const Value& v) {
    if (v.kind != Value::Kind::Map) return false;
    auto it = v.map->find("__set");
    return it != v.map->end() && it->second.kind == Value::Kind::Str &&
           it->second.s == setToken();
}

// Tensor helpers are defined after numToString (printing) below.
std::string tensorShapeText(const std::vector<long long>& shape);
std::string tensorToString(const TensorData& t);

struct NativeFunction {
    std::function<Value(std::vector<Value>&)> fn;
    // Registered builtin name ("read_file", "net_connect", ...), set
    // by Interpreter's def(). The touches checker maps it to a
    // capability even when the builtin is reached through an alias
    // variable or a std wrapper, never by guessing from the call site.
    std::string nativeName;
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
inline long long envDefineGen = 0;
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
    // `touches files, net` on a trait method caps what an impl may
    // touch; an impl that declares nothing inherits this declaration.
    bool touchesDeclared = false;
    int touchesMask = 0; // 1 = files, 2 = net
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
inline EnvPtr makeEnv(EnvPtr p = nullptr) {
    return std::make_shared<Env>(std::move(p));
}
inline void gcRegisterEnvChain(const EnvPtr& env);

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

