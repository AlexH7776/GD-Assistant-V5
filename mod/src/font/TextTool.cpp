#include "TextTool.hpp"

#include "../ToolStore.hpp"

#include <Geode/Geode.hpp>

using namespace geode::prelude;

namespace cgd::fonts {

static constexpr char const* TEXT_TOOL = R"json({
  "id": "text",
  "name": "Text",
  "label": "Text",
  "icon": 914,
  "color": "cyan",
  "selection": "none",
  "placement": ["side_menu"],
  "popup_scale": 0.85,
  "description": "Text made of objects in any installed font (or your own: Fonts > Folder). Higher quality = smoother letters but more objects. Type \\n for a new line.",
  "params": [
    {"id": "text", "label": "Text", "type": "text", "default": "Hello"},
    {"id": "font", "label": "Font", "type": "text", "default": "Arial", "picker": "font"},
    {"id": "size", "label": "Height (units)", "type": "number", "default": 60, "min": 5, "max": 600, "slider": true},
    {"id": "quality", "label": "Quality", "type": "int", "default": 4, "min": 1, "max": 10, "slider": true},
    {"id": "smooth", "label": "Smooth edges", "type": "bool", "default": true},
    {"id": "spacing", "label": "Letter spacing", "type": "number", "default": 0, "min": -30, "max": 60, "slider": true},
    {"id": "color", "label": "Color channel (0=keep)", "type": "int", "default": 0, "min": 0, "max": 1101},
    {"id": "group", "label": "Group", "type": "group", "default": 0, "min": 0, "max": 9999, "auto_free": true}
  ]
})json";

static constexpr char const* TEXT_SCRIPT = R"lua(-- Text made of objects: solid squares (211) and slopes (693) cut from the
-- font's outlines by gd.text_shapes.
local function trim(s)
  return (s:gsub("^%s+", ""):gsub("%s+$", ""))
end

function run(params)
  local text = tostring(params.text or "")
  text = text:gsub("\\n", "\n")
  if trim(text) == "" then
    gd.notify("Type some text first")
    return
  end
  local res = gd.text_shapes{
    text = text,
    font = tostring(params.font or "Arial"),
    size = tonumber(params.size) or 60,
    quality = math.floor(tonumber(params.quality) or 4),
    smooth = params.smooth ~= false,
    spacing = tonumber(params.spacing) or 0,
    align = "center",
  }
  if #res.pieces == 0 then
    gd.notify("Nothing to draw in " .. res.font)
    return
  end
  local b = res.bounds
  local v = gd.view()
  local ox = math.floor(v.cx - (b.min_x + b.max_x) / 2 + 0.5)
  local oy = math.floor(v.cy - (b.min_y + b.max_y) / 2 + 0.5)
  local g = math.floor(tonumber(params.group) or 0)
  local color = math.floor(tonumber(params.color) or 0)
  local uids = {}
  for _, p in ipairs(res.pieces) do
    local w, h = p.x1 - p.x0, p.y1 - p.y0
    if w > 0.05 and h > 0.05 then
      local o = {x = ox + (p.x0 + p.x1) / 2, y = oy + (p.y0 + p.y1) / 2, scale_x = w / 30, scale_y = h / 30}
      if p.t == "t" then
        -- slope 693 has its right angle at the bottom right; flips move it
        o.id = 693
        if p.c == 0 or p.c == 2 then o.flip_x = true end
        if p.c == 2 or p.c == 3 then o.flip_y = true end
      else
        o.id = 211
      end
      if color > 0 then o.color1 = color end
      if g > 0 then o.groups = {g} end
      table.insert(uids, gd.add(o))
    end
  end
  gd.select(uids)
  local msg = "Text: " .. #uids .. " objects, " .. res.font
  if res.missing ~= nil and res.missing ~= "" then msg = msg .. " (not in this font: " .. res.missing .. ")" end
  gd.notify(msg)
end
)lua";

void installTextTool() {
    if (Mod::get()->getSavedValue<bool>("text-tool-installed", false)) return;
    Mod::get()->setSavedValue("text-tool-installed", true);
    if (ToolStore::get().find("text")) return;
    auto parsed = matjson::parse(TEXT_TOOL);
    if (!parsed.isOk()) {
        log::warn("Text tool recipe doesn't parse");
        return;
    }
    auto json = parsed.unwrap();
    json.set("script", std::string(TEXT_SCRIPT));
    auto err = ToolStore::get().upsert(json);
    if (!err.empty()) log::warn("Couldn't install the Text tool: {}", err);
}

} // namespace cgd::fonts
