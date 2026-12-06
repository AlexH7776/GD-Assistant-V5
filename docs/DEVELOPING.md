# Developing the Build Assistant

How this repo is organized, for whoever changes it next (including Claude in the
editor, which can edit this repo through the helper's `source_*` tools).

## What's where

| Path | What it is |
|---|---|
| `mod/` | The Geode mod (C++23, Geode SDK v6.0.0, Geometry Dash 2.2091, **Windows only**). |
| `mod/mod.json` | Mod id, version, dependencies and **settings** (shown in Geode's mod settings). |
| `mod/src/main.cpp` | Editor hooks (`$modify(EditorUI)`): chat button, tool buttons in the Edit tab. |
| `mod/src/Session.*` | Talks to the helper: sending messages, polling the job, running the commands Claude sends, Undo Claude, update notices. |
| `mod/src/LiveOps.*` | The commands Claude's tools send while it works (`info`, `objects`, `apply`, `render`, `colors_*`, `script`, ...). New abilities for Claude usually start here. |
| `mod/src/Render.*` | Claude's camera (pictures of the level, and `editorUI` screenshots of the interface). |
| `mod/src/font/` | Text made of objects: `TextShapes` (pure C++: outline -> few rectangles + right triangles, tested by `tests/cpp/test_text.cpp`), `FontLibrary` (Windows + user fonts, stb_truetype fetched by CMake, `gd.text_shapes`), `FontPicker` (the font list popup), `TextTool` (installs the built-in Text tool once). |
| `mod/src/UIRules.*` | Editor UI customization: saved rules (`ui.json`) that move/resize/hide/add UI nodes, re-applied from the original state whenever the editor UI is rebuilt; selectors; the node tree dump. Claude's `view_ui`/`get_ui`/`edit_ui` tools use the `ui_*` commands in `LiveOps.cpp`. |
| `mod/src/LevelBridge.*` | Level helpers: coordinates (`levelOffset`), the view, applying edits with GD undo (`apply`, used by tool buttons). |
| `mod/src/ChatPopup.*`, `ToolsUI.*`, `VersionsUI.*` | The popups. |
| `mod/src/TextUtil.*` | `wrappedText` / `fittedLabel`: use these for text. Geode's wrapping labels didn't lay out right in the chat. |
| `mod/src/ToolStore.*` | Saved tools (`tools.json` in the mod's save folder). |
| `mod/src/recipe/` | The recipe language for simple tools. It must match `helper/recipe_engine.py`, which `tests/recipe_vectors.json` checks. |
| `mod/src/script/` | Lua scripting: `ScriptCore` (sandbox + the `gd` library, pure C++, tested by `tests/cpp/test_script.cpp`), `GameScript` (the live level), `LuaBuild.cpp` (compiles `mod/lua/`, Lua 5.4.9, as C++). |
| `helper/claude_gd_helper.py` | The helper app: HTTP server for the mod, runs Claude Code, MCP server for Claude's tools. |
| `helper/live.py` | Claude's tools (`TOOLS`, `call_tool`) and how they talk to the mod (`job.command(...)`). |
| `helper/system_prompt.md` | Claude's instructions in the editor. Describe any new tool there. |
| `helper/updater.py`, `helper/backups.py`, `helper/devtools.py` | Auto-updates, backups/rollback and source editing. **Protected**: Claude in the editor can't change these. |
| `tests/` | `test_helper_e2e.py` (helper + fake Claude + `fake_mod.py`), `test_updater.py`, `test_devtools.py`, `cpp/` (recipe + Lua engines). |
| `.github/workflows/build.yml` | Builds the mod and helper, runs the tests, and publishes the **latest** release. The release is only published if everything passes. |

## How a change reaches the game

Push to `main` → GitHub Actions builds (about 10 minutes) → the "latest" release
gets the new `.geode` and `BuildAssistantHelper.exe` → the helper on the user's
PC installs them (it backs up the old mod first) → the user restarts Geometry Dash.

If the new mod crashes GD or fails to load, the helper puts the last working
version back and skips that build. The next message to Claude starts with a
note about it.

## Adding something

- **A new ability for Claude** (for example reading something new from the level):
  1. Add a command in `LiveOps.cpp` `execute()`.
  2. Add a tool in `helper/live.py` (`TOOLS` + `call_tool`).
  3. Make `tests/fake_mod.py` answer the new command and cover it in `tests/test_helper_e2e.py`.
  4. Describe the tool in `helper/system_prompt.md`.
- **More for Lua scripts**: add a `gd.*` function in `ScriptCore.cpp` (via `Host` if it needs the game). Test it in `tests/cpp/test_script.cpp` and document it in the system prompt.
- **A new popup / button**: copy the pattern of `VersionsUI.cpp` or `ToolsUI.cpp`.
  - Use `geode::Popup` with `Popup::init(w, h)`.
  - Use `CCMenuItemExt::createSpriteExtra` and `ButtonSprite::create(text, "goldFont.fnt", "GJ_button_01.png", .8f)`.
  - Set `ScrollLayer::setAnchorPoint({0, 0})`, because Geode's ScrollLayer is center-anchored.
- **A new setting**: avoid adding settings to `mod/mod.json` for now. On the first launch Geode logs "Unable to load setting '...' for mod local.gd-build-assistant (not found in savedata)", which the helper's crash check (`LOAD_FAIL` in the protected `helper/updater.py`) mistakes for a failed load, so the update gets rolled back (this happened to v2.7.0). Use `Mod::get()->getSavedValue`/`setSavedValue` or a UI rule instead, until the updater's check ignores that message.
- **A new hook**: `$modify(MyName, SomeGDClass) { ... }`, calling the original (`SomeGDClass::fn(...)`).

## Getting GD / Geode APIs right

- `bindings/bindings/2.2091/GeometryDash.bro` lists every GD class, member and function.
  - A function is usable on Windows if its line has `win 0x...` or `win inline`.
  - With neither (or only `// ` commented), calling it fails to link.
  - Members (`m_...`) are listed in the class body.
- Geode v6 specifics used in this repo:
  - Web requests and async: `geode::async::TaskHolder<web::WebResponse>` with `.spawn(req.get(url), callback)`; the callback runs on the main thread.
  - Timeouts: `asp::Duration::fromSecs`.
  - Files: `Mod::get()->getSaveDir()` and `utils::file::*`.
  - Base64: `utils::base64::encode(span, Base64Variant::Normal)`.
- Windows headers are always included (precompiled header): don't name anything `far`, `near`, `small`, `min`/`max`-like macros, `interface`, `IN`/`OUT`, `ERROR` or `DELETE`. The Linux tests won't catch it, only the Windows build will.
- Never block the game thread for long. Never keep raw pointers to GD objects across frames unless they're retained.

## Rules

- Keep changes focused; match the existing style. Don't reformat files.
- The mod is Windows-only; don't add other platforms.
- Bump `mod/mod.json`'s version for mod changes (`source_publish` does a patch bump if you don't).
- Keep the tests passing: CI won't publish otherwise. Update `tests/` when you change the helper's tools or protocol.
- No new third-party dependencies unless really needed. They must be vendored or fetched by CMake in CI.
- Don't touch the protected files or the build workflow. Ask the user to have them changed in the main Claude chat.
