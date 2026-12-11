# v2.9.8
- Tool settings: color fields (text settings whose default is a color like #ffd9a0) show a color swatch and a Pick button that opens a color picker.

# v2.9.7
- Text: fixed letters coming out about 90% filled at every accuracy. The final edge polish shrank pieces away from every edge after the accuracy check; now it may only trim spill, and leftover gaps are filled on the fine grid up to the goal.
- Pieces along the outer edge of a letter are no longer thrown out because their (padded, rotated) box crossed the fitting grid's margin: only real ink past the margin counts, and the margin is the same size at every accuracy.
- Shape outlines are cropped to their ink and only the visibly solid part counts, so soft-edged pieces no longer leave faded rims.

# v2.9.6
- Text: high accuracy and big object budgets no longer level off at the same object count. When no clean shape fits any more, the fitter fills the leftover edge slivers, corner tips and gaps patch by patch, and merging can't drop coverage under the goal any more.
- Text budget mode fills each letter up to its share of Max objects (unless the letter is already fully covered), and keeps the more accurate of a strict and a looser fit.
- gd.text_shapes fit results include coverage and spill, and the Text tool shows the coverage.

# v2.9.5
- Text budget mode now gives the most accurate text that fits in Max objects (it searches the accuracy per letter), and passes budget that perfect letters don't need to the others.
- Accuracy now means covering the letter AND not sticking out, so high accuracy uses more, smaller pieces instead of stopping early.

# v2.9.4
- Text tool: fixed "attempt to perform arithmetic on a nil value (local 'cx')" when the letters were already fitted.
- Accuracy goes from 90 to 99.9%. Quality is either/or: Max objects > 0 uses that many objects (no accuracy goal); 0 stops at the Accuracy %.

# v2.9.3
- Text tool: two quality settings instead of one: Accuracy % (how much of each letter to cover) and Max objects (a budget for the whole text, shared by how much ink each letter has).
- Smart shapes run in the background: keep building while the text is fitted; it appears where you started it when done.
- Fewer objects for the same look: shapes are matched to the overall outline of each area (a whole curve can become one crescent), neighbouring pieces get merged into one where possible, and the search makes bigger moves. Lower accuracy is looser about spilling, like hand-made text.
- Tools can have up to 10 settings.

# v2.9.2
- Smart shapes fit thin strokes and curves much better: a finer grid for fonts with hairlines, thin parts count more, spill farther from the outline costs more (no more spikes), and a final edge polish on a 2x finer grid.
- Six more shapes: ring, lens, curved teardrop, thick crescent, four-sided shape and shield.

# v2.9.1
- Text tool quality goes up to 20 for Smart shapes: finer fit and harder search (slower the first time per letter).

# v2.9.0
- Text tool "Smart shapes": letters are built from a few stretched, skewed and rotated objects (square, slope, circle, crescent, blob, horn) fitted to each letter by search, instead of many little squares. Quality sets how close the fit gets. Letters are cached, so repeats are instant.

# v2.8.0
- New **Text** tool: writes text made of objects in any font installed in Windows, or your own (Fonts > Folder: drop .ttf/.otf files there and press Refresh). Settings for height, quality (smoother letters vs. fewer objects), smooth edges, letter spacing, color channel and group.
- Letters are built from as few pieces as possible: stretched squares plus slopes along slanted and curved edges.
- Tool params can have a font picker ("picker": "font"); scripts get gd.fonts() and gd.text_shapes{}.

# v2.7.1
- Same as v2.7.0 without the new "Show coordinates" setting: the helper mistook Geode's first-launch note about the new setting for a failed load and rolled v2.7.0 back. Ask Claude to hide the coordinates instead.

# v2.7.0
- Small live coordinates readout (X/Y at the center of the screen, the same coordinates Claude uses) under the position slider. Claude can move or restyle it. Hidden during playtest.
- The chat's Go To button also goes to objects Claude selected for you (for example after "find the trigger that...").

# v2.6.2
- Tools can set the size of their settings popup (popup_scale). Quick Translate's popup is now about the size of Quick Rotate's.

# v2.6.1
- Tool buttons by Copy/Paste and buttons added by Claude's UI rules now hide during playtest, like the editor's own buttons.

# v2.6.0
- Claude can customize the editor's interface live, with no mod update: move, resize, recolor or hide buttons and menus, and add new buttons (round or square, running tools or pressing other buttons), labels and panels. Changes are saved and come back every time the editor opens.
- Claude can take screenshots of the editor UI and read its layout, so it can place things precisely.
- Reset UI button in the Tools list undoes all UI changes.

# v2.5.0
- Tools choose where their buttons go (placement: Edit tab and/or a square button by Copy/Paste on the right). Changes apply instantly, no mod update needed.
- Side toggle in the Tools list pins or unpins any tool by Copy/Paste.

# v2.4.2
- Quick Translate gets a square button on the right side of the editor, next to Copy / Paste.

# v2.4.1
- Claude remembers your conversations across restarts (chat history search + saved notes).

# v2.4.0
- Lua script tools: tools can search the whole level, find free groups and have their own buttons (e.g. **Next free** for group fields). Claude can also run scripts directly.
- Tool settings popups use two columns when they have many fields, so they fit on screen.
- Claude can change the mod's own code: it pushes to your repo, the build is tested, and the helper installs it.
- Backups: the helper keeps previous versions of the mod, rolls back automatically if an update crashes GD, and Tools > Mod versions lets you restore one.

# v2.3.0
- Effort button in the chat: pick how much effort Claude puts into your next messages.
- The message box is two lines tall and keeps its text size; long messages scroll instead of shrinking. Enter still sends.

# v2.2.0
- Updates install themselves: the helper downloads new versions of the mod and itself from your repo's Latest build release (no zips). Restart GD when it tells you to.

# v2.1.0
- New Effort setting: choose how much effort Claude puts into each request (Low to Max).
- Claude's camera now photographs the editor's own drawing in preview mode, so color triggers, copy colors and glow show as they do in the game. Falls back to the old drawing if needed; a Camera setting lets you force the old one.
- Claude can take a "compare" picture showing both drawings.
- Needs helper v2.1.

# v2.0.1
- Claude's pictures of the level now show blending (glow) and color-channel opacity the way the game draws them.

# v2.0.0
- Claude now works live: its edits appear as it makes them, and it reads the level as it is right now.
- Claude can look at the level with its own camera (a clean render, independent of your screen), so you can keep building elsewhere while it decorates.
- Attach reference images (Image button) for Claude to take style inspiration from.
- Claude can preview what object IDs look like and read/set color channels.
- New Undo Claude button (reverts Claude's last reply; up to 10 replies back) and Go to button.
- Claude never changes your selection or camera, and waits while you playtest.
- Needs helper v2.

# v1.0.0
- First version: in-editor chat with Claude, level edits, and Claude-made tool buttons.
