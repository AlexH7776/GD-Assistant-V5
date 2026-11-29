#include "LevelBridge.hpp"

#include <Geode/binding/EditorUI.hpp>
#include <Geode/binding/GJGameLevel.hpp>
#include <Geode/binding/GameObject.hpp>
#include <Geode/binding/LevelEditorLayer.hpp>
#include <Geode/binding/ObjectToolbox.hpp>
#include <Geode/binding/UndoObject.hpp>

#include <algorithm>
#include <unordered_map>
#include <unordered_set>

using namespace geode::prelude;

namespace cgd::bridge {

// ---------------------------------------------------------------------------
// Edits
// ---------------------------------------------------------------------------
Edits Edits::fromJson(matjson::Value const& json) {
    Edits e;
    if (!json.isObject()) return e;
    for (auto const& u : json["remove"]) {
        if (u.isNumber()) e.remove.push_back(static_cast<int>(u.asInt().unwrapOr(0)));
    }
    for (auto const& r : json["replace"]) {
        if (r["uid"].isNumber() && r["data"].isString()) {
            e.replace.emplace_back(static_cast<int>(r["uid"].asInt().unwrapOr(0)), r["data"].asString().unwrapOr(""));
        }
    }
    for (auto const& a : json["add"]) {
        if (a["data"].isString()) {
            e.add.emplace_back(static_cast<int>(a["ref"].asInt().unwrapOr(0)), a["data"].asString().unwrapOr(""));
        }
    }
    if (json["select"].isArray()) {
        std::vector<int> sel;
        for (auto const& u : json["select"]) {
            if (u.isNumber()) sel.push_back(static_cast<int>(u.asInt().unwrapOr(0)));
        }
        e.select = std::move(sel);
    }
    auto const& f = json["focus"];
    if (f.isObject() && f["x"].isNumber() && f["y"].isNumber()) {
        e.focus = CCPoint(
            static_cast<float>(f["x"].asDouble().unwrapOr(0)),
            static_cast<float>(f["y"].asDouble().unwrapOr(0))
        );
    }
    return e;
}

Edits Edits::fromRun(RunResult const& run) {
    Edits e;
    e.remove = run.remove;
    e.replace = run.replace;
    e.add = run.add;
    e.select = run.select;
    return e;
}

std::string ApplyStats::summary() const {
    std::vector<std::string> parts;
    if (added) parts.push_back(fmt::format("+{} new", added));
    if (changed) parts.push_back(fmt::format("{} changed", changed));
    if (removed) parts.push_back(fmt::format("{} deleted", removed));
    if (parts.empty()) return "no changes";
    std::string out;
    for (auto& p : parts) {
        if (!out.empty()) out += ", ";
        out += p;
    }
    return out;
}

// ---------------------------------------------------------------------------
// Coordinates
// ---------------------------------------------------------------------------
static bool savePos(GameObject* obj, LevelEditorLayer* lel, double& x, double& y) {
    auto props = parseObjectString(obj->getSaveString(lel));
    auto px = props.get("2");
    auto py = props.get("3");
    return px && py && parseNumber(*px, x) && parseNumber(*py, y);
}

// Offset between the object layer's node coordinates and the x/y written in
// save strings. Measured from real objects so we don't depend on GD internals.
static CCPoint s_lastOffset = {0.f, 0.f};
static CCPoint saveOffset(LevelEditorLayer* lel);

CCPoint levelOffset(LevelEditorLayer* lel) {
    return saveOffset(lel);
}

static CCPoint saveOffset(LevelEditorLayer* lel) {
    auto objs = lel->m_objects;
    if (!objs || objs->count() == 0) return s_lastOffset;
    std::vector<float> dxs, dys;
    unsigned count = objs->count();
    unsigned step = std::max(1u, count / 21);
    for (unsigned i = 0; i < count && dxs.size() < 21; i += step) {
        auto obj = static_cast<GameObject*>(objs->objectAtIndex(i));
        double x, y;
        if (!savePos(obj, lel, x, y)) continue;
        auto p = obj->getPosition();
        dxs.push_back(static_cast<float>(x) - p.x);
        dys.push_back(static_cast<float>(y) - p.y);
    }
    if (dxs.empty()) return s_lastOffset;
    std::nth_element(dxs.begin(), dxs.begin() + dxs.size() / 2, dxs.end());
    std::nth_element(dys.begin(), dys.begin() + dys.size() / 2, dys.end());
    // Round to whole units: the offset is a constant, tiny differences are visual offsets.
    s_lastOffset = CCPoint(std::round(dxs[dxs.size() / 2]), std::round(dys[dys.size() / 2]));
    return s_lastOffset;
}

std::map<std::string, double> viewInfo(LevelEditorLayer* lel) {
    std::map<std::string, double> v;
    auto layer = lel->m_objectLayer;
    auto ui = lel->m_editorUI;
    if (!layer) return v;
    auto win = CCDirector::get()->getWinSize();
    float bottom = ui ? std::clamp(ui->m_toolbarHeight, 0.f, win.height * .6f) : 0.f;
    auto bl = layer->convertToNodeSpace(CCPoint(0.f, bottom));
    auto tr = layer->convertToNodeSpace(CCPoint(win.width, win.height));
    auto off = saveOffset(lel);
    double minX = bl.x + off.x, maxX = tr.x + off.x;
    double minY = bl.y + off.y, maxY = tr.y + off.y;
    v["min_x"] = std::round(minX);
    v["max_x"] = std::round(maxX);
    v["min_y"] = std::round(minY);
    v["max_y"] = std::round(maxY);
    v["cx"] = std::round((minX + maxX) / 2);
    v["cy"] = std::round((minY + maxY) / 2);
    v["w"] = std::round(maxX - minX);
    v["h"] = std::round(maxY - minY);
    // The editor's ground line sits at y = 90 in object-layer space.
    v["ground_y"] = 90.0 + off.y;
    return v;
}

void focusCamera(LevelEditorLayer* lel, CCPoint levelPos) {
    auto layer = lel->m_objectLayer;
    auto ui = lel->m_editorUI;
    if (!layer || !ui) return;
    auto off = saveOffset(lel);
    auto win = CCDirector::get()->getWinSize();
    CCPoint nodePos = levelPos - off;
    CCPoint center(win.width / 2.f, win.height / 2.f);
    layer->setPosition(center - nodePos * layer->getScale());
    ui->constrainGameLayerPosition();
}

// ---------------------------------------------------------------------------
// Reading
// ---------------------------------------------------------------------------
matjson::Value snapshot(LevelEditorLayer* lel) {
    auto out = matjson::Value::object();
    out["name"] = lel->m_level ? std::string(lel->m_level->m_levelName) : std::string();
    std::vector<matjson::Value> objects;
    if (lel->m_objects) {
        objects.reserve(lel->m_objects->count());
        for (auto obj : CCArrayExt<GameObject*>(lel->m_objects)) {
            auto o = matjson::Value::object();
            o["uid"] = obj->m_uniqueID;
            o["data"] = obj->getSaveString(lel);
            objects.push_back(std::move(o));
        }
    }
    out["objects"] = matjson::Value(std::move(objects));
    std::vector<matjson::Value> selected;
    if (auto ui = lel->m_editorUI) {
        if (auto sel = ui->getSelectedObjects()) {
            for (auto obj : CCArrayExt<GameObject*>(sel)) selected.push_back(obj->m_uniqueID);
        }
    }
    out["selected"] = matjson::Value(std::move(selected));
    auto view = matjson::Value::object();
    for (auto const& [k, val] : viewInfo(lel)) view[k] = val;
    out["view"] = view;
    out["editorLayer"] = static_cast<int>(lel->m_currentLayer);
    return out;
}

std::vector<SelectedObject> selection(LevelEditorLayer* lel) {
    std::vector<SelectedObject> out;
    auto ui = lel->m_editorUI;
    if (!ui) return out;
    auto sel = ui->getSelectedObjects();
    if (!sel) return out;
    for (auto obj : CCArrayExt<GameObject*>(sel)) {
        out.push_back({obj->m_uniqueID, parseObjectString(obj->getSaveString(lel))});
    }
    return out;
}

matjson::Value objectCatalog() {
    std::vector<matjson::Value> list;
    if (auto tb = ObjectToolbox::sharedState()) {
        for (auto const& [id, frame] : tb->m_allKeys) {
            auto o = matjson::Value::object();
            o["id"] = id;
            o["frame"] = std::string(frame);
            list.push_back(std::move(o));
        }
    }
    auto out = matjson::Value::object();
    out["objects"] = matjson::Value(std::move(list));
    return out;
}

// ---------------------------------------------------------------------------
// Applying
// ---------------------------------------------------------------------------
static std::string withEditorLayer(std::string const& data, short layer) {
    if (layer <= 0) return data;
    auto props = parseObjectString(data);
    if (props.has("20")) return data;
    props.set("20", std::to_string(layer));
    return serializeObject(props);
}

ApplyStats apply(LevelEditorLayer* lel, Edits const& edits, bool selectResults) {
    ApplyStats stats;
    auto ui = lel->m_editorUI;
    if (!ui) return stats;

    ui->deselectAll();

    std::unordered_map<int, GameObject*> byUid;
    if (lel->m_objects) {
        for (auto obj : CCArrayExt<GameObject*>(lel->m_objects)) byUid[obj->m_uniqueID] = obj;
    }

    // 1. delete everything that is removed or replaced (kept alive by `removed`)
    auto removed = CCArray::create();
    std::unordered_set<int> seen;
    auto collect = [&](int uid) {
        if (!seen.insert(uid).second) return;
        auto it = byUid.find(uid);
        if (it != byUid.end()) removed->addObject(it->second);
    };
    for (int uid : edits.remove) collect(uid);
    for (auto const& [uid, data] : edits.replace) collect(uid);
    for (auto obj : CCArrayExt<GameObject*>(removed)) {
        ui->deleteObject(obj, true);
    }

    // 2. create replacements + new objects in one go
    std::string str;
    std::vector<int> refs;
    for (auto const& [uid, data] : edits.replace) {
        if (byUid.find(uid) == byUid.end()) continue; // the user deleted it meanwhile
        str += data;
        str += ';';
        refs.push_back(uid);
    }
    for (auto const& [ref, data] : edits.add) {
        str += withEditorLayer(data, lel->m_currentLayer);
        str += ';';
        refs.push_back(ref);
    }
    CCArray* created = nullptr;
    if (!str.empty()) {
        created = lel->createObjectsFromString(str, true, true);
    }

    // 3. one undo step for the deletions, one for the creations
    if (removed->count() > 0) {
        lel->addToUndoList(UndoObject::createWithArray(removed, UndoCommand::DeleteMulti), false);
    }
    if (created && created->count() > 0) {
        lel->addToUndoList(UndoObject::createWithArray(created, UndoCommand::Paste), false);
    }

    int createdCount = created ? static_cast<int>(created->count()) : 0;
    int replacedCount = 0;
    for (auto const& [uid, data] : edits.replace) {
        if (byUid.contains(uid)) ++replacedCount;
    }
    stats.changed = std::min(replacedCount, createdCount);
    stats.added = std::max(0, createdCount - stats.changed);
    stats.removed = std::max(0, static_cast<int>(removed->count()) - replacedCount);

    // 4. selection
    if (selectResults && edits.select && !edits.select->empty()) {
        std::unordered_map<int, GameObject*> byRef;
        if (created && static_cast<size_t>(created->count()) == refs.size()) {
            for (size_t i = 0; i < refs.size(); ++i) {
                byRef[refs[i]] = static_cast<GameObject*>(created->objectAtIndex(static_cast<unsigned>(i)));
            }
        }
        auto toSelect = CCArray::create();
        std::unordered_set<int> removedUids(seen.begin(), seen.end());
        for (int id : *edits.select) {
            if (auto it = byRef.find(id); it != byRef.end()) {
                toSelect->addObject(it->second);
            }
            else if (!removedUids.contains(id)) {
                if (auto it2 = byUid.find(id); it2 != byUid.end()) toSelect->addObject(it2->second);
            }
        }
        if (toSelect->count() == 0 && created && created->count() > 0 && byRef.empty()) {
            toSelect->addObjectsFromArray(created);
        }
        if (toSelect->count() == 1) {
            ui->selectObject(static_cast<GameObject*>(toSelect->objectAtIndex(0)), true);
        }
        else if (toSelect->count() > 1) {
            ui->selectObjects(toSelect, true);
        }
    }

    ui->updateButtons();
    ui->updateObjectInfoLabel();

    if (edits.focus) focusCamera(lel, *edits.focus);
    return stats;
}

} // namespace cgd::bridge
