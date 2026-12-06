#pragma once

// Runs Lua scripts (ScriptCore) against the open editor.

#include "ScriptCore.hpp"

#include <Geode/Geode.hpp>

#include <set>
#include <string>

namespace cgd::script {

// Reads the live level for a script.
class GameHost : public Host {
public:
    explicit GameHost(LevelEditorLayer* lel) : m_lel(lel) {}
    std::vector<HostObject> objects() override;
    std::map<std::string, double> view() override;
    std::optional<ColorInfo> color(int id) override;
    matjson::Value fonts() override;
    matjson::Value textShapes(matjson::Value const& request) override;

private:
    LevelEditorLayer* m_lel;
};

// Runs a script in the editor; nothing is applied (see Result).
Result runInEditor(LevelEditorLayer* lel, std::string const& source, std::string const& name, Options options);

// The first of `count` adjacent groups that no object uses (and that aren't in
// `taken`), like the editor's "Next Free". Returns 0 if there's none.
int nextFreeGroup(LevelEditorLayer* lel, int count, std::set<int> const& taken);

// Changes a color channel the way the editor's color menu does.
void setChannelColor(LevelEditorLayer* lel, int id, ColorInfo const& color);

// Shows a script's notifications (and logs its print output).
void showMessages(Result const& result, std::string const& toolName);

} // namespace cgd::script
