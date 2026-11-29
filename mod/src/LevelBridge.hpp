#pragma once

// Reading the level for Claude / tools, and applying their changes.

#include "recipe/RecipeEngine.hpp"

#include <Geode/Geode.hpp>

#include <map>
#include <optional>
#include <string>
#include <vector>

namespace cgd::bridge {

// A set of changes in level-string terms (see helper/gdlevel.py).
struct Edits {
    std::vector<int> remove;                          // uids to delete
    std::vector<std::pair<int, std::string>> replace; // uid -> new save string (delete + re-create)
    std::vector<std::pair<int, std::string>> add;     // temp ref -> save string
    std::optional<std::vector<int>> select;           // uids / refs to select afterwards
    std::optional<cocos2d::CCPoint> focus;            // level-string coordinates

    bool empty() const { return remove.empty() && replace.empty() && add.empty(); }
    static Edits fromJson(matjson::Value const& json);
    static Edits fromRun(RunResult const& run);
};

struct ApplyStats {
    int added = 0, changed = 0, removed = 0;
    std::string summary() const;
};

// Everything the helper needs to know about the open level.
matjson::Value snapshot(LevelEditorLayer* lel);

// Add this to an object's node position (in the object layer) to get its
// level-string x/y.
cocos2d::CCPoint levelOffset(LevelEditorLayer* lel);

// The visible area in level-string coordinates (+ ground_y).
std::map<std::string, double> viewInfo(LevelEditorLayer* lel);

// Selected objects, parsed.
std::vector<SelectedObject> selection(LevelEditorLayer* lel);

// The game's object catalog (object id -> sprite frame name).
matjson::Value objectCatalog();

ApplyStats apply(LevelEditorLayer* lel, Edits const& edits, bool selectResults);

void focusCamera(LevelEditorLayer* lel, cocos2d::CCPoint levelPos);

} // namespace cgd::bridge
