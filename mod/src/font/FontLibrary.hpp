#pragma once

// Fonts for text made of objects: the fonts installed in Windows plus the
// mod's own fonts folder (users drop .ttf / .otf / .ttc files there).
// Outlines are read with stb_truetype (fetched by CMake) and cut into pieces
// by TextShapes.

#include <matjson.hpp>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace cgd::fonts {

struct FontEntry {
    std::string name;            // full name, e.g. "Arial Bold"
    std::filesystem::path path;
    int index = 0;               // font inside a .ttc collection
    bool custom = false;         // from the mod's fonts folder
    std::uintmax_t size = 0;     // file size in bytes
};

// All usable fonts, sorted by name (scanned once; `rescan` looks again).
std::vector<FontEntry> const& list(bool rescan = false);

// The folder for the user's own fonts (created if missing).
std::filesystem::path customFolder();
void openCustomFolder();

// By name, ignoring case: exact match, then the shortest name starting with it,
// then the shortest name containing it.
FontEntry const* find(std::string const& name);

// gd.fonts(): [{name, custom}]
matjson::Value fontList();

// gd.text_shapes{text, font, size, quality, smooth, spacing, line_spacing, align}
// -> {font, pieces = [{t = "r"|"t", x0, y0, x1, y1, c}], bounds, missing}.
// Throws std::runtime_error with a message for the user.
matjson::Value textShapes(matjson::Value const& request);

// gd.text_shapes{..., background = true} fits letters on a worker thread and
// answers {pending = true} until they're done. Calls `callback` on the main
// thread once no letters are being fitted anymore.
void whenIdle(std::function<void()> callback);

// White text on transparent, as RGBA rows from the top (for the font picker).
bool renderPreview(FontEntry const& font, std::string const& text, int heightPx, std::vector<std::uint8_t>& rgba,
                   int& w, int& h);

} // namespace cgd::fonts
