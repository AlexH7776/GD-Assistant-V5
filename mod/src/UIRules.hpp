#pragma once

// Editor UI customization: saved "UI rules" (ui.json in the mod's save folder)
// that move, resize, recolor, hide or add nodes in the editor's interface.
// Claude edits them live through the ui_* commands (LiveOps.cpp); they are
// re-applied whenever the editor (or its Edit tab bar) is rebuilt.
//
// Every node a rule touches has its original state remembered, so applying is
// always "undo everything, then apply all rules again" and stays idempotent.
// Hidden nodes are moved into an invisible holder instead of being deleted,
// because GD keeps raw pointers to many of its buttons.
//
// Selectors: segments separated by '/', resolved from the EditorUI:
//   "editor-buttons-menu/copy-button"  node IDs (a direct child first, otherwise
//                                      searched anywhere below)
//   "[3]"                              the 4th child
//   "CCMenu[1]"                        the 2nd child whose type name contains CCMenu

#include <Geode/Geode.hpp>

#include <string>

class EditorUI;

namespace cgd::uirules {

cocos2d::CCNode* resolve(cocos2d::CCNode* root, std::string const& selector);
// The node's bounding box in screen points.
cocos2d::CCRect screenRect(cocos2d::CCNode* node);

// The node tree below `root` (a selector; empty = the whole EditorUI).
matjson::Value tree(EditorUI* ui, std::string const& root, int depth, int limit);

matjson::Value rules();
// Problems from the last apply (rule id -> message).
matjson::Value lastReport();
// Validates and saves the full rule list. Returns "" or an error.
std::string setRules(matjson::Value const& rules);

// A new editor opened: forget nodes of the old one.
void reset();
// Puts every node rules changed back the way it was and removes added nodes.
void unapply(EditorUI* ui);
// unapply(), then applies all rules. Returns the report.
matjson::Value apply(EditorUI* ui);

// The editor hid/showed its UI (playtest): hide/show the nodes rules added too.
void setShown(bool shown);

} // namespace cgd::uirules
