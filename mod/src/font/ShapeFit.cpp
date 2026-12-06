#include "ShapeFit.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <random>

namespace cgd::fit {

namespace {

constexpr double PI = 3.14159265358979323846;
constexpr double DEG = PI / 180.0;

struct Eval {
    int gain = 0;   // uncovered inside cells it would cover
    int spill = 0;  // cells outside it would cover
    int cells = 0;  // all cells it covers
    bool valid = false;
};

struct Fitter {
    Target const& T;
    std::vector<ShapeMask> const& L;
    Settings const& S;
    std::vector<int> cover;  // shapes covering each cell
    int insideTotal = 0;
    std::mt19937 rng;

    Fitter(Target const& t, std::vector<ShapeMask> const& l, Settings const& s) : T(t), L(l), S(s), rng(s.seed) {
        cover.assign(static_cast<size_t>(T.W) * T.H, 0);
        for (auto v : T.inside) insideTotal += v ? 1 : 0;
    }

    double uni() { return std::uniform_real_distribution<double>(0.0, 1.0)(rng); }
    double gauss() { return std::normal_distribution<double>(0.0, 1.0)(rng); }

    // Calls fn(cellIndex) for every grid cell whose center is inside the
    // placed shape. Returns false if the shape is degenerate or leaves the grid.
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
        int i0 = static_cast<int>(std::floor((minx - T.ox) / T.cell)), i1 = static_cast<int>(std::floor((maxx - T.ox) / T.cell));
        int j0 = static_cast<int>(std::floor((miny - T.oy) / T.cell)), j1 = static_cast<int>(std::floor((maxy - T.oy) / T.cell));
        if (i0 < 0 || j0 < 0 || i1 >= T.W || j1 >= T.H) return false; // the grid has a margin: leaving it = spilling a lot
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
            if (!T.inside[idx]) ++e.spill;
            else if (cover[idx] == 0) ++e.gain;
        });
        return e;
    }

    double score(Eval const& e) const {
        if (!e.valid || e.cells == 0) return -1e18;
        return e.gain - S.spillWeight * e.spill;
    }

    bool feasible(Eval const& e) const {
        return e.valid && e.cells > 0 && e.spill <= S.maxSpill * e.cells + 1;
    }

    void add(Placed const& p, int delta) {
        forCells(p, [&](int idx) { cover[idx] += delta; });
    }

    // Hill climbing: random tweaks of one or two numbers, kept when not worse.
    Placed climb(Placed p, int iters) {
        double best = score(eval(p));
        for (int k = 0; k < iters; ++k) {
            double t = 0.12 + 0.88 * (1.0 - static_cast<double>(k) / iters);
            Placed q = p;
            switch (rng() % 7) {
                case 0: q.x += gauss() * T.cell * 3 * t; break;
                case 1: q.y += gauss() * T.cell * 3 * t; break;
                case 2: q.sx *= std::exp(gauss() * 0.25 * t); break;
                case 3: q.sy *= std::exp(gauss() * 0.25 * t); break;
                case 4: q.ax += gauss() * 20 * t; break;
                case 5: q.ay += gauss() * 20 * t; break;
                default: {
                    double d = gauss() * 20 * t; // turn the whole shape
                    q.ax += d;
                    q.ay += d;
                    break;
                }
            }
            double sc = score(eval(q));
            if (sc >= best) {
                best = sc;
                p = q;
            }
        }
        return p;
    }

    // Chamfer distance (in cells) of uncovered inside cells to everything else.
    std::vector<float> openDistance() const {
        int const W = T.W, H = T.H;
        std::vector<float> d(static_cast<size_t>(W) * H, 0.f);
        float const big = 1e9f;
        for (size_t k = 0; k < d.size(); ++k) d[k] = (T.inside[k] && cover[k] == 0) ? big : 0.f;
        auto relax = [&](int i, int j, int di, int dj, float w) {
            int a = i + di, b = j + dj;
            float other = (a < 0 || b < 0 || a >= W || b >= H) ? 0.f : d[static_cast<size_t>(b) * W + a];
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

    bool insideCell(int i, int j) const {
        return i >= 0 && j >= 0 && i < T.W && j < T.H && T.inside[static_cast<size_t>(j) * T.W + i];
    }

    // A starting shape around an open spot: oriented along the local stroke,
    // as long as the stroke runs and as thick as the spot.
    Placed seedShape(int si, int sj, float r) {
        int const W = T.W;
        // stroke direction: principal axis of the open cells nearby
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
        // how far the stroke runs along that direction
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
};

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

std::vector<Placed> fitShapes(Target const& target, std::vector<ShapeMask> const& library, Settings const& s, Stats* stats) {
    std::vector<Placed> placed;
    if (library.empty() || target.W <= 0 || target.H <= 0) return placed;
    Fitter f(target, library, s);
    if (f.insideTotal == 0) return placed;
    int const minGain = std::max(2, static_cast<int>(std::ceil(s.minGain * f.insideTotal)));

    auto coveredInside = [&] {
        int n = 0;
        for (size_t k = 0; k < f.cover.size(); ++k) n += (target.inside[k] && f.cover[k] > 0) ? 1 : 0;
        return n;
    };

    while (static_cast<int>(placed.size()) < s.maxShapes) {
        if (coveredInside() >= s.coverage * f.insideTotal) break;
        auto dist = f.openDistance();
        std::vector<int> order;
        for (size_t k = 0; k < dist.size(); ++k) {
            if (dist[k] > 0) order.push_back(static_cast<int>(k));
        }
        if (order.empty()) break;
        std::sort(order.begin(), order.end(), [&](int a, int b) { return dist[a] > dist[b]; });
        size_t top = std::max<size_t>(1, std::min<size_t>(order.size(), std::max<size_t>(6, order.size() / 6)));

        Placed best;
        double bestScore = -1e18;
        Eval bestEval;
        for (int c = 0; c < s.candidates; ++c) {
            // mostly the deepest open spots, sometimes anywhere open
            size_t pick = f.uni() < 0.75 ? static_cast<size_t>(f.rng() % top) : static_cast<size_t>(f.rng() % order.size());
            int cell = order[pick];
            auto p = f.seedShape(cell % target.W, cell / target.W, dist[cell]);
            p = f.climb(p, s.iterations);
            auto e = f.eval(p);
            if (!f.feasible(e)) continue;
            double sc = f.score(e);
            if (sc > bestScore) {
                bestScore = sc;
                best = p;
                bestEval = e;
            }
        }
        if (bestScore <= -1e17 || bestEval.gain < minGain) break;
        f.add(best, 1);
        placed.push_back(best);
    }

    // Polish: re-fit each shape against all the others.
    for (int round = 0; round < 2; ++round) {
        for (auto& p : placed) {
            f.add(p, -1);
            auto q = f.climb(p, s.iterations / 2);
            auto eq = f.eval(q), ep = f.eval(p);
            if (f.feasible(eq) && f.score(eq) > f.score(ep)) p = q;
            f.add(p, 1);
        }
    }
    // Drop shapes that barely add anything on their own (smallest first).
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
