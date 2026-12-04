# Build Assistant: Claude in the Geometry Dash editor

A Geode mod for **Geometry Dash 2.2091 (Geode v6.0.0, Windows)** that adds a chat panel to the level editor. You type what you want; Claude looks at your level with its own camera, changes it live, and can make **new editor tools** for you. Those tools show up as buttons in the editor.

```
 Geometry Dash + mod  <-- localhost -->  Helper app (on your PC)  -->  Claude Code (signed in with your Pro/Max plan)
```

- **mod/**: the Geode mod (C++). It adds the chat popup, carries out Claude's reads and edits on the open level as they happen, draws pictures of the level for Claude, and runs saved tools.
- **helper/**: a small Python app (or a `.exe` built for you). It runs Claude Code headless for each message and gives Claude level-editing tools over MCP, which it relays to the game.
- **.github/workflows/build.yml**: GitHub builds the `.geode` mod and the helper `.exe` for you, so you don't need a compiler.

---

## 1. Install Claude Code and sign in (once)

1. Open **PowerShell** and run:
   ```powershell
   irm https://claude.ai/install.ps1 | iex
   ```
2. Close PowerShell, open it again, and run `claude`. Sign in with your **Claude Pro or Max** account when the browser opens, then type `/exit`.

The helper runs this same, unmodified Claude Code under your own login. It never sees your credentials. This is for your own personal use. Don't share a helper that runs Claude through your account for other people.

## 2. Build the mod and helper on GitHub

1. Put this project in a **public** GitHub repository, including the `.github` folder. (If Claude has access to your repo, it pushes updates there for you.)
2. Every push to the main branch runs the **Build** workflow (Actions tab, about 5–10 minutes). When it's green, it publishes the files on your repo's **Releases → Latest build** page as plain files, not zips:
   - `local.gd-build-assistant.geode`: the mod
   - `BuildAssistantHelper.exe`: the helper
   - `version.json`: what the auto-updater reads

If the **Geode mod** job fails, open it, copy the red error text, and send it to Claude.

## 3. Install (first time only)

1. From the **Latest build** release, download `local.gd-build-assistant.geode` and `BuildAssistantHelper.exe`.
2. In Steam, right-click Geometry Dash → **Manage → Browse local files**. Put the `.geode` file into the `geode/mods` folder.
3. Start GD. If Geode says **Node IDs** is missing, install it from Geode's mod browser (it's a standard dependency).
4. Put `BuildAssistantHelper.exe` anywhere, e.g. your Desktop.

### Updates install themselves

While the helper runs, it checks your repo's Latest build release (at startup and every 20 minutes):
- **Mod:** when the mod's code changed, the helper puts the new `.geode` straight into your `geode/mods` folder (the mod tells it where that is). GD shows "Build Assistant … was installed. Restart Geometry Dash to use it."
- **Helper:** when the helper's code changed, it downloads the new `BuildAssistantHelper.exe`, swaps it in, and restarts itself, waiting if Claude is in the middle of something.

So after a change is pushed: wait for the build to go green, then restart GD (and the helper, if you don't want to wait for its next check). Turn this off with `"auto_update": false` in the helper's `config.json`.

### Backups and rollback

- **Mod backups:** before installing a new mod, the helper saves the installed one in `%LOCALAPPDATA%\GDBuildAssistant\backups\mod`. It keeps the 8 newest, plus the newest one that worked.
- **Automatic rollback:** if a new mod crashes Geometry Dash in the mod's code, or Geode can't load it, during the first day after it's installed:
  - The helper puts the last working version back and skips that build.
  - GD tells you about it on the next start, and Claude is told about it in your next message so it can fix the problem.
- **Restore by hand:** chat → **Tools** → **Mod versions** lists the backups with **Restore** buttons. If the mod won't even load, type `versions` and `rollback` (or `rollback 2`) in the helper's window. A restored build isn't reinstalled automatically; **Allow skipped** (or `resume` in the helper window) undoes that.
- **Helper safety:** when the helper updates itself, it keeps the previous `.exe` (`BuildAssistantHelper.exe.previous`). If the new one doesn't start properly, it switches back by itself.
- **Code history:** every change is a git commit on GitHub, so anything can be reverted there too.

## 4. Use it

1. Double-click **BuildAssistantHelper.exe** and leave its window open while you build. Windows may warn that the app is unrecognized because it's unsigned. Click **More info → Run anyway**. You can also run `helper\run_helper.bat` instead, which needs Python from python.org.
2. Open a level in the editor and click the purple **chat button** in the top-right corner.
3. Type a request and press Enter. Examples:
   - "Decorate x 3000 to 4500 in the style of the attached image" (press **Image** first to attach one)
   - "Add a row of 5 spikes starting 3 blocks after the selected block"
   - "Mirror the selected section and put it right after it"
   - "Put every selected object in group 12 and add a move trigger that moves it up 2 blocks over 1 second"
   - "Make me a tool that turns my selection into a staircase, with a setting for the number of steps"

**Tips**
- Tell Claude where to work (an x range, or select objects). Otherwise it works around the part of the level you were looking at when you sent the message.
- Claude's edits appear live while it works. It takes its own pictures of the level, so you can close the chat, scroll away and keep building. It doesn't touch your selection or camera.
- **Image** attaches up to 4 reference images (PNG, JPG, WEBP or GIF) to your next message. Claude keeps them for the rest of the conversation.
- **Undo Claude** reverts Claude's last reply: it removes what Claude placed, puts back what it changed, and resets its color changes. Press it again to go further back (up to 10 replies). Claude's edits are not on the editor's normal Undo list, so the normal Undo only undoes your own edits.
- **Go to** moves your camera to where Claude last worked.
- If you playtest while Claude is working, it waits until you stop.
- The conversation carries on until you press **New** in the chat.
- **Stop** cancels a reply in progress (what Claude already changed stays, and Undo Claude can remove it).
- **Effort** (the button in the chat, or the mod settings) sets how hard Claude works: Low is quick, Max plans, builds in passes and keeps checking and polishing. Higher effort takes longer and uses more of your plan's usage. It also gives Claude more steps and time before the helper stops it.
- **Claude's camera** (mod settings): *Editor view* photographs the editor's own drawing in preview mode, so color triggers, glow and copy colors look like they do in the game at that spot. It briefly points the editor camera at the area inside a single frame and puts it back, so you shouldn't see anything. If it ever causes flicker or wrong colors in your editor, switch to *Copies*. You can also ask Claude to "take a compare picture" to see both drawings side by side.
- Pictures use up your Claude usage faster than text. A big decoration job with several looks at the level can use a noticeable part of your plan's limit.

### Tools Claude makes

When you ask for a tool, Claude saves it as a small, safe program: either a "recipe" (a list of level edits) or a **Lua script tool**. Script tools can search the whole level, find free groups and have extra buttons, for example a **Next free** button next to a group field. It appears:
- as a button on the **last pages of the Edit tab** (scroll the Edit tab's pages to the right), and
- in the chat's **Tools** list, where you can run or delete it.

If a tool has settings, a small popup asks for them first. With more than 4 settings it uses two columns, so it fits on screen. Tools run instantly inside the game and don't need the helper or Claude. Ask Claude to change a tool ("make the staircase tool go down instead"), and it updates in place. Tools are saved in `tools.json` in the mod's save folder.

### Claude can change the mod itself

When you ask for something the mod can't do yet (a new kind of button, menu or editor feature, or a new ability for Claude), the in-editor Claude can change the mod's code:
1. It edits a copy of your GitHub repo that the helper keeps in `%LOCALAPPDATA%\GDBuildAssistant\repo`.
2. It pushes the change to GitHub, waits for the build and fixes any build errors.
3. The helper installs the new version, and you restart Geometry Dash when told.

It can't touch the updater, the backups or the build workflow, and every change goes through the tests before it's published. This needs:
- **Git for Windows** (Claude Code already needs it).
- **Sign-in for pushes:** the first push asks you to sign in to GitHub in a browser window. Or run `gh auth login` and then `gh auth setup-git` once with the GitHub CLI (`winget install GitHub.cli`). The GitHub CLI also lets Claude read the build's error logs.
- To turn this off, set `"allow_self_modify": false` in the helper's `config.json`.

Code changes take more of your Claude usage than level edits, and about 10–15 minutes before you can restart and use them.

### Mod settings (Geode → Build Assistant → settings)
- **Claude model**: e.g. `sonnet` or `opus`. Leave empty for Claude Code's default.
- **Helper address**: only change this if you changed the helper's port.
- **Max new objects**, **Select results**, **Tool buttons in Edit tab**.

### Helper settings
The helper's data folder is `%LOCALAPPDATA%\GDBuildAssistant`. Its `config.json` has:
- `model` (default for all messages), `max_turns`, `timeout_seconds`, `port`, `claude_path` (if Claude Code isn't found automatically)
- `effort`: the default effort if the mod doesn't send one.
- `auto_update` (default `true`), `update_repo` (only needed when running the helper from Python source: `owner/repo`), `mods_dir` (filled in by the mod).
- `allow_self_modify` (default `true`): lets the in-editor Claude change the mod's code; `source_dir` / `source_branch` if you want its repo copy somewhere else.
- `use_api_key_env`: `false` by default. The helper removes `ANTHROPIC_API_KEY` from Claude Code's environment, so your Pro/Max login is used instead of a stray API key.

`helper.log` in the same folder logs each message.

---

## Troubleshooting

| What you see | What to do |
| --- | --- |
| "Helper not running" / "Can't reach the helper" | Start `BuildAssistantHelper.exe` and keep its window open. |
| "Claude Code not found" | Install Claude Code (step 1), then restart the helper. Or set `claude_path` in the helper's `config.json`. |
| "Claude Code isn't signed in" | Run `claude` in PowerShell and use `/login`. |
| Usage limit reached | Your plan's Claude Code limit applies here too. Wait for it to reset. |
| Tool buttons not in the Edit tab | Page right in the Edit tab. They're added at the end. They're also always in the chat's Tools list. |
| Objects land a bit off | Tell Claude ("move them down 1 block"). Select an example object to help it match your layout. |
| Status says "Update the helper (v2 needed)" | You're running the old helper. Use the new `BuildAssistantHelper.exe` from the latest build. |
| Status says "Update the helper (v2.1 needed)" | Use the new `BuildAssistantHelper.exe` from the latest build. |
| Claude says it can't push / "sign-in" | Run `gh auth login` and `gh auth setup-git` in PowerShell (or push once from that folder with Git to sign in), then ask Claude to publish again. |
| GD crashes after an update | Start GD again after a few seconds: the helper should have put the last working version back (it checks every 10 s). If not, type `rollback` in the helper's window. |
| "That image is too big" | Use an image under 20 MB. Very large images are shrunk by the helper automatically. |

## About the code

- `helper/recipe_engine.py` and `mod/src/recipe/RecipeEngine.cpp` implement the same tool language. `tests/recipe_vectors.json` (made by `tests/make_vectors.py`) checks that both give identical results. GitHub runs these tests too.
- `tests/test_helper_e2e.py` runs the helper against a fake Claude Code and a fake game (`tests/fake_mod.py`, which carries out commands the same way the mod does).
- `mod/src/LiveOps.cpp` runs Claude's commands on the open level; `mod/src/Render.cpp` draws the pictures Claude sees (with the game's own object renderer, the one used for custom-object previews).
- `mod/src/script/` is the Lua scripting (Lua 5.4.9 is in `mod/lua`, MIT license); `tests/cpp/test_script.cpp` tests it.
- `docs/DEVELOPING.md` explains the code layout and the rules for changing it.
- The mod was checked against the real Geode v6.0.0 headers and GD 2.2091 bindings, but not run in the game before you got it. If something misbehaves, send Claude the error or a description.

**Geode Index note:** most of this mod's code was written by an AI. That's fine for building and using it yourself. But Geode's mod index rejects mods whose code is mostly AI-generated, so this one can't be published there as is.
