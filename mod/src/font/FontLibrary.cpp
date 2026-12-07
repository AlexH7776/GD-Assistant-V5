#include "FontLibrary.hpp"

#include "ShapeFit.hpp"
#include "TextShapes.hpp"
#include "../Render.hpp"

#include <Geode/Geode.hpp>
#include <Geode/binding/LevelEditorLayer.hpp>
#include <Geode/utils/file.hpp>

#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include <stb_truetype.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <functional>
#include <mutex>
#include <thread>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>
#include <unordered_map>

using namespace geode::prelude;
namespace fs = std::filesystem;

namespace cgd::fonts {

namespace {

std::string toUtf8(fs::path const& p) {
    auto u = p.u8string();
    return std::string(u.begin(), u.end());
}

fs::path fromUtf8(std::string const& s) {
    return fs::path(std::u8string(s.begin(), s.end()));
}

std::string lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

void appendUtf8(std::string& s, uint32_t c) {
    if (c < 0x80) s += static_cast<char>(c);
    else if (c < 0x800) {
        s += static_cast<char>(0xC0 | (c >> 6));
        s += static_cast<char>(0x80 | (c & 0x3F));
    }
    else if (c < 0x10000) {
        s += static_cast<char>(0xE0 | (c >> 12));
        s += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        s += static_cast<char>(0x80 | (c & 0x3F));
    }
    else if (c < 0x110000) {
        s += static_cast<char>(0xF0 | (c >> 18));
        s += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
        s += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        s += static_cast<char>(0x80 | (c & 0x3F));
    }
}

std::vector<uint32_t> decodeUtf8(std::string const& s) {
    std::vector<uint32_t> out;
    size_t i = 0;
    while (i < s.size()) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        uint32_t cp = 0;
        int n = 0;
        if (c < 0x80) { cp = c; n = 0; }
        else if ((c >> 5) == 0x6) { cp = c & 0x1F; n = 1; }
        else if ((c >> 4) == 0xE) { cp = c & 0x0F; n = 2; }
        else if ((c >> 3) == 0x1E) { cp = c & 0x07; n = 3; }
        else { ++i; continue; }
        if (n > 0 && i + n >= s.size()) break; // cut off in the middle of a character
        bool ok = true;
        for (int k = 1; k <= n; ++k) {
            unsigned char d = static_cast<unsigned char>(s[i + k]);
            if ((d >> 6) != 0x2) {
                ok = false;
                break;
            }
            cp = (cp << 6) | (d & 0x3F);
        }
        i += ok ? n + 1 : 1;
        if (ok) out.push_back(cp);
    }
    return out;
}

uint16_t be16(unsigned char const* p) {
    return static_cast<uint16_t>((p[0] << 8) | p[1]);
}

uint32_t be32(unsigned char const* p) {
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) | (static_cast<uint32_t>(p[2]) << 8) | p[3];
}

bool readAt(std::ifstream& f, uint64_t off, void* buf, size_t n) {
    f.clear();
    f.seekg(static_cast<std::streamoff>(off));
    if (!f) return false;
    f.read(static_cast<char*>(buf), static_cast<std::streamsize>(n));
    return static_cast<size_t>(f.gcount()) == n;
}

std::string utf16be(unsigned char const* p, size_t n) {
    std::string out;
    for (size_t i = 0; i + 1 < n; i += 2) {
        uint32_t c = be16(p + i);
        if (c >= 0xD800 && c < 0xDC00 && i + 3 < n) {
            uint32_t d = be16(p + i + 2);
            if (d >= 0xDC00 && d < 0xE000) {
                c = 0x10000 + ((c - 0xD800) << 10) + (d - 0xDC00);
                i += 2;
            }
        }
        if (c >= 0x20) appendUtf8(out, c);
    }
    return out;
}

std::string trim(std::string s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    size_t k = 0;
    while (k < s.size() && std::isspace(static_cast<unsigned char>(s[k]))) ++k;
    return s.substr(k);
}

// The full name of the font whose table directory starts at `off`, read from
// its 'name' table. `usable`: it has a character map and outlines.
std::string readFontName(std::ifstream& f, uint64_t off, bool& usable) {
    usable = false;
    unsigned char hdr[12];
    if (!readAt(f, off, hdr, 12)) return "";
    uint16_t numTables = be16(hdr + 4);
    if (numTables == 0 || numTables > 200) return "";
    std::vector<unsigned char> dir(static_cast<size_t>(numTables) * 16);
    if (!readAt(f, off + 12, dir.data(), dir.size())) return "";
    uint32_t nameOff = 0, nameLen = 0;
    bool cmap = false, outlines = false;
    for (int i = 0; i < numTables; ++i) {
        unsigned char const* e = dir.data() + i * 16;
        std::string tag(reinterpret_cast<char const*>(e), 4);
        if (tag == "name") {
            nameOff = be32(e + 8);
            nameLen = be32(e + 12);
        }
        else if (tag == "cmap") cmap = true;
        else if (tag == "glyf" || tag == "CFF " || tag == "CFF2") outlines = true;
    }
    usable = cmap && outlines;
    if (!nameOff || nameLen < 6 || nameLen > (4u << 20)) return "";
    std::vector<unsigned char> nt(nameLen);
    if (!readAt(f, nameOff, nt.data(), nt.size())) return "";
    uint16_t count = be16(&nt[2]), strOff = be16(&nt[4]);
    std::string full, family, sub;
    int fullScore = -1, familyScore = -1, subScore = -1;
    for (int k = 0; k < count; ++k) {
        size_t r = 6 + static_cast<size_t>(k) * 12;
        if (r + 12 > nt.size()) break;
        uint16_t plat = be16(&nt[r]), enc = be16(&nt[r + 2]), lang = be16(&nt[r + 4]), id = be16(&nt[r + 6]);
        uint16_t len = be16(&nt[r + 8]), o = be16(&nt[r + 10]);
        if (id != 1 && id != 2 && id != 4) continue;
        size_t s = static_cast<size_t>(strOff) + o;
        if (s + len > nt.size()) continue;
        std::string str;
        int score;
        if (plat == 3 && (enc == 0 || enc == 1 || enc == 10)) {
            str = utf16be(&nt[s], len);
            score = lang == 0x409 ? 4 : 3;
        }
        else if (plat == 0) {
            str = utf16be(&nt[s], len);
            score = 2;
        }
        else if (plat == 1 && enc == 0) {
            for (size_t i = 0; i < len; ++i) {
                unsigned char ch = nt[s + i];
                if (ch >= 0x20 && ch < 0x7F) str += static_cast<char>(ch);
            }
            score = lang == 0 ? 1 : 0;
        }
        else {
            continue;
        }
        str = trim(str);
        if (str.empty()) continue;
        if (id == 4 && score > fullScore) { full = str; fullScore = score; }
        if (id == 1 && score > familyScore) { family = str; familyScore = score; }
        if (id == 2 && score > subScore) { sub = str; subScore = score; }
    }
    if (!full.empty()) return full;
    if (family.empty()) return "";
    return sub.empty() || lower(sub) == "regular" ? family : family + " " + sub;
}

void scanFolder(fs::path const& dir, bool custom, std::vector<FontEntry>& out) {
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return;
    for (auto it = fs::directory_iterator(dir, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
        std::error_code ec2;
        if (!it->is_regular_file(ec2)) continue;
        auto ext = lower(toUtf8(it->path().extension()));
        if (ext != ".ttf" && ext != ".otf" && ext != ".ttc" && ext != ".otc") continue;
        std::ifstream f(it->path(), std::ios::binary);
        if (!f) continue;
        unsigned char hdr[12];
        if (!readAt(f, 0, hdr, 12)) continue;
        auto size = it->file_size(ec2);
        std::vector<uint64_t> offsets;
        if (std::memcmp(hdr, "ttcf", 4) == 0) {
            uint32_t n = std::min<uint32_t>(be32(hdr + 8), 64);
            std::vector<unsigned char> o(static_cast<size_t>(n) * 4);
            if (n && readAt(f, 12, o.data(), o.size())) {
                for (uint32_t k = 0; k < n; ++k) offsets.push_back(be32(&o[k * 4]));
            }
        }
        else {
            offsets.push_back(0);
        }
        for (size_t k = 0; k < offsets.size(); ++k) {
            bool usable = false;
            auto name = readFontName(f, offsets[k], usable);
            if (!usable) continue;
            if (name.empty()) {
                name = toUtf8(it->path().stem());
                if (offsets.size() > 1) name += " " + std::to_string(k + 1);
            }
            FontEntry e;
            e.name = name;
            e.path = it->path();
            e.index = static_cast<int>(k);
            e.custom = custom;
            e.size = ec2 ? 0 : size;
            out.push_back(std::move(e));
        }
    }
}

std::vector<fs::path> systemFolders() {
    std::vector<fs::path> dirs;
#ifdef _WIN32
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    if (auto w = _wgetenv(L"WINDIR")) dirs.push_back(fs::path(w) / L"Fonts");
    else dirs.push_back(fs::path(L"C:\\Windows\\Fonts"));
    if (auto l = _wgetenv(L"LOCALAPPDATA")) dirs.push_back(fs::path(l) / L"Microsoft" / L"Windows" / L"Fonts");
#pragma clang diagnostic pop
#endif
    return dirs;
}

std::vector<unsigned char> readFile(fs::path const& p) {
    std::vector<unsigned char> data;
    std::ifstream f(p, std::ios::binary);
    if (!f) return data;
    data.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return data;
}

// A font loaded for drawing (kept for a while: loading big fonts is slow).
struct Loaded {
    std::string key;
    std::vector<unsigned char> data;
    stbtt_fontinfo info{};
    double capHeight = 0;   // font units
    int ascent = 0, descent = 0, lineGap = 0;
};

std::vector<std::unique_ptr<Loaded>> s_loaded; // most recently used last

std::string keyOf(FontEntry const& e) {
    return toUtf8(e.path) + "|" + std::to_string(e.index);
}

Loaded* load(FontEntry const& e) {
    auto key = keyOf(e);
    for (size_t i = 0; i < s_loaded.size(); ++i) {
        if (s_loaded[i]->key == key) {
            auto keep = std::move(s_loaded[i]);
            s_loaded.erase(s_loaded.begin() + static_cast<std::ptrdiff_t>(i));
            s_loaded.push_back(std::move(keep));
            return s_loaded.back().get();
        }
    }
    auto f = std::make_unique<Loaded>();
    f->key = key;
    f->data = readFile(e.path);
    if (f->data.size() < 12) return nullptr;
    int off = stbtt_GetFontOffsetForIndex(f->data.data(), e.index);
    if (off < 0 || !stbtt_InitFont(&f->info, f->data.data(), off)) return nullptr;
    stbtt_GetFontVMetrics(&f->info, &f->ascent, &f->descent, &f->lineGap);
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    if (stbtt_FindGlyphIndex(&f->info, 'H') && stbtt_GetCodepointBox(&f->info, 'H', &x0, &y0, &x1, &y1) && y1 > 0) {
        f->capHeight = y1;
    }
    else {
        f->capHeight = std::max(1.0, f->ascent * 0.7);
    }
    if (s_loaded.size() >= 6) s_loaded.erase(s_loaded.begin());
    s_loaded.push_back(std::move(f));
    return s_loaded.back().get();
}

std::vector<text::Contour> glyphContours(stbtt_fontinfo const* info, int glyph, double tol) {
    std::vector<text::Contour> out;
    stbtt_vertex* v = nullptr;
    int n = stbtt_GetGlyphShape(info, glyph, &v);
    text::Pt cur{};
    for (int k = 0; k < n; ++k) {
        auto const& p = v[k];
        text::Pt end{static_cast<double>(p.x), static_cast<double>(p.y)};
        if (p.type == STBTT_vmove || out.empty()) {
            out.emplace_back();
            out.back().push_back(end);
        }
        else if (p.type == STBTT_vline) {
            out.back().push_back(end);
        }
        else if (p.type == STBTT_vcurve) {
            text::appendQuad(out.back(), cur, {static_cast<double>(p.cx), static_cast<double>(p.cy)}, end, tol);
        }
        else if (p.type == STBTT_vcubic) {
            text::appendCubic(out.back(), cur, {static_cast<double>(p.cx), static_cast<double>(p.cy)},
                              {static_cast<double>(p.cx1), static_cast<double>(p.cy1)}, end, tol);
        }
        else {
            out.back().push_back(end);
        }
        cur = end;
    }
    if (v) stbtt_FreeShape(info, v);
    std::erase_if(out, [](text::Contour const& c) { return c.size() < 3; });
    return out;
}

std::unordered_map<std::string, std::vector<text::Piece>> s_glyphPieces;

std::vector<text::Piece> const& glyphPieces(Loaded* f, int glyph, int cellsPerCap, bool smooth) {
    auto key = f->key + "|" + std::to_string(glyph) + "|" + std::to_string(cellsPerCap) + (smooth ? "s" : "p");
    auto it = s_glyphPieces.find(key);
    if (it != s_glyphPieces.end()) return it->second;
    if (s_glyphPieces.size() > 20000) s_glyphPieces.clear();
    double cell = f->capHeight / cellsPerCap;
    text::Options o;
    o.cell = cell;
    o.smooth = smooth;
    o.samples = 4;
    auto pieces = text::decompose(glyphContours(&f->info, glyph, cell * 0.1), o);
    return s_glyphPieces.emplace(key, std::move(pieces)).first->second;
}

double round3(double v) {
    return std::round(v * 1000.0) / 1000.0;
}

// ---- fit mode: objects fitted by search (ShapeFit) ----
std::map<int, std::shared_ptr<fit::ShapeMask>> s_masks;

std::shared_ptr<fit::ShapeMask> maskFor(int id) {
    auto it = s_masks.find(id);
    if (it != s_masks.end()) return it->second;
    auto m = std::make_shared<fit::ShapeMask>();
    std::shared_ptr<fit::ShapeMask> res;
    if (render::objectMask(LevelEditorLayer::get(), id, 96, *m)) res = m;
    s_masks[id] = res;
    return res;
}

// Finished fits by key (font|glyph|accuracy|budget|shapes). The background
// worker writes it, so it's guarded.
struct FitResult {
    std::vector<fit::Placed> placed;
    double coverage = 0; // share of the letter covered (fine grid)
    double spill = 0;    // covered outside / letter
};

std::mutex s_fitMutex;
std::unordered_map<std::string, FitResult> s_glyphFits;

bool cachedFit(std::string const& key, FitResult* out) {
    std::lock_guard lock(s_fitMutex);
    auto it = s_glyphFits.find(key);
    if (it == s_glyphFits.end()) return false;
    if (out) *out = it->second;
    return true;
}

void storeFit(std::string const& key, FitResult result) {
    std::lock_guard lock(s_fitMutex);
    if (s_glyphFits.size() > 5000) s_glyphFits.clear();
    s_glyphFits[key] = std::move(result);
}

// A glyph's outline in letter units (capital height = 1).
std::vector<text::Contour> letterContours(Loaded* f, int glyph) {
    auto contours = glyphContours(&f->info, glyph, f->capHeight * 0.003);
    for (auto& c : contours) {
        for (auto& p : c) {
            p.x /= f->capHeight;
            p.y /= f->capHeight;
        }
    }
    return contours;
}

double inkArea(std::vector<text::Contour> const& contours) {
    double sum = 0;
    for (auto const& c : contours) {
        for (size_t k = 0; k < c.size(); ++k) {
            auto const& a = c[k];
            auto const& b = c[(k + 1) % c.size()];
            sum += a.x * b.y - b.x * a.y;
        }
    }
    return std::fabs(sum) / 2;
}

// What a fit aims for. Two separate modes: an accuracy goal (no object cap),
// or an object budget (no accuracy goal: it uses the budget as well as it can).
struct FitGoal {
    double coverage = 0.97; // stop when this share of the letter is covered
    double demand = 0.5;    // 0-1: grid fineness, search effort, strictness about spill
    double minGain = 0.006; // stop when the best new shape adds less than this share
};

FitGoal accuracyGoal(double accuracy) {
    FitGoal g;
    g.coverage = std::clamp(accuracy, 0.5, 0.999);
    g.demand = std::clamp((accuracy - 0.9) / 0.099, 0.0, 1.0); // 0 at 90%, 1 at 99.9%
    g.minGain = 0.012 - 0.011 * g.demand;
    return g;
}

// The search itself (pure: safe on the worker thread). `budget` = most objects for this letter.
FitResult computeFit(std::vector<text::Contour> const& contours, std::vector<fit::ShapeMask> const& lib,
                     FitGoal const& goal, int budget, uint32_t seed) {
    FitResult result;
    auto& placed = result.placed;
    double minX = 1e18, minY = 1e18, maxX = -1e18, maxY = -1e18;
    for (auto const& c : contours) {
        for (auto const& p : c) {
            minX = std::min(minX, p.x);
            maxX = std::max(maxX, p.x);
            minY = std::min(minY, p.y);
            maxY = std::max(maxY, p.y);
        }
    }
    if (!contours.empty() && minX < maxX && minY < maxY && budget > 0) {
        double const demand = goal.demand;
        int const base = static_cast<int>(24 + 70 * demand);
        auto makeTarget = [&](double cell) {
            // the margin around the letter is the same size on every grid (0.15 of the
            // capital height): shapes along the outer edge must fit on the fine grid too
            int const pad = std::max(3, static_cast<int>(std::ceil(0.15 / cell)));
            fit::Target t;
            t.cell = cell;
            t.ox = minX - pad * cell;
            t.oy = minY - pad * cell;
            t.W = static_cast<int>(std::ceil((maxX - minX) / cell)) + 2 * pad;
            t.H = static_cast<int>(std::ceil((maxY - minY) / cell)) + 2 * pad;
            if (static_cast<long>(t.W) * t.H <= 700000) t.inside = text::rasterize(contours, t.ox, t.oy, t.cell, t.W, t.H);
            else t.W = t.H = 0;
            return t;
        };
        // 1. a finer grid when the font has thin strokes: at least ~3 cells across them
        int cellsPerCap = base;
        {
            auto probe = makeTarget(1.0 / 120);
            double thin = probe.W > 0 ? fit::thinStroke(probe) : 0; // letter units
            if (thin > 0) cellsPerCap = std::clamp(static_cast<int>(std::ceil(3.0 / thin)), base, std::min(150, base * 2));
        }
        auto tg = makeTarget(1.0 / cellsPerCap);
        if (tg.W > 0) {
            fit::Settings s;
            s.coverage = goal.coverage;
            // accuracy means both covering the letter AND not sticking out: at 90% a
            // shape may spill like hand-made text, at 99.9% it has to stay inside
            s.spillWeight = 4 + 20 * demand;
            s.maxSpill = 0.10 - 0.095 * demand;
            s.maxOutside = 3.0 - 2.5 * demand;
            // more shapes in the library -> more candidates, so each kind still gets tried
            double libScale = std::sqrt(std::max(1.0, lib.size() / 6.0));
            s.candidates = static_cast<int>((12 + 30 * demand) * libScale);
            s.iterations = static_cast<int>(150 + 300 * demand);
            s.maxShapes = budget;
            s.minGain = goal.minGain;
            s.seed = seed;
            // final edge polish on a grid twice as fine
            auto fine = makeTarget(0.5 / cellsPerCap);
            fit::Stats st;
            placed = fit::fitShapes(tg, lib, s, &st, fine.W > 0 ? &fine : nullptr);
            result.coverage = st.coverage;
            result.spill = st.spill;
        }
    }
    return result;
}

// How far a fit is from the letter: uncovered share + spill (spill shows more).
double fitError(FitResult const& r) {
    return (1.0 - r.coverage) + 2.0 * r.spill;
}

// Budget mode: the most accurate fit that uses (up to) `budget` objects.
// First the strictest shapes (99.9%), filling until the budget runs out or the
// letter is fully covered. If the budget ran out, strict shapes may be too small
// for it: find the highest accuracy whose own fit needs fewer objects than the
// budget, fill that one up to the budget too, and keep whichever is closer.
FitResult computeBudgetFit(std::vector<text::Contour> const& contours, std::vector<fit::ShapeMask> const& lib,
                           int budget, uint32_t seed) {
    auto filled = [&](double accuracy) {
        auto g = accuracyGoal(accuracy);
        g.coverage = 1.0; // keep adding objects: only the budget (or a finished letter) stops it
        g.minGain = 0.0005;
        return computeFit(contours, lib, g, budget, seed);
    };
    auto top = filled(0.999);
    if (static_cast<int>(top.placed.size()) < budget) return top; // the letter is done before the budget
    double lo = 0.9, hi = 0.999;
    auto loose = computeFit(contours, lib, accuracyGoal(lo), budget, seed);
    if (static_cast<int>(loose.placed.size()) >= budget) {
        return fitError(loose) < fitError(top) ? loose : top; // even 90% needs the whole budget
    }
    for (int step = 0; step < 4; ++step) {
        double mid = (lo + hi) / 2;
        auto r = computeFit(contours, lib, accuracyGoal(mid), budget, seed);
        if (static_cast<int>(r.placed.size()) < budget) lo = mid;
        else hi = mid;
    }
    auto best = filled(lo);
    return fitError(best) < fitError(top) ? best : top;
}

// ---- background fitting: one worker thread works through letters to fit ----
struct FitTask {
    std::string key;
    std::vector<text::Contour> contours;
    std::shared_ptr<std::vector<fit::ShapeMask> const> lib;
    FitGoal goal;
    int budget = 0;
    bool budgetSearch = false; // budget mode: computeBudgetFit instead of one accuracy goal
    uint32_t seed = 1;
};

std::mutex s_queueMutex;
std::condition_variable s_queueCv;
std::deque<FitTask> s_queue;
std::set<std::string> s_inFlight; // queued or being worked on
bool s_workerStarted = false;
std::vector<std::function<void()>> s_idleCallbacks; // main thread only

size_t pendingFits() {
    std::lock_guard lock(s_queueMutex);
    return s_inFlight.size();
}

void runIdleCallbacks() {
    if (pendingFits() != 0 || s_idleCallbacks.empty()) return;
    auto callbacks = std::move(s_idleCallbacks);
    s_idleCallbacks.clear();
    for (auto& cb : callbacks) cb();
}

void startWorker() {
    if (s_workerStarted) return;
    s_workerStarted = true;
    std::thread([] {
        for (;;) {
            FitTask task;
            {
                std::unique_lock lock(s_queueMutex);
                s_queueCv.wait(lock, [] { return !s_queue.empty(); });
                task = std::move(s_queue.front());
                s_queue.pop_front();
            }
            FitResult placed;
            try {
                placed = task.budgetSearch ? computeBudgetFit(task.contours, *task.lib, task.budget, task.seed)
                                           : computeFit(task.contours, *task.lib, task.goal, task.budget, task.seed);
            }
            catch (...) {
                placed = FitResult{};
            }
            storeFit(task.key, std::move(placed));
            {
                std::lock_guard lock(s_queueMutex);
                s_inFlight.erase(task.key);
            }
            geode::queueInMainThread([] { runIdleCallbacks(); });
        }
    }).detach();
}

void queueFit(FitTask task) {
    startWorker();
    {
        std::lock_guard lock(s_queueMutex);
        if (!s_inFlight.insert(task.key).second) return; // already on its way
        s_queue.push_back(std::move(task));
    }
    s_queueCv.notify_one();
}

std::string strField(matjson::Value const& req, char const* key, std::string def) {
    return req.contains(key) && req[key].isString() ? req[key].asString().unwrap() : def;
}

double numField(matjson::Value const& req, char const* key, double def) {
    return req.contains(key) && req[key].isNumber() ? req[key].asDouble().unwrapOr(def) : def;
}

} // namespace

std::vector<FontEntry> const& list(bool rescan) {
    static std::vector<FontEntry> s_fonts;
    static bool s_scanned = false;
    if (s_scanned && !rescan) return s_fonts;
    s_scanned = true;
    std::vector<FontEntry> all;
    scanFolder(customFolder(), true, all);
    for (auto const& d : systemFolders()) scanFolder(d, false, all);
    // one entry per name (the user's own fonts win)
    std::set<std::string> seen;
    std::vector<FontEntry> unique;
    for (auto& e : all) {
        if (seen.insert(lower(e.name)).second) unique.push_back(std::move(e));
    }
    std::sort(unique.begin(), unique.end(), [](FontEntry const& a, FontEntry const& b) { return lower(a.name) < lower(b.name); });
    s_fonts = std::move(unique);
    s_glyphPieces.clear();
    s_loaded.clear();
    log::info("Found {} fonts", s_fonts.size());
    return s_fonts;
}

fs::path customFolder() {
    auto dir = Mod::get()->getSaveDir() / "fonts";
    (void)utils::file::createDirectoryAll(dir);
    auto path = fromUtf8(dir.string());
    std::error_code ec;
    auto readme = path / "README.txt";
    if (!fs::exists(readme, ec)) {
        std::ofstream f(readme);
        f << "Put your own fonts here (.ttf, .otf or .ttc files), then press Refresh in the Text tool's font list.\n";
    }
    return path;
}

void openCustomFolder() {
    (void)customFolder();
    utils::file::openFolder(Mod::get()->getSaveDir() / "fonts");
}

FontEntry const* find(std::string const& name) {
    auto const& all = list();
    auto want = lower(trim(name));
    if (want.empty()) return nullptr;
    FontEntry const* prefix = nullptr;
    FontEntry const* contains = nullptr;
    for (auto const& e : all) {
        auto n = lower(e.name);
        if (n == want) return &e;
        if (n.starts_with(want) && (!prefix || e.name.size() < prefix->name.size())) prefix = &e;
        if (n.find(want) != std::string::npos && (!contains || e.name.size() < contains->name.size())) contains = &e;
    }
    return prefix ? prefix : contains;
}

matjson::Value fontList() {
    std::vector<matjson::Value> out;
    for (auto const& e : list()) {
        out.push_back(matjson::makeObject({{"name", e.name}, {"custom", e.custom}}));
    }
    return matjson::Value(std::move(out));
}

matjson::Value textShapes(matjson::Value const& req) {
    if (!req.isObject()) throw std::runtime_error("gd.text_shapes needs a table of options");
    auto fontName = strField(req, "font", "Arial");
    auto const* entry = find(fontName);
    if (!entry) {
        throw std::runtime_error("no font named '" + fontName + "' (" + std::to_string(list().size()) +
                                 " fonts installed; gd.fonts() lists them)");
    }
    Loaded* f = load(*entry);
    if (!f) throw std::runtime_error("couldn't read the font '" + entry->name + "'");

    double const size = std::clamp(numField(req, "size", 60), 1.0, 20000.0);
    int quality = std::clamp(static_cast<int>(std::lround(numField(req, "quality", 5))), 1, 20);
    // accuracy (share of each letter to cover) and an object budget for the whole text;
    // older callers give quality 1-20 instead
    bool const hasAccuracy = req.contains("accuracy") && req["accuracy"].isNumber();
    double const accuracy = hasAccuracy ? std::clamp(numField(req, "accuracy", 0.97), 0.5, 0.999)
        : quality <= 10 ? 0.85 + 0.014 * quality : std::min(0.997, 0.99 + 0.0007 * (quality - 10));
    if (hasAccuracy && !req.contains("quality")) {
        quality = 1 + static_cast<int>(std::lround(9 * std::clamp((accuracy - 0.9) / 0.099, 0.0, 1.0)));
    }
    int const maxObjects = std::max(0, static_cast<int>(numField(req, "max_objects", 0)));
    bool const background = req.contains("background") && req["background"].isBool() && req["background"].asBool().unwrapOr(false);
    static constexpr int CELLS[] = {5, 7, 9, 12, 15, 19, 24, 30, 38, 48};
    int const cellsPerCap = CELLS[std::min(quality, 10) - 1]; // pixel mode tops out at 10
    bool smooth = true;
    if (req.contains("smooth") && req["smooth"].isBool()) smooth = req["smooth"].asBool().unwrapOr(true);
    double const spacing = numField(req, "spacing", 0);
    double const lineSpacing = std::clamp(numField(req, "line_spacing", 1), 0.2, 10.0);
    auto const align = lower(strField(req, "align", "center"));
    auto const text = strField(req, "text", "");

    // fit mode: objects from a library fitted by search (see ShapeFit)
    bool const fitMode = lower(strField(req, "method", "grid")) == "fit";
    std::vector<fit::ShapeMask> lib;
    std::string libKey;
    if (fitMode) {
        std::vector<int> ids;
        if (req.contains("shapes") && req["shapes"].isArray()) {
            for (auto const& v : req["shapes"]) {
                if (v.isNumber()) ids.push_back(static_cast<int>(v.asDouble().unwrapOr(0)));
            }
        }
        if (ids.empty()) ids = {211, 693, 3637, 3904, 3896, 3903, 3636, 3876, 3877, 3901, 3936, 3940};
        for (int id : ids) {
            if (auto m = maskFor(id)) {
                lib.push_back(*m);
                libKey += std::to_string(id) + ",";
            }
        }
        if (lib.empty()) throw std::runtime_error("couldn't read the shapes' outlines (is the editor open?)");
    }
    std::vector<std::vector<fit::Placed>> lineFits;

    double const s = size / f->capHeight; // font units -> GD units
    double lineH = (f->ascent - f->descent + f->lineGap) * s * lineSpacing;
    if (!(lineH > 0)) lineH = size * 1.4 * lineSpacing;

    std::vector<std::string> lines;
    {
        std::string cur;
        for (char ch : text) {
            if (ch == '\n') {
                lines.push_back(cur);
                cur.clear();
            }
            else if (ch != '\r') {
                cur += ch;
            }
        }
        lines.push_back(cur);
    }

    std::set<uint32_t> missing;
    std::vector<std::vector<text::Piece>> linePieces(lines.size());
    lineFits.resize(lines.size());
    struct Occurrence {
        size_t line;
        double gx, base;
        int glyph;
    };
    std::vector<Occurrence> occurrences;
    std::vector<double> widths(lines.size(), 0);
    size_t total = 0;
    int const spaceGlyph = stbtt_FindGlyphIndex(&f->info, ' ');
    for (size_t li = 0; li < lines.size(); ++li) {
        double const base = -static_cast<double>(li) * lineH;
        double penFU = 0, extra = 0;
        int prev = 0;
        bool first = true;
        for (uint32_t cp : decodeUtf8(lines[li])) {
            int g = stbtt_FindGlyphIndex(&f->info, static_cast<int>(cp == '\t' ? ' ' : cp));
            if (g == 0) {
                if (cp == ' ' || cp == '\t') g = spaceGlyph;
                if (g == 0) {
                    if (cp == ' ' || cp == '\t') {
                        penFU += f->capHeight * 0.3; // a font without a space
                    }
                    else {
                        missing.insert(cp);
                    }
                    continue;
                }
            }
            if (!first) {
                penFU += stbtt_GetGlyphKernAdvance(&f->info, prev, g);
                extra += spacing;
            }
            double const gx = penFU * s + extra;
            if (fitMode) {
                occurrences.push_back({li, gx, base, g}); // fitted below, all letters at once
            }
            else {
                for (auto p : glyphPieces(f, g, cellsPerCap, smooth)) {
                    p.x0 = gx + p.x0 * s;
                    p.x1 = gx + p.x1 * s;
                    p.y0 = base + p.y0 * s;
                    p.y1 = base + p.y1 * s;
                    linePieces[li].push_back(p);
                }
            }
            total = 0;
            for (auto const& lp : linePieces) total += lp.size();
            for (auto const& lf : lineFits) total += lf.size();
            if (total > 30000) throw std::runtime_error("that text needs more than 30000 objects; use less text or a lower quality");
            int adv = 0, lsb = 0;
            stbtt_GetGlyphHMetrics(&f->info, g, &adv, &lsb);
            penFU += adv;
            prev = g;
            first = false;
        }
        widths[li] = penFU * s + extra;
    }

    double fitCoverage = -1, fitSpill = -1; // fit mode: how well the objects match the letters
    if (fitMode && !occurrences.empty()) {
        // each distinct letter gets a share of the object budget by how much ink it has
        std::map<int, std::vector<text::Contour>> contoursOf;
        std::map<int, double> areaOf;
        std::map<int, int> countOf;
        for (auto const& o : occurrences) {
            if (!contoursOf.count(o.glyph)) {
                contoursOf[o.glyph] = letterContours(f, o.glyph);
                areaOf[o.glyph] = inkArea(contoursOf[o.glyph]);
            }
            ++countOf[o.glyph];
        }
        double totalArea = 0;
        for (auto const& [g, a] : areaOf) totalArea += a * countOf[g];
        // EITHER an object budget (max_objects > 0, accuracy ignored) OR an accuracy goal (no cap)
        bool const budgetMode = maxObjects > 0;
        FitGoal const goal = accuracyGoal(accuracy); // accuracy mode only (budget mode searches its own)
        auto budgetFor = [&](int g) {
            if (!budgetMode || totalArea <= 0) return 300;
            return std::max(1, static_cast<int>(std::floor(maxObjects * areaOf[g] / totalArea)));
        };
        std::shared_ptr<std::vector<fit::ShapeMask> const> libPtr = std::make_shared<std::vector<fit::ShapeMask>>(lib);
        std::string const accKey = budgetMode ? std::string("budget4") : std::to_string(std::lround(accuracy * 1000)) + "g";
        std::map<int, FitResult> fits;
        size_t ready = 0;
        // fits (or queues) one letter with a given budget; true when its result is in `fits`
        auto fitLetter = [&](int g, int budget) {
            auto key = f->key + "|" + std::to_string(g) + "|" + accKey + "|" + std::to_string(budget) + "|" + libKey;
            FitResult got;
            if (cachedFit(key, &got)) {
                fits[g] = std::move(got);
                return true;
            }
            uint32_t const seed = 1234567u + static_cast<uint32_t>(g) * 2654435761u;
            if (background) {
                FitTask task;
                task.key = key;
                task.contours = contoursOf[g];
                task.lib = libPtr;
                task.goal = goal;
                task.budget = budget;
                task.budgetSearch = budgetMode;
                task.seed = seed;
                queueFit(std::move(task));
                return false;
            }
            auto placed = budgetMode ? computeBudgetFit(contoursOf[g], lib, budget, seed)
                                     : computeFit(contoursOf[g], lib, goal, budget, seed);
            storeFit(key, placed);
            fits[g] = std::move(placed);
            return true;
        };
        for (auto const& [g, contours] : contoursOf) {
            if (fitLetter(g, budgetFor(g))) ++ready;
        }
        if (budgetMode && ready == contoursOf.size()) {
            // budget left over by letters that are already as accurate as they get
            // goes to the letters that used all of theirs (one more round)
            int used = 0;
            double cappedArea = 0;
            for (auto const& [g, r] : fits) {
                used += static_cast<int>(r.placed.size()) * countOf[g];
                if (static_cast<int>(r.placed.size()) >= budgetFor(g)) cappedArea += areaOf[g] * countOf[g];
            }
            int const leftover = maxObjects - used;
            if (leftover > 0 && cappedArea > 0) {
                for (auto const& [g, contours] : contoursOf) {
                    int const share = budgetFor(g);
                    if (static_cast<int>(fits[g].placed.size()) < share) continue;
                    int extra = static_cast<int>(std::floor(leftover * areaOf[g] / cappedArea));
                    if (extra > 0 && !fitLetter(g, share + extra)) --ready;
                }
            }
        }
        if (ready < contoursOf.size()) {
            // background: not done yet (the caller runs again when it is)
            auto out = matjson::Value::object();
            out["pending"] = true;
            out["done"] = static_cast<int>(ready);
            out["total"] = static_cast<int>(contoursOf.size());
            out["font"] = entry->name;
            out["pieces"] = matjson::Value::array();
            return out;
        }
        size_t count = 0;
        double covSum = 0, spillSum = 0, areaSum = 0;
        for (auto const& o : occurrences) {
            auto const& r = fits[o.glyph];
            covSum += r.coverage * areaOf[o.glyph];
            spillSum += r.spill * areaOf[o.glyph];
            areaSum += areaOf[o.glyph];
            for (auto p : r.placed) {
                p.x = o.gx + p.x * size;
                p.y = o.base + p.y * size;
                p.sx *= size;
                p.sy *= size;
                lineFits[o.line].push_back(p);
                ++count;
            }
        }
        if (count > 30000) throw std::runtime_error("that text needs more than 30000 objects; use less text or a lower accuracy");
        if (areaSum > 0) {
            fitCoverage = covSum / areaSum;
            fitSpill = spillSum / areaSum;
        }
    }

    double maxW = 0;
    for (double w : widths) maxW = std::max(maxW, w);
    std::vector<matjson::Value> pieces;
    double bx0 = 0, by0 = 0, bx1 = 0, by1 = 0;
    bool any = false;
    for (size_t li = 0; li < lines.size(); ++li) {
        double shift = 0;
        if (align == "center") shift = (maxW - widths[li]) / 2;
        else if (align == "right") shift = maxW - widths[li];
        for (auto const& p : linePieces[li]) {
            double x0 = p.x0 + shift, x1 = p.x1 + shift;
            if (!any) {
                bx0 = x0; bx1 = x1; by0 = p.y0; by1 = p.y1;
                any = true;
            }
            bx0 = std::min(bx0, x0);
            bx1 = std::max(bx1, x1);
            by0 = std::min(by0, p.y0);
            by1 = std::max(by1, p.y1);
            pieces.push_back(matjson::makeObject({
                {"t", std::string(p.tri ? "t" : "r")},
                {"x0", round3(x0)}, {"y0", round3(p.y0)}, {"x1", round3(x1)}, {"y1", round3(p.y1)},
                {"c", p.corner},
            }));
        }
        for (auto p : lineFits[li]) {
            p.x += shift;
            double c[8];
            fit::placedCorners(p, lib[p.shape], c);
            for (int k = 0; k < 4; ++k) {
                if (!any) {
                    bx0 = bx1 = c[0];
                    by0 = by1 = c[1];
                    any = true;
                }
                bx0 = std::min(bx0, c[2 * k]);
                bx1 = std::max(bx1, c[2 * k]);
                by0 = std::min(by0, c[2 * k + 1]);
                by1 = std::max(by1, c[2 * k + 1]);
            }
            // GD keys: 132 = X axis angle (also written as rotation), 131 = Y axis angle
            auto norm = [](double a) {
                a = std::fmod(a, 360.0);
                if (a > 180) a -= 360;
                if (a <= -180) a += 360;
                return std::round(a * 100.0) / 100.0;
            };
            pieces.push_back(matjson::makeObject({
                {"id", lib[p.shape].id},
                {"x", round3(p.x)}, {"y", round3(p.y)},
                {"sx", std::round(p.sx * 10000.0) / 10000.0}, {"sy", std::round(p.sy * 10000.0) / 10000.0},
                {"ax", norm(p.ax)}, {"ay", norm(p.ay)},
            }));
        }
    }

    std::string miss;
    int shown = 0;
    for (auto cp : missing) {
        if (shown++ >= 20) break;
        appendUtf8(miss, cp);
    }
    auto out = matjson::Value::object();
    out["font"] = entry->name;
    out["pieces"] = matjson::Value(std::move(pieces));
    out["bounds"] = matjson::makeObject({{"min_x", round3(bx0)}, {"max_x", round3(bx1)}, {"min_y", round3(by0)}, {"max_y", round3(by1)}});
    out["width"] = round3(maxW);
    out["missing"] = miss;
    if (fitCoverage >= 0) {
        out["coverage"] = std::round(fitCoverage * 10000.0) / 10000.0;
        out["spill"] = std::round(fitSpill * 10000.0) / 10000.0;
    }
    return out;
}

void whenIdle(std::function<void()> callback) {
    s_idleCallbacks.push_back(std::move(callback));
    geode::queueInMainThread([] { runIdleCallbacks(); });
}

bool renderPreview(FontEntry const& font, std::string const& text, int heightPx, std::vector<std::uint8_t>& rgba,
                   int& w, int& h) {
    if (font.size > (8u << 20) || heightPx < 4 || heightPx > 200) return false;
    auto data = readFile(font.path);
    if (data.size() < 12) return false;
    stbtt_fontinfo info{};
    int off = stbtt_GetFontOffsetForIndex(data.data(), font.index);
    if (off < 0 || !stbtt_InitFont(&info, data.data(), off)) return false;
    float scale = stbtt_ScaleForPixelHeight(&info, static_cast<float>(heightPx));
    int asc = 0, desc = 0, gap = 0;
    stbtt_GetFontVMetrics(&info, &asc, &desc, &gap);
    int baseline = static_cast<int>(std::ceil(asc * scale)) + 1;
    h = static_cast<int>(std::ceil((asc - desc) * scale)) + 3;

    std::vector<std::pair<int, float>> glyphs;
    float pen = 1;
    int prev = 0;
    for (uint32_t cp : decodeUtf8(text)) {
        int g = stbtt_FindGlyphIndex(&info, static_cast<int>(cp));
        if (g == 0) continue;
        if (prev) pen += scale * stbtt_GetGlyphKernAdvance(&info, prev, g);
        glyphs.push_back({g, pen});
        int adv = 0, lsb = 0;
        stbtt_GetGlyphHMetrics(&info, g, &adv, &lsb);
        pen += adv * scale;
        prev = g;
    }
    if (glyphs.empty()) return false;
    w = std::min(1024, static_cast<int>(std::ceil(pen)) + 2);
    if (w <= 2 || h <= 2 || h > 300) return false;
    std::vector<unsigned char> alpha(static_cast<size_t>(w) * h, 0);
    std::vector<unsigned char> buf;
    for (auto const& [g, x] : glyphs) {
        int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        stbtt_GetGlyphBitmapBox(&info, g, scale, scale, &x0, &y0, &x1, &y1);
        int gw = x1 - x0, gh = y1 - y0;
        if (gw <= 0 || gh <= 0 || gw > 2048 || gh > 2048) continue;
        buf.assign(static_cast<size_t>(gw) * gh, 0);
        stbtt_MakeGlyphBitmap(&info, buf.data(), gw, gh, gw, scale, scale, g);
        int ox = static_cast<int>(std::lround(x)) + x0, oy = baseline + y0;
        for (int yy = 0; yy < gh; ++yy) {
            int ty = oy + yy;
            if (ty < 0 || ty >= h) continue;
            for (int xx = 0; xx < gw; ++xx) {
                int tx = ox + xx;
                if (tx < 0 || tx >= w) continue;
                auto& d = alpha[static_cast<size_t>(ty) * w + tx];
                d = std::max(d, buf[static_cast<size_t>(yy) * gw + xx]);
            }
        }
    }
    rgba.assign(static_cast<size_t>(w) * h * 4, 255);
    for (size_t i = 0; i < alpha.size(); ++i) rgba[i * 4 + 3] = alpha[i];
    return true;
}

} // namespace cgd::fonts
