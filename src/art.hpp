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

