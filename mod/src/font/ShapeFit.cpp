#include "ShapeFit.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <random>

namespace cgd::fit {

namespace {

constexpr double PI = 3.14159265358979323846;
constexpr double DEG = PI / 180.0;

// Chamfer distance (in cells) from each cell where region[k] is set to the
// nearest cell where it isn't (1 = touching). Out-of-grid cells count as
// "not region" when edgeIsBoundary, otherwise as region.
std::vector<float> chamfer(std::vector<uint8_t> const& region, int W, int H, bool edgeIsBoundary) {
    float const big = 1e9f;
    std::vector<float> d(static_cast<size_t>(W) * H, 0.f);
    for (size_t k = 0; k < d.size(); ++k) d[k] = region[k] ? big : 0.f;
    float const edge = edgeIsBoundary ? 0.f : big;
    auto relax = [&](int i, int j, int di, int dj, float w) {
        int a = i + di, b = j + dj;
        float other = (a < 0 || b < 0 || a >= W || b >= H) ? edge : d[static_cast<size_t>(b) * W + a];
        float& me = d[static_cast<size_t>(j) * W + i];
        me = std::min(me, other + w);
    };
    for (int j = 0; j < H; ++j) {
        for (int i = 0; i < W; ++i) {
            if (d[static_cast<size_t>(j) * W + i] == 0.f) continue;
            relax(i, j, -1, 0, 1.f);
            relax(i, j, 0, -1, 1.f);
            relax(i, j, -1, -1, 1.414f);
            relax(i, j, 1, -1, 1.414f);
        }
    }
    for (int j = H - 1; j >= 0; --j) {
        for (int i = W - 1; i >= 0; --i) {
            if (d[static_cast<size_t>(j) * W + i] == 0.f) continue;
            relax(i, j, 1, 0, 1.f);
            relax(i, j, 0, 1, 1.f);
            relax(i, j, 1, 1, 1.414f);
            relax(i, j, -1, 1, 1.414f);
        }
    }
    return d;
}

// Local stroke width at each inside cell (cells): the diameter of the largest
// inscribed disk that contains it.
std::vector<float> strokeWidth(Target const& T, std::vector<float> const& in) {
    int const W = T.W, H = T.H;
    std::vector<float> r(in.size(), 0.f);
    for (int j = 0; j < H; ++j) {
        for (int i = 0; i < W; ++i) {
            size_t k = static_cast<size_t>(j) * W + i;
            if (!T.inside[k]) continue;
            float v = in[k];
            bool ridge = true;
            for (int dj = -1; dj <= 1 && ridge; ++dj) {
                for (int di = -1; di <= 1; ++di) {
                    int a = i + di, b = j + dj;
                    if (a < 0 || b < 0 || a >= W || b >= H) continue;
                    if (in[static_cast<size_t>(b) * W + a] > v) {
                        ridge = false;
                        break;
                    }
                }
            }
            if (!ridge) continue;
            int R = static_cast<int>(std::ceil(v));
            for (int dj = -R; dj <= R; ++dj) {
                for (int di = -R; di <= R; ++di) {
                    if (di * di + dj * dj > v * v) continue;
                    int a = i + di, b = j + dj;
                    if (a < 0 || b < 0 || a >= W || b >= H) continue;
                    auto& slot = r[static_cast<size_t>(b) * W + a];
                    slot = std::max(slot, v);
                }
            }
        }
    }
    for (size_t k = 0; k < r.size(); ++k) {
        if (T.inside[k]) r[k] = 2.f * std::max(r[k], in[k]);
    }
    return r;
}

struct Eval {
    double gain = 0;       // weighted uncovered inside cells it would cover
    double spillCost = 0;  // outside cells, weighted by how far out they are
    int gainCells = 0;
    int spill = 0;
    int ringSpill = 0;     // spill cells right next to the outline
    int cells = 0;
    float maxOut = 0;      // how far (cells) past the outline it reaches
    bool valid = false;
};

// Centroid and covariance of a set of points (a shape's overall "outline").
struct Mom {
    double cx = 0, cy = 0, xx = 0, xy = 0, yy = 0, n = 0;
    void add(double x, double y) {
        n += 1;
        cx += x;
        cy += y;
        xx += x * x;
        xy += x * y;
        yy += y * y;
    }
    bool finish(double pad) { // pad: variance of one sample square
        if (n < 1) return false;
        cx /= n;
        cy /= n;
        xx = xx / n - cx * cx + pad;
        xy = xy / n - cx * cy;
        yy = yy / n - cy * cy + pad;
        return xx > 0 && yy > 0;
    }
};

// Square root (or inverse square root) of a symmetric positive 2x2 matrix [a b; b c].
bool sqrtSym(double a, double b, double c, bool inverse, double out[4]) {
    double tr = a + c, det = a * c - b * b;
    double disc = std::sqrt(std::max(0.0, tr * tr / 4 - det));
    double l1 = tr / 2 + disc, l2 = tr / 2 - disc;
    if (!(l2 > 1e-14)) return false;
    double vx, vy;
    if (std::fabs(b) > 1e-14) {
        vx = l1 - c;
        vy = b;
    }
    else if (a >= c) {
        vx = 1;
        vy = 0;
    }
    else {
        vx = 0;
        vy = 1;
    }
    double len = std::hypot(vx, vy);
    vx /= len;
    vy /= len;
    double s1 = std::sqrt(l1), s2 = std::sqrt(l2);
    if (inverse) {
        s1 = 1 / s1;
        s2 = 1 / s2;
    }
    // s1 * v v^T + s2 * w w^T with w = (-vy, vx)
    out[0] = s1 * vx * vx + s2 * vy * vy;
    out[1] = s1 * vx * vy - s2 * vx * vy;
    out[2] = out[1];
    out[3] = s1 * vy * vy + s2 * vx * vx;
    return true;
}

struct Fitter {
    Target const& T;
    std::vector<ShapeMask> const& L;
    Settings const& S;
    std::vector<Mom> libMom;     // each library shape's overall outline (local units)
    std::vector<int> cover;      // shapes covering each cell
    std::vector<float> weight;   // inside cells: how much covering them is worth
    std::vector<float> outside;  // outside cells: distance past the outline (cells)
    int insideTotal = 0;
    std::mt19937 rng;
    double spillW;               // score penalty per spill (S.spillWeight, lower while filling gaps)
    bool filling = false;        // gap filling: may touch the first ring of cells outside

    Fitter(Target const& t, std::vector<ShapeMask> const& l, Settings const& s)
        : T(t), L(l), S(s), rng(s.seed), spillW(s.spillWeight) {
        size_t n = static_cast<size_t>(T.W) * T.H;
        cover.assign(n, 0);
        for (auto v : T.inside) insideTotal += v ? 1 : 0;
        // thin parts count more (up to 3x the typical stroke)
        auto in = chamfer(T.inside, T.W, T.H, true);
        auto width = strokeWidth(T, in);
        std::vector<float> ws;
        for (size_t k = 0; k < n; ++k) {
            if (T.inside[k]) ws.push_back(width[k]);
        }
        float typical = 1.f;
        if (!ws.empty()) {
            std::nth_element(ws.begin(), ws.begin() + ws.size() / 2, ws.end());
            typical = std::max(1.f, ws[ws.size() / 2]);
        }
        weight.assign(n, 0.f);
        for (size_t k = 0; k < n; ++k) {
            if (T.inside[k]) weight[k] = std::clamp(typical / std::max(0.5f, width[k]), 1.f, 3.f);
        }
        std::vector<uint8_t> out(n);
        for (size_t k = 0; k < n; ++k) out[k] = T.inside[k] ? 0 : 1;
        outside = chamfer(out, T.W, T.H, false);
        for (auto& v : outside) v = v > 0 ? v - 0.5f : 0.f;
        for (auto const& m : L) {
            Mom mo;
            for (int j = 0; j < m.h; ++j) {
                for (int i = 0; i < m.w; ++i) {
                    if (m.bits[static_cast<size_t>(j) * m.w + i]) mo.add(m.x0 + (i + 0.5) * m.px, m.y0 + (j + 0.5) * m.px);
                }
            }
            if (!mo.finish(m.px * m.px / 12)) mo.n = 0;
            libMom.push_back(mo);
        }
    }

    int coveredInside() const {
        int n = 0;
        for (size_t k = 0; k < cover.size(); ++k) n += (T.inside[k] && cover[k] > 0) ? 1 : 0;
        return n;
    }

    // Open (inside, uncovered) cells connected to the seed within `R` cells of it.
    std::vector<int> regionAround(int si, int sj, double R) const {
        std::vector<int> out;
        std::vector<uint8_t> seen(cover.size(), 0);
        auto open = [&](int i, int j) {
            if (i < 0 || j < 0 || i >= T.W || j >= T.H) return false;
            size_t k = static_cast<size_t>(j) * T.W + i;
            return T.inside[k] && cover[k] == 0 && (i - si) * (i - si) + (j - sj) * (j - sj) <= R * R;
        };
        if (!open(si, sj)) return out;
        out.push_back(sj * T.W + si);
        seen[static_cast<size_t>(sj) * T.W + si] = 1;
        for (size_t q = 0; q < out.size(); ++q) {
            int i = out[q] % T.W, j = out[q] / T.W;
            for (int dj = -1; dj <= 1; ++dj) {
                for (int di = -1; di <= 1; ++di) {
                    int a = i + di, b = j + dj;
                    if (!open(a, b)) continue;
                    size_t k = static_cast<size_t>(b) * T.W + a;
                    if (seen[k]) continue;
                    seen[k] = 1;
                    out.push_back(static_cast<int>(k));
                }
            }
        }
        return out;
    }

    // Shapes whose overall outline matches the region's (same centroid and
    // spread): 8 turns x mirrored or not, for every library shape. Best `keep`.
    std::vector<Placed> matchRegion(std::vector<int> const& cells, size_t keep) const {
        std::vector<std::pair<double, Placed>> found;
        Mom r;
        for (int k : cells) r.add(T.ox + (k % T.W + 0.5) * T.cell, T.oy + (k / T.W + 0.5) * T.cell);
        if (!r.finish(T.cell * T.cell / 12)) return {};
        double Lr[4];
        if (!sqrtSym(r.xx, r.xy, r.yy, false, Lr)) return {};
        for (size_t s = 0; s < L.size(); ++s) {
            auto const& m = libMom[s];
            double Li[4];
            if (m.n < 1 || !sqrtSym(m.xx, m.xy, m.yy, true, Li)) continue;
            for (int mirror = 0; mirror < 2; ++mirror) {
                for (int turn = 0; turn < 8; ++turn) {
                    double th = turn * PI / 4, c = std::cos(th), sn = std::sin(th);
                    double R[4] = {c, -sn, sn, c};
                    if (mirror) {
                        R[1] = -R[1];
                        R[3] = -R[3];
                    }
                    // A = Lr * R * Li
                    double RL[4] = {R[0] * Li[0] + R[1] * Li[2], R[0] * Li[1] + R[1] * Li[3],
                                    R[2] * Li[0] + R[3] * Li[2], R[2] * Li[1] + R[3] * Li[3]};
                    double A[4] = {Lr[0] * RL[0] + Lr[1] * RL[2], Lr[0] * RL[1] + Lr[1] * RL[3],
                                   Lr[2] * RL[0] + Lr[3] * RL[2], Lr[2] * RL[1] + Lr[3] * RL[3]};
                    Placed p;
                    p.shape = static_cast<int>(s);
                    p.sx = std::hypot(A[0], A[2]);
                    p.ax = std::atan2(-A[2], A[0]) / DEG;
                    p.sy = std::hypot(A[1], A[3]);
                    p.ay = std::atan2(A[1], A[3]) / DEG;
                    p.x = r.cx - (A[0] * m.cx + A[1] * m.cy);
                    p.y = r.cy - (A[2] * m.cx + A[3] * m.cy);
                    double sc = score(eval(p));
                    if (sc > -1e17) found.push_back({sc, p});
                }
            }
        }
        std::sort(found.begin(), found.end(), [](auto const& a, auto const& b) { return a.first > b.first; });
        std::vector<Placed> out;
        for (size_t k = 0; k < found.size() && k < keep; ++k) out.push_back(found[k].second);
        return out;
    }

    double uni() { return std::uniform_real_distribution<double>(0.0, 1.0)(rng); }
    double gauss() { return std::normal_distribution<double>(0.0, 1.0)(rng); }

    // Calls fn(cellIndex) for every grid cell whose center is inside the
    // placed shape. Returns false if the shape is degenerate or its ink (not
    // just its box) leaves the grid; then fn isn't called at all.
    template <class F>
    bool forCells(Placed const& p, F&& fn) const {
        auto const& m = L[p.shape];
        double ca = std::cos(p.ax * DEG), sa = std::sin(p.ax * DEG);
        double cb = std::cos(p.ay * DEG), sb = std::sin(p.ay * DEG);
        double a11 = p.sx * ca, a21 = -p.sx * sa, a12 = p.sy * sb, a22 = p.sy * cb;
        double det = a11 * a22 - a12 * a21;
        if (!(p.sx > 0 && p.sy > 0) || std::fabs(det) < 1e-12 || std::fabs(std::cos((p.ax - p.ay) * DEG)) < 0.12) return false;
        double i11 = a22 / det, i12 = -a12 / det, i21 = -a21 / det, i22 = a11 / det;
        double c[8];
        placedCorners(p, m, c);
        double minx = std::min({c[0], c[2], c[4], c[6]}), maxx = std::max({c[0], c[2], c[4], c[6]});
        double miny = std::min({c[1], c[3], c[5], c[7]}), maxy = std::max({c[1], c[3], c[5], c[7]});
        double const gw = T.W * T.cell, gh = T.H * T.cell;
        if (!(minx > T.ox - gw && maxx < T.ox + 2 * gw && miny > T.oy - gh && maxy < T.oy + 2 * gh)) return false; // far too big / far away
        int i0 = static_cast<int>(std::floor((minx - T.ox) / T.cell)), i1 = static_cast<int>(std::floor((maxx - T.ox) / T.cell));
        int j0 = static_cast<int>(std::floor((miny - T.oy) / T.cell)), j1 = static_cast<int>(std::floor((maxy - T.oy) / T.cell));
        if (i0 < 0 || j0 < 0 || i1 >= T.W || j1 >= T.H) {
            // The box sticks out of the grid, but the box is bigger than the ink
            // (rotation, empty corners): only ink past the grid's margin (well past
            // the outline) disqualifies the shape.
            if (static_cast<double>(i1 - i0 + 1) * (j1 - j0 + 1) > 4.0 * T.W * T.H) return false;
            for (int j = j0; j <= j1; ++j) {
                bool rowOut = j < 0 || j >= T.H;
                double cy = T.oy + (j + 0.5) * T.cell - p.y;
                for (int i = i0; i <= i1; ++i) {
                    if (!rowOut && i >= 0 && i < T.W) continue;
                    double cx = T.ox + (i + 0.5) * T.cell - p.x;
                    if (m.at(i11 * cx + i12 * cy, i21 * cx + i22 * cy)) return false;
                }
            }
            i0 = std::max(i0, 0);
            j0 = std::max(j0, 0);
            i1 = std::min(i1, T.W - 1);
            j1 = std::min(j1, T.H - 1);
        }
        for (int j = j0; j <= j1; ++j) {
            double cy = T.oy + (j + 0.5) * T.cell - p.y;
            for (int i = i0; i <= i1; ++i) {
                double cx = T.ox + (i + 0.5) * T.cell - p.x;
                if (m.at(i11 * cx + i12 * cy, i21 * cx + i22 * cy)) fn(j * T.W + i);
            }
        }
        return true;
    }

    Eval eval(Placed const& p) const {
        Eval e;
        e.valid = forCells(p, [&](int idx) {
            ++e.cells;
            if (!T.inside[idx]) {
                ++e.spill;
                float d = outside[idx];
                bool const ring = d <= 1.f; // touching the outline (incl. diagonally)
                if (ring) ++e.ringSpill;
                // a sliver along the edge is cheap, a spike isn't
                e.spillCost += (ring && S.ringSpillCost >= 0) ? S.ringSpillCost : 0.25 + 0.75 * std::min(d, 4.f);
                e.maxOut = std::max(e.maxOut, d);
            }
            else if (cover[idx] == 0) {
                e.gain += weight[idx];
                ++e.gainCells;
            }
        });
        return e;
    }

    double score(Eval const& e) const {
        if (!e.valid || e.cells == 0) return -1e18;
        return e.gain - spillW * e.spillCost;
    }

    bool feasible(Eval const& e) const {
        if (filling) {
            // the ring of cells right outside the outline is a fraction of a GD unit at
            // normal text sizes: touching it is fine, going past it isn't
            return e.valid && e.cells > 0 && e.maxOut <= std::max(S.maxOutside, 1.0) &&
                   e.spill <= std::max(2.0, 0.35 * e.gainCells);
        }
        if (S.maxRingSpill >= 0) {
            // ring cells have their own (looser) limit; only spill past the ring counts as spill
            return e.valid && e.cells > 0 && e.spill - e.ringSpill <= S.maxSpill * e.cells + 1 &&
                   e.ringSpill <= S.maxRingSpill * e.cells + 2 && e.maxOut <= S.maxOutside;
        }
        return e.valid && e.cells > 0 && e.spill <= S.maxSpill * e.cells + 1 && e.maxOut <= S.maxOutside;
    }

    // Connected patches (8-neighbour) of open cells: inside and not covered yet.
    std::vector<std::vector<int>> openPatches() const {
        std::vector<std::vector<int>> out;
        std::vector<uint8_t> seen(cover.size(), 0);
        for (size_t start = 0; start < cover.size(); ++start) {
            if (seen[start] || !T.inside[start] || cover[start] != 0) continue;
            std::vector<int> patch{static_cast<int>(start)};
            seen[start] = 1;
            for (size_t q = 0; q < patch.size(); ++q) {
                int i = patch[q] % T.W, j = patch[q] / T.W;
                for (int dj = -1; dj <= 1; ++dj) {
                    for (int di = -1; di <= 1; ++di) {
                        int a = i + di, b = j + dj;
                        if (a < 0 || b < 0 || a >= T.W || b >= T.H) continue;
                        size_t k = static_cast<size_t>(b) * T.W + a;
                        if (seen[k] || !T.inside[k] || cover[k] != 0) continue;
                        seen[k] = 1;
                        patch.push_back(static_cast<int>(k));
                    }
                }
            }
            out.push_back(std::move(patch));
        }
        std::sort(out.begin(), out.end(), [](auto const& a, auto const& b) { return a.size() > b.size(); });
        return out;
    }

    void add(Placed const& p, int delta) {
        forCells(p, [&](int idx) { cover[idx] += delta; });
    }

    // Hill climbing: random tweaks of one or two numbers, kept when not worse.
    // `step` scales the tweaks (small for polishing).
    // Early on (step >= 1) it sometimes accepts a slightly worse move, to get
    // out of dead ends; it returns the best shape it saw.
    Placed climb(Placed p, int iters, double step = 1.0) {
        double cur = score(eval(p));
        Placed best = p;
        double bestScore = cur;
        double const t0 = step >= 1.0 ? 1.5 : 0.0;
        for (int k = 0; k < iters; ++k) {
            double frac = static_cast<double>(k) / std::max(1, iters);
            double t = step * (0.12 + 0.88 * (1.0 - frac));
            Placed q = p;
            switch (rng() % 10) {
                case 0: q.x += gauss() * T.cell * 3 * t; break;
                case 1: q.y += gauss() * T.cell * 3 * t; break;
                case 2: q.sx *= std::exp(gauss() * 0.25 * t); break;
                case 3: q.sy *= std::exp(gauss() * 0.25 * t); break;
                case 4: { // grow/shrink both ways
                    double f = std::exp(gauss() * 0.25 * t);
                    q.sx *= f;
                    q.sy *= f;
                    break;
                }
                case 5: q.ax += gauss() * 20 * t; break;
                case 6: q.ay += gauss() * 20 * t; break;
                case 7: { // turn the whole shape
                    double d = gauss() * 20 * t;
                    q.ax += d;
                    q.ay += d;
                    break;
                }
                case 8: { // shear
                    double d = gauss() * 12 * t;
                    q.ax += d;
                    q.ay -= d;
                    break;
                }
                default: { // a big turn plus a move (escapes dead ends)
                    double d = gauss() * 60 * t;
                    q.ax += d;
                    q.ay += d;
                    q.x += gauss() * T.cell * 2 * t;
                    q.y += gauss() * T.cell * 2 * t;
                    break;
                }
            }
            double sc = score(eval(q));
            double temp = t0 * (1.0 - frac);
            if (sc >= cur || (temp > 0 && sc > -1e17 && uni() < std::exp((sc - cur) / temp))) {
                p = q;
                cur = sc;
                if (sc > bestScore) {
                    bestScore = sc;
                    best = q;
                }
            }
        }
        return best;
    }

    // Distance of uncovered inside cells to everything else (where to put the next shape).
    std::vector<float> openDistance() const {
        std::vector<uint8_t> open(cover.size());
        for (size_t k = 0; k < open.size(); ++k) open[k] = (T.inside[k] && cover[k] == 0) ? 1 : 0;
        return chamfer(open, T.W, T.H, true);
    }

    bool insideCell(int i, int j) const {
        return i >= 0 && j >= 0 && i < T.W && j < T.H && T.inside[static_cast<size_t>(j) * T.W + i];
    }

    // A starting shape around an open spot: oriented along the local stroke,
    // as long as the stroke runs and as thick as the spot.
    Placed seedShape(int si, int sj, float r) {
        int const W = T.W;
        int R = std::max(3, static_cast<int>(std::ceil(r * 3)));
        double mx = 0, my = 0, n = 0;
        for (int j = sj - R; j <= sj + R; ++j) {
            for (int i = si - R; i <= si + R; ++i) {
                if (!insideCell(i, j) || cover[static_cast<size_t>(j) * W + i]) continue;
                mx += i;
                my += j;
                n += 1;
            }
        }
        double theta = 0;
        if (n > 2) {
            mx /= n;
            my /= n;
            double sxx = 0, syy = 0, sxy = 0;
            for (int j = sj - R; j <= sj + R; ++j) {
                for (int i = si - R; i <= si + R; ++i) {
                    if (!insideCell(i, j) || cover[static_cast<size_t>(j) * W + i]) continue;
                    sxx += (i - mx) * (i - mx);
                    syy += (j - my) * (j - my);
                    sxy += (i - mx) * (j - my);
                }
            }
            theta = 0.5 * std::atan2(2 * sxy, sxx - syy);
        }
        if (uni() < 0.25) theta = uni() * PI;
        double dx = std::cos(theta), dy = std::sin(theta);
        auto run = [&](double sign) {
            double t = 0;
            while (t < 4 * T.W + 4 * T.H) {
                double nt = t + 0.5;
                int i = static_cast<int>(std::floor(si + 0.5 + sign * dx * nt));
                int j = static_cast<int>(std::floor(sj + 0.5 + sign * dy * nt));
                if (!insideCell(i, j)) break;
                t = nt;
            }
            return t;
        };
        double fwd = run(1.0), back = run(-1.0);
        double len = std::max(1.0, fwd + back) * T.cell;
        double mid = (fwd - back) / 2;
        Placed p;
        p.shape = static_cast<int>(rng() % L.size());
        auto const& m = L[p.shape];
        double nw = std::max(1e-6, m.w * m.px), nh = std::max(1e-6, m.h * m.px);
        p.x = T.ox + (si + 0.5 + dx * mid) * T.cell;
        p.y = T.oy + (sj + 0.5 + dy * mid) * T.cell;
        double thick = std::max(1.0, 2.0 * r) * T.cell;
        p.sx = len / nw * (0.6 + 0.5 * uni());
        p.sy = thick / nh * (0.8 + 0.5 * uni());
        p.ax = p.ay = -theta / DEG + (uni() < 0.5 ? 0 : 180);
        if (uni() < 0.3) p.ay += (uni() < 0.5 ? 180 : 0); // mirrored
        return p;
    }

    // keepCoverage: a tweak may cut spill but never uncover part of the letter
    // (the final polish runs after the coverage goal was reached).
    void polish(std::vector<Placed>& placed, int rounds, int iters, double step, bool keepCoverage = false) {
        for (int round = 0; round < rounds; ++round) {
            for (auto& p : placed) {
                add(p, -1);
                auto q = climb(p, iters, step);
                auto eq = eval(q), ep = eval(p);
                if (feasible(eq) && score(eq) > score(ep) && (!keepCoverage || !ep.valid || eq.gainCells >= ep.gainCells)) p = q;
                add(p, 1);
            }
        }
    }
};

// When the search stalls before the goal (the open parts left are slivers
// along the edges, corner tips, gaps between shapes), fill those patches one
// by one: shapes matched to each patch (or a piece of it), allowed to touch the
// ring of cells right outside the outline. Stops at the goal, the budget, or
// when nothing worth adding fits.
void fillGaps(Fitter& f, std::vector<Placed>& placed, Settings const& s, int goal) {
    Target const& target = f.T;
    if (static_cast<int>(placed.size()) >= s.maxShapes || f.coveredInside() >= goal) return;
    int const fillMin = std::max(2, static_cast<int>(std::ceil(0.0004 * f.insideTotal)));
    f.filling = true;
    f.spillW = std::min(s.spillWeight, 4.0);
    while (static_cast<int>(placed.size()) < s.maxShapes && f.coveredInside() < goal) {
        auto patches = f.openPatches();
        auto dist = f.openDistance();
        Placed best;
        double bestScore = 0; // must be a net improvement
        bool found = false;
        int tried = 0;
        for (auto const& patch : patches) {
            if (static_cast<int>(patch.size()) < fillMin || tried >= 6) break; // sorted biggest first
            ++tried;
            std::vector<Placed> cands = f.matchRegion(patch, 3);
            int deep = patch[0];
            for (int k : patch) {
                if (dist[k] > dist[deep]) deep = k;
            }
            int si = deep % target.W, sj = deep / target.W;
            for (double R : {3.0, 6.0, 12.0}) {
                auto part = f.regionAround(si, sj, std::max(R, dist[deep] * 2.5));
                if (static_cast<int>(part.size()) >= fillMin && part.size() < patch.size()) {
                    for (auto const& p : f.matchRegion(part, 2)) cands.push_back(p);
                }
            }
            cands.push_back(f.seedShape(si, sj, dist[deep]));
            for (auto p : cands) {
                p = f.climb(p, std::max(60, s.iterations / 2));
                auto e = f.eval(p);
                if (!f.feasible(e) || e.gainCells < fillMin) continue;
                double sc = f.score(e);
                if (sc > bestScore) {
                    bestScore = sc;
                    best = p;
                    found = true;
                }
            }
        }
        if (!found) break;
        f.add(best, 1);
        placed.push_back(best);
    }
    f.filling = false;
    f.spillW = s.spillWeight;
}

} // namespace

bool ShapeMask::at(double lx, double ly) const {
    double u = (lx - x0) / px, v = (ly - y0) / px;
    if (u < 0 || v < 0) return false;
    int i = static_cast<int>(u), j = static_cast<int>(v);
    if (i >= w || j >= h) return false;
    return bits[static_cast<size_t>(j) * w + i] != 0;
}

void placedCorners(Placed const& p, ShapeMask const& m, double out[8]) {
    double ca = std::cos(p.ax * DEG), sa = std::sin(p.ax * DEG);
    double cb = std::cos(p.ay * DEG), sb = std::sin(p.ay * DEG);
    double a11 = p.sx * ca, a21 = -p.sx * sa, a12 = p.sy * sb, a22 = p.sy * cb;
    double lx[2] = {m.x0, m.x0 + m.w * m.px}, ly[2] = {m.y0, m.y0 + m.h * m.px};
    int k = 0;
    for (double y : ly) {
        for (double x : lx) {
            out[k++] = p.x + a11 * x + a12 * y;
            out[k++] = p.y + a21 * x + a22 * y;
        }
    }
}

double thinStroke(Target const& t) {
    auto in = chamfer(t.inside, t.W, t.H, true);
    auto width = strokeWidth(t, in);
    std::vector<float> ws;
    for (size_t k = 0; k < width.size(); ++k) {
        if (t.inside[k]) ws.push_back(width[k]);
    }
    if (ws.empty()) return 0;
    size_t at = ws.size() / 10; // the thinnest 10% of the ink
    std::nth_element(ws.begin(), ws.begin() + at, ws.end());
    return ws[at] * t.cell;
}

std::vector<Placed> fitShapes(Target const& target, std::vector<ShapeMask> const& library, Settings const& s, Stats* stats,
                              Target const* fine) {
    std::vector<Placed> placed;
    if (library.empty() || target.W <= 0 || target.H <= 0 || s.maxShapes <= 0) return placed;
    Fitter f(target, library, s);
    if (f.insideTotal == 0) return placed;
    int const minGain = std::max(2, static_cast<int>(std::ceil(s.minGain * f.insideTotal)));
    int const goal = static_cast<int>(std::ceil(s.coverage * f.insideTotal));

    // Adds shapes one by one until the goal, the budget, or nothing worth adding.
    auto greedy = [&] {
        while (static_cast<int>(placed.size()) < s.maxShapes && f.coveredInside() < goal) {
            auto dist = f.openDistance();
            std::vector<int> order;
            for (size_t k = 0; k < dist.size(); ++k) {
                if (dist[k] > 0) order.push_back(static_cast<int>(k));
            }
            if (order.empty()) break;
            // deepest open spots first; thin parts get a boost so hairlines get seeds too
            std::vector<float> key(dist.size(), 0.f);
            for (int k : order) key[k] = dist[k] * (0.5f + 0.5f * f.weight[k]);
            std::sort(order.begin(), order.end(), [&](int a, int b) { return key[a] > key[b]; });
            size_t top = std::max<size_t>(1, std::min<size_t>(order.size(), std::max<size_t>(6, order.size() / 6)));

            Placed best;
            double bestScore = -1e18;
            Eval bestEval;
            auto consider = [&](Placed p) {
                p = f.climb(p, s.iterations);
                auto e = f.eval(p);
                if (!f.feasible(e)) return;
                double sc = f.score(e);
                if (sc > bestScore) {
                    bestScore = sc;
                    best = p;
                    bestEval = e;
                }
            };
            for (int c = 0; c < s.candidates; ++c) {
                size_t pick = f.uni() < 0.75 ? static_cast<size_t>(f.rng() % top) : static_cast<size_t>(f.rng() % order.size());
                int cell = order[pick];
                int si = cell % target.W, sj = cell / target.W;
                if (c % 2 == 0) {
                    // a shape matched to the overall outline of the open area around the
                    // seed (small, medium or large area), then fine-tuned
                    static constexpr double SIZES[] = {2.5, 5.0, 10.0};
                    double R = std::max(3.0, dist[cell] * SIZES[(c / 2) % 3]);
                    for (auto const& p : f.matchRegion(f.regionAround(si, sj, R), 2)) consider(p);
                }
                else {
                    consider(f.seedShape(si, sj, dist[cell]));
                }
            }
            if (bestScore <= -1e17 || bestEval.gainCells < minGain) break;
            f.add(best, 1);
            placed.push_back(best);
        }
    };

    // Drops shapes that barely add anything on their own (smallest first).
    auto prune = [&] {
        for (bool changed = true; changed;) {
            changed = false;
            int worst = -1, worstUnique = std::numeric_limits<int>::max();
            for (size_t k = 0; k < placed.size(); ++k) {
                int unique = 0;
                f.forCells(placed[k], [&](int idx) {
                    if (target.inside[idx] && f.cover[idx] == 1) ++unique;
                });
                if (unique < worstUnique) {
                    worstUnique = unique;
                    worst = static_cast<int>(k);
                }
            }
            if (worst >= 0 && worstUnique < minGain) {
                f.add(placed[worst], -1);
                placed.erase(placed.begin() + worst);
                changed = true;
            }
        }
    };

    // Replaces one pair of neighbouring shapes with a single shape matched to
    // what they covered, if almost nothing is lost. Returns true if it merged.
    int const mergeLoss = std::max(2, static_cast<int>(f.insideTotal * (0.002 + 0.25 * (1.0 - s.coverage))));
    auto mergeOnce = [&] {
        size_t const n = placed.size();
        std::vector<double> bx0(n), bx1(n), by0(n), by1(n);
        for (size_t k = 0; k < n; ++k) {
            double c[8];
            placedCorners(placed[k], library[placed[k].shape], c);
            bx0[k] = std::min({c[0], c[2], c[4], c[6]}) - target.cell;
            bx1[k] = std::max({c[0], c[2], c[4], c[6]}) + target.cell;
            by0[k] = std::min({c[1], c[3], c[5], c[7]}) - target.cell;
            by1[k] = std::max({c[1], c[3], c[5], c[7]}) + target.cell;
        }
        std::vector<uint8_t> mark(f.cover.size(), 0);
        for (size_t i = 0; i < n; ++i) {
            for (size_t j = i + 1; j < n; ++j) {
                if (bx0[i] > bx1[j] || bx0[j] > bx1[i] || by0[i] > by1[j] || by0[j] > by1[i]) continue;
                int before = f.coveredInside();
                f.add(placed[i], -1);
                f.add(placed[j], -1);
                std::vector<int> region;
                auto collect = [&](int idx) {
                    if (target.inside[idx] && f.cover[idx] == 0 && !mark[idx]) {
                        mark[idx] = 1;
                        region.push_back(idx);
                    }
                };
                f.forCells(placed[i], collect);
                f.forCells(placed[j], collect);
                for (int idx : region) mark[idx] = 0;
                Placed best;
                double bestScore = -1e18;
                for (auto p : f.matchRegion(region, 3)) {
                    p = f.climb(p, s.iterations);
                    auto e = f.eval(p);
                    if (f.feasible(e) && f.score(e) > bestScore) {
                        bestScore = f.score(e);
                        best = p;
                    }
                }
                if (bestScore > -1e17) {
                    f.add(best, 1);
                    // never merge below the coverage goal (beyond a couple of cells): that
                    // made every high accuracy end up like a lower one
                    int const allowed = std::min(mergeLoss, std::max(2, before - goal));
                    if (f.coveredInside() >= before - allowed) {
                        placed[i] = best;
                        placed.erase(placed.begin() + static_cast<std::ptrdiff_t>(j));
                        return true;
                    }
                    f.add(best, -1);
                }
                f.add(placed[i], 1);
                f.add(placed[j], 1);
            }
        }
        return false;
    };

    // A few rounds: fill, polish, merge, prune, then use any budget freed up.
    for (int round = 0; round < 3; ++round) {
        size_t countBefore = placed.size();
        int coveredBefore = f.coveredInside();
        greedy();
        f.polish(placed, 2, s.iterations / 2, 1.0);
        if (s.merge) {
            for (int k = 0; k < 60 && mergeOnce(); ++k) {}
        }
        prune();
        if (static_cast<int>(placed.size()) >= s.maxShapes || f.coveredInside() >= goal) break;
        if (round > 0 && placed.size() == countBefore && f.coveredInside() <= coveredBefore) break; // stuck
    }

    // The search above stops when no shape fits cleanly any more: fill what's left.
    fillGaps(f, placed, s, goal);

    // Edge polish on the finer grid: small moves only, so edges line up exactly.
    // It may cut spill but never uncover anything (it used to shrink shapes away
    // from every edge after the goal was checked). Then whatever is still open on
    // the fine grid (e.g. the half-cell bands along the edges the coarse grid
    // can't see) is filled there, up to the same goal.
    if (fine && fine->W > 0 && fine->H > 0) {
        Settings fs = s;
        fs.maxOutside = s.maxOutside * (target.cell / fine->cell); // same distance in letter units
        fs.ringSpillCost = 0.08; // a fine cell touching the outline is a sliver of a GD unit
        fs.maxRingSpill = 0.15;
        Fitter g(*fine, library, fs);
        for (auto const& p : placed) g.add(p, 1);
        g.polish(placed, 2, std::max(60, s.iterations / 2), 0.35, true);
        fillGaps(g, placed, fs, static_cast<int>(std::ceil(s.coverage * g.insideTotal)));
        if (stats) {
            int in = 0, out = 0;
            for (size_t k = 0; k < g.cover.size(); ++k) {
                if (g.cover[k] > 0) {
                    if (fine->inside[k]) ++in;
                    else ++out;
                }
            }
            stats->coverage = g.insideTotal ? static_cast<double>(in) / g.insideTotal : 0;
            stats->spill = g.insideTotal ? static_cast<double>(out) / g.insideTotal : 0;
        }
        return placed;
    }

    if (stats) {
        int in = 0, out = 0;
        for (size_t k = 0; k < f.cover.size(); ++k) {
            if (f.cover[k] > 0) {
                if (target.inside[k]) ++in;
                else ++out;
            }
        }
        stats->coverage = static_cast<double>(in) / f.insideTotal;
        stats->spill = static_cast<double>(out) / f.insideTotal;
    }
    return placed;
}

} // namespace cgd::fit
