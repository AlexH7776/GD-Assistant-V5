#pragma once

// Claude's camera: draws parts of the level (or object previews) into an
// image without touching the user's view. Uses GD's own
// EditorUI::spriteFromObjectString, the same thing that draws saved custom
// objects, on copies of the objects.

#include "font/ShapeFit.hpp"

#include <Geode/Geode.hpp>

#include <optional>
#include <string>
#include <vector>

namespace cgd::render {

// region is in level-string coordinates. Returns {"image", "mime", "region", ...}
// or {"error": "..."}.
// method: "auto" (editor camera, falling back to copies; follows the "camera"
// setting), "editor" or "copies". colorsAtX: where the player is for color
// triggers (editor camera only; default: the region's center).
matjson::Value level(LevelEditorLayer* lel, double minX, double maxX, double minY, double maxY, int widthPx, bool grid,
                     std::string const& method = "auto", std::optional<double> colorsAtX = std::nullopt);

// A labeled sheet showing what each object ID looks like.
matjson::Value preview(LevelEditorLayer* lel, std::vector<int> const& ids, int columns);

// The silhouette of one object at scale 1 (centered on its position), for
// fitting objects to text. `res` = image size in pixels.
bool objectMask(LevelEditorLayer* lel, int id, int res, fit::ShapeMask& out);

// A screenshot of the editor's interface as the user sees it (level + EditorUI),
// in screen points. Popups (like the chat) are hidden unless `popups`. Optional
// grid (every 10 points, labels every 50) and outlined, labeled boxes (`marks`,
// screen rects).
matjson::Value editorUI(LevelEditorLayer* lel, int widthPx, bool grid, bool popups,
                        std::vector<std::pair<std::string, cocos2d::CCRect>> const& marks);

} // namespace cgd::render
