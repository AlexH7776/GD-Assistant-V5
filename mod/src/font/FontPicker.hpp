#pragma once

#include <Geode/Geode.hpp>

#include <functional>
#include <string>
#include <vector>

namespace cgd {

// Lists the available fonts (installed + the mod's fonts folder) with a preview
// of each; picking one calls `onPick` with its name. Used by tool params with
// "picker": "font".
class FontPickerPopup : public geode::Popup {
public:
    static void open(std::string const& current, std::function<void(std::string const&)> onPick);

protected:
    bool initPicker(std::string const& current, std::function<void(std::string const&)> onPick);
    void rebuild();
    void renderPreviews(float dt);

    struct Row {
        size_t font = 0;
        cocos2d::CCNode* slot = nullptr; // where the preview goes (owned by the list)
    };
    geode::ScrollLayer* m_scroll = nullptr;
    std::string m_current;
    std::string m_filter;
    std::function<void(std::string const&)> m_onPick;
    std::vector<Row> m_rows;
    size_t m_nextPreview = 0;
};

} // namespace cgd
