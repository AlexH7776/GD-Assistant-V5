#pragma once

#include <Geode/Geode.hpp>
#include <Geode/utils/async.hpp>
#include <Geode/utils/file.hpp>

namespace cgd {

class ChatPopup : public geode::Popup {
public:
    static ChatPopup* create();
    static void open();
    void refresh();

protected:
    bool initChat();
    void onSend();
    void onAttach();
    void onUndo();
    void onEffort();
    void onInputChanged(std::string const& value);
    ~ChatPopup() override;

    geode::ScrollLayer* m_scroll = nullptr;
    geode::TextInput* m_input = nullptr;
    cocos2d::CCLabelBMFont* m_statusLabel = nullptr;
    CCMenuItemSpriteExtra* m_sendBtn = nullptr;
    CCMenuItemSpriteExtra* m_stopBtn = nullptr;
    CCMenuItemSpriteExtra* m_attachBtn = nullptr;
    CCMenuItemSpriteExtra* m_undoBtn = nullptr;
    CCMenuItemSpriteExtra* m_effortBtn = nullptr;
    std::string m_lastInput;
    float m_attachMaxW = 100.f;
    CCMenuItemSpriteExtra* m_gotoBtn = nullptr;
    CCMenuItemSpriteExtra* m_clearAttachBtn = nullptr;
    cocos2d::CCLabelBMFont* m_attachLabel = nullptr;
    geode::async::TaskHolder<geode::utils::file::PickResult> m_pickTask;
    size_t m_shownLines = static_cast<size_t>(-1);
};

// Makes Claude's text safe for GD's bitmap fonts (ASCII punctuation, no markdown).
std::string displayText(std::string const& in);

} // namespace cgd
