#include "LiveOps.hpp"

#include "LevelBridge.hpp"
#include "Render.hpp"
#include "UIRules.hpp"
#include "recipe/RecipeEngine.hpp"
#include "script/GameScript.hpp"

#include <Geode/binding/ColorAction.hpp>
#include <Geode/binding/EditorUI.hpp>
#include <Geode/binding/GJEffectManager.hpp>
#include <Geode/binding/GJGameLevel.hpp>
#include <Geode/binding/GameObject.hpp>
#include <Geode/binding/LevelEditorLayer.hpp>
#include <Geode/binding/LevelSettingsObject.hpp>

#include <algorithm>
#include <charconv>
#include <unordered_map>

using namespace geode::prelude;

namespace cgd::live {

static matjson::Value error(std::string msg) {
    auto e = matjson::Value::object();
    e["error"] = std::move(msg);
    return e;
}

static std::unordered_map<int, GameObject*> objectsByUid(LevelEditorLayer* lel) {
    std::unordered_map<int, GameObject*> map;
    if (lel->m_objects) {
        map.reserve(lel->m_objects->count());
        for (auto obj : CCArrayExt<GameObject*>(lel->m_objects)) map[obj->m_uniqueID] = obj;
    }
    return map;
}

static matjson::Value objJson(GameObject* obj, LevelEditorLayer* lel) {
    auto o = matjson::Value::object();
    o["uid"] = obj->m_uniqueID;
    o["data"] = obj->getSaveString(lel);
    return o;
}

static int toInt(matjson::Value const& v, int def = 0) {
    if (!v.isNumber()) return def;
    return static_cast<int>(v.asDouble().unwrapOr(def));
}

static double toDouble(matjson::Value const& v, double def = 0) {
    return v.isNumber() ? v.asDouble().unwrapOr(def) : def;
}

static matjson::Value viewJson(LevelEditorLayer* lel) {
    auto view = matjson::Value::object();
    for (auto const& [k, v] : bridge::viewInfo(lel)) view[k] = v;
    return view;
}

static bool inGroup(GameObject* obj, LevelEditorLayer* lel, int group) {
    auto props = parseObjectString(obj->getSaveString(lel));
    auto groups = props.get("57");
    if (!groups) return false;
    std::string g = std::to_string(group);
    size_t start = 0;
    while (start <= groups->size()) {
        size_t end = groups->find('.', start);
        if (end == std::string::npos) end = groups->size();
        if (groups->compare(start, end - start, g) == 0 && end - start == g.size()) return true;
        start = end + 1;
    }
    return false;
}

static void growArea(ChangeRecord& rec, std::string const& data) {
    auto props = parseObjectString(data);
    double x = 0, y = 0;
    auto px = props.get("2");
    auto py = props.get("3");
    if (px) parseNumber(*px, x);
    if (py) parseNumber(*py, y);
    CCRect pt(static_cast<float>(x), static_cast<float>(y), 0.f, 0.f);
    if (!rec.hasArea) {
        rec.area = pt;
        rec.hasArea = true;
    }
    else {
        float minX = std::min(rec.area.getMinX(), pt.origin.x), maxX = std::max(rec.area.getMaxX(), pt.origin.x);
        float minY = std::min(rec.area.getMinY(), pt.origin.y), maxY = std::max(rec.area.getMaxY(), pt.origin.y);
        rec.area = CCRect(minX, minY, maxX - minX, maxY - minY);
    }
}

static std::string withEditorLayer(std::string const& data, short layer) {
    if (layer <= 0) return data;
    auto props = parseObjectString(data);
    if (props.has("20")) return data;
    props.set("20", std::to_string(layer));
    return serializeObject(props);
}

// Removes an object without touching GD's undo list. Only deselects the object
// itself; the rest of the user's selection stays as it is.
static void removeFromLevel(GameObject* obj, LevelEditorLayer* lel) {
    obj->retain();
    if (obj->m_isSelected && lel->m_editorUI) lel->m_editorUI->deselectObject(obj);
    if (obj->m_linkedGroup > 0) {
        if (auto sticky = lel->getStickyGroup(obj->m_linkedGroup)) sticky->removeObject(obj, true);
    }
    lel->removeObject(obj, true);
    obj->release();
}

// Creates objects from save strings; returns the created objects lined up with
// `datas` (nullptr where GD skipped one). Objects that couldn't be lined up go
// into `extras`.
static std::vector<GameObject*> createObjects(LevelEditorLayer* lel, std::vector<std::string> const& datas,
                                              std::vector<int> const& ids, std::vector<GameObject*>* extras = nullptr) {
    std::vector<GameObject*> out(datas.size(), nullptr);
    if (datas.empty()) return out;
    std::string str;
    for (auto const& d : datas) {
        str += d;
        str += ';';
    }
    auto created = lel->createObjectsFromString(str, true, true);
    if (!created) return out;
    if (created->count() == datas.size()) {
        for (size_t i = 0; i < datas.size(); ++i) out[i] = static_cast<GameObject*>(created->objectAtIndex(static_cast<unsigned>(i)));
        return out;
    }
    // GD skipped some (invalid IDs); line the rest up by object ID.
    unsigned ai = 0;
    for (size_t i = 0; i < datas.size() && ai < created->count(); ++i) {
        auto obj = static_cast<GameObject*>(created->objectAtIndex(ai));
        if (obj->m_objectID != ids[i]) continue;
        out[i] = obj;
        ++ai;
    }
    for (; ai < created->count(); ++ai) {
        if (extras) extras->push_back(static_cast<GameObject*>(created->objectAtIndex(ai)));
    }
    return out;
}

static int idOf(std::string const& data) {
    auto props = parseObjectString(data);
    double id = 0;
    if (auto v = props.get("1")) parseNumber(*v, id);
    return static_cast<int>(id);
}

static GJEffectManager* effects(LevelEditorLayer* lel) {
    if (lel->m_levelSettings && lel->m_levelSettings->m_effectManager) return lel->m_levelSettings->m_effectManager;
    return lel->m_effectManager;
}

static std::string hexColor(ccColor3B c) {
    return fmt::format("#{:02x}{:02x}{:02x}", c.r, c.g, c.b);
}

static void setColorAction(GJEffectManager* em, ColorAction* a, ccColor3B c, float opacity, bool blending, int copyID, int playerColor) {
    a->m_fromColor = c;
    a->m_toColor = c;
    a->m_color = c;
    a->m_fromOpacity = opacity;
    a->m_toOpacity = opacity;
    a->m_currentOpacity = opacity;
    a->m_blending = blending;
    a->m_copyID = copyID;
    a->m_playerColor = playerColor;
    em->colorActionChanged(a);
    if (a->m_colorSprite && a->m_copyID == 0) em->updateColorAction(a);
}

// The level's start colors live in the level settings' effect manager; the
// editor may draw from its own manager. Change both (when they differ).
static void setChannel(LevelEditorLayer* lel, int id, ccColor3B c, float opacity, bool blending, int copyID, int playerColor) {
    GJEffectManager* managers[2] = {effects(lel), lel->m_effectManager};
    for (int i = 0; i < 2; ++i) {
        auto em = managers[i];
        if (!em || (i == 1 && em == managers[0])) continue;
        if (auto a = em->getColorAction(id)) setColorAction(em, a, c, opacity, blending, copyID, playerColor);
    }
}

static void refreshColors(LevelEditorLayer* lel) {
    lel->updateLevelColors();
    if (lel->m_objects) lel->updateObjectColors(lel->m_objects);
}

// ---------------------------------------------------------------------------
void setChannelColor(LevelEditorLayer* lel, int id, ccColor3B color, float opacity, bool blending) {
    setChannel(lel, id, color, opacity, blending, 0, 0);
    refreshColors(lel);
}

void remapRecord(ChangeRecord& rec, std::map<int, int> const& remap) {
    std::unordered_set<int> created;
    for (int uid : rec.created) {
        auto it = remap.find(uid);
        created.insert(it != remap.end() ? it->second : uid);
    }
    rec.created = std::move(created);
}

matjson::Value revert(ChangeRecord& rec, LevelEditorLayer* lel, std::map<int, int>* remap) {
    auto out = matjson::Value::object();
    int removedNew = 0, restored = 0;
    auto map = objectsByUid(lel);
    for (int uid : rec.created) {
        auto it = map.find(uid);
        if (it == map.end()) continue;
        removeFromLevel(it->second, lel);
        ++removedNew;
    }
    std::vector<int> ids;
    std::vector<std::string> datas;
    for (auto const& [uid, d] : rec.removed) {
        ids.push_back(idOf(d));
        datas.push_back(d);
    }
    auto objs = createObjects(lel, datas, ids);
    for (size_t i = 0; i < objs.size(); ++i) {
        if (!objs[i]) continue;
        ++restored;
        if (remap) (*remap)[rec.removed[i].first] = objs[i]->m_uniqueID;
    }
    if (!rec.colors.empty()) {
        for (auto const& [id, st] : rec.colors) {
            setChannel(lel, id, st.color, st.opacity, st.blending, st.copyID, st.playerColor);
        }
        refreshColors(lel);
    }
    out["removed_new"] = removedNew;
    out["restored"] = restored;
    out["colors"] = static_cast<int>(rec.colors.size());
    rec = ChangeRecord{};
    if (auto ui = lel->m_editorUI) {
        ui->updateButtons();
        ui->updateObjectInfoLabel();
    }
    return out;
}

matjson::Value execute(std::string const& type, matjson::Value const& args, ChangeRecord& rec, Context const& ctx) {
    auto lel = LevelEditorLayer::get();
    if (!lel || lel != ctx.editor || !lel->m_editorUI) {
        return error("The editor was closed, so the level can't be read or changed. Stop and tell the user.");
    }
    if (lel->m_playbackMode != PlaybackMode::Not) {
        return error("The user is still playtesting, so the level can't be read or changed yet. Try the call again "
                     "(calls wait for the playtest to end), or finish your reply if you're done.");
    }
    auto ui = lel->m_editorUI;
    auto off = bridge::levelOffset(lel);

    if (type == "info") {
        auto out = matjson::Value::object();
        out["level_name"] = lel->m_level ? std::string(lel->m_level->m_levelName) : std::string();
        int count = 0;
        float minX = 0, maxX = 0, minY = 0, maxY = 0;
        std::unordered_map<int, int> ids;
        if (lel->m_objects) {
            for (auto obj : CCArrayExt<GameObject*>(lel->m_objects)) {
                auto p = obj->getPosition() + off;
                if (count == 0) { minX = maxX = p.x; minY = maxY = p.y; }
                minX = std::min(minX, p.x); maxX = std::max(maxX, p.x);
                minY = std::min(minY, p.y); maxY = std::max(maxY, p.y);
                ++ids[obj->m_objectID];
                ++count;
            }
        }
        out["object_count"] = count;
        if (count > 0) {
            auto b = matjson::Value::object();
            b["min_x"] = std::round(minX);
            b["max_x"] = std::round(maxX);
            b["min_y"] = std::round(minY);
            b["max_y"] = std::round(maxY);
            out["bounds"] = b;
        }
        std::vector<std::pair<int, int>> common(ids.begin(), ids.end());
        std::sort(common.begin(), common.end(), [](auto const& a, auto const& b) { return a.second > b.second; });
        std::vector<matjson::Value> commonJson;
        for (size_t i = 0; i < common.size() && i < 25; ++i) {
            auto e = matjson::Value::object();
            e["id"] = common[i].first;
            e["count"] = common[i].second;
            commonJson.push_back(e);
        }
        out["most_common_object_ids"] = matjson::Value(std::move(commonJson));
        std::vector<matjson::Value> selected;
        int selCount = 0;
        if (auto sel = ui->getSelectedObjects()) {
            selCount = static_cast<int>(sel->count());
            for (auto obj : CCArrayExt<GameObject*>(sel)) {
                if (selected.size() >= 40) break;
                selected.push_back(objJson(obj, lel));
            }
        }
        out["selected_count"] = selCount;
        out["selected"] = matjson::Value(std::move(selected));
        out["user_view"] = viewJson(lel);
        out["current_editor_layer"] = static_cast<int>(ctx.editorLayer);
        out["note"] = "The user may keep editing while you work: re-read objects right before you change them.";
        return out;
    }

    if (type == "objects") {
        std::vector<GameObject*> pool;
        std::vector<matjson::Value> missing;
        if (args["uids"].isArray()) {
            auto map = objectsByUid(lel);
            for (auto const& u : args["uids"]) {
                int uid = toInt(u);
                auto it = map.find(uid);
                if (it == map.end()) missing.push_back(uid);
                else pool.push_back(it->second);
            }
        }
        else if (args["selected"].asBool().unwrapOr(false)) {
            if (auto sel = ui->getSelectedObjects()) {
                for (auto obj : CCArrayExt<GameObject*>(sel)) pool.push_back(obj);
            }
        }
        else if (lel->m_objects) {
            for (auto obj : CCArrayExt<GameObject*>(lel->m_objects)) pool.push_back(obj);
        }
        std::unordered_set<int> idFilter;
        for (auto const& i : args["object_ids"]) idFilter.insert(toInt(i));
        bool hasRegion = args["region"].isObject();
        double rMinX = toDouble(args["region"]["min_x"], -1e18), rMaxX = toDouble(args["region"]["max_x"], 1e18);
        double rMinY = toDouble(args["region"]["min_y"], -1e18), rMaxY = toDouble(args["region"]["max_y"], 1e18);
        bool hasGroup = args["group"].isNumber();
        int group = toInt(args["group"]);
        int limit = std::clamp(toInt(args["limit"], 200), 1, 5000);
        int offset = std::max(0, toInt(args["offset"], 0));

        std::vector<matjson::Value> objs;
        int total = 0;
        for (auto obj : pool) {
            if (!idFilter.empty() && !idFilter.contains(obj->m_objectID)) continue;
            if (hasRegion) {
                auto p = obj->getPosition() + off;
                if (p.x < rMinX || p.x > rMaxX || p.y < rMinY || p.y > rMaxY) continue;
            }
            if (hasGroup && !inGroup(obj, lel, group)) continue;
            ++total;
            if (total <= offset || static_cast<int>(objs.size()) >= limit) continue;
            objs.push_back(objJson(obj, lel));
        }
        auto out = matjson::Value::object();
        out["total"] = total;
        out["objects"] = matjson::Value(std::move(objs));
        out["missing"] = matjson::Value(std::move(missing));
        out["view"] = viewJson(lel);
        return out;
    }

    if (type == "apply") {
        auto map = objectsByUid(lel);
        std::vector<matjson::Value> missing;
        std::unordered_set<int> missingSet;
        auto removeUid = [&](int uid) {
            auto it = map.find(uid);
            if (it == map.end()) {
                if (missingSet.insert(uid).second) missing.push_back(uid);
                return;
            }
            auto obj = it->second;
            if (rec.created.contains(uid)) rec.created.erase(uid);
            else rec.removed.emplace_back(uid, obj->getSaveString(lel));
            removeFromLevel(obj, lel);
            map.erase(it);
        };
        for (auto const& u : args["remove"]) removeUid(toInt(u));

        std::vector<std::string> keys, datas;
        std::vector<int> ids;
        for (auto const& r : args["replace"]) {
            int uid = toInt(r["uid"]);
            bool exists = map.contains(uid);
            removeUid(uid);
            if (!exists) continue;
            auto data = r["data"].asString().unwrapOr("");
            keys.push_back(std::to_string(uid));
            ids.push_back(idOf(data));
            datas.push_back(std::move(data));
        }
        for (auto const& a : args["add"]) {
            auto data = withEditorLayer(a["data"].asString().unwrapOr(""), ctx.editorLayer);
            keys.push_back(std::to_string(toInt(a["ref"])));
            ids.push_back(idOf(data));
            datas.push_back(std::move(data));
        }
        std::vector<GameObject*> extras;
        auto created = createObjects(lel, datas, ids, &extras);
        for (auto obj : extras) rec.created.insert(obj->m_uniqueID);
        auto createdJson = matjson::Value::object();
        int failed = 0;
        for (size_t i = 0; i < created.size(); ++i) {
            if (!created[i]) {
                ++failed;
                continue;
            }
            createdJson[keys[i]] = created[i]->m_uniqueID;
            rec.created.insert(created[i]->m_uniqueID);
            growArea(rec, datas[i]);
        }
        ui->updateButtons();
        ui->updateObjectInfoLabel();
        auto out = matjson::Value::object();
        out["created"] = createdJson;
        out["missing"] = matjson::Value(std::move(missing));
        if (failed) out["warning"] = fmt::format("{} object(s) couldn't be created (invalid object ID or data?)", failed);
        return out;
    }

    if (type == "revert") {
        std::map<int, int> remap;
        auto out = revert(rec, lel, &remap);
        if (ctx.onRemap && !remap.empty()) ctx.onRemap(remap);
        return out;
    }

    if (type == "render") {
        double minX, maxX, minY, maxY;
        double pad = toDouble(args["padding"], 90);
        if (args["region"].isObject()) {
            minX = toDouble(args["region"]["min_x"]);
            maxX = toDouble(args["region"]["max_x"]);
            minY = toDouble(args["region"]["min_y"]);
            maxY = toDouble(args["region"]["max_y"]);
        }
        else if (args["target"].asString().unwrapOr("") == "selection") {
            auto sel = ui->getSelectedObjects();
            if (!sel || sel->count() == 0) return error("the user has nothing selected");
            bool first = true;
            minX = maxX = minY = maxY = 0;
            for (auto obj : CCArrayExt<GameObject*>(sel)) {
                auto p = obj->getPosition() + off;
                if (first) { minX = maxX = p.x; minY = maxY = p.y; first = false; }
                minX = std::min<double>(minX, p.x); maxX = std::max<double>(maxX, p.x);
                minY = std::min<double>(minY, p.y); maxY = std::max<double>(maxY, p.y);
            }
            minX -= pad; maxX += pad; minY -= pad; maxY += pad;
        }
        else {
            auto v = bridge::viewInfo(lel);
            minX = v["min_x"]; maxX = v["max_x"]; minY = v["min_y"]; maxY = v["max_y"];
        }
        std::optional<double> colorsAtX;
        if (args["colors_at_x"].isNumber()) colorsAtX = toDouble(args["colors_at_x"]);
        return render::level(lel, minX, maxX, minY, maxY, toInt(args["width"], 960), args["grid"].asBool().unwrapOr(true),
                             args["method"].asString().unwrapOr("auto"), colorsAtX);
    }

    if (type == "preview") {
        std::vector<int> ids;
        for (auto const& i : args["ids"]) {
            if (ids.size() >= 40) break;
            ids.push_back(toInt(i));
        }
        return render::preview(lel, ids, toInt(args["columns"], 8));
    }

    if (type == "ui_tree") {
        return uirules::tree(ui, args["root"].asString().unwrapOr(""), toInt(args["depth"], 3), toInt(args["limit"], 300));
    }

    if (type == "ui_view") {
        std::vector<std::pair<std::string, CCRect>> marks;
        std::vector<matjson::Value> missing;
        if (args["marks"].isArray()) {
            for (auto const& m : args["marks"]) {
                auto sel = m.asString().unwrapOr("");
                if (sel.empty()) continue;
                if (auto node = uirules::resolve(ui, sel)) marks.push_back({sel, uirules::screenRect(node)});
                else missing.push_back(sel);
            }
        }
        auto out = render::editorUI(lel, toInt(args["width"], 960), args["grid"].asBool().unwrapOr(true),
                                    args["popups"].asBool().unwrapOr(false), marks);
        if (!missing.empty() && !out.contains("error")) out["marks_not_found"] = matjson::Value(std::move(missing));
        return out;
    }

    if (type == "ui_rules_get") {
        auto out = matjson::Value::object();
        out["rules"] = uirules::rules();
        out["problems"] = uirules::lastReport();
        return out;
    }

    if (type == "ui_rules_set") {
        auto err = uirules::setRules(args["rules"]);
        if (!err.empty()) return error(err);
        auto out = matjson::Value::object();
        out["problems"] = uirules::apply(ui);
        out["rules"] = static_cast<int>(uirules::rules().size());
        return out;
    }

    if (type == "colors_get") {
        auto em = effects(lel);
        if (!em) return error("couldn't access the level's colors");
        std::vector<int> ids;
        if (args["ids"].isArray()) {
            for (auto const& i : args["ids"]) ids.push_back(toInt(i));
        }
        else {
            for (int i = 1; i <= 999 && ids.size() < 200; ++i) {
                if (em->colorExists(i)) ids.push_back(i);
            }
            for (int i : {1000, 1001, 1002, 1003, 1004, 1009, 1013, 1014}) ids.push_back(i);
        }
        std::vector<matjson::Value> chans;
        for (int id : ids) {
            if (id < 1 || id > 1101) continue;
            auto a = em->getColorAction(id);
            if (!a) continue;
            auto c = matjson::Value::object();
            c["id"] = id;
            c["color"] = hexColor(a->m_fromColor);
            c["opacity"] = std::round(a->m_fromOpacity * 1000.f) / 1000.f;
            c["blending"] = a->m_blending;
            if (a->m_copyID > 0) c["copies_channel"] = a->m_copyID;
            if (a->m_playerColor > 0) c["player_color"] = a->m_playerColor;
            chans.push_back(c);
        }
        auto out = matjson::Value::object();
        out["channels"] = matjson::Value(std::move(chans));
        return out;
    }

    if (type == "colors_set") {
        auto em = effects(lel);
        if (!em) return error("couldn't access the level's colors");
        int n = 0;
        for (auto const& c : args["channels"]) {
            int id = toInt(c["id"]);
            if (id < 1 || id > 1014) continue;
            auto a = em->getColorAction(id);
            if (!a) continue;
            if (!rec.colors.contains(id)) {
                rec.colors[id] = ColorState{a->m_fromColor, a->m_fromOpacity, a->m_blending, a->m_copyID, a->m_playerColor};
            }
            ccColor3B col{
                static_cast<GLubyte>(std::clamp(toInt(c["r"]), 0, 255)),
                static_cast<GLubyte>(std::clamp(toInt(c["g"]), 0, 255)),
                static_cast<GLubyte>(std::clamp(toInt(c["b"]), 0, 255)),
            };
            float opacity = static_cast<float>(std::clamp(toDouble(c["opacity"], 1.0), 0.0, 1.0));
            setChannel(lel, id, col, opacity, c["blending"].asBool().unwrapOr(false), 0, 0);
            ++n;
        }
        refreshColors(lel);
        auto out = matjson::Value::object();
        out["channels_set"] = n;
        return out;
    }

    if (type == "script_check") {
        auto out = matjson::Value::object();
        auto err = script::checkSyntax(args["code"].asString().unwrapOr(""), args["name"].asString().unwrapOr("script"));
        if (!err.empty()) out["script_error"] = err;
        return out;
    }

    if (type == "script") {
        script::Options o;
        std::string code = args["code"].asString().unwrapOr("");
        o.entry = args["entry"].asString().unwrapOr("");
        if (args["params"].isObject()) o.params = args["params"];
        if (args["tool"].isObject()) {
            // a script tool: run its run(params) (or another of its functions)
            Recipe recipe;
            std::string err;
            if (!compileRecipe(args["tool"], recipe, err)) return error("invalid tool: " + err);
            if (recipe.script.empty()) return error("that tool isn't a script tool");
            code = recipe.script;
            if (o.entry.empty()) o.entry = "run";
            o.params = scriptParams(recipe, args["params"]);
        }
        o.maxNew = std::max<long long>(1, toInt(args["max_new"], 20000));
        if (args["aliases"].isObject()) {
            for (auto const& [k, v] : args["aliases"]) {
                int from = 0;
                if (std::from_chars(k.data(), k.data() + k.size(), from).ec == std::errc()) o.aliases[from] = toInt(v);
            }
        }
        auto res = script::runInEditor(lel, code, args["name"].asString().unwrapOr("script"), o);
        auto out = matjson::Value::object();
        out["output"] = res.output;
        out["notifications"] = matjson::Value(std::vector<matjson::Value>(res.notifications.begin(), res.notifications.end()));
        out["returned"] = res.returned;
        if (!res.ok) {
            out["script_error"] = res.error;
            return out;
        }
        std::vector<matjson::Value> removed(res.remove.begin(), res.remove.end()), replaced;
        for (auto const& [uid, data] : res.replace) replaced.push_back(uid);
        out["removed"] = matjson::Value(std::move(removed));
        out["replaced"] = matjson::Value(std::move(replaced));
        out["added"] = static_cast<int>(res.add.size());
        out["colors"] = static_cast<int>(res.colors.size());
        {
            // where the script worked (for "my_work" pictures)
            bool any = false;
            double x0 = 0, x1 = 0, y0 = 0, y1 = 0;
            auto grow = [&](std::string const& data) {
                auto p = parseObjectString(data);
                double x = 0, y = 0;
                if (auto v = p.get("2")) parseNumber(*v, x);
                if (auto v = p.get("3")) parseNumber(*v, y);
                if (!any) { x0 = x1 = x; y0 = y1 = y; any = true; }
                x0 = std::min(x0, x); x1 = std::max(x1, x); y0 = std::min(y0, y); y1 = std::max(y1, y);
            };
            for (auto const& [ref, data] : res.add) grow(data);
            for (auto const& [uid, data] : res.replace) grow(data);
            if (any) out["area"] = matjson::makeObject({{"min_x", x0}, {"max_x", x1}, {"min_y", y0}, {"max_y", y1}});
        }

        if (args["dry_run"].asBool().unwrapOr(false)) {
            out["dry_run"] = true;
            std::vector<matjson::Value> addSample, replaceSample;
            for (size_t i = 0; i < res.add.size() && i < 15; ++i) addSample.push_back(res.add[i].second);
            for (size_t i = 0; i < res.replace.size() && i < 15; ++i) {
                replaceSample.push_back(matjson::makeObject({{"uid", res.replace[i].first}, {"data", res.replace[i].second}}));
            }
            out["add_sample"] = matjson::Value(std::move(addSample));
            out["replace_sample"] = matjson::Value(std::move(replaceSample));
            return out;
        }

        if (!res.remove.empty() || !res.replace.empty() || !res.add.empty()) {
            std::vector<matjson::Value> rem(res.remove.begin(), res.remove.end()), rep, add;
            for (auto const& [uid, data] : res.replace) rep.push_back(matjson::makeObject({{"uid", uid}, {"data", data}}));
            for (auto const& [ref, data] : res.add) add.push_back(matjson::makeObject({{"ref", ref}, {"data", data}}));
            auto applyArgs = matjson::makeObject({
                {"remove", matjson::Value(std::move(rem))},
                {"replace", matjson::Value(std::move(rep))},
                {"add", matjson::Value(std::move(add))},
            });
            auto applied = execute("apply", applyArgs, rec, ctx);
            if (applied.contains("error")) return applied;
            out["created"] = applied["created"];
            out["missing"] = applied["missing"];
            if (applied.contains("warning")) out["warning"] = applied["warning"];
        }
        if (!res.colors.empty()) {
            std::vector<matjson::Value> chans;
            for (auto const& [id, c] : res.colors) {
                chans.push_back(matjson::makeObject({
                    {"id", id}, {"r", c.r}, {"g", c.g}, {"b", c.b}, {"opacity", c.opacity}, {"blending", c.blending},
                }));
            }
            execute("colors_set", matjson::makeObject({{"channels", matjson::Value(std::move(chans))}}), rec, ctx);
        }
        return out;
    }

    return error("unknown command " + type);
}

} // namespace cgd::live
