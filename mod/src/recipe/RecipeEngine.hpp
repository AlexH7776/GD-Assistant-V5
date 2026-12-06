#pragma once

// Recipe tools engine: C++ port of helper/recipe_engine.py.
// Pure C++ + matjson so it can be unit-tested outside the game
// (tests/cpp/test_recipe.cpp runs tests/recipe_vectors.json against it).

#include <matjson.hpp>

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cgd {

// Ordered GD object properties (key -> value), e.g. "1,8,2,45,3,15"
class Props {
public:
    std::vector<std::pair<std::string, std::string>> items;

    std::string const* get(std::string_view key) const;
    void set(std::string const& key, std::string value);
    void erase(std::string_view key);
    bool has(std::string_view key) const { return get(key) != nullptr; }
};

Props parseObjectString(std::string_view str);
std::string serializeObject(Props const& props);
bool isNumeric(std::string_view s);
bool parseNumber(std::string_view s, double& out);
std::string formatNumber(double x); // throws std::runtime_error for NaN/inf

struct SelectedObject {
    int uid = 0;
    Props props;
};

struct Limits {
    long long maxOps = 200000;
    long long maxNew = 20000;
    long long maxRepeat = 100000;
};

struct RunResult {
    std::vector<int> remove;
    std::vector<std::pair<int, std::string>> replace; // uid, data
    std::vector<std::pair<int, std::string>> add;     // ref (negative), data
    std::vector<int> select;
};

struct ParamInfo {
    std::string id;
    std::string label;
    std::string type; // number | int | bool | text | group
    matjson::Value defaultValue;
    bool hasMin = false, hasMax = false;
    double min = 0, max = 0;
    int count = 1;                 // group params: how many adjacent free groups "Next free" finds
    std::string buttonLabel;       // script tools: a button next to the field...
    std::string buttonCall;        // ...that calls this Lua function
    bool slider = false;           // number/int params with min and max: show a slider under the field
    bool autoFree = false;         // group params: fill in the next free group(s) when the popup opens
    std::string picker;            // text params: "font" adds a font list button
};

struct CompiledRecipe; // opaque

constexpr size_t MAX_SCRIPT = 100000;

struct Recipe {
    std::string id, name, label, description, selection, color;
    int icon = 0;
    // Where its buttons go: "edit_tab" (Edit tab pages), "side_menu" (by Copy/Paste on the right).
    std::vector<std::string> placement{"edit_tab"};
    bool placedIn(std::string_view where) const {
        for (auto const& p : placement) if (p == where) return true;
        return false;
    }
    float popupScale = 1.f;                 // size of its settings popup (0.4-1.5)
    std::vector<ParamInfo> params;
    std::string script;                     // Lua source for script tools (no `run` then)
    matjson::Value json;                    // the original recipe JSON
    std::shared_ptr<CompiledRecipe> compiled;
};

// Validates + compiles. On failure returns false and sets `error`.
bool compileRecipe(matjson::Value const& json, Recipe& out, std::string& error);

// A tool's parameter values, checked and clamped like for a run (bool params
// become true/false). Used for script tools.
matjson::Value scriptParams(Recipe const& recipe, matjson::Value const& given);

// Runs a compiled recipe. On failure returns false and sets `error`.
bool runRecipe(
    Recipe const& recipe,
    matjson::Value const& params,
    std::vector<SelectedObject> const& selection,
    std::map<std::string, double> const& view,
    Limits const& limits,
    uint64_t seed,
    RunResult& out,
    std::string& error
);

} // namespace cgd
