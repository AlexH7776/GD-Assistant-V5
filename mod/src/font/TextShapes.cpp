#include "TextShapes.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace cgd::text {

namespace {

// Coverage samples of the outline on a fine grid (cell units: one cell = 1.0,
// `S` samples per cell side, sample centers at (i + 0.5) / S).
struct Grid {
    int W = 0, H = 0;   // cells
    int S = 4;
    int FW = 0, FH = 0; // samples
    std::vector<uint8_t> inside;
    std::vector<int> pre;          // (FW + 1) * (FH + 1) prefix sums of `inside`
    std::vector<uint8_t> covered;  // samples already covered by a piece

    bool in(int i, int j) const {
        return i >= 0 && j >= 0 && i < FW && j < FH && inside[static_cast<size_t>(j) * FW + i];
    }
    // The sample whose square contains the point (cell units).
    bool at(double x, double y) const {
        return in(static_cast<int>(std::floor(x * S)), static_cast<int>(std::floor(y * S)));
    }
    // Inside samples in [i0, i1) x [j0, j1).
    int count(int i0, int j0, int i1, int j1) const {
        i0 = std::clamp(i0, 0, FW);
        i1 = std::clamp(i1, 0, FW);
        j0 = std::clamp(j0, 0, FH);
        j1 = std::clamp(j1, 0, FH);
        if (i1 <= i0 || j1 <= j0) return 0;
        auto P = [&](int i, int j) { return pre[static_cast<size_t>(j) * (FW + 1) + i]; };
        return P(i1, j1) - P(i0, j1) - P(i1, j0) + P(i0, j0);
    }
};

void fillInside(Grid& g, std::vector<Contour> const& contours) {
    g.inside.assign(static_cast<size_t>(g.FW) * g.FH, 0);
    std::vector<std::pair<double, int>> xs;
    for (int j = 0; j < g.FH; ++j) {
        double y = (j + 0.5) / g.S;
        xs.clear();
        for (auto const& c : contours) {
            size_t n = c.size();
            for (size_t k = 0; k < n; ++k) {
                Pt a = c[k], b = c[(k + 1) % n];
                if (a.y == b.y) continue;
                bool up = b.y > a.y;
                double lo = up ? a.y : b.y, hi = up ? b.y : a.y;
                if (y < lo || y >= hi) continue;
                double t = (y - a.y) / (b.y - a.y);
                xs.push_back({a.x + t * (b.x - a.x), up ? 1 : -1});
            }
        }
        std::sort(xs.begin(), xs.end(), [](auto const& p, auto const& q) { return p.first < q.first; });
        int wind = 0;
        for (size_t k = 0; k + 1 < xs.size(); ++k) {
            wind += xs[k].second;
            if (wind == 0) continue;
            int i0 = std::max(0, static_cast<int>(std::ceil(xs[k].first * g.S - 0.5)));
            int i1 = std::min(g.FW, static_cast<int>(std::ceil(xs[k + 1].first * g.S - 0.5)));
            for (int i = i0; i < i1; ++i) g.inside[static_cast<size_t>(j) * g.FW + i] = 1;
        }
    }
    g.pre.assign(static_cast<size_t>(g.FW + 1) * (g.FH + 1), 0);
    for (int j = 0; j < g.FH; ++j) {
        for (int i = 0; i < g.FW; ++i) {
            g.pre[static_cast<size_t>(j + 1) * (g.FW + 1) + i + 1] = g.inside[static_cast<size_t>(j) * g.FW + i]
                + g.pre[static_cast<size_t>(j) * (g.FW + 1) + i + 1] + g.pre[static_cast<size_t>(j + 1) * (g.FW + 1) + i]
                - g.pre[static_cast<size_t>(j) * (g.FW + 1) + i];
        }
    }
    g.covered.assign(g.inside.size(), 0);
}

struct IRect {
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0; // cells [x0, x1) x [y0, y1)
};

// Greedy cover of the `target` cells with few (overlapping) rectangles that
// stay inside `allowed` (target must be a subset of allowed).
std::vector<IRect> rectCover(int W, int H, std::vector<uint8_t> target, std::vector<uint8_t> const& allowed) {
    std::vector<IRect> out;
    std::vector<int> pre(static_cast<size_t>(W + 1) * (H + 1), 0);
    auto rebuild = [&] {
        for (int j = 0; j < H; ++j) {
            for (int i = 0; i < W; ++i) {
                pre[static_cast<size_t>(j + 1) * (W + 1) + i + 1] = target[static_cast<size_t>(j) * W + i]
                    + pre[static_cast<size_t>(j) * (W + 1) + i + 1] + pre[static_cast<size_t>(j + 1) * (W + 1) + i]
                    - pre[static_cast<size_t>(j) * (W + 1) + i];
            }
        }
    };
    auto cnt = [&](int x0, int y0, int x1, int y1) {
        auto P = [&](int i, int j) { return pre[static_cast<size_t>(j) * (W + 1) + i]; };
        return P(x1, y1) - P(x0, y1) - P(x1, y0) + P(x0, y0);
    };
    auto ok = [&](int i, int j) { return allowed[static_cast<size_t>(j) * W + i] != 0; };
    rebuild();
    // Seeds in reading order (top row first): everything above and to the left
    // of a seed is already covered, so rectangles only grow down.
    for (int j = H - 1; j >= 0; --j) {
        for (int i = 0; i < W; ++i) {
            if (!target[static_cast<size_t>(j) * W + i]) continue;
            int l = 0, r = W - 1;
            int bestScore = -1;
            long bestArea = -1;
            IRect best{i, j, i + 1, j + 1};
            for (int jb = j; jb >= 0; --jb) {
                if (!ok(i, jb)) break;
                int lr = i, rr = i;
                while (lr - 1 >= 0 && ok(lr - 1, jb)) --lr;
                while (rr + 1 < W && ok(rr + 1, jb)) ++rr;
                l = std::max(l, lr);
                r = std::min(r, rr);
                int score = cnt(l, jb, r + 1, j + 1);
                long area = static_cast<long>(r - l + 1) * (j - jb + 1);
                if (score > bestScore || (score == bestScore && area > bestArea)) {
                    bestScore = score;
                    bestArea = area;
                    best = {l, jb, r + 1, j + 1};
                }
            }
            out.push_back(best);
            for (int y = best.y0; y < best.y1; ++y) {
                for (int x = best.x0; x < best.x1; ++x) target[static_cast<size_t>(y) * W + x] = 0;
            }
            rebuild();
        }
    }
    return out;
}

double segDist(Pt p, Pt a, Pt b) {
    double dx = b.x - a.x, dy = b.y - a.y;
    double l2 = dx * dx + dy * dy;
    double t = l2 > 0 ? std::clamp(((p.x - a.x) * dx + (p.y - a.y) * dy) / l2, 0.0, 1.0) : 0.0;
    return std::hypot(p.x - (a.x + t * dx), p.y - (a.y + t * dy));
}

// Douglas-Peucker on a closed polygon.
Contour simplifyClosed(Contour const& c, double tol) {
    size_t n = c.size();
    if (n < 4 || tol <= 0) return c;
    // (not called "far": Windows headers define far/near as empty macros)
    size_t farthest = 0;
    double best = -1;
    for (size_t i = 1; i < n; ++i) {
        double d = std::hypot(c[i].x - c[0].x, c[i].y - c[0].y);
        if (d > best) {
            best = d;
            farthest = i;
        }
    }
    Contour ext = c;
    ext.push_back(c[0]);
    std::vector<char> keep(n + 1, 0);
    keep[0] = keep[farthest] = keep[n] = 1;
    std::vector<std::pair<size_t, size_t>> stack = {{0, farthest}, {farthest, n}};
    while (!stack.empty()) {
        auto [i, j] = stack.back();
        stack.pop_back();
        double dmax = -1;
        size_t k = i;
        for (size_t m = i + 1; m < j; ++m) {
            double d = segDist(ext[m], ext[i], ext[j]);
            if (d > dmax) {
                dmax = d;
                k = m;
            }
        }
        if (dmax > tol) {
            keep[k] = 1;
            stack.push_back({i, k});
            stack.push_back({k, j});
        }
    }
    Contour out;
    for (size_t i = 0; i < n; ++i) {
        if (keep[i]) out.push_back(c[i]);
    }
    return out;
}

// Tries a right triangle with hypotenuse a-b and legs along x/y on the inside
// of the outline; splits the edge when the triangle doesn't fit. Cell units.
void tryTriangle(Grid& g, Pt a, Pt b, int depth, std::vector<Piece>& out) {
    double dx = b.x - a.x, dy = b.y - a.y;
    if (std::fabs(dx) < 0.15 || std::fabs(dy) < 0.15) return; // (nearly) straight: rectangles do it
    double len = std::hypot(dx, dy);
    int const S = g.S;
    double nx = -dy / len, ny = dx / len; // left normal
    auto probe = [&](double sign) {
        int hits = 0;
        for (double t : {0.25, 0.5, 0.75}) {
            if (g.at(a.x + dx * t + nx * sign * (1.0 / S), a.y + dy * t + ny * sign * (1.0 / S))) ++hits;
        }
        return hits;
    };
    int left = probe(1.0), right = probe(-1.0);
    double side;
    if (left >= 2 && right <= 1) side = 1.0;
    else if (right >= 2 && left <= 1) side = -1.0;
    else return; // not an edge between inside and outside here

    auto sideOf = [&](double px, double py) { return dx * (py - a.y) - dy * (px - a.x); }; // > 0: left of a->b
    Pt c1{b.x, a.y}, c2{a.x, b.y};
    Pt c = sideOf(c1.x, c1.y) * side > 0 ? c1 : c2;
    double x0 = std::min(a.x, b.x), x1 = std::max(a.x, b.x);
    double y0 = std::min(a.y, b.y), y1 = std::max(a.y, b.y);
    int corner = (c.x == x0 ? 0 : 1) + (c.y == y0 ? 0 : 2);

    int i0 = std::max(0, static_cast<int>(std::floor(x0 * S))), i1 = std::min(g.FW, static_cast<int>(std::ceil(x1 * S)));
    int j0 = std::max(0, static_cast<int>(std::floor(y0 * S))), j1 = std::min(g.FH, static_cast<int>(std::ceil(y1 * S)));
    double margin = 0.5 / S; // samples this close to the slanted edge may be on either side
    int total = 0, outside = 0, fresh = 0;
    for (int j = j0; j < j1; ++j) {
        double py = (j + 0.5) / S;
        if (py < y0 || py > y1) continue;
        for (int i = i0; i < i1; ++i) {
            double px = (i + 0.5) / S;
            if (px < x0 || px > x1) continue;
            double d = sideOf(px, py) * side / len;
            if (d < 0) continue;
            ++total;
            size_t idx = static_cast<size_t>(j) * g.FW + i;
            if (!g.inside[idx]) {
                if (d > margin) ++outside;
                continue;
            }
            if (!g.covered[idx]) ++fresh;
        }
    }
    if (outside > std::max(1, total / 30)) {
        if (len > 1.2 && depth < 7) {
            Pt m{(a.x + b.x) / 2, (a.y + b.y) / 2};
            tryTriangle(g, a, m, depth + 1, out);
            tryTriangle(g, m, b, depth + 1, out);
        }
        return;
    }
    if (fresh < 0.2 * S * S) return; // not worth an object
    for (int j = j0; j < j1; ++j) {
        double py = (j + 0.5) / S;
        for (int i = i0; i < i1; ++i) {
            double px = (i + 0.5) / S;
            if (px < x0 || px > x1 || py < y0 || py > y1) continue;
            if (sideOf(px, py) * side < 0) continue;
            size_t idx = static_cast<size_t>(j) * g.FW + i;
            if (g.inside[idx]) g.covered[idx] = 1;
        }
    }
    Piece p;
    p.tri = true;
    p.x0 = x0;
    p.y0 = y0;
    p.x1 = x1;
    p.y1 = y1;
    p.corner = corner;
    out.push_back(p);
}

} // namespace

void appendQuad(Contour& out, Pt p0, Pt p1, Pt p2, double tol) {
    double dd = std::hypot(p0.x - 2 * p1.x + p2.x, p0.y - 2 * p1.y + p2.y);
    int n = 1;
    if (tol > 0 && dd > 0) n = static_cast<int>(std::ceil(std::sqrt(dd / (4 * tol))));
    n = std::clamp(n, 1, 64);
    for (int k = 1; k <= n; ++k) {
        double t = static_cast<double>(k) / n, mt = 1 - t;
        out.push_back({mt * mt * p0.x + 2 * mt * t * p1.x + t * t * p2.x, mt * mt * p0.y + 2 * mt * t * p1.y + t * t * p2.y});
    }
}

void appendCubic(Contour& out, Pt p0, Pt p1, Pt p2, Pt p3, double tol) {
    double d1 = std::hypot(p0.x - 2 * p1.x + p2.x, p0.y - 2 * p1.y + p2.y);
    double d2 = std::hypot(p1.x - 2 * p2.x + p3.x, p1.y - 2 * p2.y + p3.y);
    double dd = std::max(d1, d2);
    int n = 1;
    if (tol > 0 && dd > 0) n = static_cast<int>(std::ceil(std::sqrt(0.75 * dd / tol)));
    n = std::clamp(n, 1, 64);
    for (int k = 1; k <= n; ++k) {
        double t = static_cast<double>(k) / n, mt = 1 - t;
        double a = mt * mt * mt, b = 3 * mt * mt * t, c = 3 * mt * t * t, d = t * t * t;
        out.push_back({a * p0.x + b * p1.x + c * p2.x + d * p3.x, a * p0.y + b * p1.y + c * p2.y + d * p3.y});
    }
}

std::vector<uint8_t> rasterize(std::vector<Contour> const& contours, double ox, double oy, double cell, int W, int H) {
    Grid g;
    g.W = W;
    g.H = H;
    g.S = 1;
    g.FW = W;
    g.FH = H;
    if (W <= 0 || H <= 0 || cell <= 0) return {};
    std::vector<Contour> cc;
    for (auto const& c : contours) {
        Contour t;
        for (auto const& p : c) t.push_back({(p.x - ox) / cell, (p.y - oy) / cell});
        if (t.size() >= 3) cc.push_back(std::move(t));
    }
    fillInside(g, cc);
    return g.inside;
}

bool insideOutline(std::vector<Contour> const& contours, double x, double y) {
    int wind = 0;
    for (auto const& c : contours) {
        size_t n = c.size();
        for (size_t k = 0; k < n; ++k) {
            Pt a = c[k], b = c[(k + 1) % n];
            double isLeft = (b.x - a.x) * (y - a.y) - (x - a.x) * (b.y - a.y);
            if (a.y <= y) {
                if (b.y > y && isLeft > 0) ++wind;
            }
            else if (b.y <= y && isLeft < 0) {
                --wind;
            }
        }
    }
    return wind != 0;
}

bool insidePiece(Piece const& p, double x, double y) {
    if (x < p.x0 || x > p.x1 || y < p.y0 || y > p.y1) return false;
    if (!p.tri) return true;
    double w = p.x1 - p.x0, h = p.y1 - p.y0;
    if (w <= 0 || h <= 0) return false;
    double u = (x - p.x0) / w, v = (y - p.y0) / h;
    if (p.corner == 1 || p.corner == 3) u = 1 - u;
    if (p.corner == 2 || p.corner == 3) v = 1 - v;
    return u + v <= 1.0;
}

std::vector<Piece> decompose(std::vector<Contour> const& contours, Options const& opt) {
    std::vector<Piece> out;
    double const cell = opt.cell > 0 ? opt.cell : 1.0;
    int const S = std::clamp(opt.samples, 2, 8);

    double minX = std::numeric_limits<double>::infinity(), minY = minX;
    double maxX = -minX, maxY = -minX;
    for (auto const& c : contours) {
        for (auto const& p : c) {
            minX = std::min(minX, p.x);
            maxX = std::max(maxX, p.x);
            minY = std::min(minY, p.y);
            maxY = std::max(maxY, p.y);
        }
    }
    if (!(minX < maxX && minY < maxY)) return out;
    double const ox = std::floor(minX / cell) * cell, oy = std::floor(minY / cell) * cell;
    int const W = static_cast<int>(std::ceil((maxX - ox) / cell));
    int const H = static_cast<int>(std::ceil((maxY - oy) / cell));
    if (W <= 0 || H <= 0 || W > 2048 || H > 2048 || static_cast<long>(W) * H > 400000) return out;

    // Contours in cell units.
    std::vector<Contour> cc;
    for (auto const& c : contours) {
        Contour t;
        for (auto const& p : c) {
            Pt q{(p.x - ox) / cell, (p.y - oy) / cell};
            if (!t.empty() && std::fabs(t.back().x - q.x) < 1e-9 && std::fabs(t.back().y - q.y) < 1e-9) continue;
            t.push_back(q);
        }
        while (t.size() > 1 && std::fabs(t.back().x - t.front().x) < 1e-9 && std::fabs(t.back().y - t.front().y) < 1e-9) {
            t.pop_back();
        }
        if (t.size() >= 3) cc.push_back(std::move(t));
    }
    if (cc.empty()) return out;

    Grid g;
    g.W = W;
    g.H = H;
    g.S = S;
    g.FW = W * S;
    g.FH = H * S;
    fillInside(g, cc);

    int const full = S * S;
    std::vector<int> cov(static_cast<size_t>(W) * H);
    for (int j = 0; j < H; ++j) {
        for (int i = 0; i < W; ++i) cov[static_cast<size_t>(j) * W + i] = g.count(i * S, j * S, (i + 1) * S, (j + 1) * S);
    }
    auto emit = [&](bool tri, double x0, double y0, double x1, double y1, int corner) {
        Piece p;
        p.tri = tri;
        p.x0 = ox + x0 * cell;
        p.y0 = oy + y0 * cell;
        p.x1 = ox + x1 * cell;
        p.y1 = oy + y1 * cell;
        p.corner = corner;
        out.push_back(p);
    };

    if (!opt.smooth) {
        std::vector<uint8_t> half(cov.size());
        for (size_t k = 0; k < cov.size(); ++k) half[k] = cov[k] * 2 >= full;
        for (auto const& r : rectCover(W, H, half, half)) emit(false, r.x0, r.y0, r.x1, r.y1, 0);
        return out;
    }

    // 1. a right triangle along each slanted edge (longest first): one triangle
    //    replaces a whole staircase of rectangles
    std::vector<std::pair<Pt, Pt>> edges;
    for (auto const& c : cc) {
        auto s = simplifyClosed(c, 0.12);
        for (size_t k = 0; k < s.size(); ++k) edges.push_back({s[k], s[(k + 1) % s.size()]});
    }
    std::stable_sort(edges.begin(), edges.end(), [](auto const& p, auto const& q) {
        return std::hypot(p.second.x - p.first.x, p.second.y - p.first.y) > std::hypot(q.second.x - q.first.x, q.second.y - q.first.y);
    });
    std::vector<Piece> tris;
    for (auto const& [a, b] : edges) tryTriangle(g, a, b, 0, tris);
    for (auto const& t : tris) emit(true, t.x0, t.y0, t.x1, t.y1, t.corner);

    // 2. cells fully inside that the triangles left (partly) open: rectangles,
    //    stretched to the exact straight edges
    std::vector<uint8_t> core(cov.size()), openCells(cov.size(), 0);
    for (int j = 0; j < H; ++j) {
        for (int i = 0; i < W; ++i) {
            size_t k = static_cast<size_t>(j) * W + i;
            core[k] = cov[k] >= full - 1;
            if (!core[k]) continue;
            for (int y = j * S; y < (j + 1) * S && !openCells[k]; ++y) {
                for (int x = i * S; x < (i + 1) * S; ++x) {
                    size_t idx = static_cast<size_t>(y) * g.FW + x;
                    if (g.inside[idx] && !g.covered[idx]) {
                        openCells[k] = 1;
                        break;
                    }
                }
            }
        }
    }
    for (auto const& r : rectCover(W, H, openCells, core)) {
        int fx0 = r.x0 * S, fy0 = r.y0 * S, fx1 = r.x1 * S, fy1 = r.y1 * S;
        for (int k = 0; k < 2 * S && fx0 > 0 && g.count(fx0 - 1, fy0, fx0, fy1) == fy1 - fy0; ++k) --fx0;
        for (int k = 0; k < 2 * S && fx1 < g.FW && g.count(fx1, fy0, fx1 + 1, fy1) == fy1 - fy0; ++k) ++fx1;
        for (int k = 0; k < 2 * S && fy0 > 0 && g.count(fx0, fy0 - 1, fx1, fy0) == fx1 - fx0; ++k) --fy0;
        for (int k = 0; k < 2 * S && fy1 < g.FH && g.count(fx0, fy1, fx1, fy1 + 1) == fx1 - fx0; ++k) ++fy1;
        for (int j = fy0; j < fy1; ++j) {
            for (int i = fx0; i < fx1; ++i) g.covered[static_cast<size_t>(j) * g.FW + i] = 1;
        }
        emit(false, static_cast<double>(fx0) / S, static_cast<double>(fy0) / S, static_cast<double>(fx1) / S,
             static_cast<double>(fy1) / S, 0);
    }

    // 3. whatever is still uncovered: whole cells that are at least half inside
    std::vector<uint8_t> need(cov.size(), 0), allowed(cov.size(), 0);
    for (int j = 0; j < H; ++j) {
        for (int i = 0; i < W; ++i) {
            size_t k = static_cast<size_t>(j) * W + i;
            allowed[k] = cov[k] * 2 >= full;
            if (!allowed[k]) continue;
            int left = 0;
            for (int y = j * S; y < (j + 1) * S; ++y) {
                for (int x = i * S; x < (i + 1) * S; ++x) {
                    size_t idx = static_cast<size_t>(y) * g.FW + x;
                    if (g.inside[idx] && !g.covered[idx]) ++left;
                }
            }
            need[k] = left * 10 >= full * 3;
        }
    }
    for (auto const& r : rectCover(W, H, need, allowed)) emit(false, r.x0, r.y0, r.x1, r.y1, 0);
    return out;
}

} // namespace cgd::text
