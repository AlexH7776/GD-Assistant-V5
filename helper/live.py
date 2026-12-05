"""
Live editing: Claude's tools talk to the running game while it works.

The mod long-polls the helper (GET /job). When one of Claude's tools needs the
game (read objects, change them, render a picture...), the helper queues a
command for the mod and waits; the mod runs it on the game thread and posts the
result back (POST /command). Changes therefore appear in the editor as Claude
makes them, and Claude can look at its own work with view_level while the user
keeps building somewhere else.

Replacing an object gives it a new uid inside the game, so the helper keeps a
stable "handle" for every object Claude has touched during a message.
"""

from __future__ import annotations

import json
import threading
import time
import uuid
from collections import OrderedDict

import images
import recipe_engine as RE
from gdlevel import Level, LevelError, friendly, obj_xy

COMMAND_TIMEOUT = 60.0


class LiveError(Exception):
    pass


# ---------------------------------------------------------------------------
# Job
# ---------------------------------------------------------------------------
class Job:
    def __init__(self, message: str, tools: list, model: str, max_new: int):
        self.effort = ""
        self.source_changed = False
        self.published = ""
        self.id = uuid.uuid4().hex
        self.message = message
        self.model = model
        self.max_new = max_new
        self.state = "running"
        self.events: list[dict] = []
        self.cond = threading.Condition()
        self.result: dict | None = None
        self.proc = None
        self.cancelled = False
        self.created_at = time.time()
        self.tools: "OrderedDict[str, dict]" = OrderedDict()
        for t in tools or []:
            if isinstance(t, dict) and isinstance(t.get("id"), str):
                self.tools[t["id"]] = t
        self.tool_upserts: "OrderedDict[str, dict]" = OrderedDict()
        self.tool_deletes: set[str] = set()
        self.tool_calls = 0
        # command channel
        self._pending: list[dict] = []
        self._waiting: dict[str, dict] = {}
        # change tracking (handles = stable ids shown to Claude)
        self.alias: dict[int, int] = {}   # handle -> current real uid
        self.rev: dict[int, int] = {}     # real uid -> handle
        self.created: set[int] = set()
        self.changed: set[int] = set()
        self.deleted: set[int] = set()
        self.colors_changed: set[int] = set()
        self.final_select: list[int] | None = None
        self.work: list[float] | None = None  # min_x, max_x, min_y, max_y
        self.select_area: list[float] | None = None  # bounds of what Claude selected (for Go To)
        self.ui_before: list | None = None  # editor UI rules before Claude's first edit_ui this message

    # ---- events / state ----
    def event(self, kind: str, text: str) -> None:
        with self.cond:
            self.events.append({"kind": kind, "text": text[:600]})
            self.cond.notify_all()

    def finish(self, state: str, result: dict) -> None:
        with self.cond:
            self.state = state
            self.result = result
            for slot in self._waiting.values():
                slot["result"] = {"error": "The message was stopped."}
                slot["event"].set()
            self._waiting.clear()
            self._pending.clear()
            self.cond.notify_all()

    def all_tools(self) -> "OrderedDict[str, dict]":
        out = OrderedDict((k, v) for k, v in self.tools.items() if k not in self.tool_deletes)
        out.update(self.tool_upserts)
        return out

    # ---- command channel ----
    def command(self, ctype: str, args: dict | None = None, timeout: float = COMMAND_TIMEOUT) -> dict:
        cid = uuid.uuid4().hex[:12]
        slot = {"event": threading.Event(), "result": None}
        with self.cond:
            if self.state != "running":
                raise LiveError("The message was stopped.")
            self._waiting[cid] = slot
            self._pending.append({"id": cid, "type": ctype, "args": args or {}})
            self.cond.notify_all()
        if not slot["event"].wait(timeout):
            with self.cond:
                self._waiting.pop(cid, None)
                self._pending = [c for c in self._pending if c["id"] != cid]
            raise LiveError("The game didn't respond. Geometry Dash may be closed, frozen, or not in the editor.")
        res = slot["result"] or {}
        if isinstance(res, dict) and res.get("error"):
            raise LiveError(str(res["error"]))
        return res

    def has_commands(self) -> bool:
        return bool(self._pending)

    def take_commands(self) -> list[dict]:
        cmds, self._pending = self._pending, []
        return cmds

    def deliver(self, cid: str, result) -> bool:
        with self.cond:
            slot = self._waiting.pop(cid, None)
        if not slot:
            return False
        slot["result"] = result if isinstance(result, dict) else {"error": "bad result from the game"}
        slot["event"].set()
        return True

    # ---- handles ----
    def real(self, h: int) -> int:
        return self.alias.get(int(h), int(h))

    def handle(self, r: int) -> int:
        return self.rev.get(int(r), int(r))

    def reset_tracking(self) -> None:
        self.alias.clear()
        self.rev.clear()
        self.created.clear()
        self.changed.clear()
        self.deleted.clear()
        self.colors_changed.clear()
        self.final_select = None
        self.work = None

    def summary(self) -> dict:
        return {"added": len(self.created), "modified": len(self.changed),
                "deleted": len(self.deleted), "colors": len(self.colors_changed)}

    def note_work(self, props) -> None:
        x, y = obj_xy(props)
        if self.work is None:
            self.work = [x, x, y, y]
        else:
            self.work = [min(self.work[0], x), max(self.work[1], x), min(self.work[2], y), max(self.work[3], y)]


# ---------------------------------------------------------------------------
# Game access helpers
# ---------------------------------------------------------------------------
def _objs_to_props(objs) -> "OrderedDict[int, OrderedDict[str, str]]":
    out = OrderedDict()
    for o in objs or []:
        try:
            out[int(o["uid"])] = RE.parse_object_string(str(o.get("data", "")))
        except (KeyError, TypeError, ValueError):
            continue
    return out


def fetch(job: Job, handles: list[int]) -> "tuple[OrderedDict[int, OrderedDict[str, str]], list[int]]":
    """Current props of objects by handle. Returns ({real: props}, missing_handles)."""
    reals = [job.real(h) for h in handles]
    if not reals:
        return OrderedDict(), []
    res = job.command("objects", {"uids": reals, "limit": max(len(reals), 1)})
    objs = _objs_to_props(res.get("objects"))
    missing = [job.handle(r) for r in reals if r not in objs]
    return objs, missing


def apply_changes(job: Job, remove: list[int] | None = None,
                  replace: "list[tuple[int, OrderedDict]] | None" = None,
                  add: "list[OrderedDict] | None" = None) -> "tuple[list[int], list[int]]":
    """Sends a change set (real uids) to the game. Returns (handles of added objects, missing handles)."""
    remove = remove or []
    replace = replace or []
    add = add or []
    if len(job.created) + len(add) > job.max_new:
        raise LevelError(f"that would create more than {job.max_new} objects in one message")
    payload = {
        "remove": remove,
        "replace": [{"uid": r, "data": RE.serialize_object(p)} for r, p in replace],
        "add": [{"ref": -(i + 1), "data": RE.serialize_object(p)} for i, p in enumerate(add)],
    }
    if not (remove or replace or add):
        return [], []
    res = job.command("apply", payload)
    created = {int(k): int(v) for k, v in (res.get("created") or {}).items()}
    missing = set(int(m) for m in res.get("missing") or [])

    for r in remove:
        if r in missing:
            continue
        h = job.handle(r)
        job.rev.pop(r, None)
        job.alias.pop(h, None)
        if h in job.created:
            job.created.discard(h)
        else:
            job.changed.discard(h)
            job.deleted.add(h)
    for r, props in replace:
        new = created.get(r)
        if new is None:
            continue
        h = job.handle(r)
        job.rev.pop(r, None)
        job.alias[h] = new
        job.rev[new] = h
        if h not in job.created:
            job.changed.add(h)
        job.note_work(props)
    new_handles = []
    for i, props in enumerate(add):
        new = created.get(-(i + 1))
        if new is None:
            continue
        job.created.add(new)
        new_handles.append(new)
        job.note_work(props)
    return new_handles, [job.handle(m) for m in missing]


def script_args(job: Job, extra: dict) -> dict:
    """Arguments for the game's "script" command: Claude's ids for replaced objects and the object budget."""
    return {**extra, "aliases": {str(h): r for h, r in job.alias.items()},
            "max_new": max(1, job.max_new - len(job.created))}


def record_script(job: Job, res: dict) -> None:
    """Updates the job's bookkeeping after the game ran and applied a script (real uids in `res`)."""
    created = {int(k): int(v) for k, v in (res.get("created") or {}).items()}
    missing = set(int(m) for m in res.get("missing") or [])
    for r in res.get("removed") or []:
        r = int(r)
        if r in missing:
            continue
        h = job.handle(r)
        job.rev.pop(r, None)
        job.alias.pop(h, None)
        if h in job.created:
            job.created.discard(h)
        else:
            job.changed.discard(h)
            job.deleted.add(h)
    for r in res.get("replaced") or []:
        r = int(r)
        new = created.get(r)
        if new is None:
            continue
        h = job.handle(r)
        job.rev.pop(r, None)
        if h in job.created:
            # Claude's own new object was edited: it's simply a new object now
            job.created.discard(h)
            job.created.add(new)
        else:
            job.alias[h] = new
            job.rev[new] = h
            job.changed.add(h)
    for k, new in created.items():
        if k < 0:
            job.created.add(new)
    area = res.get("area")
    if isinstance(area, dict):
        job.note_work({"2": str(area.get("min_x", 0)), "3": str(area.get("min_y", 0))})
        job.note_work({"2": str(area.get("max_x", 0)), "3": str(area.get("max_y", 0))})
    if res.get("colors"):
        job.colors_changed.add(f"script:{len(job.colors_changed)}")


def script_report(job: Job, res: dict, applied: bool) -> dict:
    out = {k: res[k] for k in ("output", "returned", "notifications") if res.get(k)}
    verb = "" if applied else "would_"
    out.update({f"{verb}add": res.get("added", 0), f"{verb}change": len(res.get("replaced") or []),
                f"{verb}delete": len(res.get("removed") or []), f"{verb}set_colors": res.get("colors", 0)})
    if not applied:
        if res.get("add_sample"):
            out["sample_added"] = [friendly(-(i + 1), RE.parse_object_string(d)) for i, d in enumerate(res["add_sample"])]
        if res.get("replace_sample"):
            out["sample_changed"] = [friendly(job.handle(int(r["uid"])), RE.parse_object_string(r["data"]))
                                     for r in res["replace_sample"]]
    else:
        out["your_changes_so_far"] = job.summary()
        if res.get("warning"):
            out["warning"] = res["warning"]
    return out


def show(job: Job, real: int, props, raw=False) -> dict:
    return friendly(job.handle(real), props, raw)


# ---------------------------------------------------------------------------
# MCP tools
# ---------------------------------------------------------------------------
OBJ_SCHEMA = {
    "type": "object",
    "description": "Object properties by name (id, x, y, rot, scale, flip_x, flip_y, groups, color1, color2, z_layer, z_order, ...) "
                   "or raw numeric GD key as a string. Optional 'k': {key: value} for raw keys.",
    "additionalProperties": True,
}
UIDS = {"type": "array", "items": {"type": "integer"}}
REGION = {"type": "object", "properties": {k: {"type": "number"} for k in ("min_x", "max_x", "min_y", "max_y")}}
MOVE = {"type": "object", "properties": {"dx": {"type": "number"}, "dy": {"type": "number"}}}

TOOLS = [
    {"name": "level_info",
     "description": "Overview of the level right now: name, object count, bounds, the user's current selection (up to 40 objects), "
                    "the area the user is looking at (user_view, with ground_y), current editor layer, most common object IDs, "
                    "attached reference images, and your changes so far. Call this first.",
     "inputSchema": {"type": "object", "properties": {}}},
    {"name": "get_objects",
     "description": "Read objects from the live level. Filter by uids, selected, region (center inside), object_ids, or group. "
                    "Returns friendly properties plus raw extra keys under 'k'. Paginated (limit default 200, max 400).",
     "inputSchema": {"type": "object", "properties": {
         "uids": UIDS, "selected": {"type": "boolean"}, "region": REGION,
         "object_ids": {"type": "array", "items": {"type": "integer"}}, "group": {"type": "integer"},
         "limit": {"type": "integer"}, "offset": {"type": "integer"},
         "raw": {"type": "boolean", "description": "also include the raw GD save string"}}}},
    {"name": "add_objects",
     "description": "Add objects to the level (they appear immediately). Each needs id, x, y. Returns their uids. "
                    "Add many objects per call (up to a few thousand) rather than one at a time.",
     "inputSchema": {"type": "object", "properties": {"objects": {"type": "array", "items": OBJ_SCHEMA}}, "required": ["objects"]}},
    {"name": "edit_objects",
     "description": "Change existing objects. Each edit: uids, optional set {props}, unset [keys], move {dx, dy}.",
     "inputSchema": {"type": "object", "properties": {"edits": {"type": "array", "items": {"type": "object", "properties": {
         "uids": UIDS, "set": OBJ_SCHEMA, "unset": {"type": "array", "items": {"type": "string"}}, "move": MOVE},
         "required": ["uids"]}}}, "required": ["edits"]}},
    {"name": "delete_objects",
     "description": "Delete objects by uid.",
     "inputSchema": {"type": "object", "properties": {"uids": UIDS}, "required": ["uids"]}},
    {"name": "transform_objects",
     "description": "Move, rotate (degrees clockwise, also rotates each object), scale (spreads/compresses positions; does not resize "
                    "objects) or mirror (flip_x/flip_y) a group of objects around a pivot (default: their center).",
     "inputSchema": {"type": "object", "properties": {
         "uids": UIDS, "move": MOVE, "rotate": {"type": "number"}, "scale": {"type": "number"},
         "flip_x": {"type": "boolean"}, "flip_y": {"type": "boolean"},
         "pivot": {"type": "object", "properties": {"x": {"type": "number"}, "y": {"type": "number"}}}},
         "required": ["uids"]}},
    {"name": "view_level",
     "description": "Take a picture of part of the level with your own camera (independent of the user's screen). Give a region "
                    "(level units), or target='my_work' (what you changed this message), 'selection' or 'user_view'. The image has "
                    "coordinate labels on its edges and a grid line every block (30 units) unless grid=false. Pictures cost context: "
                    "use the default width (960) unless you need detail. Normally the editor draws the picture itself in preview "
                    "mode, so color triggers, copy colors and blending look like they do when the player reaches colors_at_x "
                    "(default: the middle of the picture). If that isn't possible it falls back to a simpler drawing with start "
                    "colors and says so. method='compare' returns both drawings (only when the user asks to compare them).",
     "inputSchema": {"type": "object", "properties": {
         "region": REGION, "target": {"type": "string", "enum": ["my_work", "selection", "user_view"]},
         "padding": {"type": "number", "description": "extra units around a target (default 90)"},
         "width": {"type": "integer", "description": "image width in pixels, 256-1400 (default 960)"},
         "grid": {"type": "boolean"},
         "colors_at_x": {"type": "number", "description": "x position whose color-trigger state to show (default: the middle)"},
         "method": {"type": "string", "enum": ["auto", "editor", "copies", "compare"],
                    "description": "auto (default), editor (the editor's own drawing only), copies (start colors), compare (both)"}}}},
    {"name": "view_ui",
     "description": "Screenshot of the editor's interface as the user sees it (buttons, menus, the level behind), in screen "
                    "points (origin bottom-left). Popups like the chat are hidden unless popups=true. grid draws a line every "
                    "10 points (labels every 50). 'mark' outlines nodes given by selector, to check positions and sizes.",
     "inputSchema": {"type": "object", "properties": {
         "width": {"type": "integer", "description": "image width in pixels, 256-1600 (default 1100)"},
         "grid": {"type": "boolean"}, "popups": {"type": "boolean"},
         "mark": {"type": "array", "items": {"type": "string"}}}}},
    {"name": "get_ui",
     "description": "The editor UI's node tree (from the EditorUI, or below 'root', a selector): each node's selector path, "
                    "type, screen box [x, y, w, h] in points, position in its parent, scale, visibility, z, label text, "
                    "layout. Also returns your saved UI rules and the problems from applying them.",
     "inputSchema": {"type": "object", "properties": {
         "root": {"type": "string"}, "depth": {"type": "integer", "description": "levels below root (default 2)"},
         "limit": {"type": "integer", "description": "max nodes (default 300)"}}}},
    {"name": "edit_ui",
     "description": "Change the editor UI with saved rules (see 'Editor UI' in your instructions). 'set' adds or replaces rules "
                    "by id, 'remove' deletes rules by id, 'clear' removes all first. Applied live, saved, and re-applied "
                    "whenever the editor opens. Returns problems (targets not found etc.).",
     "inputSchema": {"type": "object", "properties": {
         "set": {"type": "array", "items": {"type": "object"}},
         "remove": {"type": "array", "items": {"type": "string"}},
         "clear": {"type": "boolean"}}}},
    {"name": "preview_objects",
     "description": "See what object IDs look like: renders up to 40 objects in a labeled sheet. Use it to pick decoration "
                    "objects that fit a style (search candidates with find_object_ids first).",
     "inputSchema": {"type": "object", "properties": {"ids": {"type": "array", "items": {"type": "integer"}},
                                                      "columns": {"type": "integer"}}, "required": ["ids"]}},
    {"name": "find_object_ids",
     "description": "Search Geometry Dash object IDs by name or sprite name (e.g. 'spike', 'saw', 'slope', 'orb', 'pixel', 'Move'). "
                    "Uses the game's own object catalog.",
     "inputSchema": {"type": "object", "properties": {"query": {"type": "string"}, "limit": {"type": "integer"}}, "required": ["query"]}},
    {"name": "get_colors",
     "description": "Read the level's color channels (start colors). Omit ids to get every channel that's in use plus the "
                    "special ones (1000 BG, 1001 G1, 1002 Line, 1003 3DL, 1004 Obj, 1009 G2, 1013 MG, 1014 MG2).",
     "inputSchema": {"type": "object", "properties": {"ids": {"type": "array", "items": {"type": "integer"}}}}},
    {"name": "set_colors",
     "description": "Set color channels (start colors): each {id, color: '#rrggbb', opacity 0-1 (default 1), blending (bool)}. "
                    "Normal channels are 1-999; 1000 = background, 1001 = ground, 1013 = middleground.",
     "inputSchema": {"type": "object", "properties": {"channels": {"type": "array", "items": {"type": "object", "properties": {
         "id": {"type": "integer"}, "color": {"type": "string"}, "opacity": {"type": "number"}, "blending": {"type": "boolean"}},
         "required": ["id", "color"]}}}, "required": ["channels"]}},
    {"name": "view_reference_images",
     "description": "Look at the reference images the user attached in this conversation (all, or one by index).",
     "inputSchema": {"type": "object", "properties": {"index": {"type": "integer"}}}},
    {"name": "recall",
     "description": "Search your past chats with this user (every message and reply, across restarts, levels and new chats; "
                    "newest first) and read your saved notes. Words in 'query' must all match; omit it to list the latest.",
     "inputSchema": {"type": "object", "properties": {"query": {"type": "string"}, "limit": {"type": "integer"},
                                                      "offset": {"type": "integer"}}}},
    {"name": "remember",
     "description": "Save a short lasting note to your long-term memory (user preferences, level projects, styles, plans). "
                    "Notes are shown to you whenever a new conversation starts. Give 'forget' instead to delete notes "
                    "containing that text.",
     "inputSchema": {"type": "object", "properties": {"note": {"type": "string"}, "forget": {"type": "string"}}}},
    {"name": "select_objects",
     "description": "Objects to select in the editor when you finish (only applied if the user has nothing selected then, so you "
                    "never disturb their work).",
     "inputSchema": {"type": "object", "properties": {"uids": UIDS}, "required": ["uids"]}},
    {"name": "revert_my_changes",
     "description": "Undo everything you changed during this message (objects and colors), restoring the level as it was.",
     "inputSchema": {"type": "object", "properties": {}}},
    {"name": "run_script",
     "description": "Run a Lua script in the editor (see 'Lua scripts' in your instructions). Use it for anything that needs "
                    "logic: searching the level, free groups, patterns, bulk edits. Changes are applied live and are part of your "
                    "changes this message (revert_my_changes undoes them); with dry_run=true nothing changes and you get a summary. "
                    "Returns print() output, the script's return value and counts, or the error with a line number.",
     "inputSchema": {"type": "object", "properties": {"code": {"type": "string"}, "dry_run": {"type": "boolean"}},
                     "required": ["code"]}},
    {"name": "create_tool",
     "description": "Create or update a reusable editor tool. It appears as a button in the editor. A tool is either a recipe "
                    "(run actions) or a Lua script tool ('script' with function run(params)). 'placement' (list of edit_tab, "
                    "side_menu) picks where its buttons go. Returns validation "
                    "errors, or a dry-run summary on the user's current selection.",
     "inputSchema": {"type": "object", "properties": {"recipe": {"type": "object"}, "test_params": {"type": "object"}}, "required": ["recipe"]}},
    {"name": "test_tool",
     "description": "Dry-run a tool ('recipe' or an existing 'tool_id') on the current selection or given uids. With apply=true the "
                    "result is applied to the level.",
     "inputSchema": {"type": "object", "properties": {
         "recipe": {"type": "object"}, "tool_id": {"type": "string"}, "params": {"type": "object"},
         "uids": UIDS, "apply": {"type": "boolean"}}}},
    {"name": "get_tools",
     "description": "List the user's saved tools, or get the full recipe of one (tool_id).",
     "inputSchema": {"type": "object", "properties": {"tool_id": {"type": "string"}}}},
    {"name": "delete_tool",
     "description": "Delete a saved tool (removes its button).",
     "inputSchema": {"type": "object", "properties": {"tool_id": {"type": "string"}}, "required": ["tool_id"]}},
]

# Changing the mod itself (see helper/devtools.py and "Changing the mod" in the system prompt).
_PATH = {"type": "string", "description": "path relative to the repo, e.g. mod/src/ChatPopup.cpp"}
SOURCE_TOOLS = [
    {"name": "source_files",
     "description": "List files of the mod's source code (your local copy of the user's GitHub repo). Optional folder and glob pattern.",
     "inputSchema": {"type": "object", "properties": {"folder": {"type": "string"}, "pattern": {"type": "string"}}}},
    {"name": "source_read",
     "description": "Read a source file with line numbers (offset/limit in lines, up to 1500 per call).",
     "inputSchema": {"type": "object", "properties": {"path": _PATH, "offset": {"type": "integer"}, "limit": {"type": "integer"}},
                     "required": ["path"]}},
    {"name": "source_search",
     "description": "Search the source code with a regex. Optional glob like 'mod/src/*.cpp'.",
     "inputSchema": {"type": "object", "properties": {"pattern": {"type": "string"}, "glob": {"type": "string"},
                                                      "limit": {"type": "integer"}}, "required": ["pattern"]}},
    {"name": "source_write",
     "description": "Create or overwrite a source file with the full content. Prefer source_edit for changes to existing files.",
     "inputSchema": {"type": "object", "properties": {"path": _PATH, "content": {"type": "string"}}, "required": ["path", "content"]}},
    {"name": "source_edit",
     "description": "Replace exact text in a source file (old_text must match exactly once unless replace_all).",
     "inputSchema": {"type": "object", "properties": {"path": _PATH, "old_text": {"type": "string"}, "new_text": {"type": "string"},
                                                      "replace_all": {"type": "boolean"}},
                     "required": ["path", "old_text", "new_text"]}},
    {"name": "source_delete",
     "description": "Delete a source file.",
     "inputSchema": {"type": "object", "properties": {"path": _PATH}, "required": ["path"]}},
    {"name": "source_diff",
     "description": "Show your uncommitted changes to the source code.",
     "inputSchema": {"type": "object", "properties": {}}},
    {"name": "source_publish",
     "description": "Commit your source changes and push them to the user's GitHub repo. That starts a build (about 10 minutes); "
                    "when it succeeds the helper installs it and the user restarts Geometry Dash. Bumps the mod version if you didn't.",
     "inputSchema": {"type": "object", "properties": {"message": {"type": "string", "description": "commit message: what and why"}},
                     "required": ["message"]}},
    {"name": "source_build_status",
     "description": "Wait (up to 'wait' seconds, max 150) for the GitHub build of your last publish and report the result, "
                    "with compiler/test errors if it failed. Call repeatedly until it's completed.",
     "inputSchema": {"type": "object", "properties": {"commit": {"type": "string"}, "wait": {"type": "integer"}}}},
    {"name": "source_restore",
     "description": "Undo source changes that broke things: puts mod/, helper/ and tests/ back to the last version that started "
                    "fine (or a given commit) as a new commit, and pushes it. Discards unpublished edits.",
     "inputSchema": {"type": "object", "properties": {"commit": {"type": "string"}, "reason": {"type": "string"}},
                     "required": ["reason"]}},
    {"name": "sdk_search",
     "description": "Search the Geode SDK headers (geode/loader/include/...) and GD bindings (bindings/bindings/2.2091/*.bro, "
                    "which list every GD class, member and function the mod can use) with a regex. Use this to get APIs right.",
     "inputSchema": {"type": "object", "properties": {"pattern": {"type": "string"}, "glob": {"type": "string"},
                                                      "limit": {"type": "integer"}}, "required": ["pattern"]}},
    {"name": "sdk_read",
     "description": "Read a Geode SDK / bindings file found with sdk_search (path as shown there).",
     "inputSchema": {"type": "object", "properties": {"path": {"type": "string"}, "offset": {"type": "integer"},
                                                      "limit": {"type": "integer"}}, "required": ["path"]}},
]
TOOLS = TOOLS + SOURCE_TOOLS

SOURCE_TOOL_LABELS = {
    "source_files": lambda a: "looking through the mod's code",
    "source_read": lambda a: f"reading {a.get('path', 'code')}",
    "source_search": lambda a: "searching the mod's code",
    "source_write": lambda a: f"writing {a.get('path', 'a file')}",
    "source_edit": lambda a: f"editing {a.get('path', 'a file')}",
    "source_delete": lambda a: f"deleting {a.get('path', 'a file')}",
    "source_diff": lambda a: "reviewing its code changes",
    "source_publish": lambda a: "publishing a mod update to GitHub",
    "source_build_status": lambda a: "waiting for the mod to build",
    "source_restore": lambda a: "restoring the last working version of the mod",
    "sdk_search": lambda a: "looking up Geode APIs",
    "sdk_read": lambda a: "reading Geode headers",
}


def call_dev_tool(helper, job, name: str, args: dict):
    import devtools  # local import: keeps live.py usable without git
    dev = getattr(helper, "dev", None)
    if dev is None:
        return text("Changing the mod isn't available in this helper.", True)
    try:
        if name.startswith("sdk_"):
            ok, why = dev.available()
            if not ok:
                return text(why, True)
            if name == "sdk_search":
                return text(dev.sdk_search(str(args.get("pattern", "")), str(args.get("glob") or ""), args.get("limit") or 60))
            return text(dev.sdk_read(str(args.get("path", "")), args.get("offset") or 1, args.get("limit") or 300))
        dev.ensure(job.id)
        if name == "source_files":
            return text(dev.files(str(args.get("folder") or ""), str(args.get("pattern") or "")))
        if name == "source_read":
            return text(dev.read(str(args.get("path", "")), args.get("offset") or 1, args.get("limit") or 400))
        if name == "source_search":
            return text(dev.search(str(args.get("pattern", "")), str(args.get("glob") or ""), args.get("limit") or 80))
        if name == "source_write":
            job.source_changed = True
            return text(dev.write(str(args.get("path", "")), args.get("content")))
        if name == "source_edit":
            job.source_changed = True
            return text(dev.edit(str(args.get("path", "")), str(args.get("old_text", "")), str(args.get("new_text", "")),
                                 bool(args.get("replace_all"))))
        if name == "source_delete":
            job.source_changed = True
            return text(dev.delete(str(args.get("path", ""))))
        if name == "source_diff":
            return text(dev.diff())
        if name == "source_publish":
            res = dev.publish(str(args.get("message", "")))
            job.published = res.get("commit", "")
            return text(res)
        if name == "source_build_status":
            return text(dev.build_status(str(args.get("commit") or ""), args.get("wait") if args.get("wait") is not None else 120))
        if name == "source_restore":
            commit = str(args.get("commit") or helper.cfg.get("known_good_commit") or "")
            if not commit and getattr(helper, "updater", None):
                commit = helper.updater.installed_mod_commit if not helper.updater.pending else ""
            return text(dev.restore(commit, str(args.get("reason") or "")))
        return text(f"Unknown tool {name}", True)
    except devtools.DevError as e:
        return text(f"Error: {e}", True)
    except OSError as e:
        return text(f"Error: {e}", True)


def _j(x) -> str:
    return json.dumps(x, separators=(",", ":"), ensure_ascii=False)


def text(s, is_error=False):
    return [{"type": "text", "text": s if isinstance(s, str) else _j(s)}], is_error


def _hex_to_rgb(s: str):
    s = str(s).strip().lstrip("#")
    if len(s) == 3:
        s = "".join(c * 2 for c in s)
    if len(s) != 6:
        raise LevelError(f"color '{s}' must look like #rrggbb")
    try:
        return int(s[0:2], 16), int(s[2:4], 16), int(s[4:6], 16)
    except ValueError:
        raise LevelError(f"color '{s}' must look like #rrggbb")


def _selection(job: Job, handles=None):
    """[(real, props)] for the given handles or the user's current selection, plus the view."""
    if handles:
        objs, missing = fetch(job, [int(h) for h in handles])
        if missing:
            raise LevelError(f"objects not found (deleted?): {missing[:20]}")
        res = job.command("objects", {"selected": True, "limit": 1})
        view = res.get("view") or {}
        return list(objs.items()), view
    res = job.command("objects", {"selected": True, "limit": 5000})
    return list(_objs_to_props(res.get("objects")).items()), res.get("view") or {}


def summarize_run(job: Job, res: dict) -> dict:
    out = {"would_add": len(res["add"]), "would_change": len(res["replace"]), "would_delete": len(res["remove"])}
    sample = [friendly(a["ref"], RE.parse_object_string(a["data"])) for a in res["add"][:12]]
    if sample:
        out["sample_added"] = sample
    ch = [friendly(job.handle(r["uid"]), RE.parse_object_string(r["data"])) for r in res["replace"][:8]]
    if ch:
        out["sample_changed"] = ch
    return out


def call_tool(helper, job: Job, name: str, args: dict):
    """Returns (content_list, is_error)."""
    job.tool_calls += 1
    if name.startswith("source_") or name.startswith("sdk_"):
        return call_dev_tool(helper, job, name, args)
    try:
        if name == "level_info":
            info = job.command("info", {})
            info["selected_objects"] = [show(job, int(o["uid"]), RE.parse_object_string(o.get("data", "")))
                                        for o in info.pop("selected", [])]
            for e in info.get("most_common_object_ids", []):
                fr = helper.catalog.get(int(e.get("id", 0)))
                if fr:
                    e["sprite"] = fr
            info["saved_tools"] = [{"id": t["id"], "name": t.get("name"), "label": t.get("label")} for t in job.all_tools().values()]
            info["reference_images"] = [{"index": i, "name": r["name"]} for i, r in enumerate(helper.references)]
            info["your_changes_so_far"] = job.summary()
            if info.get("level_name"):
                job.level_name = str(info["level_name"])
            return text(info)

        if name in ("recall", "remember"):
            mem = getattr(helper, "memory", None)
            if mem is None:
                return text("Memory isn't available in this helper.", True)
            if name == "recall":
                out = mem.search(str(args.get("query") or ""), args.get("limit") or 20, args.get("offset") or 0)
                out["notes"] = mem.notes()
                return text(out)
            if args.get("forget"):
                n = mem.forget(str(args["forget"]))
                return text({"forgot": n, "notes": mem.notes()})
            return text({"saved": True, "notes": mem.remember(str(args.get("note") or ""))})

        if name == "get_objects":
            q = {"limit": max(1, min(int(args.get("limit") or 200), 400)), "offset": max(0, int(args.get("offset") or 0))}
            if args.get("uids"):
                q["uids"] = [job.real(h) for h in args["uids"]]
            if args.get("selected"):
                q["selected"] = True
            for k in ("region", "object_ids", "group"):
                if args.get(k) is not None:
                    q[k] = args[k]
            res = job.command("objects", q)
            objs = _objs_to_props(res.get("objects"))
            out = {"total_matches": res.get("total", len(objs)), "returned": len(objs), "offset": q["offset"],
                   "objects": [show(job, r, p, bool(args.get("raw"))) for r, p in objs.items()]}
            if out["total_matches"] > q["offset"] + len(objs):
                out["note"] = f"more objects match; call again with offset={q['offset'] + len(objs)}"
            if res.get("missing"):
                out["missing_uids"] = [job.handle(r) for r in res["missing"]][:50]
            return text(out)

        if name == "add_objects":
            tmp = Level({}, None, max_new=job.max_new)
            refs = tmp.add(args.get("objects") or [])
            handles, _ = apply_changes(job, add=[tmp.objects[r] for r in refs])
            return text({"added": len(handles), "uids": handles, "your_changes_so_far": job.summary()})

        if name in ("edit_objects", "transform_objects"):
            if name == "edit_objects":
                edits = args.get("edits") or []
                if not isinstance(edits, list) or not edits:
                    raise LevelError("edits must be a non-empty list")
                wanted = []
                for e in edits:
                    us = e.get("uids") if isinstance(e, dict) else None
                    if us is None and isinstance(e, dict) and "uid" in e:
                        us = [e["uid"]]
                    wanted += [int(u) for u in us or []]
            else:
                wanted = [int(u) for u in args.get("uids") or []]
            objs, missing = fetch(job, sorted(set(wanted)))
            if missing:
                raise LevelError(f"objects not found (deleted or never existed): {missing[:20]}")
            tmp = Level({"objects": [{"uid": r, "data": RE.serialize_object(p)} for r, p in objs.items()]}, None)
            if name == "edit_objects":
                real_edits = []
                for e in edits:
                    e2 = dict(e)
                    us = e.get("uids") if e.get("uids") is not None else [e.get("uid")]
                    e2["uids"] = [job.real(u) for u in us]
                    e2.pop("uid", None)
                    real_edits.append(e2)
                n = tmp.edit(real_edits)
            else:
                n = tmp.transform([job.real(u) for u in wanted], args.get("move"), args.get("rotate", 0), args.get("scale", 1),
                                  bool(args.get("flip_x")), bool(args.get("flip_y")), args.get("pivot"))
            d = tmp.diff()
            apply_changes(job, replace=[(r["uid"], RE.parse_object_string(r["data"])) for r in d["replace"]])
            key = "edited" if name == "edit_objects" else "transformed"
            return text({key: n, "your_changes_so_far": job.summary()})

        if name == "delete_objects":
            reals = [job.real(h) for h in args.get("uids") or []]
            if not reals:
                raise LevelError("uids is empty")
            _, missing = apply_changes(job, remove=reals)
            out = {"deleted": len(reals) - len(missing), "your_changes_so_far": job.summary()}
            if missing:
                out["not_found"] = missing[:50]
            return text(out)

        if name == "select_objects":
            job.final_select = [int(u) for u in args.get("uids") or []]
            # the chat's Go To button also takes the user to what Claude selected
            job.select_area = None
            try:
                objs, _ = fetch(job, job.final_select[:5000])
                xs, ys = [], []
                for p in objs.values():
                    try:
                        xs.append(float(p.get("2", "0")))
                        ys.append(float(p.get("3", "0")))
                    except ValueError:
                        pass
                if xs:
                    job.select_area = [min(xs), max(xs), min(ys), max(ys)]
            except LiveError:
                pass
            return text({"will_select": len(job.final_select)})

        if name == "revert_my_changes":
            res = job.command("revert", {})
            job.reset_tracking()
            out = {"reverted": True, **(res or {})}
            if job.ui_before is not None:
                job.command("ui_rules_set", {"rules": job.ui_before})
                job.ui_before = None
                out["ui_rules_restored"] = True
            return text(out)

        if name == "view_level":
            width = int(args.get("width") or 960)
            width = max(256, min(width, 1400))
            q = {"width": width, "grid": args.get("grid", True) is not False}
            pad = float(args.get("padding") if args.get("padding") is not None else 90)
            target = args.get("target")
            region = args.get("region")
            if region:
                q["region"] = {k: float(region[k]) for k in ("min_x", "max_x", "min_y", "max_y") if k in region}
                if len(q["region"]) != 4:
                    raise LevelError("region needs min_x, max_x, min_y and max_y")
            elif target == "my_work":
                if not job.work:
                    raise LevelError("you haven't changed anything yet in this message; give a region or another target")
                w = job.work
                q["region"] = {"min_x": w[0] - pad, "max_x": w[1] + pad, "min_y": w[2] - pad, "max_y": w[3] + pad}
            else:
                q["target"] = target or "user_view"
                q["padding"] = pad
            if args.get("colors_at_x") is not None:
                q["colors_at_x"] = float(args["colors_at_x"])
            method = str(args.get("method") or "auto")
            if method not in ("auto", "editor", "copies", "compare"):
                raise LevelError("method must be auto, editor, copies or compare")
            how = ("x grows right, y grows up. Edge labels are level coordinates. "
                   "Faint lines every 30 units (1 block) when grid is on.")
            out = []
            for m in (("editor", "copies") if method == "compare" else (method,)):
                try:
                    res = job.command("render", {**q, "method": m}, timeout=90)
                except LiveError as e:
                    if method != "compare":
                        raise
                    out.append({"type": "text", "text": f"{m} picture failed: {e}"})
                    continue
                data, mime = images.compact(res.pop("image", ""), res.pop("mime", "image/jpeg"))
                res["how_to_read"] = how
                if method == "compare":
                    out.append({"type": "text", "text": f"Picture drawn with method '{res.get('method', m)}':"})
                out.append({"type": "image", "data": data, "mimeType": mime})
                out.append({"type": "text", "text": _j(res)})
            return out, False

        if name == "preview_objects":
            ids = [int(i) for i in args.get("ids") or []][:40]
            if not ids:
                raise LevelError("give 1-40 object ids")
            res = job.command("preview", {"ids": ids, "columns": int(args.get("columns") or 8)}, timeout=60)
            data, mime = images.compact(res.pop("image", ""), res.pop("mime", "image/jpeg"))
            img = {"type": "image", "data": data, "mimeType": mime}
            names = {i: helper.catalog.get(i, "") for i in ids}
            res["sprites"] = {str(k): v for k, v in names.items() if v}
            return [img, {"type": "text", "text": _j(res)}], False

        if name == "view_ui":
            width = max(256, min(int(args.get("width") or 1100), 1600))
            marks = [str(m) for m in (args.get("mark") or []) if str(m).strip()][:20]
            res = job.command("ui_view", {"width": width, "grid": args.get("grid", True) is not False,
                                          "popups": bool(args.get("popups")), "marks": marks}, timeout=60)
            data, mime = images.compact(res.pop("image", ""), res.pop("mime", "image/jpeg"))
            res["how_to_read"] = ("Screen points: x grows right, y grows up, origin bottom-left. Yellow edge labels every "
                                  "50 points, faint lines every 10. Marked nodes are outlined in pink.")
            return [{"type": "image", "data": data, "mimeType": mime}, {"type": "text", "text": _j(res)}], False

        if name == "get_ui":
            q = {"root": str(args.get("root") or ""), "depth": max(1, min(int(args.get("depth") or 2), 12)),
                 "limit": max(1, min(int(args.get("limit") or 300), 1500))}
            out = job.command("ui_tree", q)
            rules = job.command("ui_rules_get", {})
            out["ui_rules"] = rules.get("rules", [])
            if rules.get("problems"):
                out["ui_rule_problems"] = rules["problems"]
            return text(out)

        if name == "edit_ui":
            current = job.command("ui_rules_get", {}).get("rules", [])
            if not isinstance(current, list):
                current = []
            if job.ui_before is None:
                job.ui_before = list(current)
            rules = [] if args.get("clear") else list(current)
            drop = {str(r) for r in (args.get("remove") or [])}
            unknown = sorted(d for d in drop if not any(isinstance(r, dict) and r.get("id") == d for r in rules))
            rules = [r for r in rules if not (isinstance(r, dict) and r.get("id") in drop)]
            for r in args.get("set") or []:
                if not isinstance(r, dict) or not isinstance(r.get("id"), str):
                    raise LevelError("each rule in 'set' needs a string id")
                for i, old in enumerate(rules):
                    if isinstance(old, dict) and old.get("id") == r["id"]:
                        rules[i] = r
                        break
                else:
                    rules.append(r)
            res = job.command("ui_rules_set", {"rules": rules})
            out = {"rules": len(rules), "problems": res.get("problems", [])}
            if unknown:
                out["not_found_to_remove"] = unknown
            return text(out)

        if name == "find_object_ids":
            return text(find_ids(helper.catalog, str(args.get("query", "")), int(args.get("limit", 40) or 40)))

        if name == "get_colors":
            q = {}
            if args.get("ids"):
                q["ids"] = [int(i) for i in args["ids"]][:200]
            return text(job.command("colors_get", q))

        if name == "set_colors":
            chans = []
            for c in args.get("channels") or []:
                cid = int(c["id"])
                if not (1 <= cid <= 999 or 1000 <= cid <= 1014):
                    raise LevelError(f"channel {cid} can't be set (use 1-999 or 1000-1014)")
                r, g, b = _hex_to_rgb(c.get("color", ""))
                op = float(c.get("opacity", 1))
                chans.append({"id": cid, "r": r, "g": g, "b": b, "opacity": max(0.0, min(1.0, op)),
                              "blending": bool(c.get("blending", False))})
            if not chans:
                raise LevelError("channels is empty")
            res = job.command("colors_set", {"channels": chans})
            job.colors_changed.update(c["id"] for c in chans)
            return text({"set": [c["id"] for c in chans], **(res or {})})

        if name == "view_reference_images":
            refs = helper.references
            if not refs:
                return text("The user hasn't attached any reference images in this conversation.")
            idx = args.get("index")
            chosen = list(enumerate(refs)) if idx is None else [(int(idx), refs[int(idx)])] if 0 <= int(idx) < len(refs) else []
            if not chosen:
                return text(f"No image with index {idx} (there are {len(refs)}).", True)
            content = []
            for i, r in chosen:
                content.append({"type": "text", "text": f"Reference image {i}: {r['name']}"})
                content.append({"type": "image", "data": r["data"], "mimeType": r["mime"]})
            return content, False

        if name == "run_script":
            code = args.get("code")
            if not isinstance(code, str) or not code.strip():
                raise LevelError("code must be Lua source")
            dry = bool(args.get("dry_run"))
            res = job.command("script", script_args(job, {"code": code, "name": "script", "dry_run": dry}), timeout=120)
            if res.get("script_error"):
                err = {"error": res["script_error"]}
                if res.get("output"):
                    err["output"] = res["output"]
                return text(err, True)
            if not dry:
                record_script(job, res)
            return text(script_report(job, res, applied=not dry))

        if name == "create_tool":
            recipe = RE.validate_recipe(args.get("recipe"))
            msg = {"saved": recipe["id"], "label": recipe["label"]}
            if "script" in recipe:
                chk = job.command("script_check", {"code": recipe["script"], "name": recipe["id"]})
                if chk.get("script_error"):
                    return text(f"Error: the script doesn't compile: {chk['script_error']}", True)
                try:
                    res = job.command("script", script_args(job, {"tool": recipe, "params": args.get("test_params") or {},
                                                                  "dry_run": True, "name": recipe["id"]}), timeout=120)
                    if res.get("script_error"):
                        msg["dry_run_error"] = res["script_error"]
                        if res.get("output"):
                            msg["dry_run_output"] = res["output"]
                    else:
                        msg["dry_run"] = script_report(job, res, applied=False)
                except LiveError as e:
                    msg["note"] = f"Saved, but couldn't dry-run ({e})."
                job.tool_upserts[recipe["id"]] = recipe
                job.tool_deletes.discard(recipe["id"])
                return text(msg)
            try:
                sel, view = _selection(job)
                if sel or recipe["selection"] == "none":
                    try:
                        res = RE.run_recipe(recipe, args.get("test_params"), sel, view, {"max_new": job.max_new}, seed=1)
                        msg["dry_run_on_selection"] = summarize_run(job, res)
                    except RE.RecipeError as e:
                        msg["dry_run_error"] = str(e)
                else:
                    msg["note"] = "No selection to dry-run on; tool saved anyway."
            except LiveError as e:
                msg["note"] = f"Saved, but couldn't dry-run ({e})."
            job.tool_upserts[recipe["id"]] = recipe
            job.tool_deletes.discard(recipe["id"])
            return text(msg)

        if name == "test_tool":
            recipe = args.get("recipe")
            if recipe is None:
                tid = args.get("tool_id")
                recipe = job.all_tools().get(tid)
                if recipe is None:
                    return text(f"No tool with id '{tid}'.", True)
            recipe = RE.validate_recipe(recipe)
            if "script" in recipe:
                apply = bool(args.get("apply"))
                res = job.command("script", script_args(job, {"tool": recipe, "params": args.get("params") or {},
                                                              "dry_run": not apply, "name": recipe["id"]}), timeout=120)
                if res.get("script_error"):
                    err = {"error": res["script_error"]}
                    if res.get("output"):
                        err["output"] = res["output"]
                    return text(err, True)
                if apply:
                    record_script(job, res)
                out = script_report(job, res, applied=apply)
                if args.get("uids"):
                    out["note"] = "Script tools work on the user's selection (gd.selected()); uids were ignored."
                return text(out)
            sel, view = _selection(job, args.get("uids"))
            res = RE.run_recipe(recipe, args.get("params"), sel, view, {"max_new": job.max_new}, seed=None)
            out = summarize_run(job, res)
            if args.get("apply"):
                apply_changes(job, remove=list(res["remove"]),
                              replace=[(r["uid"], RE.parse_object_string(r["data"])) for r in res["replace"]],
                              add=[RE.parse_object_string(a["data"]) for a in res["add"]])
                out["applied"] = True
                out["your_changes_so_far"] = job.summary()
            return text(out)

        if name == "get_tools":
            tools = job.all_tools()
            tid = args.get("tool_id")
            if tid:
                t = tools.get(tid)
                return text(t) if t else text(f"No tool with id '{tid}'.", True)
            return text([{"id": t["id"], "name": t.get("name"), "label": t.get("label"),
                          "description": t.get("description", "")} for t in tools.values()])

        if name == "delete_tool":
            tid = str(args.get("tool_id", ""))
            if tid not in job.all_tools():
                return text(f"No tool with id '{tid}'.", True)
            job.tool_upserts.pop(tid, None)
            job.tool_deletes.add(tid)
            return text({"deleted": tid})

        return text(f"Unknown tool {name}", True)
    except (LiveError, LevelError, RE.RecipeError) as e:
        return text(f"Error: {e}", True)
    except (ValueError, TypeError, KeyError, IndexError, OverflowError) as e:
        return text(f"Error: bad arguments ({type(e).__name__}: {e})", True)


# ---------------------------------------------------------------------------
# Object search
# ---------------------------------------------------------------------------
KNOWN_OBJECTS = {
    1: "basic block (default square block)", 8: "spike", 39: "small spike (half height)",
    35: "yellow jump pad", 36: "yellow jump orb", 140: "pink jump pad", 141: "pink jump orb",
    67: "blue gravity pad", 84: "blue gravity orb", 12: "cube portal", 13: "ship portal",
    47: "ball portal", 111: "ufo portal", 660: "wave portal", 745: "robot portal",
    1331: "spider portal", 1933: "swing portal", 10: "blue gravity portal (upside down)",
    11: "yellow gravity portal (normal)", 45: "orange mirror portal", 46: "blue mirror portal",
    99: "normal size portal", 101: "mini size portal", 286: "dual portal", 287: "single portal (exit dual)",
    200: "slow speed portal", 201: "normal speed portal", 202: "fast speed portal",
    203: "faster speed portal", 1334: "fastest speed portal", 914: "text object",
    899: "color trigger", 901: "move trigger", 1006: "pulse trigger", 1007: "alpha trigger",
    1049: "toggle trigger", 1268: "spawn trigger", 1346: "rotate trigger", 1347: "follow trigger",
    1520: "shake trigger", 1616: "stop trigger",
}


def find_ids(catalog: dict, query: str, limit: int) -> dict:
    q = [w for w in query.lower().replace("_", " ").split() if w]
    limit = max(1, min(limit, 100))
    hits = []
    seen = set()

    def matches(t):
        t = t.lower().replace("_", " ")
        return all(w in t for w in q)

    for oid, nm in KNOWN_OBJECTS.items():
        if q and matches(nm):
            hits.append({"id": oid, "name": nm, "sprite": catalog.get(oid, "")})
            seen.add(oid)
    for oid in sorted(catalog):
        if len(hits) >= limit:
            break
        fr = catalog[oid]
        if oid not in seen and q and matches(fr):
            hits.append({"id": oid, "sprite": fr})
            seen.add(oid)
    res = {"matches": hits[:limit]}
    if not catalog:
        res["note"] = "The game's object catalog wasn't received; only well-known objects were searched."
    elif not hits:
        res["note"] = "No matches. Try a shorter word, or ask the user to select an example object."
    else:
        res["tip"] = "Use preview_objects to see what these look like."
    return res


def describe_tool_use(name: str, inp: dict) -> str:
    short = name.split("__")[-1]
    try:
        if short == "add_objects":
            return f"adding {len(inp.get('objects') or [])} object(s)"
        if short == "edit_objects":
            n = sum(len(e.get("uids") or [1]) for e in inp.get("edits") or [])
            return f"editing {n} object(s)"
        if short == "delete_objects":
            return f"deleting {len(inp.get('uids') or [])} object(s)"
        if short == "transform_objects":
            return f"transforming {len(inp.get('uids') or [])} object(s)"
        if short == "get_objects":
            return "reading objects"
        if short == "level_info":
            return "looking at the level"
        if short == "view_level":
            return "looking at its work" if inp.get("target") == "my_work" else "taking a picture of the level"
        if short == "preview_objects":
            return f"previewing {len(inp.get('ids') or [])} object type(s)"
        if short == "view_ui":
            return "looking at the editor's buttons"
        if short == "get_ui":
            return "reading the editor's layout"
        if short == "edit_ui":
            return "changing the editor's buttons"
        if short == "view_reference_images":
            return "looking at your reference image"
        if short == "set_colors":
            return f"setting {len(inp.get('channels') or [])} color channel(s)"
        if short == "get_colors":
            return "reading color channels"
        if short == "create_tool":
            return f"creating tool '{(inp.get('recipe') or {}).get('name', '?')}'"
        if short == "test_tool":
            return "testing a tool" if not inp.get("apply") else "running a tool"
        if short == "find_object_ids":
            return f"looking up objects for '{inp.get('query', '')}'"
        if short == "recall":
            return "remembering earlier chats"
        if short == "remember":
            return "updating its memory"
        if short == "revert_my_changes":
            return "undoing its changes"
        if short == "run_script":
            return "testing a script" if inp.get("dry_run") else "running a script"
        if short in SOURCE_TOOL_LABELS:
            return SOURCE_TOOL_LABELS[short](inp)
    except Exception:  # noqa: BLE001
        pass
    return short.replace("_", " ")
