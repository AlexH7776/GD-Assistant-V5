#pragma once

// Commands the helper sends while Claude works (see helper/live.py). They run
// on the game thread against the live editor.

#include <Geode/Geode.hpp>

#include <functional>
#include <map>
#include <string>
#include <unordered_set>
#include <vector>

namespace cgd::live {

struct ColorState {
    cocos2d::ccColor3B color;
    float opacity = 1.f;
    bool blending = false;
    int copyID = 0;
    int playerColor = 0;
};

// Everything one Claude reply changed, so it can be undone as a unit.
struct ChangeRecord {
    std::unordered_set<int> created;      // uids of objects Claude made (current uids)
    std::vector<std::pair<int, std::string>> removed; // (uid, save string) of objects Claude removed/replaced
    std::map<int, ColorState> colors;     // channel -> color before Claude changed it
    cocos2d::CCRect area;                 // bounding box of Claude's work (level coords)
    bool hasArea = false;

    bool empty() const { return created.empty() && removed.empty() && colors.empty(); }
};

struct Context {
    LevelEditorLayer* editor = nullptr;   // the editor the message was sent from
    short editorLayer = 0;                // the editor layer at send time (new objects go there)
    std::function<void(std::map<int, int> const&)> onRemap; // see revert()
};

// Runs one command; returns its result, or {"error": "..."}.
matjson::Value execute(std::string const& type, matjson::Value const& args, ChangeRecord& rec, Context const& ctx);

// Undoes a record in the open editor. Returns {"removed_new", "restored", "colors"}.
// Restored objects get new uids; `remap` (old uid -> new uid) lets older records
// keep pointing at them.
matjson::Value revert(ChangeRecord& rec, LevelEditorLayer* lel, std::map<int, int>* remap = nullptr);

// Applies a uid remap from revert() to an older record.
void remapRecord(ChangeRecord& rec, std::map<int, int> const& remap);

// Sets a color channel (start color) and refreshes the level's colors.
void setChannelColor(LevelEditorLayer* lel, int id, cocos2d::ccColor3B color, float opacity, bool blending);

} // namespace cgd::live
