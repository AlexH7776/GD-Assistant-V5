#pragma once

#include "recipe/RecipeEngine.hpp"

#include <Geode/Geode.hpp>

namespace cgd {

// Lists saved tools with Run / Delete.
class ToolsPopup : public geode::Popup {
public:
    static void open();
    void rebuild();

protected:
    bool initTools();
    geode::ScrollLayer* m_scroll = nullptr;
};

// Asks for a tool's parameters, then runs it.
class ToolParamsPopup : public geode::Popup {
public:
    static void open(Recipe const& recipe);

protected:
    bool initParams(Recipe const& recipe);
    void onRun();
    void onNextFree(std::string const& id, int count);
    void onPickFont(std::string const& id);
    void onPickColor(std::string const& id);
    void updateSwatch(std::string const& id);
    void onScriptButton(std::string const& call);
    matjson::Value currentParams() const;
    void setParam(std::string const& id, matjson::Value const& value);
    std::string m_toolId;
    std::vector<std::pair<std::string, geode::TextInput*>> m_inputs;
    std::vector<std::pair<std::string, CCMenuItemToggler*>> m_toggles;
    // color fields (text params whose default is "#rrggbb"): a swatch of the typed color
    std::vector<std::pair<std::string, cocos2d::CCLayerColor*>> m_swatches;
};

// Runs a tool: opens the parameter popup if it has params, otherwise runs now.
void startTool(std::string const& toolId);
// Runs a tool immediately with the given params.
void runToolNow(Recipe const& recipe, matjson::Value const& params);

// Button for the editor's Edit tab.
CCMenuItemSpriteExtra* createToolButton(Recipe const& recipe);

} // namespace cgd
