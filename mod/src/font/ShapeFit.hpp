#pragma once

// Search-based fitting of GD objects to a filled shape ("text made of
// objects", fit mode). Like the "Primitive" image approximator: try shapes
// from a library (any object's silhouette), each stretched, skewed and
// rotated like GD can (scale x/y + separate X/Y axis angles = any linear map),
// hill-climb their numbers to cover as much uncovered inside as possible while
// spilling outside as little as possible, keep the best, repeat. Then polish
// and drop shapes that barely add anything. Pure C++: tests/cpp/test_fit.cpp.

#include <cstdint>
#include <vector>

namespace cgd::fit {

// One GD object's silhouette at scale 1, in local units (GD units relative to
// the object's position, y up).
struct ShapeMask {
    int id = 0;
    int w = 0, h = 0;             // pixels
    double x0 = 0, y0 = 0;        // local position of the bottom-left corner of pixel (0, 0)
    double px = 1;                // local units per pixel
    std::vector<uint8_t> bits;    // w * h, row 0 = bottom

    bool at(double lx, double ly) const;
};

// What to cover: cells of a grid; cell (i, j) spans [ox + i*cell, ox + (i+1)*cell) x [oy + j*cell, ...).
struct Target {
    int W = 0, H = 0;
    double ox = 0, oy = 0, cell = 1;
    std::vector<uint8_t> inside;  // W * H, row 0 = bottom
};

// A placed object, in target units. Its local +x axis maps to
// sx * (cos ax, -sin ax) and +y to sy * (sin ay, cos ay); angles in degrees,
// clockwise, exactly GD's keys 132 (ax) and 131 (ay); scales are target units
// per GD unit.
struct Placed {
    int shape = 0;  // index into the library
    double x = 0, y = 0, sx = 1, sy = 1, ax = 0, ay = 0;
};

struct Settings {
    double coverage = 0.95;    // stop once this share of the inside is covered
    double spillWeight = 6;    // score penalty per covered cell outside (more the farther out it is)
    double maxSpill = 0.04;    // a shape may have at most this share of its cells outside
    double maxOutside = 1.5;   // ...and may stick out at most this many cells past the outline
    int candidates = 24;       // tried per added shape
    int iterations = 250;      // hill-climb steps per candidate
    int maxShapes = 60;        // object budget for this outline
    double minGain = 0.004;    // stop when the best shape adds less than this share of the inside
    double ringSpillCost = -1; // >= 0: spill cost of a cell touching the outline (else like any spill cell)
    double maxRingSpill = -1;  // >= 0: cells touching the outline don't count toward maxSpill, but
                               // may be at most this share of a shape's cells
    bool merge = true;         // try replacing neighbouring pairs with one shape
    uint32_t seed = 1;
};

struct Stats {
    double coverage = 0;  // covered inside / inside
    double spill = 0;     // covered outside / inside
};

// Covering thin parts counts more (up to 3x) than thick ones, since a missing
// hairline shows more than a slightly fat stroke. `fine`: the same outline on a
// finer grid (same origin/area); if given, every shape is polished against it
// at the end, which smooths the edges.
std::vector<Placed> fitShapes(Target const& target, std::vector<ShapeMask> const& library, Settings const& settings,
                              Stats* stats = nullptr, Target const* fine = nullptr);

// The width of the thin strokes (a low percentile of stroke widths), in target
// units; 0 if there's nothing inside.
double thinStroke(Target const& target);

// Corners of the placed object's local bounding box, in target units (4 x/y pairs).
void placedCorners(Placed const& p, ShapeMask const& m, double out[8]);

} // namespace cgd::fit
