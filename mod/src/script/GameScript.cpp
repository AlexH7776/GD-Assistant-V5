#include "GameScript.hpp"

#include "../LevelBridge.hpp"
#include "../LiveOps.hpp"
#include "../ChatPopup.hpp"
#include "../font/FontLibrary.hpp"

#include <Geode/binding/ColorAction.hpp>
#include <Geode/binding/GJEffectManager.hpp>
#include <Geode/binding/GameObject.hpp>
#include <Geode/binding/LevelEditorLayer.hpp>
#include <Geode/binding/LevelSettingsObject.hpp>

#include <cmath>

using namespace geode::prelude;

namespace cgd::script {

std::vector<HostObject> GameHost::objects() {
    std::vector<HostObject> out;
    if (!m_lel->m_objects) return out;
    out.reserve(m_lel->m_objects->count());
    for (auto obj : CCArrayExt<GameObject*>(m_lel->m_objects)) {
        out.push_back({obj->m_uniqueID, obj->getSaveString(m_lel), obj->m_isSelected});
    }
    return out;
}

std::map<std::string, double> GameHost::view() {
    return bridge::viewInfo(m_lel);
}

matjson::Value GameHost::fonts() {
    return ::cgd::fonts::fontList();
}

matjson::Value GameHost::textShapes(matjson::Value const& request) {
    return ::cgd::fonts::textShapes(request);
}

std::optional<ColorInfo> GameHost::color(int id) {
    GJEffectManager* em = m_lel->m_levelSettings && m_lel->m_levelSettings->m_effectManager
        ? m_lel->m_levelSettings->m_effectManager : m_lel->m_effectManager;
    if (!em || id < 1 || id > 1101 || !em->colorExists(id)) return std::nullopt;
    auto a = em->getColorAction(id);
    if (!a) return std::nullopt;
    return ColorInfo{a->m_fromColor.r, a->m_fromColor.g, a->m_fromColor.b, a->m_fromOpacity, a->m_blending};
}

Result runInEditor(LevelEditorLayer* lel, std::string const& source, std::string const& name, Options options) {
    GameHost host(lel);
    if (options.maxNew <= 0) options.maxNew = 20000;
    return run(source, name, host, options);
}

// A tiny script, so the "used group" rules are the same as gd.free_group's.
static constexpr char const* NEXT_FREE = R"(
local used = gd.used_groups()
for _, g in ipairs(gd.params.taken) do used[g] = true end
local count = gd.params.count
for g = 1, 9999 - count + 1 do
    local ok = true
    for k = 0, count - 1 do
        if used[g + k] then ok = false break end
    end
    if ok then return g end
end
return 0
)";

int nextFreeGroup(LevelEditorLayer* lel, int count, std::set<int> const& taken) {
    Options o;
    std::vector<matjson::Value> list(taken.begin(), taken.end());
    o.params = matjson::makeObject({{"count", std::clamp(count, 1, 10)}, {"taken", matjson::Value(std::move(list))}});
    auto res = runInEditor(lel, NEXT_FREE, "next_free", std::move(o));
    if (!res.ok) {
        log::warn("next free group failed: {}", res.error);
        return 0;
    }
    return static_cast<int>(res.returned.asInt().unwrapOr(0));
}

void setChannelColor(LevelEditorLayer* lel, int id, ColorInfo const& c) {
    live::setChannelColor(lel, id,
        {static_cast<GLubyte>(c.r), static_cast<GLubyte>(c.g), static_cast<GLubyte>(c.b)},
        static_cast<float>(c.opacity), c.blending);
}

void showMessages(Result const& result, std::string const& toolName) {
    if (!result.output.empty()) log::info("[{}] script output:\n{}", toolName, result.output);
    for (auto const& n : result.notifications) {
        Notification::create(displayText(n), NotificationIcon::Info)->show();
    }
}

} // namespace cgd::script
