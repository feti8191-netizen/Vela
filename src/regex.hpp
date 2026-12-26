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
// \d is Unicode decimal digits (Nd), \s is Unicode whitespace
// (White_Space), \w is Unicode word characters; ASCII text still
// tests through a 128-entry fast-path table per character set.
// ---------------------------------------------------------------------------
namespace vela_re {
struct ReError { std::string msg; };
// Character set over Unicode code points, as inclusive ranges.
struct CharSet {
    std::vector<std::pair<int,int>> ranges;
    mutable bool sorted = false;
    // ASCII fast path: \d/\w/\s are Unicode sets now, but ASCII text
    // (the common case) still tests in O(1) once the table is built
    // on first use, instead of binary-searching the Unicode ranges.
    mutable bool asciiBuilt = false;
    mutable bool asciiTable[128] = {};
    void add(int lo, int hi) {
        ranges.push_back({lo, hi}); sorted = false; asciiBuilt = false;
    }
    void addOne(int cp) { add(cp, cp); }
    void unite(const CharSet& o) {
        ranges.insert(ranges.end(), o.ranges.begin(), o.ranges.end());
        sorted = false; asciiBuilt = false;
    }
    bool test(int cp) const {
        if (cp >= 0 && cp < 128) {
            if (!asciiBuilt) {
                for (int i = 0; i < 128; i++) asciiTable[i] = false;
                for (auto& r : ranges)
                    for (int i = std::max(r.first, 0);
                         i <= std::min(r.second, 127); i++)
                        asciiTable[i] = true;
                asciiBuilt = true;
            }
            return asciiTable[cp];
        }
        // \w carries ~800 Unicode ranges; sort+merge once, then
        // binary-search instead of scanning per character.
        if (!sorted) {
            auto& rs = const_cast<std::vector<std::pair<int,int>>&>(ranges);
            std::sort(rs.begin(), rs.end());
            std::vector<std::pair<int,int>> merged;
            for (auto& r : rs) {
                if (!merged.empty() && r.first <= merged.back().second + 1)
                    merged.back().second = std::max(merged.back().second, r.second);
                else merged.push_back(r);
            }
            rs = std::move(merged);
            sorted = true;
        }
        size_t lo = 0, hi = ranges.size();
        while (lo < hi) {
            size_t mid = (lo + hi) / 2;
            if (cp < ranges[mid].first) hi = mid;
            else if (cp > ranges[mid].second) lo = mid + 1;
            else return true;
        }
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
        case 'd': case 'D': {
            // Unicode decimal digits (category Nd): Arabic-Indic
            // ٠-٩, Devanagari, fullwidth, ... are digits, not just
            // [0-9]. Other numbers (², ½, Roman numerals: No/Nl)
            // are not \d, matching Unicode-aware regex engines.
            static const std::pair<int,int> digitRanges[] = {
        {48,57},{1632,1641},{1776,1785},{1984,1993},{2406,2415},{2534,2543},
        {2662,2671},{2790,2799},{2918,2927},{3046,3055},{3174,3183},{3302,3311},
        {3430,3439},{3558,3567},{3664,3673},{3792,3801},{3872,3881},{4160,4169},
        {4240,4249},{6112,6121},{6160,6169},{6470,6479},{6608,6617},{6784,6793},
        {6800,6809},{6992,7001},{7088,7097},{7232,7241},{7248,7257},{42528,42537},
        {43216,43225},{43264,43273},{43472,43481},{43504,43513},{43600,43609},{44016,44025},
        {65296,65305},{66720,66729},{68912,68921},{69734,69743},{69872,69881},{69942,69951},
        {70096,70105},{70384,70393},{70736,70745},{70864,70873},{71248,71257},{71360,71369},
        {71472,71481},{71904,71913},{72016,72025},{72784,72793},{73040,73049},{73120,73129},
        {73552,73561},{92768,92777},{92864,92873},{93008,93017},{120782,120831},{123200,123209},
        {123632,123641},{124144,124153},{125264,125273},{130032,130041},
            };
            for (auto& r : digitRanges) b.add(r.first, r.second);
            break;
        }
        case 'w': case 'W': {
            // Unicode word characters: letters, marks, numbers and
            // connector punctuation (categories L/M/N/Pc, plus ZWJ/
            // ZWNJ) — caf\u00e9 and \u4e2d\u6587 are word text, not just [A-Za-z0-9_].
            static const std::pair<int,int> wordRanges[] = {
        {48,57},{65,90},{95,95},{97,122},{170,170},{178,179},
        {181,181},{185,186},{188,190},{192,214},{216,246},{248,705},
        {710,721},{736,740},{748,748},{750,750},{768,884},{886,887},
        {890,893},{895,895},{902,902},{904,906},{908,908},{910,929},
        {931,1013},{1015,1153},{1155,1327},{1329,1366},{1369,1369},{1376,1416},
        {1425,1469},{1471,1471},{1473,1474},{1476,1477},{1479,1479},{1488,1514},
        {1519,1522},{1552,1562},{1568,1641},{1646,1747},{1749,1756},{1759,1768},
        {1770,1788},{1791,1791},{1808,1866},{1869,1969},{1984,2037},{2042,2042},
        {2045,2045},{2048,2093},{2112,2139},{2144,2154},{2160,2183},{2185,2190},
        {2200,2273},{2275,2403},{2406,2415},{2417,2435},{2437,2444},{2447,2448},
        {2451,2472},{2474,2480},{2482,2482},{2486,2489},{2492,2500},{2503,2504},
        {2507,2510},{2519,2519},{2524,2525},{2527,2531},{2534,2545},{2548,2553},
        {2556,2556},{2558,2558},{2561,2563},{2565,2570},{2575,2576},{2579,2600},
        {2602,2608},{2610,2611},{2613,2614},{2616,2617},{2620,2620},{2622,2626},
        {2631,2632},{2635,2637},{2641,2641},{2649,2652},{2654,2654},{2662,2677},
        {2689,2691},{2693,2701},{2703,2705},{2707,2728},{2730,2736},{2738,2739},
        {2741,2745},{2748,2757},{2759,2761},{2763,2765},{2768,2768},{2784,2787},
        {2790,2799},{2809,2815},{2817,2819},{2821,2828},{2831,2832},{2835,2856},
        {2858,2864},{2866,2867},{2869,2873},{2876,2884},{2887,2888},{2891,2893},
        {2901,2903},{2908,2909},{2911,2915},{2918,2927},{2929,2935},{2946,2947},
        {2949,2954},{2958,2960},{2962,2965},{2969,2970},{2972,2972},{2974,2975},
        {2979,2980},{2984,2986},{2990,3001},{3006,3010},{3014,3016},{3018,3021},
        {3024,3024},{3031,3031},{3046,3058},{3072,3084},{3086,3088},{3090,3112},
        {3114,3129},{3132,3140},{3142,3144},{3146,3149},{3157,3158},{3160,3162},
        {3165,3165},{3168,3171},{3174,3183},{3192,3198},{3200,3203},{3205,3212},
        {3214,3216},{3218,3240},{3242,3251},{3253,3257},{3260,3268},{3270,3272},
        {3274,3277},{3285,3286},{3293,3294},{3296,3299},{3302,3311},{3313,3315},
        {3328,3340},{3342,3344},{3346,3396},{3398,3400},{3402,3406},{3412,3427},
        {3430,3448},{3450,3455},{3457,3459},{3461,3478},{3482,3505},{3507,3515},
        {3517,3517},{3520,3526},{3530,3530},{3535,3540},{3542,3542},{3544,3551},
        {3558,3567},{3570,3571},{3585,3642},{3648,3662},{3664,3673},{3713,3714},
        {3716,3716},{3718,3722},{3724,3747},{3749,3749},{3751,3773},{3776,3780},
        {3782,3782},{3784,3790},{3792,3801},{3804,3807},{3840,3840},{3864,3865},
        {3872,3891},{3893,3893},{3895,3895},{3897,3897},{3902,3911},{3913,3948},
        {3953,3972},{3974,3991},{3993,4028},{4038,4038},{4096,4169},{4176,4253},
        {4256,4293},{4295,4295},{4301,4301},{4304,4346},{4348,4680},{4682,4685},
        {4688,4694},{4696,4696},{4698,4701},{4704,4744},{4746,4749},{4752,4784},
        {4786,4789},{4792,4798},{4800,4800},{4802,4805},{4808,4822},{4824,4880},
        {4882,4885},{4888,4954},{4957,4959},{4969,4988},{4992,5007},{5024,5109},
        {5112,5117},{5121,5740},{5743,5759},{5761,5786},{5792,5866},{5870,5880},
        {5888,5909},{5919,5940},{5952,5971},{5984,5996},{5998,6000},{6002,6003},
        {6016,6099},{6103,6103},{6108,6109},{6112,6121},{6128,6137},{6155,6157},
        {6159,6169},{6176,6264},{6272,6314},{6320,6389},{6400,6430},{6432,6443},
        {6448,6459},{6470,6509},{6512,6516},{6528,6571},{6576,6601},{6608,6618},
        {6656,6683},{6688,6750},{6752,6780},{6783,6793},{6800,6809},{6823,6823},
        {6832,6862},{6912,6988},{6992,7001},{7019,7027},{7040,7155},{7168,7223},
        {7232,7241},{7245,7293},{7296,7304},{7312,7354},{7357,7359},{7376,7378},
        {7380,7418},{7424,7957},{7960,7965},{7968,8005},{8008,8013},{8016,8023},
        {8025,8025},{8027,8027},{8029,8029},{8031,8061},{8064,8116},{8118,8124},
        {8126,8126},{8130,8132},{8134,8140},{8144,8147},{8150,8155},{8160,8172},
        {8178,8180},{8182,8188},{8204,8205},{8255,8256},{8276,8276},{8304,8305},
        {8308,8313},{8319,8329},{8336,8348},{8400,8432},{8450,8450},{8455,8455},
        {8458,8467},{8469,8469},{8473,8477},{8484,8484},{8486,8486},{8488,8488},
        {8490,8493},{8495,8505},{8508,8511},{8517,8521},{8526,8526},{8528,8585},
        {9312,9371},{9450,9471},{10102,10131},{11264,11492},{11499,11507},{11517,11517},
        {11520,11557},{11559,11559},{11565,11565},{11568,11623},{11631,11631},{11647,11670},
        {11680,11686},{11688,11694},{11696,11702},{11704,11710},{11712,11718},{11720,11726},
        {11728,11734},{11736,11742},{11744,11775},{11823,11823},{12293,12295},{12321,12335},
        {12337,12341},{12344,12348},{12353,12438},{12441,12442},{12445,12447},{12449,12538},
        {12540,12543},{12549,12591},{12593,12686},{12690,12693},{12704,12735},{12784,12799},
        {12832,12841},{12872,12879},{12881,12895},{12928,12937},{12977,12991},{13312,19903},
        {19968,42124},{42192,42237},{42240,42508},{42512,42539},{42560,42610},{42612,42621},
        {42623,42737},{42775,42783},{42786,42888},{42891,42954},{42960,42961},{42963,42963},
        {42965,42969},{42994,43047},{43052,43052},{43056,43061},{43072,43123},{43136,43205},
        {43216,43225},{43232,43255},{43259,43259},{43261,43309},{43312,43347},{43360,43388},
        {43392,43456},{43471,43481},{43488,43518},{43520,43574},{43584,43597},{43600,43609},
        {43616,43638},{43642,43714},{43739,43741},{43744,43759},{43762,43766},{43777,43782},
        {43785,43790},{43793,43798},{43808,43814},{43816,43822},{43824,43866},{43868,43881},
        {43888,44010},{44012,44013},{44016,44025},{44032,55203},{55216,55238},{55243,55291},
        {63744,64109},{64112,64217},{64256,64262},{64275,64279},{64285,64296},{64298,64310},
        {64312,64316},{64318,64318},{64320,64321},{64323,64324},{64326,64433},{64467,64829},
        {64848,64911},{64914,64967},{65008,65019},{65024,65039},{65056,65071},{65075,65076},
        {65101,65103},{65136,65140},{65142,65276},{65296,65305},{65313,65338},{65343,65343},
        {65345,65370},{65382,65470},{65474,65479},{65482,65487},{65490,65495},{65498,65500},
        {65536,65547},{65549,65574},{65576,65594},{65596,65597},{65599,65613},{65616,65629},
        {65664,65786},{65799,65843},{65856,65912},{65930,65931},{66045,66045},{66176,66204},
        {66208,66256},{66272,66299},{66304,66339},{66349,66378},{66384,66426},{66432,66461},
        {66464,66499},{66504,66511},{66513,66517},{66560,66717},{66720,66729},{66736,66771},
        {66776,66811},{66816,66855},{66864,66915},{66928,66938},{66940,66954},{66956,66962},
        {66964,66965},{66967,66977},{66979,66993},{66995,67001},{67003,67004},{67072,67382},
        {67392,67413},{67424,67431},{67456,67461},{67463,67504},{67506,67514},{67584,67589},
        {67592,67592},{67594,67637},{67639,67640},{67644,67644},{67647,67669},{67672,67702},
        {67705,67742},{67751,67759},{67808,67826},{67828,67829},{67835,67867},{67872,67897},
        {67968,68023},{68028,68047},{68050,68099},{68101,68102},{68108,68115},{68117,68119},
        {68121,68149},{68152,68154},{68159,68168},{68192,68222},{68224,68255},{68288,68295},
        {68297,68326},{68331,68335},{68352,68405},{68416,68437},{68440,68466},{68472,68497},
        {68521,68527},{68608,68680},{68736,68786},{68800,68850},{68858,68903},{68912,68921},
        {69216,69246},{69248,69289},{69291,69292},{69296,69297},{69373,69415},{69424,69460},
        {69488,69509},{69552,69579},{69600,69622},{69632,69702},{69714,69749},{69759,69818},
        {69826,69826},{69840,69864},{69872,69881},{69888,69940},{69942,69951},{69956,69959},
        {69968,70003},{70006,70006},{70016,70084},{70089,70092},{70094,70106},{70108,70108},
        {70113,70132},{70144,70161},{70163,70199},{70206,70209},{70272,70278},{70280,70280},
        {70282,70285},{70287,70301},{70303,70312},{70320,70378},{70384,70393},{70400,70403},
        {70405,70412},{70415,70416},{70419,70440},{70442,70448},{70450,70451},{70453,70457},
        {70459,70468},{70471,70472},{70475,70477},{70480,70480},{70487,70487},{70493,70499},
        {70502,70508},{70512,70516},{70656,70730},{70736,70745},{70750,70753},{70784,70853},
        {70855,70855},{70864,70873},{71040,71093},{71096,71104},{71128,71133},{71168,71232},
        {71236,71236},{71248,71257},{71296,71352},{71360,71369},{71424,71450},{71453,71467},
        {71472,71483},{71488,71494},{71680,71738},{71840,71922},{71935,71942},{71945,71945},
        {71948,71955},{71957,71958},{71960,71989},{71991,71992},{71995,72003},{72016,72025},
        {72096,72103},{72106,72151},{72154,72161},{72163,72164},{72192,72254},{72263,72263},
        {72272,72345},{72349,72349},{72368,72440},{72704,72712},{72714,72758},{72760,72768},
        {72784,72812},{72818,72847},{72850,72871},{72873,72886},{72960,72966},{72968,72969},
        {72971,73014},{73018,73018},{73020,73021},{73023,73031},{73040,73049},{73056,73061},
        {73063,73064},{73066,73102},{73104,73105},{73107,73112},{73120,73129},{73440,73462},
        {73472,73488},{73490,73530},{73534,73538},{73552,73561},{73648,73648},{73664,73684},
        {73728,74649},{74752,74862},{74880,75075},{77712,77808},{77824,78895},{78912,78933},
        {82944,83526},{92160,92728},{92736,92766},{92768,92777},{92784,92862},{92864,92873},
        {92880,92909},{92912,92916},{92928,92982},{92992,92995},{93008,93017},{93019,93025},
        {93027,93047},{93053,93071},{93760,93846},{93952,94026},{94031,94087},{94095,94111},
        {94176,94177},{94179,94180},{94192,94193},{94208,100343},{100352,101589},{101632,101640},
        {110576,110579},{110581,110587},{110589,110590},{110592,110882},{110898,110898},{110928,110930},
        {110933,110933},{110948,110951},{110960,111355},{113664,113770},{113776,113788},{113792,113800},
        {113808,113817},{113821,113822},{118528,118573},{118576,118598},{119141,119145},{119149,119154},
        {119163,119170},{119173,119179},{119210,119213},{119362,119364},{119488,119507},{119520,119539},
        {119648,119672},{119808,119892},{119894,119964},{119966,119967},{119970,119970},{119973,119974},
        {119977,119980},{119982,119993},{119995,119995},{119997,120003},{120005,120069},{120071,120074},
        {120077,120084},{120086,120092},{120094,120121},{120123,120126},{120128,120132},{120134,120134},
        {120138,120144},{120146,120485},{120488,120512},{120514,120538},{120540,120570},{120572,120596},
        {120598,120628},{120630,120654},{120656,120686},{120688,120712},{120714,120744},{120746,120770},
        {120772,120779},{120782,120831},{121344,121398},{121403,121452},{121461,121461},{121476,121476},
        {121499,121503},{121505,121519},{122624,122654},{122661,122666},{122880,122886},{122888,122904},
        {122907,122913},{122915,122916},{122918,122922},{122928,122989},{123023,123023},{123136,123180},
        {123184,123197},{123200,123209},{123214,123214},{123536,123566},{123584,123641},{124112,124153},
        {124896,124902},{124904,124907},{124909,124910},{124912,124926},{124928,125124},{125127,125142},
        {125184,125259},{125264,125273},{126065,126123},{126125,126127},{126129,126132},{126209,126253},
        {126255,126269},{126464,126467},{126469,126495},{126497,126498},{126500,126500},{126503,126503},
        {126505,126514},{126516,126519},{126521,126521},{126523,126523},{126530,126530},{126535,126535},
        {126537,126537},{126539,126539},{126541,126543},{126545,126546},{126548,126548},{126551,126551},
        {126553,126553},{126555,126555},{126557,126557},{126559,126559},{126561,126562},{126564,126564},
        {126567,126570},{126572,126578},{126580,126583},{126585,126588},{126590,126590},{126592,126601},
        {126603,126619},{126625,126627},{126629,126633},{126635,126651},{127232,127244},{130032,130041},
        {131072,173791},{173824,177977},{177984,178205},{178208,183969},{183984,191456},{194560,195101},
        {196608,201546},{201552,205743},{917760,917999},
            };
            for (auto& r : wordRanges) b.add(r.first, r.second);
            break;
        }
        case 's': case 'S': {
            // Unicode whitespace (the White_Space property, 25 code
            // points): ASCII space/tab/newline/... plus NBSP, em
            // space and friends, NEL, line/paragraph separators,
            // narrow NBSP, medium math space, ideographic space.
            // Zero-width space (U+200B) is not whitespace.
            static const int spaces[] = {
                0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x20, 0x85, 0xA0, 0x1680,
                0x2000, 0x2001, 0x2002, 0x2003, 0x2004, 0x2005, 0x2006,
                0x2007, 0x2008, 0x2009, 0x200A, 0x2028, 0x2029, 0x202F,
                0x205F, 0x3000,
            };
            for (int s : spaces) b.addOne(s);
            break;
        }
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

