#include "VersionsUI.hpp"

#include "ChatPopup.hpp"
#include "Session.hpp"
#include "TextUtil.hpp"

#include <Geode/binding/ButtonSprite.hpp>
#include <Geode/binding/CCMenuItemSpriteExtra.hpp>

using namespace geode::prelude;

namespace cgd {

static constexpr float VW = 380.f;
static constexpr float VH = 270.f;

void VersionsPopup::open() {
    auto p = new VersionsPopup();
    if (p->initVersions()) {
        p->autorelease();
        p->show();
    }
    else {
        delete p;
    }
}

bool VersionsPopup::initVersions() {
    if (!Popup::init(VW, VH)) return false;
    this->setTitle("Mod versions");

    auto bg = NineSlice::create("square02b_001.png");
    bg->setColor({0, 0, 0});
    bg->setOpacity(90);
    bg->setContentSize({VW - 30.f, 160.f});
    bg->setAnchorPoint({0.f, 0.f});
    bg->setPosition({15.f, 40.f});
    m_mainLayer->addChild(bg);

    m_scroll = ScrollLayer::create(CCSize(VW - 38.f, 152.f));
    m_scroll->setAnchorPoint({0.f, 0.f}); // Geode's ScrollLayer is center-anchored
    m_scroll->setPosition({19.f, 44.f});
    m_mainLayer->addChild(m_scroll);

    m_header = CCNode::create();
    m_header->setPosition({0.f, 0.f});
    m_mainLayer->addChild(m_header);

    auto hint = fittedLabel("Backups the helper made before each update. Restoring needs a game restart.",
                            "chatFont.fnt", .42f, VW - 30.f);
    hint->setColor({190, 200, 220});
    hint->setPosition({VW / 2.f, 22.f});
    m_mainLayer->addChild(hint);

    this->display(matjson::makeObject({{"loading", true}}));
    Ref<VersionsPopup> self = this;
    Session::get().fetchVersions([self](matjson::Value data) {
        if (self->getParent()) self->display(data);
    });
    return true;
}

void VersionsPopup::display(matjson::Value const& data) {
    m_header->removeAllChildren();
    auto content = m_scroll->m_contentLayer;
    content->removeAllChildren();
    float w = m_scroll->getContentSize().width;
    float viewH = m_scroll->getContentSize().height;

    auto message = [&](std::string const& text) {
        content->setContentSize({w, viewH});
        auto msg = wrappedText(text, "chatFont.fnt", .55f, w - 20.f, {255, 255, 255});
        msg->setAnchorPoint({.5f, .5f});
        msg->setPosition({w / 2.f, viewH / 2.f + msg->getContentHeight() / 2.f});
        content->addChild(msg);
        m_scroll->scrollToTop();
    };
    if (data.contains("loading")) return message("Loading...");
    if (data.contains("error")) return message(data["error"].asString().unwrapOr("Error"));

    // header: what's installed, the last rollback, skipped builds
    std::string head = "Installed: " + data["installed"].asString().unwrapOr("unknown");
    if (auto const& rb = data["rolled_back"]; rb.isObject()) {
        head += fmt::format("   Last rollback: {} -> {}", rb["from"].asString().unwrapOr("?"), rb["to"].asString().unwrapOr("?"));
    }
    auto headLabel = fittedLabel(head, "chatFont.fnt", .5f, VW - 140.f);
    headLabel->setAnchorPoint({0.f, .5f});
    headLabel->setPosition({18.f, VH - 52.f});
    m_header->addChild(headLabel);
    int skipped = static_cast<int>(data["paused_builds"].asInt().unwrapOr(0));
    if (skipped > 0) {
        auto menu = CCMenu::create();
        menu->setPosition({0.f, 0.f});
        auto spr = ButtonSprite::create("Allow skipped", "goldFont.fnt", "GJ_button_04.png", .8f);
        spr->setScale(.45f);
        auto btn = CCMenuItemExt::createSpriteExtra(spr, [](CCMenuItemSpriteExtra*) {
            geode::createQuickPopup("Skipped builds",
                "Builds that crashed or that you rolled back are skipped. Allow the helper to install the newest build again?",
                "Cancel", "Allow", [](auto, bool yes) { if (yes) Session::get().resumeUpdates(); });
        });
        btn->setPosition({VW - 62.f, VH - 52.f});
        menu->addChild(btn);
        m_header->addChild(menu);
    }

    auto const& backups = data["backups"];
    if (!backups.isArray() || backups.size() == 0) {
        return message("No backups yet. The helper backs up the mod before it installs an update.");
    }
    float rowH = 34.f;
    float contentH = std::max(viewH, rowH * backups.size());
    content->setContentSize({w, contentH});
    float y = contentH;
    for (auto const& b : backups) {
        y -= rowH;
        auto row = CCNode::create();
        row->setContentSize({w, rowH});
        row->setPosition({0.f, y});

        auto version = b["version"].asString().unwrapOr("?");
        auto name = fittedLabel(version, "bigFont.fnt", .42f, 120.f);
        name->setAnchorPoint({0.f, .5f});
        name->setPosition({8.f, 22.f});
        row->addChild(name);

        bool good = b["known_good"].asBool().unwrapOr(false);
        auto info = fittedLabel(fmt::format("{}{}", b["saved_at"].asString().unwrapOr(""), good ? "   worked" : ""),
                                "chatFont.fnt", .4f, w - 110.f);
        info->setAnchorPoint({0.f, .5f});
        info->setPosition({8.f, 8.f});
        info->setColor(good ? ccColor3B{150, 255, 150} : ccColor3B{180, 190, 210});
        row->addChild(info);

        auto menu = CCMenu::create();
        menu->setContentSize({w, rowH});
        menu->setPosition({0.f, 0.f});
        menu->ignoreAnchorPointForPosition(true);
        auto spr = ButtonSprite::create("Restore", "goldFont.fnt", "GJ_button_01.png", .8f);
        spr->setScale(.5f);
        std::string file = b["file"].asString().unwrapOr("");
        Ref<VersionsPopup> self = this;
        auto btn = CCMenuItemExt::createSpriteExtra(spr, [self, file, version](CCMenuItemSpriteExtra*) {
            geode::createQuickPopup("Restore version",
                fmt::format("Put Build Assistant <cy>{}</c> back? It's loaded the next time you start Geometry Dash, "
                            "and the build you're replacing won't be reinstalled automatically.", version),
                "Cancel", "Restore", [self, file](auto, bool yes) {
                    if (!yes) return;
                    Session::get().restoreVersion(file);
                    self->onClose(nullptr);
                });
        });
        btn->setPosition({w - 40.f, rowH / 2.f});
        menu->addChild(btn);
        row->addChild(menu);
        content->addChild(row);
    }
    m_scroll->scrollToTop();
}

} // namespace cgd
