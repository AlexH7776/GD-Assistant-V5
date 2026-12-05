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
#include "LevelBridge.hpp"
#include "Session.hpp"
#include "ToolStore.hpp"
#include "ToolsUI.hpp"
#include "UIRules.hpp"

#include <Geode/Geode.hpp>
#include <Geode/modify/EditorUI.hpp>

using namespace geode::prelude;
using namespace cgd;

// Small live readout of the level coordinates at the center of the screen (the
// same x/y Claude uses). ID "coords-label"_spr, so UI rules can move/restyle it.
class CoordsNode : public CCNodeRGBA {
public:
    static CoordsNode* create() {
        auto n = new CoordsNode();
        if (n->initCoords()) {
            n->autorelease();
            return n;
        }
        delete n;
        return nullptr;
    }

    void tick(float) {
        auto lel = LevelEditorLayer::get();
        if (!lel || !m_label) return;
        auto v = bridge::viewInfo(lel);
        if (v.empty()) return;
        auto text = fmt::format("X {}  Y {}", static_cast<long long>(v["cx"]), static_cast<long long>(v["cy"]));
        if (text == m_text) return;
        m_text = text;
        m_label->setString(text.c_str());
        auto size = m_label->getScaledContentSize();
        this->setContentSize(size);
        m_label->setPosition(size / 2);
    }

protected:
    bool initCoords() {
        if (!CCNodeRGBA::init()) return false;
        m_label = CCLabelBMFont::create("X 0  Y 0", "chatFont.fnt");
        if (!m_label) return false;
        m_label->setScale(.45f);
        this->addChild(m_label);
        this->setAnchorPoint({.5f, .5f});
        this->setCascadeOpacityEnabled(true);
        this->setCascadeColorEnabled(true);
        this->setOpacity(170);
        this->schedule(schedule_selector(CoordsNode::tick), .2f);
        this->tick(0.f);
        return true;
    }

    CCLabelBMFont* m_label = nullptr;
    std::string m_text;
};

class $modify(AssistantEditorUI, EditorUI) {
    struct Fields {
        std::vector<Ref<CCMenuItemSpriteExtra>> toolButtons;
        std::vector<Ref<CCMenuItemSpriteExtra>> sideButtons;
        Ref<CCNode> coords;
        bool uiShown = true;
        bool rulesReady = false; // UI rules are applied (after init)
    };

    bool init(LevelEditorLayer* editorLayer) {
        uirules::reset();
        if (!EditorUI::init(editorLayer)) return false;
        this->addChatButton();
        this->addCoords();
        this->updateSideButtons();
        Session::get().onEditorOpened(editorLayer);
        // The user's UI customizations (Claude's UI rules). Again next frame, after
        // anything else that builds UI late.
        m_fields->rulesReady = true;
        (void)uirules::apply(this);
        Ref<EditorUI> self = this;
        geode::queueInMainThread([self] {
            if (EditorUI::get() == self.data()) (void)uirules::apply(self);
        });
        return true;
    }

    void createMoveMenu() {
        // Rules may have moved nodes of the old Edit tab bar: put them back first.
        bool ready = m_fields->rulesReady;
        if (ready) uirules::unapply(this);
        EditorUI::createMoveMenu();
        // A new Edit tab bar was just built; our old buttons went with the old one.
        m_fields->toolButtons.clear();
        this->addToolButtons(false);
        if (ready) (void)uirules::apply(this);
    }

    // Playtest hides the editor's buttons one by one; hide ours with them.
    void showUI(bool show) {
        EditorUI::showUI(show);
        for (auto& b : m_fields->sideButtons) b->setVisible(show);
        m_fields->uiShown = show;
        this->updateCoordsVisible();
        uirules::setShown(show);
    }

    // Under the position slider at the top; small and dim to stay out of the way.
    void addCoords() {
        auto coords = CoordsNode::create();
        if (!coords) return;
        coords->setID("coords-label"_spr);
        auto win = CCDirector::get()->getWinSize();
        coords->setPosition({win.width * .536f, win.height - 33.f});
        this->addChild(coords, 10);
        m_fields->coords = coords;
        this->updateCoordsVisible();
    }

    void updateCoordsVisible() {
        if (auto c = m_fields->coords.data()) {
            c->setVisible(m_fields->uiShown && Mod::get()->getSettingValue<bool>("show-coordinates"));
        }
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
            if (!tool.placedIn("edit_tab")) continue;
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
        bool ready = m_fields->rulesReady;
        if (ready) uirules::unapply(this);
        this->updateSideButtons();
        auto bar = m_editButtonBar;
        if (bar && bar->m_buttonArray) {
            for (auto& b : m_fields->toolButtons) {
                bar->m_buttonArray->removeObject(b);
                b->removeFromParentAndCleanup(false);
            }
            m_fields->toolButtons.clear();
            this->addToolButtons(true);
        }
        if (ready) (void)uirules::apply(this);
    }

    // Square buttons next to Copy / Paste / Edit Object etc. on the right side
    // of the editor, for tools whose placement includes "side_menu".
    void updateSideButtons() {
        auto& side = m_fields->sideButtons;
        CCNode* oldMenu = nullptr;
        for (auto& b : side) {
            if (!oldMenu) oldMenu = b->getParent();
            b->removeFromParentAndCleanup(true);
        }
        side.clear();

        if (!m_copyBtn || !m_copyBtn->getParent()) return;
        auto menu = m_copyBtn->getParent();
        for (auto const& tool : ToolStore::get().tools()) {
            if (!tool.placedIn("side_menu")) continue;
            auto btn = createToolButton(tool);
            if (!btn) continue;
            // Match the size of the vanilla buttons.
            if (auto ref = m_copyBtn->getNormalImage(); ref && btn->getNormalImage()) {
                auto refW = ref->getScaledContentSize().width;
                auto ownW = btn->getNormalImage()->getContentSize().width;
                if (refW > 0.f && ownW > 0.f) {
                    btn->getNormalImage()->setScale(refW / ownW);
                    btn->setContentSize(btn->getNormalImage()->getScaledContentSize());
                    btn->getNormalImage()->setPosition(btn->getContentSize() / 2);
                }
            }
            btn->setID(fmt::format("side-tool-{}", tool.id));

            if (menu->getLayout()) {
                menu->addChild(btn);
            }
            else {
                // No layout: put it under the lowest button, in the copy button's column.
                float lowest = m_copyBtn->getPositionY();
                for (auto child : CCArrayExt<CCNode*>(menu->getChildren())) {
                    if (child->isVisible()) lowest = std::min(lowest, child->getPositionY());
                }
                float step = m_copyBtn->getScaledContentSize().height + 4.f;
                btn->setPosition({m_copyBtn->getPositionX(), lowest - step});
                menu->addChild(btn);
            }
            side.push_back(btn);
        }
        if (menu->getLayout() && (!side.empty() || oldMenu == menu)) menu->updateLayout();
    }
};

namespace cgd {
void refreshEditorToolButtons() {
    if (auto ui = EditorUI::get()) {
        static_cast<AssistantEditorUI*>(ui)->refreshToolButtons();
    }
}

static void refreshCoords() {
    if (auto ui = EditorUI::get()) {
        static_cast<AssistantEditorUI*>(ui)->updateCoordsVisible();
    }
}
}

$on_mod(Loaded) {
    (void)ToolStore::get(); // load saved tools early
    // v2.4.2 put Quick Translate by Copy/Paste in code; that's a tool setting now (placement).
    if (!Mod::get()->getSavedValue<bool>("placement-migrated", false)) {
        Mod::get()->setSavedValue("placement-migrated", true);
        if (auto t = ToolStore::get().find("quick-translate"); t && !t->json.contains("placement")) {
            auto json = t->json;
            std::vector<matjson::Value> where{matjson::Value(std::string("edit_tab")), matjson::Value(std::string("side_menu"))};
            json.set("placement", matjson::Value(std::move(where)));
            auto err = ToolStore::get().upsert(json);
            if (!err.empty()) log::warn("Couldn't move Quick Translate's button: {}", err);
        }
    }
    // The user asked for a smaller Quick Translate popup (about Quick Rotate's size).
    if (!Mod::get()->getSavedValue<bool>("qt-popup-migrated", false)) {
        Mod::get()->setSavedValue("qt-popup-migrated", true);
        if (auto t = ToolStore::get().find("quick-translate"); t && !t->json.contains("popup_scale")) {
            auto json = t->json;
            json.set("popup_scale", matjson::Value(0.62));
            auto err = ToolStore::get().upsert(json);
            if (!err.empty()) log::warn("Couldn't resize Quick Translate's popup: {}", err);
        }
    }
    listenForSettingChanges<bool>("show-edit-tab-buttons", [](bool) { refreshEditorToolButtons(); });
    listenForSettingChanges<bool>("show-coordinates", [](bool) { cgd::refreshCoords(); });
    // Say hi to the helper early, so it can install mod updates (if it's running).
    Session::get().checkStatus();
}
