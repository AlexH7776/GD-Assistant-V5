#include "UIRules.hpp"

#include "ChatPopup.hpp"
#include "TextUtil.hpp"
#include "ToolStore.hpp"
#include "ToolsUI.hpp"

#include <Geode/binding/ButtonSprite.hpp>
#include <Geode/binding/CCMenuItemSpriteExtra.hpp>
#include <Geode/binding/EditorUI.hpp>
#include <Geode/binding/ObjectToolbox.hpp>
#include <Geode/utils/file.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <functional>
#include <map>
#include <optional>
#include <set>

using namespace geode::prelude;

namespace cgd::uirules {

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------
static bool has(matjson::Value const& r, char const* key) {
    return r.contains(key) && !r[key].isNull();
}

static float num(matjson::Value const& v, float def = 0.f) {
    return v.isNumber() ? static_cast<float>(v.asDouble().unwrapOr(def)) : def;
}

static std::string str(matjson::Value const& v) {
    return v.isString() ? v.asString().unwrap() : std::string();
}

static double round1(double v) {
    return std::round(v * 10.0) / 10.0;
}

static std::optional<ccColor3B> parseColor(std::string s) {
    if (!s.empty() && s[0] == '#') s = s.substr(1);
    if (s.size() == 3) s = std::string{s[0], s[0], s[1], s[1], s[2], s[2]};
    if (s.size() != 6) return std::nullopt;
    unsigned v = 0;
    auto res = std::from_chars(s.data(), s.data() + s.size(), v, 16);
    if (res.ec != std::errc() || res.ptr != s.data() + s.size()) return std::nullopt;
    return ccColor3B{static_cast<GLubyte>(v >> 16), static_cast<GLubyte>((v >> 8) & 0xFF), static_cast<GLubyte>(v & 0xFF)};
}

static std::string typeName(CCNode* node) {
    std::string name(geode::cocos::getObjectName(node));
    for (std::string prefix : {"class ", "struct "}) {
        if (name.starts_with(prefix)) name = name.substr(prefix.size());
    }
    if (name.starts_with("cocos2d::")) name = name.substr(9);
    return name;
}

static std::vector<std::string> splitPath(std::string const& s) {
    std::vector<std::string> out;
    size_t start = 0;
    while (start <= s.size()) {
        size_t end = s.find('/', start);
        if (end == std::string::npos) end = s.size();
        out.push_back(s.substr(start, end - start));
        start = end + 1;
    }
    return out;
}

static CCNode* childFor(CCNode* parent, std::string const& seg) {
    auto lb = seg.find('[');
    if (lb != std::string::npos && seg.size() > lb + 1 && seg.back() == ']') {
        int idx = -1;
        auto inner = seg.substr(lb + 1, seg.size() - lb - 2);
        auto res = std::from_chars(inner.data(), inner.data() + inner.size(), idx);
        if (res.ec == std::errc() && res.ptr == inner.data() + inner.size() && idx >= 0) {
            auto type = seg.substr(0, lb);
            auto children = parent->getChildren();
            if (!children) return nullptr;
            int n = 0;
            for (auto c : CCArrayExt<CCNode*>(children)) {
                if (!type.empty() && typeName(c).find(type) == std::string::npos) continue;
                if (n++ == idx) return c;
            }
            return nullptr;
        }
    }
    if (auto c = parent->getChildByID(seg)) return c;
    return parent->getChildByIDRecursive(seg);
}

CCNode* resolve(CCNode* root, std::string const& selector) {
    if (!root) return nullptr;
    auto parts = splitPath(selector);
    CCNode* cur = root;
    size_t i = 0;
    while (i < parts.size()) {
        if (parts[i].empty()) { ++i; continue; }
        // Node IDs can contain '/' (mod IDs like "mod.id/name"), so try longer joins too.
        CCNode* found = nullptr;
        size_t used = 0;
        std::string joined;
        for (size_t j = i; j < parts.size(); ++j) {
            joined = j == i ? parts[j] : joined + "/" + parts[j];
            if (auto c = childFor(cur, joined)) {
                found = c;
                used = j - i + 1;
                break;
            }
        }
        if (!found) return nullptr;
        cur = found;
        i += used;
    }
    return cur;
}

CCRect screenRect(CCNode* node) {
    auto bb = node->boundingBox();
    auto parent = node->getParent();
    if (!parent) return bb;
    auto a = parent->convertToWorldSpace(bb.origin);
    auto b = parent->convertToWorldSpace(CCPoint(bb.getMaxX(), bb.getMaxY()));
    return CCRect(std::min(a.x, b.x), std::min(a.y, b.y), std::abs(b.x - a.x), std::abs(b.y - a.y));
}

// ---------------------------------------------------------------------------
// Tree dump
// ---------------------------------------------------------------------------
static matjson::Value describe(CCNode* c, std::string const& path) {
    auto o = matjson::Value::object();
    o["path"] = path;
    o["type"] = typeName(c);
    auto r = screenRect(c);
    o["screen"] = matjson::Value(std::vector<matjson::Value>{round1(r.origin.x), round1(r.origin.y), round1(r.size.width), round1(r.size.height)});
    o["pos"] = matjson::Value(std::vector<matjson::Value>{round1(c->getPositionX()), round1(c->getPositionY())});
    if (c->getScaleX() == c->getScaleY()) {
        if (c->getScale() != 1.f) o["scale"] = round1(c->getScale() * 100.0) / 100.0;
    }
    else {
        o["scale_x"] = round1(c->getScaleX() * 100.0) / 100.0;
        o["scale_y"] = round1(c->getScaleY() * 100.0) / 100.0;
    }
    if (!c->isVisible()) o["visible"] = false;
    if (c->getZOrder() != 0) o["z"] = c->getZOrder();
    if (auto n = c->getChildrenCount()) o["children"] = static_cast<int>(n);
    if (c->getLayout()) o["layout"] = true;
    if (auto lbl = typeinfo_cast<CCLabelBMFont*>(c)) {
        if (auto s = lbl->getString()) o["text"] = std::string(s).substr(0, 60);
    }
    if (auto item = typeinfo_cast<CCMenuItem*>(c); item && !item->isEnabled()) o["enabled"] = false;
    return o;
}

matjson::Value tree(EditorUI* ui, std::string const& rootSel, int depth, int limit) {
    auto out = matjson::Value::object();
    CCNode* root = rootSel.empty() ? static_cast<CCNode*>(ui) : resolve(ui, rootSel);
    if (!root) {
        out["error"] = "no node matches '" + rootSel + "'";
        return out;
    }
    depth = std::clamp(depth, 1, 12);
    limit = std::clamp(limit, 1, 1500);
    std::vector<matjson::Value> nodes;
    bool truncated = false;
    std::string base = rootSel;
    while (!base.empty() && base.back() == '/') base.pop_back();

    std::function<void(CCNode*, std::string const&, int)> walk = [&](CCNode* n, std::string const& path, int d) {
        auto children = n->getChildren();
        if (!children) return;
        std::map<std::string, int> idCount;
        for (auto c : CCArrayExt<CCNode*>(children)) {
            std::string id = c->getID();
            if (!id.empty()) ++idCount[id];
        }
        int idx = 0;
        for (auto c : CCArrayExt<CCNode*>(children)) {
            int i = idx++;
            if (static_cast<int>(nodes.size()) >= limit) {
                truncated = true;
                return;
            }
            std::string id = c->getID();
            std::string seg = (!id.empty() && idCount[id] == 1) ? id : fmt::format("[{}]", i);
            std::string p = path.empty() ? seg : path + "/" + seg;
            nodes.push_back(describe(c, p));
            if (d < depth) walk(c, p, d + 1);
        }
    };
    walk(root, base, 1);

    auto win = CCDirector::get()->getWinSize();
    out["screen_size"] = matjson::Value(std::vector<matjson::Value>{round1(win.width), round1(win.height)});
    out["nodes"] = matjson::Value(std::move(nodes));
    if (truncated) out["truncated"] = true;
    return out;
}

// ---------------------------------------------------------------------------
// Saved rules
// ---------------------------------------------------------------------------
static asp::fs::Path rulesPath() {
    return Mod::get()->getSaveDir() / "ui.json";
}

static matjson::Value& stored() {
    static matjson::Value rules = matjson::Value::array();
    static bool loaded = false;
    if (!loaded) {
        loaded = true;
        auto path = rulesPath();
        if (path.exists()) {
            auto res = utils::file::readJson(path);
            if (res) {
                auto json = res.unwrap();
                if (json.isArray()) rules = json;
            }
            else {
                log::warn("Couldn't read {}: {}", path.string(), res.unwrapErr());
            }
        }
    }
    return rules;
}

matjson::Value rules() {
    return stored();
}

std::string setRules(matjson::Value const& list) {
    if (!list.isArray()) return "rules must be a list";
    if (list.size() > 500) return "at most 500 rules";
    std::set<std::string> ids;
    static std::set<std::string> const ADDS = {"button", "label", "menu", "panel", "sprite"};
    for (auto const& r : list) {
        if (!r.isObject()) return "each rule must be an object";
        auto id = str(r["id"]);
        if (id.empty() || id.size() > 60) return "each rule needs an id (1-60 characters)";
        if (!ids.insert(id).second) return "duplicate rule id '" + id + "'";
        bool hasAdd = r.contains("add"), hasTarget = r.contains("target");
        if (hasAdd == hasTarget) return "rule '" + id + "': give either target (change a node) or add (make a new one)";
        if (hasAdd && !ADDS.contains(str(r["add"])))
            return "rule '" + id + "': add must be button, label, menu, panel or sprite";
        if (hasTarget && str(r["target"]).empty()) return "rule '" + id + "': target must be a selector";
    }
    stored() = list;
    auto dir = Mod::get()->getSaveDir();
    (void)utils::file::createDirectoryAll(dir);
    auto res = utils::file::writeStringSafe(rulesPath(), list.dump());
    if (!res) return "couldn't save the rules: " + res.unwrapErr().toString();
    return "";
}

// ---------------------------------------------------------------------------
// Applying
// ---------------------------------------------------------------------------
namespace {
struct Orig {
    Ref<CCNode> node;
    Ref<CCNode> parent;
    int z = 0;
    unsigned arrival = 0;
    CCPoint pos, anchor;
    CCSize size;
    float sx = 1.f, sy = 1.f, rot = 0.f, baseScale = 1.f;
    bool visible = true, enabled = true, hasRGBA = false, cascadeO = false, cascadeC = false;
    GLubyte opacity = 255;
    ccColor3B color{255, 255, 255};
};

struct State {
    EditorUI* ui = nullptr;
    std::vector<Orig> origs;
    std::vector<Ref<CCNode>> added;
    std::set<CCNode*> addedSet;
    Ref<CCNode> holder;
    matjson::Value report = matjson::Value::array();
    bool shown = true; // false while the editor hides its UI (playtest)
};
} // namespace

static State& state() {
    static State s;
    return s;
}

matjson::Value lastReport() {
    return state().report;
}

static bool isAdded(CCNode* n) {
    auto& st = state();
    for (auto p = n; p; p = p->getParent()) {
        if (st.addedSet.contains(p)) return true;
    }
    return false;
}

static void remember(CCNode* n) {
    auto& st = state();
    if (isAdded(n)) return;
    for (auto const& o : st.origs) {
        if (o.node.data() == n) return;
    }
    Orig o;
    o.node = n;
    o.parent = n->getParent();
    o.z = n->getZOrder();
    o.arrival = n->getOrderOfArrival();
    o.pos = n->getPosition();
    o.anchor = n->getAnchorPoint();
    o.size = n->getContentSize();
    o.sx = n->getScaleX();
    o.sy = n->getScaleY();
    o.rot = n->getRotation();
    o.visible = n->isVisible();
    if (auto item = typeinfo_cast<CCMenuItem*>(n)) o.enabled = item->isEnabled();
    if (auto ex = typeinfo_cast<CCMenuItemSpriteExtra*>(n)) o.baseScale = ex->m_baseScale;
    if (auto rgba = typeinfo_cast<CCRGBAProtocol*>(n)) {
        o.hasRGBA = true;
        o.opacity = rgba->getOpacity();
        o.color = rgba->getColor();
        o.cascadeO = rgba->isCascadeOpacityEnabled();
        o.cascadeC = rgba->isCascadeColorEnabled();
    }
    st.origs.push_back(std::move(o));
}

static void rememberChildren(CCNode* parent) {
    if (auto children = parent->getChildren()) {
        for (auto c : CCArrayExt<CCNode*>(children)) remember(c);
    }
}

static void moveTo(CCNode* n, CCNode* parent, int z) {
    n->retain();
    n->removeFromParentAndCleanup(false);
    parent->addChild(n, z);
    n->release();
}

static void restore(Orig& o) {
    auto n = o.node.data();
    // Gone from the tree (e.g. our tool buttons were rebuilt): leave it gone.
    if (!n->getParent()) return;
    if (o.parent && n->getParent() != o.parent.data()) {
        moveTo(n, o.parent, o.z);
        n->setOrderOfArrival(o.arrival);
    }
    else if (n->getZOrder() != o.z) {
        n->getParent()->reorderChild(n, o.z);
        n->setOrderOfArrival(o.arrival);
    }
    n->setAnchorPoint(o.anchor);
    n->setContentSize(o.size);
    n->setScaleX(o.sx);
    n->setScaleY(o.sy);
    n->setRotation(o.rot);
    n->setPosition(o.pos);
    n->setVisible(o.visible);
    if (auto item = typeinfo_cast<CCMenuItem*>(n)) item->setEnabled(o.enabled);
    if (auto ex = typeinfo_cast<CCMenuItemSpriteExtra*>(n)) ex->m_baseScale = o.baseScale;
    if (o.hasRGBA) {
        if (auto rgba = typeinfo_cast<CCRGBAProtocol*>(n)) {
            rgba->setCascadeOpacityEnabled(o.cascadeO);
            rgba->setCascadeColorEnabled(o.cascadeC);
            rgba->setOpacity(o.opacity);
            rgba->setColor(o.color);
        }
    }
}

void reset() {
    auto& st = state();
    st.ui = nullptr;
    st.origs.clear();
    st.added.clear();
    st.addedSet.clear();
    st.holder = nullptr;
    st.report = matjson::Value::array();
    st.shown = true;
}

void unapply(EditorUI* ui) {
    auto& st = state();
    if (st.ui != ui) {
        reset();
        st.ui = ui;
        return;
    }
    for (auto it = st.origs.rbegin(); it != st.origs.rend(); ++it) restore(*it);
    st.origs.clear();
    for (auto& n : st.added) {
        if (n->getParent()) n->removeFromParentAndCleanup(true);
    }
    st.added.clear();
    st.addedSet.clear();
}

// ---- making new nodes ----
static CCSprite* objectSprite(int id) {
    if (id <= 0) return nullptr;
    auto tb = ObjectToolbox::sharedState();
    if (!tb) return nullptr;
    auto frame = tb->intKeyToFrame(id);
    if (!frame || !CCSpriteFrameCache::get()->spriteFrameByName(frame)) return nullptr;
    return CCSprite::createWithSpriteFrameName(frame);
}

static CCSprite* namedSprite(std::string const& name) {
    if (name.empty()) return nullptr;
    if (CCSpriteFrameCache::get()->spriteFrameByName(name.c_str())) return CCSprite::createWithSpriteFrameName(name.c_str());
    return CCSprite::create(name.c_str());
}

static CircleBaseColor circleColor(std::string const& c) {
    if (c == "pink") return CircleBaseColor::Pink;
    if (c == "gray") return CircleBaseColor::Gray;
    if (c == "blue") return CircleBaseColor::Blue;
    if (c == "cyan") return CircleBaseColor::Cyan;
    if (c == "purple") return CircleBaseColor::DarkPurple;
    if (c == "aqua") return CircleBaseColor::DarkAqua;
    if (c == "red") return CircleBaseColor::Red;
    return CircleBaseColor::Green;
}

static CircleBaseSize circleSize(std::string const& s) {
    if (s == "tiny") return CircleBaseSize::Tiny;
    if (s == "small_alt") return CircleBaseSize::SmallAlt;
    if (s == "medium") return CircleBaseSize::Medium;
    if (s == "medium_alt") return CircleBaseSize::MediumAlt;
    if (s == "big") return CircleBaseSize::Big;
    if (s == "big_alt") return CircleBaseSize::BigAlt;
    if (s == "large") return CircleBaseSize::Large;
    return CircleBaseSize::Small;
}

static EditorBaseColor editorColor(std::string const& c) {
    if (c == "blue" || c == "lightblue") return EditorBaseColor::LightBlue;
    if (c == "green") return EditorBaseColor::Green;
    if (c == "orange") return EditorBaseColor::Orange;
    if (c == "darkgray") return EditorBaseColor::DarkGray;
    if (c == "gray") return EditorBaseColor::Gray;
    if (c == "pink") return EditorBaseColor::Pink;
    if (c == "teal") return EditorBaseColor::Teal;
    if (c == "aqua") return EditorBaseColor::Aqua;
    if (c == "magenta") return EditorBaseColor::Magenta;
    if (c == "dimgreen") return EditorBaseColor::DimGreen;
    if (c == "brightgreen") return EditorBaseColor::BrightGreen;
    if (c == "salmon") return EditorBaseColor::Salmon;
    return EditorBaseColor::Cyan;
}

static char const* textButtonBg(std::string const& c) {
    if (c == "cyan") return "GJ_button_02.png";
    if (c == "blue") return "GJ_button_03.png";
    if (c == "gray") return "GJ_button_04.png";
    if (c == "red") return "GJ_button_05.png";
    if (c == "pink") return "GJ_button_06.png";
    return "GJ_button_01.png";
}

static CCNode* buttonTop(CCNode* icon, std::string const& label) {
    if (icon && label.empty()) return icon;
    if (!icon) return fittedLabel(label.empty() ? std::string("?") : label, "bigFont.fnt", .7f, 56.f);
    auto top = CCNode::create();
    top->setContentSize({60.f, 60.f});
    top->setAnchorPoint({.5f, .5f});
    limitNodeSize(icon, {50.f, 34.f}, 1.f, .05f);
    icon->setPosition({30.f, 38.f});
    top->addChild(icon);
    auto lbl = fittedLabel(label, "bigFont.fnt", .45f, 58.f);
    lbl->setPosition({30.f, 10.f});
    top->addChild(lbl);
    return top;
}

static void runButtonAction(std::string const& tool, std::string const& click, std::string const& action) {
    if (!tool.empty()) {
        if (!ToolStore::get().find(tool)) {
            Notification::create("No tool '" + tool + "' anymore", NotificationIcon::Warning)->show();
            return;
        }
        startTool(tool);
        return;
    }
    if (!click.empty()) {
        auto ui = EditorUI::get();
        if (!ui) return;
        if (auto item = typeinfo_cast<CCMenuItem*>(resolve(ui, click))) {
            item->activate();
        }
        else {
            Notification::create("Button '" + click + "' not found", NotificationIcon::Warning)->show();
        }
        return;
    }
    if (action == "chat") ChatPopup::open();
    else if (action == "tools") ToolsPopup::open();
}

using Problem = std::function<void(std::string)>;

static CCNode* buttonSprite(matjson::Value const& r, Problem const& problem) {
    auto toolId = str(r["tool"]);
    Recipe const* tool = toolId.empty() ? nullptr : ToolStore::get().find(toolId);
    if (!toolId.empty() && !tool) problem("no tool '" + toolId + "' (the button shows anyway)");
    std::string shape = str(r["shape"]);
    std::string base = str(r["base"]);

    CCNode* icon = nullptr;
    if (r["icon"].isNumber()) icon = objectSprite(static_cast<int>(num(r["icon"])));
    else if (has(r, "sprite")) {
        icon = namedSprite(str(r["sprite"]));
        if (!icon) problem("sprite '" + str(r["sprite"]) + "' not found");
    }
    else if (tool && tool->icon > 0) icon = objectSprite(tool->icon);
    std::string label = str(r["label"]);
    if (!has(r, "label") && !icon && tool) label = tool->label;

    if (shape == "text") {
        return ButtonSprite::create((label.empty() ? std::string("?") : label).c_str(), "goldFont.fnt", textButtonBg(base), .8f);
    }
    auto top = buttonTop(icon, label);
    if (shape == "plain") return top;
    if (shape == "circle") return CircleButtonSprite::create(top, circleColor(base), circleSize(str(r["circle_size"])));
    if (base.empty() && tool) base = tool->color;
    return EditorButtonSprite::create(top, editorColor(base));
}

// Creates the node of an "add" rule inside `parent`. Returns it, or nullptr.
static CCNode* create(matjson::Value const& r, std::string const& id, CCNode* parent, Problem const& problem) {
    auto& st = state();
    auto kind = str(r["add"]);
    int z = has(r, "z") ? static_cast<int>(num(r["z"])) : 10;
    std::string nodeId = "ui-" + id;
    auto track = [&](CCNode* n) {
        st.added.push_back(n);
        st.addedSet.insert(n);
    };

    if (kind == "button") {
        auto spr = buttonSprite(r, problem);
        if (!spr) {
            problem("couldn't make the button's sprite");
            return nullptr;
        }
        auto tool = str(r["tool"]), click = str(r["click"]), action = str(r["action"]);
        if (tool.empty() && click.empty() && action.empty()) problem("the button does nothing (give tool, click or action)");
        auto btn = CCMenuItemExt::createSpriteExtra(spr, [tool, click, action](CCMenuItemSpriteExtra*) {
            runButtonAction(tool, click, action);
        });
        btn->setID(nodeId);
        if (typeinfo_cast<CCMenu*>(parent)) {
            parent->addChild(btn);
            track(btn);
        }
        else {
            // Buttons only work inside a menu: wrap it in one at the parent's origin.
            auto menu = CCMenu::create();
            menu->setPosition({0.f, 0.f});
            menu->setID(nodeId + "-menu");
            parent->addChild(menu, z);
            menu->addChild(btn);
            track(menu);
        }
        return btn;
    }

    CCNode* node = nullptr;
    if (kind == "label") {
        auto font = has(r, "font") ? str(r["font"]) : std::string("bigFont.fnt");
        auto text = str(r["text"]);
        auto lbl = CCLabelBMFont::create(text.c_str(), font.c_str());
        if (!lbl) lbl = CCLabelBMFont::create(text.c_str(), "bigFont.fnt");
        node = lbl;
    }
    else if (kind == "menu") {
        auto menu = CCMenu::create();
        menu->setPosition({0.f, 0.f});
        node = menu;
    }
    else if (kind == "panel") {
        auto panel = NineSlice::create(has(r, "sprite") ? str(r["sprite"]).c_str() : "square02b_001.png");
        if (!panel) {
            problem("couldn't make the panel");
            return nullptr;
        }
        panel->setContentSize({100.f, 60.f});
        panel->setColor({0, 0, 0});
        panel->setOpacity(120);
        node = panel;
    }
    else if (kind == "sprite") {
        CCSprite* spr = r["icon"].isNumber() ? objectSprite(static_cast<int>(num(r["icon"]))) : namedSprite(str(r["sprite"]));
        if (!spr) {
            problem("sprite not found");
            return nullptr;
        }
        node = spr;
    }
    if (!node) return nullptr;
    node->setID(nodeId);
    parent->addChild(node, z);
    track(node);
    return node;
}

// ---- changing nodes ----
// Is `n` the node `ancestor` or somewhere below it?
static bool isInside(CCNode* n, CCNode* ancestor) {
    for (auto p = n; p; p = p->getParent()) {
        if (p == ancestor) return true;
    }
    return false;
}

static void setScaleBoth(CCNode* n, float s) {
    n->setScale(s);
    if (auto ex = typeinfo_cast<CCMenuItemSpriteExtra*>(n)) ex->m_baseScale = s;
}

static void applyProps(EditorUI* ui, CCNode* node, matjson::Value const& r, bool isAddRule,
                       std::function<void(CCNode*)> const& markLayout, Problem const& problem) {
    auto& st = state();
    bool layoutParent = r["layout_parent"].asBool().unwrapOr(true);
    auto mark = [&](CCNode* p) { if (layoutParent) markLayout(p); };

    if (r["hide"].asBool().unwrapOr(false)) {
        mark(node->getParent());
        moveTo(node, st.holder, node->getZOrder());
        return;
    }
    if (!isAddRule && has(r, "parent")) {
        auto np = resolve(ui, str(r["parent"]));
        if (!np) problem("parent not found");
        else if (np == st.holder.data() || isInside(np, node)) problem("can't move a node into itself");
        else if (np != node->getParent()) {
            auto old = node->getParent();
            CCPoint world = old ? old->convertToWorldSpace(node->getPosition()) : node->getPosition();
            mark(old);
            moveTo(node, np, node->getZOrder());
            node->setPosition(np->convertToNodeSpace(world));
            mark(np);
            if (typeinfo_cast<CCMenuItem*>(node) && !typeinfo_cast<CCMenu*>(np))
                problem("moved a button out of a menu, so it can't be clicked");
        }
    }
    if (r.contains("visible")) {
        node->setVisible(r["visible"].asBool().unwrapOr(true));
        mark(node->getParent());
    }
    if (r.contains("enabled")) {
        if (auto item = typeinfo_cast<CCMenuItem*>(node)) item->setEnabled(r["enabled"].asBool().unwrapOr(true));
        else problem("enabled is only for buttons");
    }
    if (has(r, "size") && r["size"].isArray() && r["size"].size() == 2) {
        node->setContentSize({num(r["size"][0]), num(r["size"][1])});
    }
    if (has(r, "scale")) setScaleBoth(node, num(r["scale"], 1.f));
    if (has(r, "width")) {
        float w = node->getContentSize().width;
        if (w > 0.f) setScaleBoth(node, num(r["width"]) / w);
        else problem("this node has no width to scale");
    }
    if (has(r, "height")) {
        float h = node->getContentSize().height;
        if (h > 0.f) setScaleBoth(node, num(r["height"]) / h);
        else problem("this node has no height to scale");
    }
    if (has(r, "scale_x")) node->setScaleX(num(r["scale_x"], 1.f));
    if (has(r, "scale_y")) node->setScaleY(num(r["scale_y"], 1.f));
    if (has(r, "rotation")) node->setRotation(num(r["rotation"]));
    if (has(r, "anchor") && r["anchor"].isArray() && r["anchor"].size() == 2) {
        node->setAnchorPoint({num(r["anchor"][0]), num(r["anchor"][1])});
    }
    if (has(r, "opacity") || has(r, "color")) {
        if (auto rgba = typeinfo_cast<CCRGBAProtocol*>(node)) {
            if (has(r, "opacity")) {
                rgba->setCascadeOpacityEnabled(true);
                rgba->setOpacity(static_cast<GLubyte>(std::clamp(num(r["opacity"], 255.f), 0.f, 255.f)));
            }
            if (has(r, "color")) {
                if (auto c = parseColor(str(r["color"]))) {
                    rgba->setCascadeColorEnabled(true);
                    rgba->setColor(*c);
                }
                else problem("color must look like #rrggbb");
            }
        }
        else problem("this node has no color/opacity");
    }
    if (has(r, "z") && !isAddRule) {
        if (auto p = node->getParent()) p->reorderChild(node, static_cast<int>(num(r["z"])));
    }
    if (r["update_layout"].asBool().unwrapOr(false)) {
        if (node->getLayout()) markLayout(node);
        else problem("update_layout: this node has no layout");
    }
}

static void applyPosition(CCNode* node, matjson::Value const& r) {
    auto parent = node->getParent();
    if (!parent || parent == state().holder.data()) return;
    bool screen = str(r["space"]) == "screen";
    bool hx = has(r, "x") || has(r, "right");
    bool hy = has(r, "y") || has(r, "top");
    if (hx || hy) {
        if (screen) {
            auto win = CCDirector::get()->getWinSize();
            CCPoint world = parent->convertToWorldSpace(node->getPosition());
            if (has(r, "x")) world.x = num(r["x"]);
            else if (has(r, "right")) world.x = win.width - num(r["right"]);
            if (has(r, "y")) world.y = num(r["y"]);
            else if (has(r, "top")) world.y = win.height - num(r["top"]);
            node->setPosition(parent->convertToNodeSpace(world));
        }
        else {
            CCPoint p = node->getPosition();
            auto size = parent->getContentSize();
            if (has(r, "x")) p.x = num(r["x"]);
            else if (has(r, "right")) p.x = size.width - num(r["right"]);
            if (has(r, "y")) p.y = num(r["y"]);
            else if (has(r, "top")) p.y = size.height - num(r["top"]);
            node->setPosition(p);
        }
    }
    if (has(r, "dx") || has(r, "dy")) {
        node->setPosition(node->getPosition() + CCPoint(num(r["dx"]), num(r["dy"])));
    }
}

matjson::Value apply(EditorUI* ui) {
    unapply(ui);
    auto& st = state();
    st.ui = ui;
    if (!ui) return matjson::Value::array();
    if (!st.holder || st.holder->getParent() != ui) {
        auto holder = CCNode::create();
        holder->setVisible(false);
        holder->setID("hidden-by-rules");
        ui->addChild(holder);
        st.holder = holder;
    }

    std::vector<matjson::Value> problems;
    std::vector<std::pair<CCNode*, matjson::Value const*>> placed;
    std::vector<CCNode*> relayout;
    auto markLayout = [&](CCNode* p) {
        if (p && p->getLayout() && std::find(relayout.begin(), relayout.end(), p) == relayout.end()) relayout.push_back(p);
    };

    auto const& list = stored();
    for (auto const& r : list) {
        auto id = str(r["id"]);
        Problem problem = [&problems, id](std::string msg) {
            problems.push_back(matjson::makeObject({{"rule", id}, {"problem", std::move(msg)}}));
        };
        try {
            bool isAdd = r.contains("add");
            CCNode* node = nullptr;
            if (isAdd) {
                CCNode* parent = ui;
                if (has(r, "parent")) {
                    parent = resolve(ui, str(r["parent"]));
                    if (!parent) {
                        problem("parent '" + str(r["parent"]) + "' not found");
                        continue;
                    }
                }
                node = create(r, id, parent, problem);
                if (!node) continue;
                if (r["layout_parent"].asBool().unwrapOr(true)) {
                    rememberChildren(parent);
                    markLayout(parent);
                }
            }
            else {
                auto target = str(r["target"]);
                node = resolve(ui, target);
                if (!node) {
                    problem("target '" + target + "' not found");
                    continue;
                }
                if (node == ui || node == st.holder.data()) {
                    problem("that node can't be changed");
                    continue;
                }
                remember(node);
            }
            applyProps(ui, node, r, isAdd, markLayout, problem);
            placed.push_back({node, &r});
        }
        catch (std::exception const& e) {
            problem(e.what());
        }
    }
    for (auto p : relayout) {
        rememberChildren(p);
        p->updateLayout();
    }
    for (auto const& [node, r] : placed) applyPosition(node, *r);
    if (!st.shown) setShown(false);
    st.report = matjson::Value(std::move(problems));
    return st.report;
}

void setShown(bool shown) {
    auto& st = state();
    st.shown = shown;
    // Top-level added nodes only (buttons inside an added menu follow it).
    for (auto& n : st.added) {
        auto p = n->getParent();
        if (p && isAdded(p)) continue;
        n->setVisible(shown);
    }
}

} // namespace cgd::uirules
