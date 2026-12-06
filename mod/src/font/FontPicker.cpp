#include "FontPicker.hpp"

#include "FontLibrary.hpp"
#include "../TextUtil.hpp"

#include <Geode/binding/ButtonSprite.hpp>
#include <Geode/binding/CCMenuItemSpriteExtra.hpp>

#include <algorithm>
#include <cctype>

using namespace geode::prelude;

namespace cgd {

static constexpr float PICK_W = 400.f;
static constexpr float PICK_H = 280.f;
static constexpr float ROW_H = 30.f;

static std::string lowerStr(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

void FontPickerPopup::open(std::string const& current, std::function<void(std::string const&)> onPick) {
    auto p = new FontPickerPopup();
    if (p->initPicker(current, std::move(onPick))) {
        p->autorelease();
        p->show();
    }
    else {
        delete p;
    }
}

bool FontPickerPopup::initPicker(std::string const& current, std::function<void(std::string const&)> onPick) {
    if (!Popup::init(PICK_W, PICK_H)) return false;
    m_current = current;
    m_onPick = std::move(onPick);
    this->setTitle("Fonts");

    auto search = TextInput::create(200.f, "Search fonts", "chatFont.fnt");
    search->setCommonFilter(CommonFilter::Text);
    search->setPosition({PICK_W / 2.f, PICK_H - 52.f});
    search->setCallback([this](std::string const& value) {
        m_filter = value;
        this->rebuild();
    });
    m_mainLayer->addChild(search);

    auto bg = NineSlice::create("square02b_001.png");
    bg->setColor({0, 0, 0});
    bg->setOpacity(90);
    bg->setContentSize({PICK_W - 30.f, PICK_H - 122.f});
    bg->setAnchorPoint({0.f, 0.f});
    bg->setPosition({15.f, 46.f});
    m_mainLayer->addChild(bg);

    m_scroll = ScrollLayer::create(CCSize(PICK_W - 38.f, PICK_H - 130.f));
    // Geode's ScrollLayer is center-anchored; position it by its bottom-left corner instead.
    m_scroll->setAnchorPoint({0.f, 0.f});
    m_scroll->setPosition({19.f, 50.f});
    m_mainLayer->addChild(m_scroll);

    auto hint = fittedLabel("Your own fonts: put .ttf/.otf files in the folder, then Refresh.", "chatFont.fnt", .42f,
                            PICK_W - 175.f);
    hint->setColor({190, 200, 220});
    hint->setAnchorPoint({0.f, .5f});
    hint->setPosition({18.f, 24.f});
    m_mainLayer->addChild(hint);

    auto folderSpr = ButtonSprite::create("Folder", "goldFont.fnt", "GJ_button_04.png", .8f);
    folderSpr->setScale(.45f);
    auto folderBtn = CCMenuItemExt::createSpriteExtra(folderSpr, [](CCMenuItemSpriteExtra*) { fonts::openCustomFolder(); });
    folderBtn->setPosition({PICK_W - 112.f, 24.f});
    m_buttonMenu->addChild(folderBtn);

    auto refreshSpr = ButtonSprite::create("Refresh", "goldFont.fnt", "GJ_button_01.png", .8f);
    refreshSpr->setScale(.45f);
    auto refreshBtn = CCMenuItemExt::createSpriteExtra(refreshSpr, [this](CCMenuItemSpriteExtra*) {
        (void)fonts::list(true);
        this->rebuild();
    });
    refreshBtn->setPosition({PICK_W - 48.f, 24.f});
    m_buttonMenu->addChild(refreshBtn);

    this->schedule(schedule_selector(FontPickerPopup::renderPreviews), 0.f);
    this->rebuild();
    return true;
}

void FontPickerPopup::rebuild() {
    auto content = m_scroll->m_contentLayer;
    content->removeAllChildren();
    m_rows.clear();
    m_nextPreview = 0;

    auto const& all = fonts::list();
    auto filter = lowerStr(m_filter);
    auto current = lowerStr(m_current);
    std::vector<size_t> shown;
    for (size_t i = 0; i < all.size(); ++i) {
        if (filter.empty() || lowerStr(all[i].name).find(filter) != std::string::npos) shown.push_back(i);
    }
    float w = m_scroll->getContentSize().width;
    float viewH = m_scroll->getContentSize().height;
    if (shown.empty()) {
        content->setContentSize({w, viewH});
        auto msg = fittedLabel(all.empty() ? "No fonts found" : "No font matches", "bigFont.fnt", .5f, w - 20.f);
        msg->setPosition({w / 2.f, viewH / 2.f});
        content->addChild(msg);
        m_scroll->scrollToTop();
        return;
    }

    float contentH = std::max(viewH, ROW_H * static_cast<float>(shown.size()));
    content->setContentSize({w, contentH});
    auto menu = CCMenu::create();
    menu->setPosition({0.f, 0.f});
    menu->setContentSize({w, contentH});
    content->addChild(menu);

    float y = contentH;
    for (size_t idx : shown) {
        y -= ROW_H;
        auto const& f = all[idx];
        bool selected = lowerStr(f.name) == current;

        auto row = CCNode::create();
        row->setContentSize({w, ROW_H - 2.f});
        auto rowBg = NineSlice::create("square02b_001.png");
        rowBg->setContentSize({w, ROW_H - 2.f});
        rowBg->setAnchorPoint({0.f, 0.f});
        rowBg->setColor(selected ? ccColor3B{60, 170, 80} : ccColor3B{0, 0, 0});
        rowBg->setOpacity(selected ? 140 : 70);
        row->addChild(rowBg);

        auto name = fittedLabel(f.name + (f.custom ? "  (yours)" : ""), "bigFont.fnt", .32f, 150.f);
        name->setAnchorPoint({0.f, .5f});
        name->setPosition({8.f, (ROW_H - 2.f) / 2.f});
        if (f.custom) name->setColor({120, 220, 255});
        row->addChild(name);

        auto slot = CCNode::create();
        slot->setPosition({166.f, (ROW_H - 2.f) / 2.f});
        row->addChild(slot);

        std::string pick = f.name;
        auto btn = CCMenuItemExt::createSpriteExtra(row, [this, pick](CCMenuItemSpriteExtra*) {
            auto cb = m_onPick;
            if (cb) cb(pick);
            this->onClose(nullptr);
        });
        btn->m_scaleMultiplier = 1.02f;
        btn->setPosition({w / 2.f, y + ROW_H / 2.f});
        menu->addChild(btn);
        m_rows.push_back({idx, slot});
    }
    m_scroll->scrollToTop();
}

// A few previews per frame, so long lists open instantly.
void FontPickerPopup::renderPreviews(float) {
    auto const& all = fonts::list();
    float maxW = m_scroll->getContentSize().width - 174.f;
    std::uintmax_t bytes = 0;
    while (m_nextPreview < m_rows.size() && bytes < (3u << 20)) {
        auto const& row = m_rows[m_nextPreview++];
        if (row.font >= all.size() || !row.slot) continue;
        auto const& f = all[row.font];
        bytes += std::max<std::uintmax_t>(f.size, 200000);
        std::vector<std::uint8_t> rgba;
        int w = 0, h = 0;
        if (!fonts::renderPreview(f, "Hello Abc 123", 48, rgba, w, h)) continue;
        auto tex = new CCTexture2D();
        if (!tex->initWithData(rgba.data(), kCCTexture2DPixelFormat_RGBA8888, static_cast<unsigned>(w),
                               static_cast<unsigned>(h), CCSize(static_cast<float>(w), static_cast<float>(h)))) {
            tex->release();
            continue;
        }
        tex->autorelease();
        auto spr = CCSprite::createWithTexture(tex);
        if (!spr) continue;
        auto size = spr->getContentSize();
        if (size.width <= 0 || size.height <= 0) continue;
        spr->setScale(std::min(22.f / size.height, maxW / size.width));
        spr->setAnchorPoint({0.f, .5f});
        row.slot->addChild(spr);
    }
}

} // namespace cgd
