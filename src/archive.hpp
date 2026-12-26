// ---------------------------------------------------------------------------
// Archive + gzip (std/archive): ZIP create/list/read/extract and gzip.
// Creation uses stored (method 0) ZIP entries and stored DEFLATE blocks
// inside gzip, so output is deterministic and needs no zlib. Reading
// implements full DEFLATE inflate (stored/fixed/dynamic Huffman), so
// archives made by other tools (method 8, gzip) open too. Extraction
// is traversal-safe by construction: every entry name is validated
// before anything is written, symlinks/devices are refused, and each
// destination component is checked for symlinks as it is created.
// ---------------------------------------------------------------------------
namespace vela_archive {
static uint32_t crc32(const std::string& data) {
    static uint32_t table[256];
    static bool ready = false;
    if (!ready) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        ready = true;
    }
    uint32_t c = 0xFFFFFFFFu;
    for (unsigned char ch : data) c = table[(c ^ ch) & 0xff] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}
static void put16(std::string& out, uint32_t v) {
    out += (char)(v & 0xff); out += (char)((v >> 8) & 0xff);
}
static void put32(std::string& out, uint32_t v) {
    for (int i = 0; i < 4; i++) out += (char)((v >> (8 * i)) & 0xff);
}
static uint16_t get16(const std::string& s, size_t at) {
    return (uint16_t)((unsigned char)s[at] | ((unsigned char)s[at + 1] << 8));
}
static uint32_t get32(const std::string& s, size_t at) {
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) v |= (uint32_t)(unsigned char)s[at + i] << (8 * i);
    return v;
}
// A safe archive member name: relative, '/'-separated, no empty, "."
// or ".." components (a trailing slash marks a directory), no
// backslash, drive letter, NUL or control characters.
static bool safeName(const std::string& name, std::string& why) {
    if (name.empty()) { why = "empty name"; return false; }
    if (name.size() > 4096) { why = "name too long"; return false; }
    if (name[0] == '/') { why = "absolute path"; return false; }
    if (name.size() >= 2 && std::isalpha((unsigned char)name[0]) && name[1] == ':') {
        why = "drive-letter path"; return false;
    }
    for (unsigned char c : name) {
        if (c == '\\') { why = "backslash in name"; return false; }
        if (c < 0x20 || c == 0x7f) { why = "control character in name"; return false; }
    }
    size_t start = 0;
    while (start < name.size()) {
        size_t slash = name.find('/', start);
        std::string part = name.substr(start, slash == std::string::npos
                                              ? std::string::npos : slash - start);
        if (part.empty()) {
            if (slash != name.size() - 1) { why = "empty path component"; return false; }
        } else if (part == "." || part == "..") {
            why = "'" + part + "' path component"; return false;
        }
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
    return true;
}

// ---- DEFLATE inflate (RFC 1951) -------------------------------------
struct BitReader {
    const std::string& s; size_t pos = 0; uint32_t bitbuf = 0; int bitcnt = 0;
    explicit BitReader(const std::string& str) : s(str) {}
    int bits(int n) {
        while (bitcnt < n) {
            if (pos >= s.size()) return -1;
            bitbuf |= (uint32_t)(unsigned char)s[pos++] << bitcnt;
            bitcnt += 8;
        }
        int v = (int)(bitbuf & ((n == 32) ? 0xFFFFFFFFu : ((1u << n) - 1)));
        bitbuf >>= n; bitcnt -= n;
        return v;
    }
    void alignByte() { int drop = bitcnt % 8; bitbuf >>= drop; bitcnt -= drop; }
    size_t bytePos() const { return pos - (size_t)(bitcnt / 8); }
};
struct Huffman {
    // Canonical decoding by (length, code) lookup tables.
    int counts[16] = {0};
    std::vector<int> symbols;
    bool build(const std::vector<int>& lengths) {
        for (int l : lengths) {
            if (l < 0 || l > 15) return false;
            counts[l]++;
        }
        if (counts[0] == (int)lengths.size()) return false; // no codes
        int left = 1;
        for (int len = 1; len <= 15; len++) {
            left <<= 1; left -= counts[len];
            if (left < 0) return false; // over-subscribed
        }
        int offs[16] = {0};
        for (int len = 1; len < 15; len++) offs[len + 1] = offs[len] + counts[len];
        symbols.assign(lengths.size(), 0);
        for (size_t i = 0; i < lengths.size(); i++)
            if (lengths[i]) symbols[offs[lengths[i]]++] = (int)i;
        return true;
    }
    int decode(BitReader& br) const {
        int code = 0, first = 0, index = 0;
        for (int len = 1; len <= 15; len++) {
            int bit = br.bits(1);
            if (bit < 0) return -1;
            code |= bit;
            int count = counts[len];
            if (code - first < count) return symbols[index + (code - first)];
            index += count; first = (first + count) << 1; code <<= 1;
        }
        return -1;
    }
};
// Inflate `data` starting at byte `start`; on success `used` is the
// number of input bytes consumed (rounded up to a byte). Output is
// capped at maxOut so a zip bomb fails instead of exhausting memory.
static bool inflate(const std::string& data, size_t start, size_t maxOut,
                    std::string& out, size_t& used, std::string& err) {
    static const int lenBase[29] = {3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,
        35,43,51,59,67,83,99,115,131,163,195,227,258};
    static const int lenExtra[29] = {0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,
        3,3,3,3,4,4,4,4,5,5,5,5,0};
    static const int distBase[30] = {1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,
        193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577};
    static const int distExtra[30] = {0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,
        7,7,8,8,9,9,10,10,11,11,12,12,13,13};
    std::string window; // view into `data` from start, for BitReader
    window = data.substr(start);
    BitReader br(window);
    out.clear();
    while (true) {
        int bfinal = br.bits(1);
        int btype = br.bits(2);
        if (bfinal < 0 || btype < 0) { err = "truncated deflate stream"; return false; }
        if (btype == 0) {
            br.alignByte();
            size_t at = br.bytePos();
            if (at + 4 > window.size()) { err = "truncated stored block"; return false; }
            uint32_t len = get16(window, at);
            uint32_t nlen = get16(window, at + 2);
            if ((len ^ 0xFFFFu) != nlen) { err = "stored block length check failed"; return false; }
            if (at + 4 + len > window.size()) { err = "truncated stored block"; return false; }
            if (out.size() + len > maxOut) { err = "decompressed data too large"; return false; }
            out.append(window, at + 4, len);
            // Resync the bit reader past the stored bytes.
            br.pos = at + 4 + len; br.bitbuf = 0; br.bitcnt = 0;
        } else if (btype == 1 || btype == 2) {
            Huffman lit, dist;
            if (btype == 1) {
                std::vector<int> ll(288), dd(32, 5);
                for (int i = 0; i < 288; i++)
                    ll[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
                if (!lit.build(ll) || !dist.build(dd)) { err = "bad fixed Huffman table"; return false; }
            } else {
                int hlit = br.bits(5), hdist = br.bits(5), hclen = br.bits(4);
                if (hlit < 0 || hdist < 0 || hclen < 0) { err = "truncated dynamic table"; return false; }
                hlit += 257; hdist += 1; hclen += 4;
                if (hlit > 288 || hdist > 32) { err = "dynamic table too large"; return false; }
                static const int order[19] = {16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15};
                std::vector<int> cl(19, 0);
                for (int i = 0; i < hclen; i++) {
                    int v = br.bits(3);
                    if (v < 0) { err = "truncated dynamic table"; return false; }
                    cl[order[i]] = v;
                }
                Huffman ch;
                if (!ch.build(cl)) { err = "bad code-length Huffman table"; return false; }
                std::vector<int> lengths;
                while ((int)lengths.size() < hlit + hdist) {
                    int sym = ch.decode(br);
                    if (sym < 0) { err = "bad code length symbol"; return false; }
                    if (sym < 16) lengths.push_back(sym);
                    else if (sym == 16) {
                        if (lengths.empty()) { err = "repeat with no previous length"; return false; }
                        int rep = br.bits(2);
                        if (rep < 0) { err = "truncated code lengths"; return false; }
                        for (int i = 0; i < rep + 3; i++) lengths.push_back(lengths.back());
                    } else if (sym == 17 || sym == 18) {
                        int rep = br.bits(sym == 17 ? 3 : 7);
                        if (rep < 0) { err = "truncated code lengths"; return false; }
                        int n = rep + (sym == 17 ? 3 : 11);
                        for (int i = 0; i < n; i++) lengths.push_back(0);
                    } else { err = "bad code length symbol"; return false; }
                }
                if ((int)lengths.size() != hlit + hdist) { err = "code lengths overrun table"; return false; }
                std::vector<int> ll(lengths.begin(), lengths.begin() + hlit);
                std::vector<int> dd(lengths.begin() + hlit, lengths.end());
                if (ll[256] == 0) { err = "missing end-of-block code"; return false; }
                // A single distance code of length 0/1 is legal-ish in
                // the wild; Huffman::build rejects all-zero, so pad.
                bool anyDist = false;
                for (int d : dd) if (d) anyDist = true;
                if (!anyDist) dd[0] = 1;
                if (!lit.build(ll) || !dist.build(dd)) { err = "bad dynamic Huffman table"; return false; }
            }
            while (true) {
                int sym = lit.decode(br);
                if (sym < 0) { err = "bad literal/length symbol"; return false; }
                if (sym < 256) {
                    if (out.size() + 1 > maxOut) { err = "decompressed data too large"; return false; }
                    out += (char)sym;
                } else if (sym == 256) {
                    break;
                } else {
                    int li = sym - 257;
                    if (li >= 29) { err = "bad length symbol"; return false; }
                    int length = lenBase[li];
                    if (lenExtra[li]) {
                        int ex = br.bits(lenExtra[li]);
                        if (ex < 0) { err = "truncated length"; return false; }
                        length += ex;
                    }
                    int dsym = dist.decode(br);
                    if (dsym < 0 || dsym >= 30) { err = "bad distance symbol"; return false; }
                    int distance = distBase[dsym];
                    if (distExtra[dsym]) {
                        int ex = br.bits(distExtra[dsym]);
                        if (ex < 0) { err = "truncated distance"; return false; }
                        distance += ex;
                    }
                    if ((size_t)distance > out.size()) { err = "distance too far back"; return false; }
                    if (out.size() + (size_t)length > maxOut) { err = "decompressed data too large"; return false; }
                    size_t from = out.size() - (size_t)distance;
                    for (int i = 0; i < length; i++) out += out[from + (size_t)i];
                }
            }
        } else {
            err = "reserved deflate block type"; return false;
        }
        if (bfinal) break;
    }
    used = br.bytePos(); // ceil(consumed bits / 8); bitbuf holds the rest
    if (used > window.size()) used = window.size();
    return true;
}
// Stored-block DEFLATE: valid, deterministic, no compression ratio.
static std::string deflateStored(const std::string& data) {
    std::string out;
    size_t at = 0;
    do {
        size_t chunk = std::min<size_t>(data.size() - at, 65535);
        bool last = at + chunk >= data.size();
        out += (char)(last ? 1 : 0); // BFINAL in bit 0, BTYPE=00, pad to byte
        put16(out, (uint32_t)chunk);
        put16(out, (uint32_t)(chunk ^ 0xFFFFu));
        out.append(data, at, chunk);
        at += chunk;
    } while (at < data.size());
    return out;
}
static std::string gzipMake(const std::string& data) {
    std::string out = std::string("\x1f\x8b\x08\x00\x00\x00\x00\x00\x00\x03", 10);
    out += deflateStored(data);
    put32(out, crc32(data));
    put32(out, (uint32_t)(data.size() & 0xFFFFFFFFu));
    return out;
}
static bool gzipRead(const std::string& data, size_t maxOut,
                     std::string& out, std::string& err) {
    out.clear();
    size_t at = 0;
    if (data.empty()) { err = "empty input is not gzip data"; return false; }
    while (at < data.size()) {
        if (at + 18 > data.size() || (unsigned char)data[at] != 0x1f ||
            (unsigned char)data[at + 1] != 0x8b) { err = "missing gzip header"; return false; }
        if ((unsigned char)data[at + 2] != 8) { err = "gzip method is not deflate"; return false; }
        unsigned flg = (unsigned char)data[at + 3];
        if (flg & 0xE0) { err = "reserved gzip flags set"; return false; }
        size_t p = at + 10;
        if (flg & 0x04) { // FEXTRA
            if (p + 2 > data.size()) { err = "truncated gzip extra field"; return false; }
            p += 2 + get16(data, p);
            if (p > data.size()) { err = "truncated gzip extra field"; return false; }
        }
        for (int which = 0; which < 2; which++) {
            if (flg & (which == 0 ? 0x08 : 0x10)) { // FNAME, FCOMMENT
                size_t z = data.find('\0', p);
                if (z == std::string::npos) { err = "truncated gzip name/comment"; return false; }
                p = z + 1;
            }
        }
        if (flg & 0x02) p += 2; // FHCRC (not verified, per common practice)
        if (p > data.size()) { err = "truncated gzip header"; return false; }
        std::string member;
        size_t used = 0;
        if (!inflate(data, p, maxOut - std::min(maxOut, out.size()), member, used, err)) return false;
        size_t trailer = p + used;
        if (trailer + 8 > data.size()) { err = "truncated gzip trailer"; return false; }
        if (get32(data, trailer) != crc32(member)) { err = "gzip CRC mismatch — data is corrupt"; return false; }
        if (get32(data, trailer + 4) != (uint32_t)(member.size() & 0xFFFFFFFFu)) {
            err = "gzip size mismatch — data is corrupt"; return false;
        }
        out += member;
        at = trailer + 8;
    }
    return true;
}

// ---- ZIP -------------------------------------------------------------
struct ZipEntry {
    std::string name;
    uint16_t method = 0, flags = 0;
    uint32_t crc = 0, compSize = 0, size = 0, localAt = 0, extAttrs = 0;
    bool isDir() const { return !name.empty() && name.back() == '/'; }
};
static const size_t kMaxEntries = 10000;
static const size_t kMaxTotal = (size_t)512 * 1024 * 1024;
static bool zipParse(const std::string& data, std::vector<ZipEntry>& entries,
                     std::string& err) {
    entries.clear();
    if (data.size() < 22) { err = "too small to be a zip archive"; return false; }
    // Find End Of Central Directory (comment up to 64KiB).
    size_t eocd = std::string::npos;
    size_t scanBack = std::min<size_t>(data.size(), 22 + 65536);
    for (size_t i = data.size() - 22 + 1; i-- > data.size() - scanBack;) {
        if (get32(data, i) == 0x06054b50u &&
            i + 22 + get16(data, i + 20) == data.size()) { eocd = i; break; }
        if (i == 0) break;
    }
    if (eocd == std::string::npos) { err = "no zip end-of-central-directory — not a zip archive (or truncated)"; return false; }
    uint32_t count = get16(data, eocd + 10);
    uint32_t cdSize = get32(data, eocd + 12);
    uint32_t cdAt = get32(data, eocd + 16);
    if (count == 0xFFFFu || cdSize == 0xFFFFFFFFu || cdAt == 0xFFFFFFFFu) {
        err = "zip64 archives are not supported"; return false;
    }
    if (count > kMaxEntries) { err = "too many entries in archive"; return false; }
    if ((size_t)cdAt + cdSize > eocd) { err = "central directory runs past the archive"; return false; }
    size_t p = cdAt;
    uint64_t total = 0;
    std::unordered_set<std::string> seen;
    for (uint32_t i = 0; i < count; i++) {
        if (p + 46 > data.size() || get32(data, p) != 0x02014b50u) {
            err = "corrupt central directory"; return false;
        }
        ZipEntry e;
        e.flags = get16(data, p + 8);
        e.method = get16(data, p + 10);
        e.crc = get32(data, p + 16);
        e.compSize = get32(data, p + 20);
        e.size = get32(data, p + 24);
        uint32_t nameLen = get16(data, p + 28);
        uint32_t extraLen = get16(data, p + 30);
        uint32_t commentLen = get16(data, p + 32);
        e.extAttrs = get32(data, p + 38);
        e.localAt = get32(data, p + 42);
        if (e.compSize == 0xFFFFFFFFu || e.size == 0xFFFFFFFFu ||
            e.localAt == 0xFFFFFFFFu) { err = "zip64 archives are not supported"; return false; }
        if (p + 46 + nameLen + extraLen + commentLen > data.size()) {
            err = "corrupt central directory entry"; return false;
        }
        e.name = data.substr(p + 46, nameLen);
        std::string why;
        if (!safeName(e.name, why)) {
            err = "unsafe entry name '" + e.name + "' (" + why + ") — refusing the whole archive";
            return false;
        }
        if (!seen.insert(e.name).second) {
            err = "duplicate entry '" + e.name + "' — refusing the whole archive";
            return false;
        }
        if (e.flags & 0x1) { err = "entry '" + e.name + "' is encrypted — not supported"; return false; }
        if (e.method != 0 && e.method != 8) {
            err = "entry '" + e.name + "' uses compression method " +
                  std::to_string(e.method) + " — only stored (0) and deflate (8) are supported";
            return false;
        }
        uint32_t unixMode = e.extAttrs >> 16;
        if (unixMode && (unixMode & 0170000u) != 0 &&
            (unixMode & 0170000u) != 0100000u && (unixMode & 0170000u) != 0040000u) {
            err = "entry '" + e.name + "' is a link or device — refusing the whole archive";
            return false;
        }
        total += e.size;
        if (total > kMaxTotal) { err = "archive expands past 512 MiB — refusing"; return false; }
        entries.push_back(e);
        p += 46 + nameLen + extraLen + commentLen;
    }
    return true;
}
static bool zipEntryData(const std::string& data, const ZipEntry& e,
                         std::string& out, std::string& err) {
    size_t p = e.localAt;
    if (p + 30 > data.size() || get32(data, p) != 0x04034b50u) {
        err = "corrupt local header for '" + e.name + "'"; return false;
    }
    uint32_t nameLen = get16(data, p + 26);
    uint32_t extraLen = get16(data, p + 28);
    if (p + 30 + nameLen + extraLen > data.size()) {
        err = "corrupt local header for '" + e.name + "'"; return false;
    }
    if (data.substr(p + 30, nameLen) != e.name) {
        err = "local and central names disagree for '" + e.name + "'"; return false;
    }
    size_t at = p + 30 + nameLen + extraLen;
    if (at + e.compSize > data.size()) {
        err = "entry '" + e.name + "' runs past the archive"; return false;
    }
    if (e.method == 0) {
        out = data.substr(at, e.compSize);
    } else {
        size_t used = 0;
        std::string slice = data.substr(at, e.compSize);
        if (!inflate(slice, 0, e.size, out, used, err)) {
            err = "entry '" + e.name + "': " + err; return false;
        }
    }
    if (out.size() != e.size) {
        err = "entry '" + e.name + "' size mismatch — archive is corrupt"; return false;
    }
    if (crc32(out) != e.crc) {
        err = "entry '" + e.name + "' CRC mismatch — archive is corrupt"; return false;
    }
    return true;
}
static std::string zipMake(const std::vector<std::pair<std::string, std::string>>& files) {
    std::string out, central;
    for (auto& f : files) {
        uint32_t crc = crc32(f.second);
        uint32_t at = (uint32_t)out.size();
        bool dir = !f.first.empty() && f.first.back() == '/';
        put32(out, 0x04034b50u); put16(out, 20); put16(out, 0x0800); // UTF-8 names
        put16(out, 0); put16(out, 0); put16(out, 0x21); // method, time, date 1980-01-01
        put32(out, crc); put32(out, (uint32_t)f.second.size());
        put32(out, (uint32_t)f.second.size());
        put16(out, (uint32_t)f.first.size()); put16(out, 0);
        out += f.first; out += f.second;
        put32(central, 0x02014b50u); put16(central, 20); put16(central, 20);
        put16(central, 0x0800); put16(central, 0); put16(central, 0); put16(central, 0x21);
        put32(central, crc); put32(central, (uint32_t)f.second.size());
        put32(central, (uint32_t)f.second.size());
        put16(central, (uint32_t)f.first.size());
        put16(central, 0); put16(central, 0); put16(central, 0); put16(central, 0);
        put32(central, (dir ? 0040755u : 0100644u) << 16);
        put32(central, at);
        central += f.first;
    }
    uint32_t cdAt = (uint32_t)out.size();
    out += central;
    put32(out, 0x06054b50u); put16(out, 0); put16(out, 0);
    put16(out, (uint32_t)files.size()); put16(out, (uint32_t)files.size());
    put32(out, (uint32_t)central.size()); put32(out, cdAt); put16(out, 0);
    return out;
}
} // namespace vela_archive


