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
    {"name": "select_objects",
     "description": "Objects to select in the editor when you finish (only applied if the user has nothing selected then, so you "
                    "never disturb their work).",
     "inputSchema": {"type": "object", "properties": {"uids": UIDS}, "required": ["uids"]}},
    {"name": "revert_my_changes",
     "description": "Undo everything you changed during this message (objects and colors), restoring the level as it was.",
     "inputSchema": {"type": "object", "properties": {}}},
    {"name": "create_tool",
     "description": "Create or update a reusable editor tool (recipe). It appears as a button in the editor. Returns validation "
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
            return text(info)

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
            return text({"will_select": len(job.final_select)})

        if name == "revert_my_changes":
            res = job.command("revert", {})
            job.reset_tracking()
            return text({"reverted": True, **(res or {})})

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

        if name == "create_tool":
            recipe = RE.validate_recipe(args.get("recipe"))
            msg = {"saved": recipe["id"], "label": recipe["label"]}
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
        if short == "revert_my_changes":
            return "undoing its changes"
    except Exception:  # noqa: BLE001
        pass
    return short.replace("_", " ")
