#include "ToolsUI.hpp"

#include "ChatPopup.hpp"
#include "LevelBridge.hpp"
#include "Session.hpp"
#include "TextUtil.hpp"
#include "ToolStore.hpp"

#include <Geode/binding/ButtonSprite.hpp>
#include <Geode/binding/CCMenuItemSpriteExtra.hpp>
#include <Geode/binding/CCMenuItemToggler.hpp>
#include <Geode/binding/EditorUI.hpp>
#include <Geode/binding/LevelEditorLayer.hpp>
#include <Geode/binding/ObjectToolbox.hpp>

#include <random>

using namespace geode::prelude;

namespace cgd {

// ---------------------------------------------------------------------------
// Running tools
// ---------------------------------------------------------------------------
void runToolNow(Recipe const& recipe, matjson::Value const& params) {
    auto lel = LevelEditorLayer::get();
    if (!lel || !lel->m_editorUI) return;
    if (lel->m_playbackMode != PlaybackMode::Not) {
        Notification::create("Stop the playtest first", NotificationIcon::Warning)->show();
        return;
    }
    auto sel = bridge::selection(lel);
    auto view = bridge::viewInfo(lel);
    Limits limits;
    limits.maxNew = std::max<int64_t>(1, Mod::get()->getSettingValue<int64_t>("max-new-objects"));
    RunResult res;
    std::string err;
    uint64_t seed = (static_cast<uint64_t>(std::random_device{}()) << 32) ^ std::random_device{}();
    if (!runRecipe(recipe, params, sel, view, limits, seed, res, err)) {
        FLAlertLayer::create(recipe.name.c_str(), displayText(err), "OK")->show();
        return;
    }
    auto edits = bridge::Edits::fromRun(res);
    if (edits.empty()) {
        Notification::create(recipe.label + ": nothing to change", NotificationIcon::Info)->show();
        return;
    }
    auto stats = bridge::apply(lel, edits, Mod::get()->getSettingValue<bool>("select-results"));
    Notification::create(fmt::format("{}: {}", recipe.label, stats.summary()), NotificationIcon::Success)->show();
}

void startTool(std::string const& toolId) {
    auto recipe = ToolStore::get().find(toolId);
    if (!recipe) return;
    if (!recipe->params.empty()) {
        ToolParamsPopup::open(*recipe);
        return;
    }
    runToolNow(*recipe, matjson::Value::object());
}

// ---------------------------------------------------------------------------
// Edit tab button
// ---------------------------------------------------------------------------
static EditorBaseColor baseColor(std::string const& name) {
    if (name == "green") return EditorBaseColor::Green;
    if (name == "pink") return EditorBaseColor::Pink;
    if (name == "orange") return EditorBaseColor::Orange;
    if (name == "gray") return EditorBaseColor::Gray;
    if (name == "blue") return EditorBaseColor::LightBlue;
    if (name == "magenta") return EditorBaseColor::Magenta;
    if (name == "salmon") return EditorBaseColor::Salmon;
    return EditorBaseColor::Cyan;
}

CCMenuItemSpriteExtra* createToolButton(Recipe const& recipe) {
    auto top = CCNode::create();
    top->setContentSize({60.f, 60.f});
    top->setAnchorPoint({.5f, .5f});

    CCSprite* icon = nullptr;
    if (recipe.icon > 0) {
        if (auto tb = ObjectToolbox::sharedState()) {
            if (auto frame = tb->intKeyToFrame(recipe.icon)) {
                if (CCSpriteFrameCache::get()->spriteFrameByName(frame)) {
                    icon = CCSprite::createWithSpriteFrameName(frame);
                }
            }
        }
    }
    CCLabelBMFont* label;
    if (icon) {
        limitNodeSize(icon, {50.f, 34.f}, 1.f, .05f);
        icon->setPosition({30.f, 38.f});
        top->addChild(icon);
        label = fittedLabel(recipe.label, "bigFont.fnt", .45f, 58.f);
        label->setPosition({30.f, 10.f});
    }
    else {
        label = fittedLabel(recipe.label, "bigFont.fnt", .7f, 56.f);
        label->setPosition({30.f, 30.f});
    }
    top->addChild(label);

    auto spr = EditorButtonSprite::create(top, baseColor(recipe.color));
    auto btn = CCMenuItemExt::createSpriteExtra(spr, [id = recipe.id](CCMenuItemSpriteExtra*) { startTool(id); });
    return btn;
}

// ---------------------------------------------------------------------------
// Tools list
// ---------------------------------------------------------------------------
static constexpr float TOOLS_W = 380.f;
static constexpr float TOOLS_H = 260.f;

void ToolsPopup::open() {
    auto p = new ToolsPopup();
    if (p->initTools()) {
        p->autorelease();
        p->show();
    }
    else {
        delete p;
    }
}

bool ToolsPopup::initTools() {
    if (!Popup::init(TOOLS_W, TOOLS_H)) return false;
    this->setTitle("Your tools");

    auto bg = NineSlice::create("square02b_001.png");
    bg->setColor({0, 0, 0});
    bg->setOpacity(90);
    bg->setContentSize({TOOLS_W - 30.f, 186.f});
    bg->setAnchorPoint({0.f, 0.f});
    bg->setPosition({15.f, 36.f});
    m_mainLayer->addChild(bg);

    m_scroll = ScrollLayer::create(CCSize(TOOLS_W - 38.f, 178.f));
    // Geode's ScrollLayer is center-anchored; position it by its bottom-left corner instead.
    m_scroll->setAnchorPoint({0.f, 0.f});
    m_scroll->setPosition({19.f, 40.f});
    m_mainLayer->addChild(m_scroll);

    auto hint = fittedLabel("Tool buttons are also on the last pages of the Edit tab.", "chatFont.fnt", .45f, TOOLS_W - 30.f);
    hint->setColor({190, 200, 220});
    hint->setPosition({TOOLS_W / 2.f, 20.f});
    m_mainLayer->addChild(hint);

    this->rebuild();
    return true;
}

void ToolsPopup::rebuild() {
    auto content = m_scroll->m_contentLayer;
    content->removeAllChildren();
    auto const& tools = ToolStore::get().tools();
    float w = m_scroll->getContentSize().width;
    float viewH = m_scroll->getContentSize().height;

    if (tools.empty()) {
        content->setContentSize({w, viewH});
        auto msg = wrappedText(
            "No tools yet. Ask Claude for one in the chat, for example: \"make a tool that puts a spike on top of every "
            "selected block\" or \"make a staircase tool with a step count\".",
            "chatFont.fnt", .55f, w - 20.f, {255, 255, 255}
        );
        msg->setAnchorPoint({.5f, .5f});
        msg->setPosition({w / 2.f, viewH / 2.f});
        content->addChild(msg);
        m_scroll->scrollToTop();
        return;
    }

    float rowH = 40.f;
    float contentH = std::max(viewH, rowH * tools.size());
    content->setContentSize({w, contentH});
    float y = contentH;
    for (auto const& t : tools) {
        y -= rowH;
        auto row = CCNode::create();
        row->setContentSize({w, rowH});
        row->setPosition({0.f, y});

        auto name = fittedLabel(t.name, "bigFont.fnt", .45f, w - 120.f);
        name->setAnchorPoint({0.f, .5f});
        name->setPosition({8.f, 27.f});
        row->addChild(name);

        auto desc = fittedLabel(t.description.empty() ? std::string("(no description)") : displayText(t.description),
            "chatFont.fnt", .4f, w - 120.f);
        desc->setAnchorPoint({0.f, .5f});
        desc->setPosition({8.f, 11.f});
        desc->setColor({180, 190, 210});
        row->addChild(desc);

        auto menu = CCMenu::create();
        menu->setContentSize({w, rowH});
        menu->setPosition({0.f, 0.f});
        menu->ignoreAnchorPointForPosition(true);

        std::string id = t.id;
        auto runSpr = ButtonSprite::create("Run", "goldFont.fnt", "GJ_button_01.png", .8f);
        runSpr->setScale(.55f);
        auto runBtn = CCMenuItemExt::createSpriteExtra(runSpr, [this, id](CCMenuItemSpriteExtra*) {
            geode::queueInMainThread([id] { startTool(id); });
            this->onClose(nullptr);
        });
        runBtn->setPosition({w - 72.f, rowH / 2.f});
        menu->addChild(runBtn);

        auto delSpr = ButtonSprite::create("X", "goldFont.fnt", "GJ_button_06.png", .8f);
        delSpr->setScale(.55f);
        Ref<ToolsPopup> self = this;
        std::string toolName = t.name;
        auto delBtn = CCMenuItemExt::createSpriteExtra(delSpr, [self, id, toolName](CCMenuItemSpriteExtra*) {
            geode::createQuickPopup("Delete tool", fmt::format("Delete <cy>{}</c> and its button?", toolName), "Cancel", "Delete",
                [self, id](auto, bool yes) {
                    if (!yes) return;
                    ToolStore::get().remove(id);
                    refreshEditorToolButtons();
                    self->rebuild();
                });
        });
        delBtn->setPosition({w - 24.f, rowH / 2.f});
        menu->addChild(delBtn);
        row->addChild(menu);

        content->addChild(row);
    }
    m_scroll->scrollToTop();
}

// ---------------------------------------------------------------------------
// Parameters
// ---------------------------------------------------------------------------
void ToolParamsPopup::open(Recipe const& recipe) {
    auto p = new ToolParamsPopup();
    if (p->initParams(recipe)) {
        p->autorelease();
        p->show();
    }
    else {
        delete p;
    }
}

static std::string valueToText(matjson::Value const& v) {
    if (v.isString()) return v.asString().unwrapOr("");
    if (v.isNumber()) {
        try {
            return formatNumber(v.asDouble().unwrapOr(0));
        }
        catch (...) {
            return "0";
        }
    }
    if (v.isBool()) return v.asBool().unwrapOr(false) ? "1" : "0";
    return "";
}

bool ToolParamsPopup::initParams(Recipe const& recipe) {
    float rowH = 34.f;
    float w = 320.f;
    float h = 112.f + rowH * static_cast<float>(recipe.params.size());
    if (!Popup::init(w, h)) return false;
    m_toolId = recipe.id;
    this->setTitle(recipe.name);

    if (!recipe.description.empty()) {
        auto desc = fittedLabel(displayText(recipe.description), "chatFont.fnt", .45f, w - 30.f);
        desc->setColor({200, 210, 230});
        desc->setPosition({w / 2.f, h - 40.f});
        m_mainLayer->addChild(desc);
    }

    auto last = ToolStore::get().lastParams(recipe.id);
    float y = h - 66.f;
    for (auto const& p : recipe.params) {
        auto label = fittedLabel(p.label, "bigFont.fnt", .45f, 150.f);
        label->setAnchorPoint({0.f, .5f});
        label->setPosition({22.f, y});
        m_mainLayer->addChild(label);

        matjson::Value initial = last.isObject() && last.contains(p.id) ? last[p.id] : p.defaultValue;
        if (p.type == "bool") {
            auto toggler = CCMenuItemExt::createTogglerWithStandardSprites(.7f, [](CCMenuItemToggler*) {});
            bool on = initial.isBool() ? initial.asBool().unwrapOr(false)
                : (initial.isNumber() ? initial.asDouble().unwrapOr(0) != 0 : valueToText(initial) == "1");
            toggler->toggle(on);
            toggler->setPosition({w - 70.f, y});
            m_buttonMenu->addChild(toggler);
            m_toggles.emplace_back(p.id, toggler);
        }
        else {
            bool text = p.type == "text";
            auto input = TextInput::create(120.f, text ? "text" : "number", text ? "chatFont.fnt" : "bigFont.fnt");
            if (!text) {
                input->setCommonFilter(p.type == "int" ? CommonFilter::Int : CommonFilter::Float);
                input->setNumericMode(true);
            }
            else {
                input->setCommonFilter(CommonFilter::Text);
            }
            input->setString(valueToText(initial));
            input->setPosition({w - 82.f, y});
            m_mainLayer->addChild(input);
            m_inputs.emplace_back(p.id, input);
        }
        y -= rowH;
    }

    auto runSpr = ButtonSprite::create("Run", "goldFont.fnt", "GJ_button_01.png", .8f);
    auto runBtn = CCMenuItemExt::createSpriteExtra(runSpr, [this](CCMenuItemSpriteExtra*) { this->onRun(); });
    runBtn->setPosition({w / 2.f, 28.f});
    m_buttonMenu->addChild(runBtn);
    return true;
}

void ToolParamsPopup::onRun() {
    auto recipe = ToolStore::get().find(m_toolId);
    if (!recipe) {
        this->onClose(nullptr);
        return;
    }
    auto params = matjson::Value::object();
    for (auto const& [id, input] : m_inputs) {
        auto const* info = static_cast<ParamInfo const*>(nullptr);
        for (auto const& p : recipe->params) {
            if (p.id == id) info = &p;
        }
        std::string text = input->getString();
        double num;
        if (info && info->type != "text" && parseNumber(text, num)) params.set(id, num);
        else params.set(id, text);
    }
    for (auto const& [id, toggler] : m_toggles) {
        params.set(id, toggler->isToggled());
    }
    ToolStore::get().setLastParams(m_toolId, params);
    std::string id = m_toolId;
    geode::queueInMainThread([id, params] {
        if (auto r = ToolStore::get().find(id)) runToolNow(*r, params);
    });
    this->onClose(nullptr);
}

} // namespace cgd
