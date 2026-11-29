#pragma once

// Saved recipe tools (the buttons Claude creates). Stored in the mod's save
// folder as tools.json so they survive restarts and can be backed up/shared.

#include "recipe/RecipeEngine.hpp"

#include <functional>
#include <string>
#include <vector>

namespace cgd {

class ToolStore {
public:
    static ToolStore& get();

    void load();
    std::vector<Recipe> const& tools() const { return m_tools; }
    Recipe const* find(std::string const& id) const;

    // Adds or replaces a tool. Returns an error message, or "" on success.
    std::string upsert(matjson::Value const& json);
    bool remove(std::string const& id);

    matjson::Value toJson() const;

    // Remembered parameter values for a tool's popup.
    matjson::Value lastParams(std::string const& id) const;
    void setLastParams(std::string const& id, matjson::Value params);

private:
    ToolStore() = default;
    void save() const;
    std::vector<Recipe> m_tools;
    bool m_loaded = false;
};

} // namespace cgd
