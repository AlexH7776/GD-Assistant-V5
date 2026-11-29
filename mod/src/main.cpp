// Build Assistant: chat with Claude in the Geometry Dash editor.
//
// - A chat button in the editor's top-right menu opens the chat popup.
// - Messages go to the helper app (helper/claude_gd_helper.py), which runs
//   Claude Code with your own account. While Claude works, the helper sends
//   commands back (read/change objects, render a view, colors) that the mod
//   runs live on the open level (LiveOps.cpp, Render.cpp).
// - Tools Claude creates are saved recipes that show up as buttons in the
//   Edit tab and in the chat's Tools list.

#include "ChatPopup.hpp"
#include "Session.hpp"
#include "ToolStore.hpp"
#include "ToolsUI.hpp"

#include <Geode/Geode.hpp>
#include <Geode/modify/EditorUI.hpp>

using namespace geode::prelude;
using namespace cgd;

class $modify(AssistantEditorUI, EditorUI) {
    struct Fields {
        std::vector<Ref<CCMenuItemSpriteExtra>> toolButtons;
    };

    bool init(LevelEditorLayer* editorLayer) {
        if (!EditorUI::init(editorLayer)) return false;
        this->addChatButton();
        Session::get().onEditorOpened(editorLayer);
        return true;
    }

    void createMoveMenu() {
        EditorUI::createMoveMenu();
        // A new Edit tab bar was just built; our old buttons went with the old one.
        m_fields->toolButtons.clear();
        this->addToolButtons(false);
    }

    void addChatButton() {
        CCNode* spr = nullptr;
        if (auto icon = CircleButtonSprite::createWithSprite("chat-icon.png"_spr, 1.f, CircleBaseColor::DarkPurple, CircleBaseSize::Small)) {
            spr = icon;
        }
        else {
            auto label = CCLabelBMFont::create("AI", "bigFont.fnt");
            spr = CircleButtonSprite::create(label, CircleBaseColor::DarkPurple, CircleBaseSize::Small);
        }
        spr->setScale(.85f);
        auto btn = CCMenuItemExt::createSpriteExtra(spr, [](CCMenuItemSpriteExtra*) { ChatPopup::open(); });
        btn->setID("chat-button"_spr);

        if (auto menu = this->getChildByID("settings-menu")) {
            menu->addChild(btn);
            menu->updateLayout();
            return;
        }
        // Fallback if node IDs aren't available: our own menu under the top-right buttons.
        auto win = CCDirector::get()->getWinSize();
        auto menu = CCMenu::create();
        menu->setID("chat-menu"_spr);
        menu->setPosition({win.width - 24.f, win.height - 70.f});
        menu->addChild(btn);
        this->addChild(menu, 10);
    }

    void addToolButtons(bool reload) {
        auto bar = m_editButtonBar;
        if (!bar || !bar->m_buttonArray) return;
        if (!Mod::get()->getSettingValue<bool>("show-edit-tab-buttons")) {
            if (reload) this->reloadBar();
            return;
        }
        for (auto const& tool : ToolStore::get().tools()) {
            auto btn = createToolButton(tool);
            if (!btn) continue;
            bar->m_buttonArray->addObject(btn);
            m_fields->toolButtons.push_back(btn);
        }
        if (reload || !m_fields->toolButtons.empty()) this->reloadBar();
    }

    void reloadBar() {
        auto bar = m_editButtonBar;
        if (!bar || !bar->m_buttonArray) return;
        auto gm = GameManager::get();
        int cols = gm->getIntGameVariable(GameVar::EditorButtonsPerRow);
        int rows = gm->getIntGameVariable(GameVar::EditorButtonRows);
        if (cols <= 0) cols = 6;
        if (rows <= 0) rows = 2;
        bar->loadFromItems(bar->m_buttonArray, cols, rows, true);
    }

    void refreshToolButtons() {
        auto bar = m_editButtonBar;
        if (!bar || !bar->m_buttonArray) return;
        for (auto& b : m_fields->toolButtons) {
            bar->m_buttonArray->removeObject(b);
            b->removeFromParentAndCleanup(false);
        }
        m_fields->toolButtons.clear();
        this->addToolButtons(true);
    }
};

namespace cgd {
void refreshEditorToolButtons() {
    if (auto ui = EditorUI::get()) {
        static_cast<AssistantEditorUI*>(ui)->refreshToolButtons();
    }
}
}

$on_mod(Loaded) {
    (void)ToolStore::get(); // load saved tools early
    listenForSettingChanges<bool>("show-edit-tab-buttons", [](bool) { refreshEditorToolButtons(); });
    // Say hi to the helper early, so it can install mod updates (if it's running).
    Session::get().checkStatus();
}
