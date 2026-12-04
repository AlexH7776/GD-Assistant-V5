#pragma once

#include <Geode/Geode.hpp>

namespace cgd {

// Lists the mod versions the helper backed up, with Restore buttons.
class VersionsPopup : public geode::Popup {
public:
    static void open();

protected:
    bool initVersions();
    void display(matjson::Value const& data);
    geode::ScrollLayer* m_scroll = nullptr;
    cocos2d::CCNode* m_header = nullptr;
};

} // namespace cgd
