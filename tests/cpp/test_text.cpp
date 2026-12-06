// Checks the text-to-objects decomposition (mod/src/font/TextShapes.cpp) on
// simple outlines: pieces must cover (almost) everything inside, stick out
// (almost) nowhere, and stay few.

#include "../../mod/src/font/TextShapes.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <initializer_list>
#include <string>
#include <vector>

using namespace cgd::text;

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

static Contour circle(double cx, double cy, double r, int n, bool ccw) {
    Contour c;
    for (int k = 0; k < n; ++k) {
        double a = 2 * M_PI * k / n * (ccw ? 1 : -1);
        c.push_back({cx + r * std::cos(a), cy + r * std::sin(a)});
    }
    return c;
}

static Contour poly(std::initializer_list<Pt> pts) {
    return Contour(pts);
}

struct Stats {
    double coverage = 0;  // inside samples covered by pieces
    double outside = 0;   // samples covered but outside, relative to the inside area
    int pieces = 0, tris = 0;
};

static Stats measure(std::vector<Contour> const& cs, std::vector<Piece> const& ps, double step) {
    double minX = 1e9, minY = 1e9, maxX = -1e9, maxY = -1e9;
    for (auto const& c : cs) {
        for (auto const& p : c) {
            minX = std::min(minX, p.x);
            maxX = std::max(maxX, p.x);
            minY = std::min(minY, p.y);
            maxY = std::max(maxY, p.y);
        }
    }
    long in = 0, inCov = 0, outCov = 0;
    for (double y = minY - 3 + step / 2; y < maxY + 3; y += step) {
        for (double x = minX - 3 + step / 2; x < maxX + 3; x += step) {
            bool i = insideOutline(cs, x, y);
            bool c = false;
            for (auto const& p : ps) {
                if (insidePiece(p, x, y)) {
                    c = true;
                    break;
                }
            }
            if (i) {
                ++in;
                if (c) ++inCov;
            }
            else if (c) {
                ++outCov;
            }
        }
    }
    Stats s;
    s.coverage = in ? static_cast<double>(inCov) / in : 0;
    s.outside = in ? static_cast<double>(outCov) / in : 0;
    s.pieces = static_cast<int>(ps.size());
    for (auto const& p : ps) s.tris += p.tri ? 1 : 0;
    return s;
}

static Stats run(char const* name, std::vector<Contour> const& cs, double cell, bool smooth) {
    Options o;
    o.cell = cell;
    o.smooth = smooth;
    auto ps = decompose(cs, o);
    for (auto const& p : ps) {
        CHECK(p.x1 > p.x0 && p.y1 > p.y0, "%s: empty piece", name);
        CHECK(p.corner >= 0 && p.corner <= 3, "%s: bad corner", name);
    }
    auto s = measure(cs, ps, cell / 7.3);
    std::printf("%-22s %-6s pieces %3d (tris %3d)  coverage %.3f  outside %.3f\n", name, smooth ? "smooth" : "pixel",
                s.pieces, s.tris, s.coverage, s.outside);
    return s;
}

int main() {
    // aligned square: one rectangle either way
    {
        std::vector<Contour> sq = {poly({{0, 0}, {10, 0}, {10, 10}, {0, 10}})};
        auto a = run("square", sq, 1.0, false);
        CHECK(a.pieces == 1 && a.coverage > 0.999 && a.outside < 0.001, "square pixel");
        auto b = run("square", sq, 1.0, true);
        CHECK(b.pieces == 1 && b.coverage > 0.999 && b.outside < 0.001, "square smooth");
    }
    // square off the grid: smooth mode stretches the rectangle to the real edges
    {
        std::vector<Contour> sq = {poly({{0.3, 0.3}, {9.7, 0.3}, {9.7, 9.7}, {0.3, 9.7}})};
        auto s = run("offset square", sq, 1.0, true);
        CHECK(s.pieces == 1 && s.coverage > 0.99 && s.outside < 0.05, "offset square");
    }
    // L shape: two rectangles
    {
        std::vector<Contour> l = {poly({{0, 0}, {10, 0}, {10, 3}, {3, 3}, {3, 15}, {0, 15}})};
        auto s = run("L", l, 1.0, false);
        CHECK(s.pieces == 2 && s.coverage > 0.999, "L pixel");
        auto t = run("L", l, 1.0, true);
        CHECK(t.pieces <= 3 && t.coverage > 0.99, "L smooth");
    }
    // right triangle: a single triangle
    {
        std::vector<Contour> tr = {poly({{0, 0}, {20, 0}, {0, 20}})};
        auto s = run("triangle", tr, 1.0, true);
        CHECK(s.pieces <= 3 && s.tris >= 1 && s.coverage > 0.97 && s.outside < 0.03, "triangle smooth");
    }
    // ring (outer counter-clockwise, hole clockwise)
    {
        std::vector<Contour> ring = {circle(25, 25, 20, 96, true), circle(25, 25, 12, 72, false)};
        auto s = run("ring", ring, 1.5, true);
        CHECK(s.coverage > 0.93 && s.outside < 0.06 && s.pieces < 150, "ring smooth");
        auto p = run("ring", ring, 1.5, false);
        CHECK(p.coverage > 0.88 && p.outside < 0.12, "ring pixel");
    }
    // thin diagonal stroke
    {
        std::vector<Contour> st = {poly({{0, 0}, {4, 0}, {24, 30}, {20, 30}})};
        auto s = run("diagonal stroke", st, 1.0, true);
        CHECK(s.coverage > 0.9 && s.outside < 0.08 && s.pieces < 120, "diagonal stroke smooth");
    }
    // curves: a flattened quadratic bowl stays inside its tolerance
    {
        Contour c = {{0, 0}};
        appendQuad(c, {0, 0}, {10, 20}, {20, 0}, 0.05);
        double worst = 0;
        for (size_t k = 0; k + 1 < c.size(); ++k) {
            // the curve point at the chord's middle parameter isn't known; check the points lie on the curve
            double t = static_cast<double>(k) / (c.size() - 1);
            double x = 2 * (1 - t) * t * 10 + t * t * 20, y = 2 * (1 - t) * t * 20;
            worst = std::max(worst, std::hypot(c[k].x - x, c[k].y - y));
        }
        CHECK(c.size() > 5 && worst < 1e-9, "quad flattening (%zu points, %.3g)", c.size(), worst);
    }
    if (g_failures) {
        std::printf("%d text check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("TEXT TESTS PASSED\n");
    return 0;
}
