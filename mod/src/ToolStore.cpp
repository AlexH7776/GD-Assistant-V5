#include "ToolStore.hpp"

#include "script/ScriptCore.hpp"

#include <Geode/Geode.hpp>
#include <Geode/utils/file.hpp>

using namespace geode::prelude;

namespace cgd {

static asp::fs::Path toolsPath() {
    return Mod::get()->getSaveDir() / "tools.json";
}

ToolStore& ToolStore::get() {
    static ToolStore* inst = new ToolStore();
    if (!inst->m_loaded) inst->load();
    return *inst;
}

void ToolStore::load() {
    m_loaded = true;
    m_tools.clear();
    auto path = toolsPath();
    if (!path.exists()) return;
    auto res = utils::file::readJson(path);
    if (!res) {
        log::warn("Couldn't read {}: {}", path.string(), res.unwrapErr());
        return;
    }
    auto json = res.unwrap();
    if (!json.isArray()) return;
    for (auto const& t : json) {
        Recipe r;
        std::string err;
        if (compileRecipe(t, r, err)) {
            m_tools.push_back(std::move(r));
        }
        else {
            log::warn("Skipping saved tool: {}", err);
        }
    }
    log::info("Loaded {} tool(s)", m_tools.size());
}

void ToolStore::save() const {
    auto dir = Mod::get()->getSaveDir();
    (void)utils::file::createDirectoryAll(dir);
    auto res = utils::file::writeStringSafe(toolsPath(), this->toJson().dump());
    if (!res) log::error("Couldn't save tools: {}", res.unwrapErr().toString());
}

Recipe const* ToolStore::find(std::string const& id) const {
    for (auto const& t : m_tools) {
        if (t.id == id) return &t;
    }
    return nullptr;
}

std::string ToolStore::upsert(matjson::Value const& json) {
    Recipe r;
    std::string err;
    if (!compileRecipe(json, r, err)) return err;
    if (!r.script.empty()) {
        auto syntax = script::checkSyntax(r.script, r.id);
        if (!syntax.empty()) return "the script has an error: " + syntax;
    }
    for (auto& t : m_tools) {
        if (t.id == r.id) {
            t = std::move(r);
            this->save();
            return "";
        }
    }
    m_tools.push_back(std::move(r));
    this->save();
    return "";
}

bool ToolStore::remove(std::string const& id) {
    auto before = m_tools.size();
    std::erase_if(m_tools, [&](Recipe const& t) { return t.id == id; });
    if (m_tools.size() == before) return false;
    this->save();
    return true;
}

matjson::Value ToolStore::toJson() const {
    std::vector<matjson::Value> arr;
    for (auto const& t : m_tools) arr.push_back(t.json);
    return matjson::Value(std::move(arr));
}

matjson::Value ToolStore::lastParams(std::string const& id) const {
    auto all = Mod::get()->getSavedValue<matjson::Value>("tool-params", matjson::Value::object());
    if (all.isObject() && all.contains(id)) return all[id];
    return matjson::Value::object();
}

void ToolStore::setLastParams(std::string const& id, matjson::Value params) {
    auto all = Mod::get()->getSavedValue<matjson::Value>("tool-params", matjson::Value::object());
    if (!all.isObject()) all = matjson::Value::object();
    all.set(id, std::move(params));
    Mod::get()->setSavedValue("tool-params", all);
}

} // namespace cgd
