#pragma once

// Lua script tools: a sandboxed Lua 5.4 with a `gd` library for reading and
// changing the level. Pure C++ (+ Lua + matjson), so it's tested outside the
// game (tests/cpp/test_script.cpp). The game side (GameHost.cpp) provides the
// level through `Host` and applies the result.
//
// Scripts never change the level directly: every change is staged and handed
// back in `Result`, so a whole script run is one undo step (tool buttons) or
// one "Undo Claude" entry (Claude's run_script). Reads see the staged changes.
//
// The `gd` library (documented for Claude in helper/system_prompt.md):
//   gd.objects{region=, ids=, id=, group=, selected=, limit=} -> list of objects
//   gd.selected()            gd.get(uid)           gd.view()
//   gd.add(obj) -> uid        gd.update(obj)        gd.remove(uid | obj)
//   gd.used_groups() -> set   gd.free_group(count?, start?) -> first of `count` adjacent free groups
//   gd.select{uids}           gd.color(id)          gd.set_color(id, {r,g,b,opacity,blending})
//   gd.notify(text)           gd.params             print(...)
//   gd.fonts() -> {{name, custom}}   gd.text_shapes{text, font, size, quality, smooth, spacing, ...}
// An object is a table: uid, id, x, y, selected, props (raw key -> string) and
// friendly fields for the keys it has (rotation, scale, groups = {..}, color1, ...).

#include <matjson.hpp>

#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace cgd::script {

struct HostObject {
    int uid = 0;
    std::string data;   // GD save string
    bool selected = false;
};

struct ColorInfo {
    int r = 255, g = 255, b = 255;
    double opacity = 1.0;
    bool blending = false;
};

class Host {
public:
    virtual ~Host() = default;
    // Every object in the level (called at most once per run, lazily).
    virtual std::vector<HostObject> objects() = 0;
    // min_x, max_x, min_y, max_y, cx, cy, ground_y of the user's view.
    virtual std::map<std::string, double> view() = 0;
    virtual std::optional<ColorInfo> color(int id) = 0;
    // Text made of objects (gd.fonts / gd.text_shapes, see fonts/FontLibrary.hpp).
    // Only the game has fonts; elsewhere these say so.
    virtual matjson::Value fonts() { return matjson::Value::array(); }
    virtual matjson::Value textShapes(matjson::Value const& request) {
        (void)request;
        throw std::runtime_error("fonts aren't available here");
    }
};

struct Options {
    long long maxInstructions = 300'000'000;   // stops runaway loops (a few seconds)
    size_t maxMemory = 256u << 20;
    long long maxNew = 20000;                  // objects a run may add
    // "" runs the chunk as the script body. Any other name loads the chunk
    // (which should only define functions) and calls that function with params.
    std::string entry;
    matjson::Value params = matjson::Value::object();
    // Claude's ids for objects it replaced earlier in a message (old uid -> current uid).
    std::map<int, int> aliases;
    // Tool buttons: what the previous run passed to gd.rerun_when_ready (gd.rerun_data), or null.
    matjson::Value rerunData;
};

struct Result {
    bool ok = false;
    std::string error;
    std::vector<int> remove;                              // existing uids
    std::vector<std::pair<int, std::string>> replace;     // existing uid -> new data
    std::vector<std::pair<int, std::string>> add;         // ref (negative) -> data
    std::optional<std::vector<int>> select;               // uids / refs
    std::vector<std::pair<int, ColorInfo>> colors;        // channel -> new color
    std::vector<std::string> notifications;
    std::string output;                                   // print() output
    matjson::Value returned;                              // the script's return value
    std::optional<matjson::Value> rerun;                  // gd.rerun_when_ready(data): run the tool again later

    bool changesLevel() const { return !remove.empty() || !replace.empty() || !add.empty() || !colors.empty(); }
};

Result run(std::string const& source, std::string const& chunkName, Host& host, Options const& options);

// Only checks that the source compiles (no host needed).
std::string checkSyntax(std::string const& source, std::string const& chunkName);

} // namespace cgd::script
