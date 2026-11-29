"""
In-memory working copy of the user's level for one chat turn.

The mod sends a snapshot (every object's GD save string + its unique ID).
Claude's tools read and change this copy; when the turn ends the helper
sends the mod a diff:

    remove:  [uid]                    originals Claude deleted
    replace: [{"uid", "data"}]        originals Claude changed (re-created from data)
    add:     [{"ref", "data"}]        brand-new objects (ref is a negative temp id)
    select:  [uid/ref] | None         what to select afterwards
    focus:   {"x", "y"} | None        where to move the camera
"""

from __future__ import annotations

import math
from collections import OrderedDict, Counter

from recipe_engine import (
    ALIASES, RecipeError, is_numeric_str, fmt_num, parse_object_string,
    serialize_object, resolve_key, parse_groups,
)

# Aliases shown in tool output (first alias wins for duplicate keys)
DISPLAY_ALIASES: "OrderedDict[str, str]" = OrderedDict()
for _name, (_key, _t, _d) in ALIASES.items():
    if _key not in DISPLAY_ALIASES.values() and _name != "rotation":
        DISPLAY_ALIASES[_name] = _key
KEY_TO_ALIAS = {v: k for k, v in DISPLAY_ALIASES.items()}


class LevelError(Exception):
    pass


def _num(v, what):
    if isinstance(v, bool):
        return 1.0 if v else 0.0
    if isinstance(v, (int, float)):
        return float(v)
    if isinstance(v, str) and is_numeric_str(v.strip()):
        return float(v.strip())
    raise LevelError(f"{what} must be a number")


def value_to_str(v) -> str:
    if isinstance(v, bool):
        return "1" if v else "0"
    if isinstance(v, (int, float)):
        return fmt_num(float(v))
    if isinstance(v, str):
        return v
    if v is None:
        return ""
    raise LevelError("property values must be numbers, booleans or strings")


def normalize_props(d: dict, where: str = "object") -> "list[tuple[str, str]]":
    """Accepts friendly names (x, rot, groups...) or numeric GD keys, plus an optional
    nested "k": {...} dict of raw keys. Returns [(key, value_str)]."""
    if not isinstance(d, dict):
        raise LevelError(f"{where}: expected an object of properties")
    out = []
    for k, v in d.items():
        if k in ("uid", "ref"):
            continue
        if k == "k" and isinstance(v, dict):
            for rk, rv in v.items():
                out.append((resolve_key(str(rk)), value_to_str(rv)))
            continue
        try:
            key = resolve_key(str(k))
        except RecipeError as e:
            raise LevelError(f"{where}: {e}")
        if key == "57" and isinstance(v, list):
            v = ".".join(str(int(g)) for g in v)
        out.append((key, value_to_str(v)))
    return out


def friendly(uid: int, props: "OrderedDict[str, str]", raw: bool = False) -> dict:
    o: dict = {"uid": uid}
    other = {}
    for k, v in props.items():
        name = KEY_TO_ALIAS.get(k)
        if name is None:
            other[k] = v
            continue
        t = ALIASES[name][1]
        if t in ("num", "bool") and is_numeric_str(v):
            f = float(v)
            o[name] = int(f) if f == int(f) and abs(f) < 1e15 else f
        else:
            o[name] = v
    if other:
        o["k"] = other
    if raw:
        o["raw"] = serialize_object(props)
    return o


def obj_xy(props) -> "tuple[float, float]":
    def g(key):
        v = props.get(key, "0")
        return float(v) if is_numeric_str(v) else 0.0
    return g("2"), g("3")


class Level:
    def __init__(self, snapshot: dict, catalog: dict | None = None, max_new: int = 20000):
        self.name = snapshot.get("name", "")
        self.objects: "OrderedDict[int, OrderedDict[str, str]]" = OrderedDict()
        for o in snapshot.get("objects", []):
            try:
                uid = int(o["uid"])
            except (KeyError, TypeError, ValueError):
                continue
            self.objects[uid] = parse_object_string(str(o.get("data", "")))
        self.originals = set(self.objects)
        self.deleted: set[int] = set()
        self.modified: set[int] = set()
        self.new_order: list[int] = []
        self.next_ref = -1
        self.selected = [int(u) for u in snapshot.get("selected", []) if int(u) in self.objects]
        self.view = snapshot.get("view") or {}
        self.editor_layer = snapshot.get("editorLayer", -1)
        self.catalog = catalog or {}
        self.max_new = max_new
        self.final_select: list[int] | None = None
        self.focus: dict | None = None
        self.created_count = 0

    # ---------------- queries ----------------
    def bounds(self, uids=None):
        xs, ys = [], []
        for uid in (uids if uids is not None else self.objects.keys()):
            p = self.objects.get(uid)
            if p is None:
                continue
            x, y = obj_xy(p)
            xs.append(x)
            ys.append(y)
        if not xs:
            return None
        return {"min_x": min(xs), "max_x": max(xs), "min_y": min(ys), "max_y": max(ys)}

    def frame_for(self, oid) -> str:
        return self.catalog.get(int(oid), "") if str(oid).lstrip("-").isdigit() else ""

    def info(self) -> dict:
        ids = Counter()
        for p in self.objects.values():
            ids[p.get("1", "?")] += 1
        common = []
        for oid, cnt in ids.most_common(25):
            entry = {"id": int(oid) if oid.isdigit() else oid, "count": cnt}
            fr = self.frame_for(oid)
            if fr:
                entry["sprite"] = fr
            common.append(entry)
        sel_preview = [friendly(u, self.objects[u]) for u in self.selected[:40]]
        return {
            "level_name": self.name,
            "object_count": len(self.objects),
            "bounds": self.bounds(),
            "selected_count": len(self.selected),
            "selected_bounds": self.bounds(self.selected),
            "selected_objects": sel_preview,
            "selected_truncated": len(self.selected) > 40,
            "view": self.view,
            "current_editor_layer": self.editor_layer,
            "most_common_object_ids": common,
            "pending_changes": self.change_summary(),
        }

    def query(self, uids=None, selected=False, region=None, object_ids=None, group=None,
              limit=200, offset=0, raw=False) -> dict:
        limit = max(1, min(int(limit or 200), 400))
        offset = max(0, int(offset or 0))
        if uids:
            pool = [int(u) for u in uids]
        elif selected:
            pool = list(self.selected)
        else:
            pool = list(self.objects.keys())
        idset = {str(int(i)) for i in object_ids} if object_ids else None
        out = []
        total = 0
        missing = []
        for uid in pool:
            p = self.objects.get(uid)
            if p is None:
                if uids:
                    missing.append(uid)
                continue
            if idset is not None and p.get("1") not in idset:
                continue
            if group is not None and int(group) not in parse_groups(p.get("57", "")):
                continue
            if region:
                x, y = obj_xy(p)
                if not (_num(region.get("min_x", -1e18), "region.min_x") <= x <= _num(region.get("max_x", 1e18), "region.max_x")
                        and _num(region.get("min_y", -1e18), "region.min_y") <= y <= _num(region.get("max_y", 1e18), "region.max_y")):
                    continue
            total += 1
            if total <= offset or len(out) >= limit:
                continue
            out.append(friendly(uid, p, raw))
        res = {"total_matches": total, "returned": len(out), "offset": offset, "objects": out}
        if total > offset + len(out):
            res["note"] = f"more objects match; call again with offset={offset + len(out)}"
        if missing:
            res["missing_uids"] = missing[:50]
        return res

    # ---------------- edits ----------------
    def _touch(self, uid):
        if uid in self.originals:
            self.modified.add(uid)

    def add(self, objects: list) -> list[int]:
        if not isinstance(objects, list) or not objects:
            raise LevelError("objects must be a non-empty list")
        if self.created_count + len(objects) > self.max_new:
            raise LevelError(f"that would create more than {self.max_new} objects in one turn")
        staged = []
        for i, d in enumerate(objects):
            pairs = normalize_props(d, f"objects[{i}]")
            props: "OrderedDict[str, str]" = OrderedDict()
            for k, v in pairs:
                if v == "":
                    props.pop(k, None)
                else:
                    props[k] = v
            if "1" not in props:
                raise LevelError(f"objects[{i}] needs an id (object ID)")
            if not is_numeric_str(props["1"]) or float(props["1"]) <= 0:
                raise LevelError(f"objects[{i}]: id must be a positive number")
            for key in ("2", "3"):
                props.setdefault(key, "0")
            staged.append(props)
        refs = []
        for props in staged:
            ref = self.next_ref
            self.next_ref -= 1
            # keep id, x, y first for readability
            ordered = OrderedDict()
            for k in ("1", "2", "3"):
                ordered[k] = props.pop(k)
            ordered.update(props)
            self.objects[ref] = ordered
            self.new_order.append(ref)
            refs.append(ref)
        self.created_count += len(staged)
        return refs

    def _get(self, uid) -> "OrderedDict[str, str]":
        uid = int(uid)
        p = self.objects.get(uid)
        if p is None:
            raise LevelError(f"no object with uid {uid} (it may have been deleted; re-query)")
        return p

    def edit(self, edits: list) -> int:
        if not isinstance(edits, list) or not edits:
            raise LevelError("edits must be a non-empty list")
        # validate first so a bad edit doesn't half-apply
        plans = []
        for i, e in enumerate(edits):
            if not isinstance(e, dict):
                raise LevelError(f"edits[{i}] must be an object")
            uids = e.get("uids")
            if uids is None and "uid" in e:
                uids = [e["uid"]]
            if not uids:
                raise LevelError(f"edits[{i}] needs uids")
            uids = [int(u) for u in uids]
            for u in uids:
                self._get(u)
            pairs = normalize_props(e.get("set", {}), f"edits[{i}].set")
            unset = [resolve_key(str(k)) for k in e.get("unset", [])]
            move = e.get("move")
            dx = dy = 0.0
            if move:
                dx = _num(move.get("dx", 0), "move.dx")
                dy = _num(move.get("dy", 0), "move.dy")
            plans.append((uids, pairs, unset, dx, dy))
        count = 0
        for uids, pairs, unset, dx, dy in plans:
            for u in uids:
                p = self.objects[u]
                for k, v in pairs:
                    if v == "":
                        p.pop(k, None)
                    else:
                        p[k] = v
                for k in unset:
                    if k in ("1",):
                        continue
                    p.pop(k, None)
                if dx or dy:
                    x, y = obj_xy(p)
                    p["2"] = fmt_num(x + dx)
                    p["3"] = fmt_num(y + dy)
                self._touch(u)
                count += 1
        return count

    def delete(self, uids: list) -> int:
        n = 0
        for u in uids:
            u = int(u)
            if u not in self.objects:
                continue
            del self.objects[u]
            if u in self.originals:
                self.deleted.add(u)
                self.modified.discard(u)
            else:
                self.new_order = [r for r in self.new_order if r != u]
            n += 1
        self.selected = [u for u in self.selected if u in self.objects]
        return n

    def transform(self, uids, move=None, rotate=0.0, scale=1.0, flip_x=False, flip_y=False, pivot=None) -> int:
        uids = [int(u) for u in uids]
        if not uids:
            raise LevelError("uids is empty")
        for u in uids:
            self._get(u)
        if pivot is None or pivot == "center":
            b = self.bounds(uids)
            px, py = (b["min_x"] + b["max_x"]) / 2, (b["min_y"] + b["max_y"]) / 2
        else:
            px, py = _num(pivot.get("x"), "pivot.x"), _num(pivot.get("y"), "pivot.y")
        dx = _num((move or {}).get("dx", 0), "move.dx")
        dy = _num((move or {}).get("dy", 0), "move.dy")
        rot = _num(rotate or 0, "rotate")
        sc = _num(scale if scale is not None else 1, "scale")
        th = math.radians(rot)
        c, s = math.cos(th), math.sin(th)
        for u in uids:
            p = self.objects[u]
            x, y = obj_xy(p)
            rx, ry = x - px, y - py
            if flip_x:
                rx = -rx
                p["4"] = "0" if p.get("4", "0") not in ("0", "") else "1"
            if flip_y:
                ry = -ry
                p["5"] = "0" if p.get("5", "0") not in ("0", "") else "1"
            rx, ry = rx * sc, ry * sc
            if rot:
                # GD rotation is clockwise-positive
                rx, ry = rx * c + ry * s, -rx * s + ry * c
                cur = float(p.get("6", "0")) if is_numeric_str(p.get("6", "0")) else 0.0
                nr = math.fmod(cur + rot, 360.0)
                p["6"] = fmt_num(nr)
                if p["6"] == "0":
                    p.pop("6")
            p["2"] = fmt_num(px + rx + dx)
            p["3"] = fmt_num(py + ry + dy)
            for k in ("4", "5"):
                if p.get(k) == "0":
                    p.pop(k)
            self._touch(u)
        return len(uids)

    # ---------------- results ----------------
    def change_summary(self) -> dict:
        return {
            "added": len(self.new_order),
            "modified": len(self.modified - self.deleted),
            "deleted": len(self.deleted),
        }

    def has_changes(self) -> bool:
        return bool(self.new_order or self.modified or self.deleted)

    def diff(self) -> dict:
        remove = sorted(self.deleted)
        replace = [{"uid": u, "data": serialize_object(self.objects[u])}
                   for u in self.objects if u in self.modified and u not in self.deleted]
        add = [{"ref": r, "data": serialize_object(self.objects[r])} for r in self.new_order]
        select = self.final_select
        if select is not None:
            select = [u for u in select if u in self.objects]
        else:
            # By default, select what changed so the user can see it.
            select = [r["uid"] for r in replace] + [a["ref"] for a in add]
            if len(select) > 5000:
                select = None
        return {"remove": remove, "replace": replace, "add": add, "select": select, "focus": self.focus}

    def apply_tool_result(self, res: dict) -> None:
        """Merge a recipe run (run on this level's selection) into the working copy."""
        for u in res.get("remove", []):
            self.delete([u])
        for r in res.get("replace", []):
            u = int(r["uid"])
            if u in self.objects:
                self.objects[u] = parse_object_string(r["data"])
                self._touch(u)
        adds = [parse_object_string(a["data"]) for a in res.get("add", [])]
        if adds:
            self.add([{"k": dict(p)} for p in adds])
