#include "TextTool.hpp"

#include "../ToolStore.hpp"

#include <Geode/Geode.hpp>

using namespace geode::prelude;

namespace cgd::fonts {

// Settings of the built-in Text tool (its button placement etc. are kept on upgrades).
static constexpr char const* TEXT_TOOL = R"json({
  "id": "text",
  "name": "Text",
  "label": "Text",
  "icon": 914,
  "color": "cyan",
  "selection": "none",
  "placement": ["side_menu"],
  "popup_scale": 0.8,
  "description": "Text made of objects in any installed font (or your own: Fonts > Folder). Quality: Max objects > 0 = stop at that many objects; 0 = stop at the Accuracy %. \\n = new line.",
  "params": [
    {"id": "text", "label": "Text", "type": "text", "default": "Hello"},
    {"id": "font", "label": "Font", "type": "text", "default": "Arial", "picker": "font"},
    {"id": "size", "label": "Height (units)", "type": "number", "default": 60, "min": 5, "max": 600, "slider": true},
    {"id": "accuracy", "label": "Accuracy %", "type": "number", "default": 97, "min": 90, "max": 99.9, "slider": true},
    {"id": "max_objects", "label": "Max objects (0=accuracy)", "type": "int", "default": 0, "min": 0, "max": 5000},
    {"id": "smooth", "label": "Smart shapes", "type": "bool", "default": true},
    {"id": "spacing", "label": "Letter spacing", "type": "number", "default": 0, "min": -30, "max": 60, "slider": true},
    {"id": "color", "label": "Color channel (0=keep)", "type": "int", "default": 0, "min": 0, "max": 1101},
    {"id": "group", "label": "Group", "type": "group", "default": 0, "min": 0, "max": 9999, "auto_free": true}
  ]
})json";

static constexpr char const* TEXT_SCRIPT = R"lua(-- Text made of objects (gd.text_shapes).
-- Smart shapes: objects from SHAPES fitted to each letter by search (in the
-- background), stretched, skewed and rotated (keys 132 = X axis angle,
-- 131 = Y axis angle). Accuracy = how much of each letter to cover; Max
-- objects = budget for the whole text. Off: a pixel look from squares.
local SHAPES = {
  211, 693, 3637,     -- square, slope, circle
  3904, 3896, 3903,   -- thin crescent, blob, horn
  3636, 3876, 3877,   -- ring, lens, curved teardrop
  3901, 3936, 3940,   -- thick crescent, four-sided, shield
}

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
  local smart = params.smooth ~= false
  -- where the text goes, remembered when the letters were fitted in the background
  local anchor = gd.rerun_data
  if not (type(anchor) == "table" and anchor.cx and anchor.cy) then anchor = nil end
  local res = gd.text_shapes{
    text = text,
    font = tostring(params.font or "Arial"),
    size = tonumber(params.size) or 60,
    accuracy = (tonumber(params.accuracy) or 97) / 100,
    max_objects = math.floor(tonumber(params.max_objects) or 0),
    method = smart and "fit" or "grid",
    smooth = false,
    shapes = SHAPES,
    spacing = tonumber(params.spacing) or 0,
    align = "center",
    background = smart,
  }
  if res.pending then
    local v = gd.view()
    gd.rerun_when_ready{cx = anchor and anchor.cx or v.cx, cy = anchor and anchor.cy or v.cy}
    if not anchor then
      gd.notify("Text: fitting " .. res.total .. " letter(s) in the background. Keep building; it appears when done")
    end
    return
  end
  if #res.pieces == 0 then
    gd.notify("Nothing to draw in " .. res.font)
    return
  end
  local cx, cy
  if anchor then
    cx, cy = anchor.cx, anchor.cy
  else
    local v = gd.view()
    cx, cy = v.cx, v.cy
  end
  local b = res.bounds
  local ox = math.floor(cx - (b.min_x + b.max_x) / 2 + 0.5)
  local oy = math.floor(cy - (b.min_y + b.max_y) / 2 + 0.5)
  local g = math.floor(tonumber(params.group) or 0)
  local color = math.floor(tonumber(params.color) or 0)
  local uids = {}
  for _, p in ipairs(res.pieces) do
    local o
    if p.id then
      o = {id = p.id, x = ox + p.x, y = oy + p.y, scale_x = p.sx, scale_y = p.sy, rotation = p.ax,
           props = {["132"] = string.format("%.2f", p.ax), ["131"] = string.format("%.2f", p.ay)}}
    else
      local w, h = p.x1 - p.x0, p.y1 - p.y0
      if w > 0.05 and h > 0.05 then
        o = {x = ox + (p.x0 + p.x1) / 2, y = oy + (p.y0 + p.y1) / 2, scale_x = w / 30, scale_y = h / 30}
        if p.t == "t" then
          o.id = 693
          if p.c == 0 or p.c == 2 then o.flip_x = true end
          if p.c == 2 or p.c == 3 then o.flip_y = true end
        else
          o.id = 211
        end
      end
    end
    if o then
      if color > 0 then
        o.color1 = color
        o.color2 = color
      end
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
    // v3: accuracy + object budget + background fitting. Installs the tool, or
    // upgrades an existing one while keeping where its buttons are.
    if (Mod::get()->getSavedValue<bool>("text-tool-v3", false)) return;
    bool wasInstalled = Mod::get()->getSavedValue<bool>("text-tool-installed", false);
    Mod::get()->setSavedValue("text-tool-v3", true);
    Mod::get()->setSavedValue("text-tool-installed", true);
    auto existing = ToolStore::get().find("text");
    if (!existing && wasInstalled) return; // the user deleted it
    auto parsed = matjson::parse(TEXT_TOOL);
    if (!parsed.isOk()) {
        log::warn("Text tool recipe doesn't parse");
        return;
    }
    auto json = parsed.unwrap();
    json.set("script", std::string(TEXT_SCRIPT));
    if (existing) {
        for (auto key : {"placement", "label", "color", "icon"}) {
            if (existing->json.contains(key)) json.set(key, existing->json[key]);
        }
    }
    auto err = ToolStore::get().upsert(json);
    if (!err.empty()) log::warn("Couldn't install the Text tool: {}", err);
}

} // namespace cgd::fonts
