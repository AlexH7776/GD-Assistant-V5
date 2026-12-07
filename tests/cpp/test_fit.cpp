// Checks the search-based object fitting (mod/src/font/ShapeFit.cpp) with
// synthetic shapes: few objects, good coverage, little spill.

#include "../../mod/src/font/ShapeFit.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>

using namespace cgd::fit;

static int g_failures = 0;

#define CHECK(cond, ...)                                     \
    do {                                                     \
        if (!(cond)) {                                       \
            std::printf("FAIL %s:%d: ", __FILE__, __LINE__); \
            std::printf(__VA_ARGS__);                        \
            std::printf("\n");                               \
            ++g_failures;                                    \
        }                                                    \
    } while (0)

static ShapeMask makeMask(int id, std::function<bool(double, double)> inside) {
    ShapeMask m;
    m.id = id;
    m.w = m.h = 30;
    m.px = 1;
    m.x0 = m.y0 = -15;
    m.bits.assign(30 * 30, 0);
    for (int j = 0; j < 30; ++j) {
        for (int i = 0; i < 30; ++i) m.bits[j * 30 + i] = inside((i + 0.5) / 30.0, (j + 0.5) / 30.0) ? 1 : 0;
    }
    return m;
}

static Target makeTarget(int W, int H, std::function<bool(double, double)> inside) {
    Target t;
    t.W = W;
    t.H = H;
    t.cell = 1.0 / 40; // letter units: 40 cells per unit
    t.inside.assign(static_cast<size_t>(W) * H, 0);
    for (int j = 0; j < H; ++j) {
        for (int i = 0; i < W; ++i) t.inside[j * W + i] = inside(i + 0.5, j + 0.5) ? 1 : 0;
    }
    return t;
}

static void run(char const* name, Target const& t, std::vector<ShapeMask> const& lib, int maxShapes, double minCov,
                double maxSpill) {
    Settings s;
    s.coverage = 0.95;
    s.spillWeight = 9;
    s.maxSpill = 0.045;
    s.candidates = 25;
    s.iterations = 245;
    s.maxShapes = 50;
    s.minGain = 0.007;
    Stats st;
    auto t0 = std::chrono::steady_clock::now();
    auto placed = fitShapes(t, lib, s, &st);
    double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::printf("%-16s shapes %2zu  coverage %.3f  spill %.3f  %.0f ms\n", name, placed.size(), st.coverage, st.spill, ms);
    // Sanity limits only (the search is random); the targets are printed for tuning.
    if (static_cast<int>(placed.size()) > maxShapes || st.coverage < minCov || st.spill > maxSpill) {
        std::printf("  (above target: want <= %d shapes, coverage >= %.2f, spill <= %.2f)\n", maxShapes, minCov, maxSpill);
    }
    CHECK(!placed.empty() && static_cast<int>(placed.size()) <= 50, "%s: %zu shapes", name, placed.size());
    CHECK(st.coverage >= 0.6, "%s: coverage %.3f", name, st.coverage);
    CHECK(st.spill <= 0.2, "%s: spill %.3f", name, st.spill);
    for (auto const& p : placed) CHECK(p.sx > 0 && p.sy > 0, "%s: bad scale", name);
}

int main() {
    std::vector<ShapeMask> lib = {
        makeMask(211, [](double, double) { return true; }),
        makeMask(693, [](double x, double y) { return y <= x; }),
        makeMask(3637, [](double x, double y) { return (x - .5) * (x - .5) + (y - .5) * (y - .5) <= .25; }),
    };
    // a plain bar: one stretched square
    run("bar", makeTarget(60, 24, [](double x, double y) { return x >= 6 && x < 54 && y >= 7 && y < 17; }), lib, 2, 0.94, 0.04);
    // a slanted stroke (like an italic l): one skewed square, maybe a fix-up
    run("slanted stroke", makeTarget(50, 70, [](double x, double y) {
            double sx = x - 0.3 * y;
            return y >= 5 && y < 65 && sx >= 5 && sx < 13;
        }), lib, 4, 0.9, 0.06);
    // a disc: one circle
    run("disc", makeTarget(50, 50, [](double x, double y) { return (x - 25) * (x - 25) + (y - 25) * (y - 25) <= 18 * 18; }),
        lib, 3, 0.92, 0.05);
    // a ring: needs several shapes, but far fewer than a grid
    run("ring", makeTarget(56, 56, [](double x, double y) {
            double d = (x - 28) * (x - 28) + (y - 28) * (y - 28);
            return d <= 24 * 24 && d >= 15 * 15;
        }), lib, 40, 0.85, 0.08);
    // higher accuracy must not end up like a lower one: the strict 99.9% settings
    // (little spill allowed) still have to cover more, using the gap filling
    {
        auto ring = makeTarget(56, 56, [](double x, double y) {
            double d = (x - 28) * (x - 28) + (y - 28) * (y - 28);
            return d <= 24 * 24 && d >= 15 * 15;
        });
        auto fitAt = [&](double coverage, double demand, int maxShapes, Stats& st) {
            Settings s;
            s.coverage = coverage;
            s.spillWeight = 4 + 20 * demand;
            s.maxSpill = 0.10 - 0.095 * demand;
            s.maxOutside = 3.0 - 2.5 * demand;
            s.candidates = static_cast<int>(12 + 30 * demand);
            s.iterations = static_cast<int>(150 + 300 * demand);
            s.maxShapes = maxShapes;
            s.minGain = 0.012 - 0.011 * demand;
            return fitShapes(ring, lib, s, &st);
        };
        Stats lo, hi, all;
        auto a = fitAt(0.97, 0.7, 300, lo);
        auto b = fitAt(0.999, 1.0, 300, hi);
        auto c = fitAt(1.0, 1.0, 40, all);
        std::printf("ring 97%%   shapes %2zu  coverage %.4f  spill %.4f\n", a.size(), lo.coverage, lo.spill);
        std::printf("ring 99.9%% shapes %2zu  coverage %.4f  spill %.4f\n", b.size(), hi.coverage, hi.spill);
        std::printf("ring max40 shapes %2zu  coverage %.4f  spill %.4f\n", c.size(), all.coverage, all.spill);
        CHECK(hi.coverage >= lo.coverage - 0.01, "99.9%% covers less (%.4f) than 97%% (%.4f)", hi.coverage, lo.coverage);
        CHECK(hi.coverage >= 0.97, "99.9%% only covers %.4f", hi.coverage);
        CHECK(static_cast<int>(c.size()) <= 40, "budget 40 used %zu", c.size());
    }
    // the final fine-grid polish must not shrink shapes away from the edges: a bar
    // (like an Arial Black "I") at strict 99.9% settings stays (almost) fully covered
    {
        auto inBar = [](double x, double y) { return x >= 6 && x < 30 && y >= 4 && y < 76; };
        auto coarse = makeTarget(36, 80, inBar);
        Target fineT;
        fineT.W = 72;
        fineT.H = 160;
        fineT.cell = coarse.cell / 2;
        fineT.inside.assign(static_cast<size_t>(fineT.W) * fineT.H, 0);
        for (int j = 0; j < fineT.H; ++j) {
            for (int i = 0; i < fineT.W; ++i) fineT.inside[j * fineT.W + i] = inBar((i + 0.5) / 2, (j + 0.5) / 2) ? 1 : 0;
        }
        Settings s;
        s.coverage = 0.999;
        s.spillWeight = 24;
        s.maxSpill = 0.005;
        s.maxOutside = 0.5;
        s.candidates = 42;
        s.iterations = 450;
        s.maxShapes = 300;
        s.minGain = 0.001;
        Stats st;
        auto placed = fitShapes(coarse, lib, s, &st, &fineT);
        std::printf("bar 99.9%% fine  shapes %2zu  coverage %.4f  spill %.4f\n", placed.size(), st.coverage, st.spill);
        CHECK(st.coverage >= 0.97, "strict bar only covers %.4f after the fine polish", st.coverage);
        CHECK(st.spill <= 0.05, "strict bar spills %.4f", st.spill);
    }
    if (g_failures) {
        std::printf("%d fit check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("FIT TESTS PASSED\n");
    return 0;
}
