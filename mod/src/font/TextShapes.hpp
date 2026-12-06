#pragma once

// Turns filled outlines (font glyphs) into few GD-friendly pieces:
// rectangles (a stretched solid square) and right triangles whose legs run
// along x and y (a stretched, flipped solid slope). Pure C++, so
// tests/cpp/test_text.cpp checks it outside the game.
//
// How: the outline is sampled on a grid (`cell` outline units, `samples`^2
// samples per cell). Pixel mode covers cells that are at least half inside with
// as few overlapping rectangles as possible. Smooth mode covers only the cells
// that are fully inside, stretches those rectangles out to the exact
// horizontal/vertical edges, adds a right triangle along each slanted edge
// (split until it fits inside the outline), then fills what's left.

#include <cstdint>
#include <vector>

namespace cgd::text {

struct Pt {
    double x = 0, y = 0;
};

// A closed polygon (the last point connects back to the first). Contours are
// filled with the nonzero winding rule, like TrueType/OpenType outlines.
using Contour = std::vector<Pt>;

struct Piece {
    bool tri = false;                       // false = rectangle
    double x0 = 0, y0 = 0, x1 = 0, y1 = 0;  // bounding box (x0 < x1, y0 < y1)
    // Triangles: the corner with the right angle: 0 bottom-left, 1 bottom-right, 2 top-left, 3 top-right.
    int corner = 0;
};

struct Options {
    double cell = 1.0;   // grid size in outline units (smaller = finer and more pieces)
    bool smooth = true;  // triangles along slanted edges instead of steps
    int samples = 4;     // coverage samples per cell side (2-8)
};

std::vector<Piece> decompose(std::vector<Contour> const& contours, Options const& opt);

// Curve flattening: appends points after p0 (up to and including the end
// point), at most `tol` outline units away from the curve.
void appendQuad(Contour& out, Pt p0, Pt p1, Pt p2, double tol);
void appendCubic(Contour& out, Pt p0, Pt p1, Pt p2, Pt p3, double tol);

// Which cell centers of a W x H grid (cell (i, j) spans ox + i*cell ...) are
// inside the outline. Row 0 = bottom.
std::vector<uint8_t> rasterize(std::vector<Contour> const& contours, double ox, double oy, double cell, int W, int H);

// Nonzero-winding point test.
bool insideOutline(std::vector<Contour> const& contours, double x, double y);

// Is (x, y) inside the piece?
bool insidePiece(Piece const& p, double x, double y);

} // namespace cgd::text
