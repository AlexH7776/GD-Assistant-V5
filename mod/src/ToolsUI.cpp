#include "ToolsUI.hpp"

#include "ChatPopup.hpp"
#include "LevelBridge.hpp"
#include "Session.hpp"
#include "TextUtil.hpp"
#include "ToolStore.hpp"
#include "UIRules.hpp"
#include "VersionsUI.hpp"
#include "font/FontLibrary.hpp"
#include "font/FontPicker.hpp"
#include "script/GameScript.hpp"

#include <Geode/binding/ButtonSprite.hpp>
#include <Geode/binding/CCMenuItemSpriteExtra.hpp>
#include <Geode/binding/CCMenuItemToggler.hpp>
#include <Geode/binding/EditorUI.hpp>
#include <Geode/binding/LevelEditorLayer.hpp>
#include <Geode/binding/ObjectToolbox.hpp>
#include <Geode/ui/ColorPickPopup.hpp>
#include <Geode/ui/SliderNode.hpp>

#include <cctype>
#include <cstdio>
#include <random>
#include <set>

using namespace geode::prelude;

namespace cgd {

// ---------------------------------------------------------------------------
// Running tools
// ---------------------------------------------------------------------------
static void runScriptTool(LevelEditorLayer* lel, Recipe const& recipe, matjson::Value const& params,
                          matjson::Value const& rerunData = matjson::Value(), int attempt = 0);

// Runs a tool again for gd.rerun_when_ready (e.g. text fitted in the
// background): waits out a playtest, gives up if the editor or tool is gone.
static void rerunTool(std::string const& toolId, matjson::Value const& params, matjson::Value const& data, int attempt) {
    auto lel = LevelEditorLayer::get();
    if (!lel || !lel->m_editorUI) return;
    auto recipe = ToolStore::get().find(toolId);
    if (!recipe) return;
    if (lel->m_playbackMode != PlaybackMode::Not) {
        lel->m_editorUI->runAction(CCSequence::create(
            CCDelayTime::create(.5f),
            CallFuncExt::create([toolId, params, data, attempt] { rerunTool(toolId, params, data, attempt); }),
            nullptr
        ));
        return;
    }
    runScriptTool(lel, *recipe, params, data, attempt);
}

static void runScriptTool(LevelEditorLayer* lel, Recipe const& recipe, matjson::Value const& params,
                          matjson::Value const& rerunData, int attempt) {
    if (recipe.selection == "required" && attempt == 0) {
        auto sel = lel->m_editorUI->getSelectedObjects();
        if (!sel || sel->count() == 0) {
            Notification::create(recipe.label + ": select some objects first", NotificationIcon::Warning)->show();
            return;
        }
    }
    script::Options o;
    o.entry = "run";
    o.params = scriptParams(recipe, params);
    o.maxNew = std::max<int64_t>(1, Mod::get()->getSettingValue<int64_t>("max-new-objects"));
    o.rerunData = rerunData;
    auto res = script::runInEditor(lel, recipe.script, recipe.id, std::move(o));
    script::showMessages(res, recipe.label);
    if (!res.ok) {
        FLAlertLayer::create(recipe.name.c_str(), displayText(res.error), "OK")->show();
        return;
    }
    if (res.rerun && attempt < 3) {
        // the script is waiting for background work: run it again when that's done
        std::string toolId = recipe.id;
        matjson::Value p = params, data = *res.rerun;
        fonts::whenIdle([toolId, p, data, attempt] { rerunTool(toolId, p, data, attempt + 1); });
    }
    bridge::Edits edits;
    edits.remove = res.remove;
    edits.replace = res.replace;
    edits.add = res.add;
    edits.select = res.select;
    for (auto const& [id, c] : res.colors) script::setChannelColor(lel, id, c);
    if (edits.empty()) {
        if (res.colors.empty() && res.notifications.empty()) {
            Notification::create(recipe.label + ": nothing to change", NotificationIcon::Info)->show();
        }
        return;
    }
    auto stats = bridge::apply(lel, edits, Mod::get()->getSettingValue<bool>("select-results"));
    if (res.notifications.empty()) {
        Notification::create(fmt::format("{}: {}", recipe.label, stats.summary()), NotificationIcon::Success)->show();
    }
}

void runToolNow(Recipe const& recipe, matjson::Value const& params) {
    auto lel = LevelEditorLayer::get();
    if (!lel || !lel->m_editorUI) return;
    if (lel->m_playbackMode != PlaybackMode::Not) {
        Notification::create("Stop the playtest first", NotificationIcon::Warning)->show();
        return;
    }
    if (!recipe.script.empty()) {
        runScriptTool(lel, recipe, params);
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

    auto hint = fittedLabel("Tool buttons are on the Edit tab's last pages. Side: also by Copy/Paste.", "chatFont.fnt", .42f, TOOLS_W - 130.f);
    hint->setColor({190, 200, 220});
    hint->setAnchorPoint({0.f, .5f});
    hint->setPosition({18.f, 20.f});
    m_mainLayer->addChild(hint);

    auto verSpr = ButtonSprite::create("Mod versions", "goldFont.fnt", "GJ_button_04.png", .8f);
    verSpr->setScale(.45f);
    auto verBtn = CCMenuItemExt::createSpriteExtra(verSpr, [](CCMenuItemSpriteExtra*) { VersionsPopup::open(); });
    verBtn->setPosition({TOOLS_W - 58.f, 20.f});
    m_buttonMenu->addChild(verBtn);

    // Safety net for Claude's editor UI changes.
    auto resetSpr = ButtonSprite::create("Reset UI", "goldFont.fnt", "GJ_button_06.png", .8f);
    resetSpr->setScale(.4f);
    auto resetBtn = CCMenuItemExt::createSpriteExtra(resetSpr, [](CCMenuItemSpriteExtra*) {
        auto count = uirules::rules().size();
        if (count == 0) {
            Notification::create("The editor UI has no changes", NotificationIcon::Info)->show();
            return;
        }
        geode::createQuickPopup("Reset UI",
            fmt::format("Undo all <cy>{}</c> of Claude's editor UI changes (moved, resized, hidden and added buttons)?", count),
            "Cancel", "Reset", [](auto, bool yes) {
                if (!yes) return;
                auto err = uirules::setRules(matjson::Value::array());
                if (!err.empty()) {
                    FLAlertLayer::create("Reset UI", displayText(err), "OK")->show();
                    return;
                }
                if (auto ui = EditorUI::get()) (void)uirules::apply(ui);
                Notification::create("Editor UI reset", NotificationIcon::Success)->show();
            });
    });
    resetBtn->setPosition({TOOLS_W - 36.f, TOOLS_H - 18.f});
    m_buttonMenu->addChild(resetBtn);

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

        auto name = fittedLabel(t.name, "bigFont.fnt", .45f, w - 160.f);
        name->setAnchorPoint({0.f, .5f});
        name->setPosition({8.f, 27.f});
        row->addChild(name);

        auto desc = fittedLabel(t.description.empty() ? std::string("(no description)") : displayText(t.description),
            "chatFont.fnt", .4f, w - 160.f);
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

        // Side: also pin the tool as a square button by Copy/Paste on the right.
        bool onSide = t.placedIn("side_menu");
        auto sideSpr = ButtonSprite::create("Side", "goldFont.fnt", onSide ? "GJ_button_02.png" : "GJ_button_04.png", .8f);
        sideSpr->setScale(.5f);
        auto sideBtn = CCMenuItemExt::createSpriteExtra(sideSpr, [this, id](CCMenuItemSpriteExtra*) {
            auto tool = ToolStore::get().find(id);
            if (!tool) return;
            auto json = tool->json;
            bool had = tool->placedIn("side_menu");
            std::vector<matjson::Value> where;
            for (auto const& p : tool->placement) {
                if (p != "side_menu") where.push_back(matjson::Value(p));
            }
            if (!had) where.push_back(matjson::Value(std::string("side_menu")));
            json.set("placement", matjson::Value(std::move(where)));
            auto err = ToolStore::get().upsert(json);
            if (!err.empty()) {
                FLAlertLayer::create("Side button", displayText(err), "OK")->show();
                return;
            }
            // Rebuild after this click finishes: it removes the button being clicked.
            Ref<ToolsPopup> sideSelf = this;
            geode::queueInMainThread([sideSelf] {
                refreshEditorToolButtons();
                sideSelf->rebuild();
            });
        });
        sideBtn->setPosition({w - 122.f, rowH / 2.f});
        menu->addChild(sideBtn);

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
        // show() pops the popup up to full size; pop it up to the tool's size instead.
        if (recipe.popupScale != 1.f && p->m_mainLayer) {
            p->m_mainLayer->stopAllActions();
            p->m_mainLayer->setScale(recipe.popupScale * .1f);
            p->m_mainLayer->runAction(CCEaseElasticOut::create(CCScaleTo::create(.5f, recipe.popupScale), .6f));
        }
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

// "#rrggbb" or "rrggbb" (spaces ignored) -> color
static bool parseHexColor(std::string const& text, ccColor3B& out) {
    std::string s;
    for (char c : text) {
        if (!std::isspace(static_cast<unsigned char>(c))) s += c;
    }
    if (!s.empty() && s[0] == '#') s.erase(0, 1);
    if (s.size() != 6 || !std::all_of(s.begin(), s.end(), [](char c) { return std::isxdigit(static_cast<unsigned char>(c)) != 0; }))
        return false;
    unsigned long v = std::stoul(s, nullptr, 16);
    out = {static_cast<GLubyte>((v >> 16) & 255), static_cast<GLubyte>((v >> 8) & 255), static_cast<GLubyte>(v & 255)};
    return true;
}

// Text params whose default is a "#rrggbb" color get a swatch and a Pick
// button (Geode's color picker).
static bool isColorParam(ParamInfo const& p) {
    ccColor3B c;
    return p.type == "text" && p.picker.empty() && p.buttonCall.empty() && p.defaultValue.isString() &&
        parseHexColor(p.defaultValue.asString().unwrapOr(""), c);
}

// One or two columns of fields (two when there are more than 4, so the popup
// always fits on screen). Group fields get "Next free"; color fields get
// "Pick"; script tools can add their own button next to a field.
bool ToolParamsPopup::initParams(Recipe const& recipe) {
    size_t n = recipe.params.size();
    int cols = n > 4 ? 2 : 1;
    int rows = static_cast<int>((n + cols - 1) / cols);
    bool anyButton = std::any_of(recipe.params.begin(), recipe.params.end(), [](ParamInfo const& p) {
        return p.type == "group" || !p.buttonCall.empty() || !p.picker.empty() || isColorParam(p);
    });
    bool anySlider = std::any_of(recipe.params.begin(), recipe.params.end(), [](ParamInfo const& p) { return p.slider; });
    // sliders sit under their label + field, so rows get taller when there are any
    float const rowH = anySlider ? 50.f : 34.f;
    float const colW = cols == 1 ? 300.f : 262.f;
    float const w = cols == 1 ? 320.f : 544.f;
    float const h = 112.f + rowH * static_cast<float>(rows);
    float const btnW = anyButton ? 58.f : 0.f;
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
    for (size_t i = 0; i < n; ++i) {
        auto const& p = recipe.params[i];
        int col = static_cast<int>(i) / rows, row = static_cast<int>(i) % rows;
        float x0 = 10.f + col * colW;
        float y = h - 66.f - row * rowH;
        if (anySlider) y -= 6.f;
        if (p.slider) y += 9.f;
        bool text = p.type == "text";
        bool color = isColorParam(p);
        float inputW = text ? 104.f : 84.f;
        float inputX = x0 + colW - btnW - inputW / 2.f - 6.f;

        auto label = fittedLabel(p.label, "bigFont.fnt", .45f, colW - btnW - inputW - 24.f - (color ? 20.f : 0.f));
        label->setAnchorPoint({0.f, .5f});
        label->setPosition({x0 + 10.f, y});
        m_mainLayer->addChild(label);

        matjson::Value initial = last.isObject() && last.contains(p.id) ? last[p.id] : p.defaultValue;
        if (p.type == "bool") {
            auto toggler = CCMenuItemExt::createTogglerWithStandardSprites(.7f, [](CCMenuItemToggler*) {});
            bool on = initial.isBool() ? initial.asBool().unwrapOr(false)
                : (initial.isNumber() ? initial.asDouble().unwrapOr(0) != 0 : valueToText(initial) == "1");
            toggler->toggle(on);
            toggler->setPosition({inputX, y});
            m_buttonMenu->addChild(toggler);
            m_toggles.emplace_back(p.id, toggler);
        }
        else {
            auto input = TextInput::create(inputW, text ? "text" : "number", text ? "chatFont.fnt" : "bigFont.fnt");
            if (!text) {
                input->setCommonFilter(p.type == "number" ? CommonFilter::Float : CommonFilter::Int);
                input->setNumericMode(true);
            }
            else {
                input->setCommonFilter(CommonFilter::Text);
            }
            input->setString(valueToText(initial));
            input->setPosition({inputX, y});
            m_mainLayer->addChild(input);
            m_inputs.emplace_back(p.id, input);

            if (color) {
                ccColor3B c = {255, 255, 255};
                parseHexColor(input->getString(), c);
                auto swatch = CCLayerColor::create(ccc4(c.r, c.g, c.b, 255), 14.f, 14.f);
                swatch->setPosition({inputX - inputW / 2.f - 19.f, y - 7.f});
                m_mainLayer->addChild(swatch);
                m_swatches.emplace_back(p.id, swatch);
                std::string id = p.id;
                input->setCallback([this, id](std::string const&) { this->updateSwatch(id); });
            }

            if (p.slider) {
                auto slider = SliderNode::create([](SliderNode*, float) {});
                slider->setMin(static_cast<float>(p.min));
                slider->setMax(static_cast<float>(p.max));
                if (p.type == "int") slider->setSnapStep(1.f);
                double start = 0;
                if (!parseNumber(input->getString(), start)) start = p.defaultValue.asDouble().unwrapOr(p.min);
                slider->setValue(static_cast<float>(std::clamp(start, p.min, p.max)));
                float sliderW = colW - 28.f;
                slider->setContentSize({sliderW, slider->getContentSize().height});
                slider->setAnchorPoint({.5f, .5f});
                slider->setPosition({x0 + 14.f + sliderW / 2.f, y - 19.f});
                m_mainLayer->addChild(slider);
                // keep the typed value (the slider rewrites the field otherwise)
                std::string typed = input->getString();
                slider->linkTextInput(input, p.type == "int" ? 0 : 2);
                input->setString(typed);
            }
        }

        std::string btnLabel = !p.buttonLabel.empty() ? p.buttonLabel
            : p.type == "group" ? "Next free"
            : p.picker == "font" ? "Fonts"
            : color ? "Pick" : "";
        if (!btnLabel.empty()) {
            auto spr = ButtonSprite::create(btnLabel.c_str(), "goldFont.fnt", "GJ_button_04.png", .8f);
            spr->setScale(std::min(.45f, (btnW - 4.f) / std::max(1.f, spr->getContentWidth())));
            std::string id = p.id, call = p.buttonCall, picker = p.buttonLabel.empty() ? p.picker : "";
            int count = p.count;
            auto btn = CCMenuItemExt::createSpriteExtra(spr, [this, id, call, count, picker, color](CCMenuItemSpriteExtra*) {
                if (!call.empty()) this->onScriptButton(call);
                else if (picker == "font") this->onPickFont(id);
                else if (color) this->onPickColor(id);
                else this->onNextFree(id, count);
            });
            btn->setPosition({x0 + colW - btnW / 2.f - 2.f, y});
            m_buttonMenu->addChild(btn);
        }
    }

    auto runSpr = ButtonSprite::create("Run", "goldFont.fnt", "GJ_button_01.png", .8f);
    auto runBtn = CCMenuItemExt::createSpriteExtra(runSpr, [this](CCMenuItemSpriteExtra*) { this->onRun(); });
    runBtn->setPosition({w / 2.f, 28.f});
    m_buttonMenu->addChild(runBtn);

    // group fields marked auto_free start on the next free group(s)
    for (auto const& p : recipe.params) {
        if (p.type == "group" && p.autoFree) this->onNextFree(p.id, p.count);
    }
    return true;
}

matjson::Value ToolParamsPopup::currentParams() const {
    auto recipe = ToolStore::get().find(m_toolId);
    auto params = matjson::Value::object();
    for (auto const& [id, input] : m_inputs) {
        ParamInfo const* info = nullptr;
        if (recipe) {
            for (auto const& p : recipe->params) {
                if (p.id == id) info = &p;
            }
        }
        std::string text = input->getString();
        double num;
        if (info && info->type != "text" && parseNumber(text, num)) params.set(id, num);
        else params.set(id, text);
    }
    for (auto const& [id, toggler] : m_toggles) {
        params.set(id, toggler->isToggled());
    }
    return params;
}

void ToolParamsPopup::setParam(std::string const& id, matjson::Value const& value) {
    for (auto const& [pid, input] : m_inputs) {
        if (pid == id) input->setString(valueToText(value));
    }
    for (auto const& [pid, toggler] : m_toggles) {
        if (pid != id) continue;
        bool on = value.isBool() ? value.asBool().unwrapOr(false) : (value.isNumber() && value.asDouble().unwrapOr(0) != 0);
        toggler->toggle(on);
    }
}

void ToolParamsPopup::onPickFont(std::string const& id) {
    std::string current;
    for (auto const& [pid, input] : m_inputs) {
        if (pid == id) current = input->getString();
    }
    Ref<ToolParamsPopup> self = this;
    FontPickerPopup::open(current, [self, id](std::string const& name) { self->setParam(id, matjson::Value(name)); });
}

void ToolParamsPopup::onPickColor(std::string const& id) {
    ccColor3B current = {255, 255, 255};
    for (auto const& [pid, input] : m_inputs) {
        if (pid == id) parseHexColor(input->getString(), current);
    }
    auto picker = ColorPickPopup::create(current);
    if (!picker) return;
    Ref<ToolParamsPopup> self = this;
    picker->setCallback([self, id](ccColor4B const& c) {
        char hex[8];
        std::snprintf(hex, sizeof(hex), "#%02x%02x%02x", c.r, c.g, c.b);
        self->setParam(id, matjson::Value(std::string(hex)));
        self->updateSwatch(id);
    });
    picker->show();
}

void ToolParamsPopup::updateSwatch(std::string const& id) {
    std::string text;
    for (auto const& [pid, input] : m_inputs) {
        if (pid == id) text = input->getString();
    }
    ccColor3B c;
    if (!parseHexColor(text, c)) return;
    for (auto const& [sid, swatch] : m_swatches) {
        if (sid == id) swatch->setColor(c);
    }
}

void ToolParamsPopup::onNextFree(std::string const& id, int count) {
    auto lel = LevelEditorLayer::get();
    auto recipe = ToolStore::get().find(m_toolId);
    if (!lel || !recipe) return;
    // groups typed into the tool's other group fields count as taken
    std::set<int> taken;
    auto params = this->currentParams();
    for (auto const& p : recipe->params) {
        if (p.type != "group" || p.id == id || !params[p.id].isNumber()) continue;
        int g = static_cast<int>(params[p.id].asDouble().unwrapOr(0));
        for (int k = 0; k < p.count; ++k) {
            if (g + k > 0) taken.insert(g + k);
        }
    }
    int g = script::nextFreeGroup(lel, count, taken);
    if (g <= 0) {
        Notification::create("No free groups left", NotificationIcon::Warning)->show();
        return;
    }
    this->setParam(id, matjson::Value(g));
}

void ToolParamsPopup::onScriptButton(std::string const& call) {
    auto lel = LevelEditorLayer::get();
    auto recipe = ToolStore::get().find(m_toolId);
    if (!lel || !recipe || recipe->script.empty()) return;
    script::Options o;
    o.entry = call;
    o.params = scriptParams(*recipe, this->currentParams());
    auto res = script::runInEditor(lel, recipe->script, recipe->id, std::move(o));
    script::showMessages(res, recipe->label);
    if (!res.ok) {
        FLAlertLayer::create(recipe->name.c_str(), displayText(res.error), "OK")->show();
        return;
    }
    // the function returns new values for fields: {group = 12, center = 13}
    if (res.returned.isObject()) {
        for (auto const& [k, v] : res.returned) this->setParam(k, v);
    }
}

void ToolParamsPopup::onRun() {
    auto recipe = ToolStore::get().find(m_toolId);
    if (!recipe) {
        this->onClose(nullptr);
        return;
    }
    auto params = this->currentParams();
    ToolStore::get().setLastParams(m_toolId, params);
    std::string id = m_toolId;
    geode::queueInMainThread([id, params] {
        if (auto r = ToolStore::get().find(id)) runToolNow(*r, params);
    });
    this->onClose(nullptr);
}

} // namespace cgd
