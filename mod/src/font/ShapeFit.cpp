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
    int cells = 0;
    float maxOut = 0;      // how far (cells) past the outline it reaches
    bool valid = false;
};

struct Fitter {
    Target const& T;
    std::vector<ShapeMask> const& L;
    Settings const& S;
    std::vector<int> cover;      // shapes covering each cell
    std::vector<float> weight;   // inside cells: how much covering them is worth
    std::vector<float> outside;  // outside cells: distance past the outline (cells)
    int insideTotal = 0;
    std::mt19937 rng;

    Fitter(Target const& t, std::vector<ShapeMask> const& l, Settings const& s) : T(t), L(l), S(s), rng(s.seed) {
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
            if (!T.inside[idx]) {
                ++e.spill;
                float d = outside[idx];
                e.spillCost += 0.25 + 0.75 * std::min(d, 4.f); // a sliver along the edge is cheap, a spike isn't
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
        return e.gain - S.spillWeight * e.spillCost;
    }

    bool feasible(Eval const& e) const {
        return e.valid && e.cells > 0 && e.spill <= S.maxSpill * e.cells + 1 && e.maxOut <= S.maxOutside;
    }

    void add(Placed const& p, int delta) {
        forCells(p, [&](int idx) { cover[idx] += delta; });
    }

    // Hill climbing: random tweaks of one or two numbers, kept when not worse.
    // `step` scales the tweaks (small for polishing).
    Placed climb(Placed p, int iters, double step = 1.0) {
        double best = score(eval(p));
        for (int k = 0; k < iters; ++k) {
            double t = step * (0.12 + 0.88 * (1.0 - static_cast<double>(k) / iters));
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

    void polish(std::vector<Placed>& placed, int rounds, int iters, double step) {
        for (int round = 0; round < rounds; ++round) {
            for (auto& p : placed) {
                add(p, -1);
                auto q = climb(p, iters, step);
                auto eq = eval(q), ep = eval(p);
                if (feasible(eq) && score(eq) > score(ep)) p = q;
                add(p, 1);
            }
        }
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
        // deepest open spots first; thin parts get a boost so hairlines get seeds too
        std::vector<float> key(dist.size(), 0.f);
        for (int k : order) key[k] = dist[k] * (0.5f + 0.5f * f.weight[k]);
        std::sort(order.begin(), order.end(), [&](int a, int b) { return key[a] > key[b]; });
        size_t top = std::max<size_t>(1, std::min<size_t>(order.size(), std::max<size_t>(6, order.size() / 6)));

        Placed best;
        double bestScore = -1e18;
        Eval bestEval;
        for (int c = 0; c < s.candidates; ++c) {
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
        if (bestScore <= -1e17 || bestEval.gainCells < minGain) break;
        f.add(best, 1);
        placed.push_back(best);
    }

    // Polish: re-fit each shape against all the others.
    f.polish(placed, 2, s.iterations / 2, 1.0);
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

    // Edge polish on the finer grid: small moves only, so edges line up exactly.
    Target const& last = fine && fine->W > 0 && fine->H > 0 ? *fine : target;
    if (&last != &target) {
        Settings fs = s;
        fs.maxOutside = s.maxOutside * (target.cell / fine->cell); // same distance in letter units
        Fitter g(*fine, library, fs);
        for (auto const& p : placed) g.add(p, 1);
        g.polish(placed, 2, std::max(60, s.iterations / 2), 0.35);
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
