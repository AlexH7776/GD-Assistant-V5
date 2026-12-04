"""
A stand-in for the Geode mod's live side, for tests: polls the helper's /job
endpoint and executes commands against an in-memory level, the same way
mod/src/LiveOps.cpp does in the game.
"""
import base64
import json
import threading
import urllib.request

TINY_JPEG = base64.b64encode(bytes.fromhex(
    "ffd8ffe000104a46494600010100000100010000ffdb004300080606070605080707070909080a0c140d0c0b0b0c1912130f141d1a1f1e1d1a1c1c"
    "20242e2720222c231c1c2837292c30313434341f27393d38323c2e333432ffc0000b080001000101011100ffc4001f000001050101010101010000"
    "0000000000000102030405060708090a0bffc400b5100002010303020403050504040000017d01020300041105122131410613516107227114328191"
    "a1082342b1c11552d1f02433627282090a161718191a25262728292a3435363738393a434445464748494a535455565758595a636465666768696a"
    "737475767778797a838485868788898a92939495969798999aa2a3a4a5a6a7a8a9aab2b3b4b5b6b7b8b9bac2c3c4c5c6c7c8c9cad2d3d4d5d6d7d8"
    "d9dae1e2e3e4e5e6e7e8e9eaf1f2f3f4f5f6f7f8f9faffda0008010100003f00fbd3ffd9")).decode()


def parse(s):
    parts = s.split(",")
    return {parts[i]: parts[i + 1] for i in range(0, len(parts) - 1, 2)}


class FakeMod:
    def __init__(self, base, objects, selected, view):
        self.base = base
        self.objects = dict(objects)  # uid -> data
        self.selected = list(selected)
        self.view = view
        self.next_uid = 10000
        self.colors = {1000: (40, 125, 255, 1.0, False)}
        self.ui_rules = []
        self.record = {"created": set(), "removed": [], "colors": {}}
        self.log = []
        self.render_methods = []
        self.script_calls = []
        self.stop = False

    def req(self, method, path, body=None):
        data = json.dumps(body).encode() if body is not None else None
        r = urllib.request.Request(self.base + path, data=data, method=method,
                                   headers={"X-Claude-GD": "1", "Content-Type": "application/json"})
        with urllib.request.urlopen(r, timeout=60) as resp:
            return json.loads(resp.read())

    def run_job(self, job_id):
        since = 0
        while not self.stop:
            j = self.req("GET", f"/job?id={job_id}&since={since}&wait=5")
            since = j["next"]
            results = []
            for c in j.get("commands") or []:
                self.log.append(c["type"])
                try:
                    res = self.execute(c["type"], c["args"])
                except Exception as e:  # noqa: BLE001
                    res = {"error": f"fake mod error: {e}"}
                results.append({"id": c["id"], "result": res})
            # The real mod sends one batch per poll; alternate to cover both forms.
            if len(results) == 1 and since % 2:
                self.req("POST", "/command", {"job": job_id, **results[0]})
            elif results:
                r = self.req("POST", "/command", {"job": job_id, "results": results})
                assert r["delivered"] == len(results), r
            if j["state"] != "running":
                return j

    def start(self, job_id):
        out = {}
        t = threading.Thread(target=lambda: out.setdefault("job", self.run_job(job_id)), daemon=True)
        t.start()
        return t, out

    # ---- commands ----
    def xy(self, uid):
        p = parse(self.objects[uid])
        return float(p.get("2", 0)), float(p.get("3", 0))

    def execute(self, t, a):
        if t == "info":
            return {"level_name": "Fake", "object_count": len(self.objects), "selected_count": len(self.selected),
                    "selected": [{"uid": u, "data": self.objects[u]} for u in self.selected if u in self.objects],
                    "user_view": self.view, "current_editor_layer": 0,
                    "most_common_object_ids": [{"id": 1, "count": len(self.objects)}]}
        if t == "objects":
            if a.get("uids"):
                pool = [int(u) for u in a["uids"]]
            elif a.get("selected"):
                pool = list(self.selected)
            else:
                pool = list(self.objects)
            out, missing = [], []
            for u in pool:
                if u not in self.objects:
                    missing.append(u)
                    continue
                if a.get("region"):
                    x, y = self.xy(u)
                    r = a["region"]
                    if not (r.get("min_x", -1e9) <= x <= r.get("max_x", 1e9) and r.get("min_y", -1e9) <= y <= r.get("max_y", 1e9)):
                        continue
                out.append({"uid": u, "data": self.objects[u]})
            off = a.get("offset", 0)
            return {"total": len(out), "objects": out[off:off + a.get("limit", 200)], "missing": missing, "view": self.view}
        if t == "apply":
            created, missing = {}, []
            for u in list(a.get("remove", [])) + [r["uid"] for r in a.get("replace", [])]:
                if u not in self.objects:
                    missing.append(u)
                    continue
                if u in self.record["created"]:
                    self.record["created"].discard(u)
                else:
                    self.record["removed"].append(self.objects[u])
                del self.objects[u]
                if u in self.selected:
                    self.selected.remove(u)
            for r in a.get("replace", []):
                if r["uid"] in missing:
                    continue
                self.next_uid += 1
                self.objects[self.next_uid] = r["data"]
                self.record["created"].add(self.next_uid)
                created[str(r["uid"])] = self.next_uid
            for r in a.get("add", []):
                self.next_uid += 1
                self.objects[self.next_uid] = r["data"]
                self.record["created"].add(self.next_uid)
                created[str(r["ref"])] = self.next_uid
            return {"created": created, "missing": missing}
        if t == "script_check":
            return {"script_error": "[string]:1: unexpected symbol"} if "SYNTAX" in a.get("code", "") else {}
        if t == "script":
            # Not real Lua: '--fake' lines say what the script does, so the helper's bookkeeping can be tested.
            self.script_calls.append(a)
            code = a.get("code") or (a.get("tool") or {}).get("script", "")
            aliases = {int(k): int(v) for k, v in (a.get("aliases") or {}).items()}
            real = lambda u: aliases.get(int(u), int(u))  # noqa: E731
            out, remove, replace, add = "", [], [], []
            for line in code.splitlines():
                parts = line.strip().split(maxsplit=2)
                if len(parts) < 2 or parts[0] != "--fake":
                    continue
                cmd, rest = parts[1], parts[2] if len(parts) > 2 else ""
                if cmd == "error":
                    return {"script_error": "script:3: " + rest, "output": out}
                if cmd == "print":
                    out += rest + "\n"
                if cmd == "add":
                    add += [{"ref": -(len(add) + i + 1), "data": f"1,1,2,{600 + 30 * i},3,15"} for i in range(int(rest))]
                if cmd == "replace":
                    u = real(rest)
                    replace.append({"uid": u, "data": self.objects[u].replace(",6,", ",6,1") if u in self.objects else ""})
                if cmd == "remove":
                    remove.append(real(rest))
            res = {"output": out, "returned": {"ok": True}, "removed": remove, "replaced": [r["uid"] for r in replace],
                   "added": len(add), "colors": 0, "area": {"min_x": 600, "max_x": 660, "min_y": 15, "max_y": 15}}
            if a.get("dry_run"):
                res["dry_run"] = True
                res["add_sample"] = [x["data"] for x in add]
                return res
            applied = self.execute("apply", {"remove": remove, "replace": replace, "add": add})
            res["created"], res["missing"] = applied["created"], applied["missing"]
            return res
        if t == "revert":
            n = 0
            for u in self.record["created"]:
                if self.objects.pop(u, None) is not None:
                    n += 1
            for d in self.record["removed"]:
                self.next_uid += 1
                self.objects[self.next_uid] = d
            for cid, prev in self.record["colors"].items():
                self.colors[cid] = prev
            restored = len(self.record["removed"])
            self.record = {"created": set(), "removed": [], "colors": {}}
            return {"removed_new": n, "restored": restored}
        if t == "render":
            region = a.get("region") or {"min_x": 0, "max_x": 600, "min_y": 0, "max_y": 300}
            self.render_methods.append(a.get("method"))
            m = a.get("method") or "auto"
            return {"image": TINY_JPEG, "mime": "image/jpeg", "region": region, "width_px": a.get("width", 960),
                    "height_px": 480, "objects_drawn": len(self.objects),
                    "method": "editor" if m == "auto" else m, "colors_at_x": a.get("colors_at_x")}
        if t == "preview":
            return {"image": TINY_JPEG, "mime": "image/jpeg", "ids": a["ids"], "missing": []}
        if t == "ui_view":
            return {"image": TINY_JPEG, "mime": "image/jpeg", "screen_size": [569.0, 320.0], "px_per_point": 1.933,
                    **({"marks_not_found": [m for m in a.get("marks", []) if m == "nope"]} if "nope" in a.get("marks", []) else {})}
        if t == "ui_tree":
            return {"screen_size": [569.0, 320.0], "nodes": [
                {"path": "editor-buttons-menu", "type": "CCMenu", "screen": [480, 100, 80, 200], "pos": [480, 100], "children": 1},
                {"path": "editor-buttons-menu/copy-button", "type": "CCMenuItemSpriteExtra", "screen": [500, 260, 40, 40],
                 "pos": [20, 160]}]}
        if t == "ui_rules_get":
            return {"rules": list(self.ui_rules), "problems": []}
        if t == "ui_rules_set":
            rules = a.get("rules")
            if not isinstance(rules, list) or any(not isinstance(r, dict) or not r.get("id") for r in rules):
                return {"error": "each rule needs an id (1-60 characters)"}
            self.ui_rules = list(rules)
            problems = [{"rule": r["id"], "problem": f"target '{r['target']}' not found"}
                        for r in rules if r.get("target") == "missing"]
            return {"problems": problems, "rules": len(rules)}
        if t == "colors_get":
            return {"channels": [{"id": k, "color": "#%02x%02x%02x" % v[:3], "opacity": v[3], "blending": v[4]}
                                 for k, v in self.colors.items()]}
        if t == "colors_set":
            for c in a["channels"]:
                self.record["colors"].setdefault(c["id"], self.colors.get(c["id"], (255, 255, 255, 1.0, False)))
                self.colors[c["id"]] = (c["r"], c["g"], c["b"], c["opacity"], c["blending"])
            return {"ok": True}
        return {"error": f"unknown command {t}"}
