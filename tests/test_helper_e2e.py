"""
End-to-end test of the helper: starts it on a random port with the fake
claude CLI, plays the mod's part with tests/fake_mod.py (live command channel),
and checks the results.
Run: python3 tests/test_helper_e2e.py
"""
import base64
import io
import json
import os
import socket
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from fake_mod import FakeMod  # noqa: E402

HELPER = os.path.join(HERE, "..", "helper", "claude_gd_helper.py")
FAKE = os.path.join(HERE, "fake_claude.py")


def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


PORT = free_port()
BASE = f"http://127.0.0.1:{PORT}"


def req(method, path, body=None, headers=None, mod=True):
    h = {"Content-Type": "application/json"}
    if mod:
        h["X-Claude-GD"] = "1"
    h.update(headers or {})
    data = json.dumps(body).encode() if body is not None else None
    r = urllib.request.Request(BASE + path, data=data, headers=h, method=method)
    try:
        with urllib.request.urlopen(r, timeout=60) as resp:
            return resp.status, json.loads(resp.read() or b"null")
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read() or b"null")


VIEW = {"cx": 200, "cy": 150, "min_x": 0, "max_x": 400, "min_y": 0, "max_y": 300, "w": 400, "h": 300, "ground_y": 0}


def new_mod():
    objs = {100: "1,1,2,15,3,15", 101: "1,8,2,45,3,15,57,2", 102: "1,1,2,75,3,45,6,45", 103: "1,1,2,300,3,15"}
    return FakeMod(BASE, objs, [100, 101, 102], VIEW)


def chat(mod, message, **extra):
    code, r = req("POST", "/chat", {"message": message, "tools": extra.pop("tools", []), **extra})
    assert code == 200, r
    t, out = mod.start(r["job"])
    t.join(90)
    job = out["job"]
    assert job["state"] == "done", job
    res = job["result"]
    log = json.loads(res["reply"][len("Done. "):])
    return res, log


def tiny_png_b64():
    try:
        from PIL import Image
        buf = io.BytesIO()
        Image.new("RGB", (2000, 1000), (200, 30, 30)).save(buf, "PNG")
        return base64.b64encode(buf.getvalue()).decode()
    except ImportError:
        return base64.b64encode(bytes.fromhex(
            "89504e470d0a1a0a0000000d49484452000000010000000108060000001f15c4890000000d4944415478da63f8cfc0f01f0005000201"
            "e2a6c3d70000000049454e44ae426082")).decode()


def main():
    tmp = tempfile.mkdtemp()
    env = dict(os.environ, ANTHROPIC_API_KEY="should-be-removed")
    proc = subprocess.Popen([sys.executable, HELPER, "--port", str(PORT), "--claude", FAKE, "--data-dir", tmp],
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=env)
    try:
        st, last = None, None
        for _ in range(100):
            try:
                code, st = req("GET", "/status")
                break
            except Exception as e:
                last = e
                time.sleep(0.1)
        assert st is not None, f"helper didn't start: {last}"
        assert st["ok"] and st["claude_found"] and st["needs_catalog"], st

        # security
        assert req("GET", "/status", mod=False)[0] == 403
        assert req("POST", "/chat", {"message": "x"}, headers={"Origin": "https://evil.example"})[0] == 403
        assert req("POST", "/mcp", {"jsonrpc": "2.0", "id": 1, "method": "tools/list"}, mod=False)[0] == 403

        code, r = req("POST", "/catalog", {"objects": [{"id": 8, "frame": "spike_01_001.png"}, {"id": 1, "frame": "square_01_001.png"},
                                                       {"id": 103, "frame": "spike_03_001.png"}]})
        assert r["count"] == 3

        # 1) build: live adds, stable handles across edits, my_work render
        mod = new_mod()
        res, log = chat(mod, "build", tools=[{"id": "old", "name": "Old", "label": "Old", "run": [{"do": "add", "props": {"id": 1}}]}])
        assert log["resumed"] is None and log["api_key"] is None, log
        assert log["info"]["selected_count"] == 3 and log["info"]["saved_tools"][0]["id"] == "old"
        h = log["add"]["uids"][0]
        assert log["after_edit"]["objects"][0]["uid"] == h and log["after_edit"]["objects"][0]["rot"] == 90, log["after_edit"]
        o2 = log["after_second_edit"]["objects"][0]
        assert o2["uid"] == h and o2["x"] == 45 and o2["rot"] == 90, o2
        assert log["view_types"] == ["image", "text"], log
        assert log["view_info"]["region"]["min_x"] == 15 - 90, log["view_info"]
        assert log["view_info"]["method"] == "editor", log["view_info"]
        assert log["compare_types"] == ["text", "image", "text", "text", "image", "text"], log["compare_types"]
        assert "'editor'" in log["compare_texts"][0] and "'copies'" in log["compare_texts"][2], log["compare_texts"]
        assert mod.render_methods == ["auto", "editor", "copies"], mod.render_methods
        assert res["summary"] == {"added": 3, "modified": 0, "deleted": 0, "colors": 0}, res["summary"]
        assert log["effort"] is None and log["max_turns"] == "120", log

        # effort setting -> --effort, more turns, a note for Claude
        emod = new_mod()
        _, elog = chat(emod, "plain", effort="max")
        assert elog["effort"] == "max" and elog["max_turns"] == "300", elog
        assert elog["prompt_head"].startswith("[Effort: maximum."), elog["prompt_head"]
        _, elog = chat(emod, "plain", effort="bogus")
        assert elog["effort"] is None, elog
        print("effort OK")
        assert len(res["select"]) == 3 and all(u in mod.objects for u in res["select"]), res["select"]
        assert res["work_area"]["min_x"] == 15 and res["work_area"]["max_x"] == 75, res["work_area"]
        assert len(mod.objects) == 7
        assert sorted(d for d in mod.objects.values() if d.startswith("1,8,2,45,3,15,6")) == ["1,8,2,45,3,15,6,90"], mod.objects
        print("build OK")

        # 2) edit/delete/transform on the user's objects (resumes the session)
        mod = new_mod()
        res, log = chat(mod, "edit bad")
        assert log["resumed"], "second message should resume"
        after = {o["uid"]: o for o in log["after"]["objects"]}
        assert after[100]["x"] == 45 and after[100]["rot"] == 90, after
        assert after[102]["x"] == 45 and after[102]["y"] == -75 and after[102]["rot"] == 135, after
        assert log["after"]["missing_uids"] == [101], log["after"]
        assert log["delete"]["deleted"] == 1
        assert log["bad_edit"][1] and "999999" in log["bad_edit"][0], log["bad_edit"]
        assert res["summary"] == {"added": 0, "modified": 2, "deleted": 1, "colors": 0}, res["summary"]
        assert 101 not in mod.objects and 100 not in mod.objects and 103 in mod.objects
        print("edit/delete/transform OK")

        # 3) tools
        mod = new_mod()
        res, log = chat(mod, "tool")
        assert log["tool"]["dry_run_on_selection"]["would_add"] == 9, log["tool"]
        assert log["test"]["would_add"] == 6 and log["test"]["applied"], log["test"]
        assert res["tools"]["upsert"][0]["id"] == "spike-row"
        assert len(mod.objects) == 4 + 6
        print("tools OK")

        # 4) colors + preview + find
        mod = new_mod()
        res, log = chat(mod, "colors preview")
        assert log["set_colors"]["set"] == [1, 1000], log
        assert log["bad_color"][1] and "can't be set" in log["bad_color"][0]
        cols = {c["id"]: c for c in log["colors"]["channels"]}
        assert cols[1]["color"] == "#ff0000" and cols[1000]["opacity"] == 0.5, cols
        assert log["preview"] == ["image", "text"]
        assert any(m["id"] == 103 for m in log["find"]["matches"])
        assert res["summary"]["colors"] == 2
        print("colors/preview OK")

        # 4a) selecting without changing anything still gives Go To a place to go
        mod = new_mod()
        res, log = chat(mod, "selectonly")
        s0 = log["info"]["selected_objects"][0]
        assert log["select_only"]["will_select"] == 1, log["select_only"]
        wa = res["work_area"]
        assert wa and wa["min_x"] == wa["max_x"] == s0["x"] and wa["min_y"] == wa["max_y"] == s0["y"], (wa, s0)
        print("select Go To OK")

        # 4b) editor UI: screenshot, node tree, saved rules (merge by id, remove, revert)
        mod = new_mod()
        mod.ui_rules = [{"id": "keep", "target": "settings-menu", "dx": 5}]
        res, log = chat(mod, "uirules")
        assert log["view_ui"] == ["image", "text"], log["view_ui"]
        assert log["view_ui_info"]["marks_not_found"] == ["nope"], log["view_ui_info"]
        assert log["get_ui"]["nodes"][1]["path"] == "editor-buttons-menu/copy-button", log["get_ui"]
        assert log["get_ui"]["ui_rules"][0]["id"] == "keep", log["get_ui"]
        assert log["edit_ui"]["rules"] == 3 and log["edit_ui"]["problems"][0]["rule"] == "gone", log["edit_ui"]
        assert log["edit_ui2"]["rules"] == 2 and log["edit_ui2"]["not_found_to_remove"] == ["never"], log["edit_ui2"]
        assert [r["id"] for r in log["rules_after"]] == ["keep", "small"], log["rules_after"]
        assert log["rules_after"][1]["scale"] == 0.7, log["rules_after"]
        assert log["edit_ui_bad"][1] and "id" in log["edit_ui_bad"][0], log["edit_ui_bad"]
        assert log["ui_revert"]["ui_rules_restored"] is True, log["ui_revert"]
        assert mod.ui_rules == [{"id": "keep", "target": "settings-menu", "dx": 5}], mod.ui_rules
        print("editor UI OK")

        # 5) reference images (attachment is downscaled when Pillow is present)
        mod = new_mod()
        res, log = chat(mod, "refs", attachments=[{"name": "style.png", "data": tiny_png_b64()}])
        assert log["refs"] == ["text", "image"], log
        assert "[The user attached reference image(s): #0 style.png" in log["prompt"], log["prompt"]
        code, r = req("POST", "/chat", {"message": "refs", "attachments": [{"name": "x.txt", "data": base64.b64encode(b"hello").decode()}]})
        assert code == 400 and "unsupported" in r["error"], r
        print("reference images OK")

        # 5b) Lua scripts: run_script (dry run, live with aliases, errors), script tools
        mod = new_mod()
        res, log = chat(mod, "script")
        assert log["script_dry"]["would_add"] == 2 and log["script_dry"]["output"] == "hi\n", log["script_dry"]
        assert len(log["script_dry"]["sample_added"]) == 2
        dry_call, live_call = mod.script_calls[0], mod.script_calls[1]
        assert dry_call["dry_run"] and not live_call["dry_run"]
        # the edited object (handle 102) was replaced before; the script got the alias to its real uid
        assert live_call["aliases"].get("102"), live_call
        sc = log["script"]
        assert sc["add"] == 2 and sc["change"] == 1 and sc["delete"] == 1 and sc["output"] == "hello\n", sc
        assert log["after_script"]["objects"][0]["uid"] == 102, log["after_script"]  # still reachable by its handle
        err, is_err = log["script_error"]
        assert is_err and "nil value" in err["error"] and err["output"] == "before\n", log["script_error"]
        assert log["script_tool"]["saved"] == "pairs" and "dry_run" in log["script_tool"], log["script_tool"]
        bad, bad_err = log["script_tool_bad"]
        assert bad_err and "doesn't compile" in bad, bad
        assert log["script_tool_run"]["add"] == 1, log["script_tool_run"]
        tool_call = mod.script_calls[-1]
        assert tool_call["tool"]["id"] == "pairs" and tool_call["params"] == {"g": 4}
        saved = {t["id"]: t for t in res["tools"]["upsert"]}
        assert saved["pairs"]["params"][0] == {"id": "g", "label": "g", "type": "group", "default": 0, "count": 2,
                                               "button": {"label": "Next", "call": "next_free"}}, saved["pairs"]
        assert "broken" not in saved
        assert res["summary"]["added"] == 3 and res["summary"]["deleted"] == 1, res["summary"]
        src, src_err = log["source_unavailable"]
        assert src_err, log["source_unavailable"]   # no git repo configured in the test helper
        print("scripts OK")

        # 6) revert
        mod = new_mod()
        before = dict(mod.objects)
        res, log = chat(mod, "build revert")
        assert log["revert"]["reverted"], log
        assert sorted(mod.objects.values()) == sorted(before.values()), mod.objects
        assert res["summary"]["added"] == 0 and res["work_area"] is None
        print("revert OK")

        # 7) busy + cancel; commands fail fast after cancel
        mod = new_mod()
        code, r = req("POST", "/chat", {"message": "slow"})
        t, out = mod.start(r["job"])
        time.sleep(1.5)
        assert req("POST", "/chat", {"message": "again"})[0] == 409
        assert req("POST", "/cancel", {})[1]["ok"]
        t.join(30)
        assert out["job"]["state"] == "cancelled", out
        print("busy/cancel OK")

        # 7b) memory: notes, recall of the chat log, session saved to disk
        mod = new_mod()
        res, log = chat(mod, "memory")
        assert log["memory_note"] == "", "a resumed conversation gets no memory note"
        assert "likes neon purple deco" in log["remember"][0]["notes"], log["remember"]
        assert log["forget"][0]["forgot"] == 1 and "Skyline" not in log["forget"][0]["notes"], log["forget"]
        rec = log["recall"][0]
        assert rec["matches"] >= 1 and rec["chats"][0]["user"] == "build revert", rec
        assert log["recall_all"][0]["total_chats"] >= 8, log["recall_all"]
        with open(os.path.join(tmp, "session.json"), encoding="utf-8") as f:
            assert json.load(f)["session_id"] == log["resumed"]
        print("memory OK")

        # 8) reset clears session + references, but memory carries over
        assert req("POST", "/reset", {})[1]["ok"]
        code, st = req("GET", "/status")
        assert not st["has_session"]
        assert not os.path.exists(os.path.join(tmp, "session.json"))
        mod = new_mod()
        res, log = chat(mod, "refs")
        assert log["refs"] == ["text"], log
        assert not log["resumed"], log
        note = log["memory_note"]
        assert note.startswith("[Memory from your earlier chats") and "likes neon purple deco" in note, note
        assert "user: memory" in note, note
        print("ALL E2E TESTS PASSED")
    finally:
        proc.terminate()
        try:
            out = proc.communicate(timeout=5)[0].decode()
        except Exception:
            out = ""
        if "--verbose-log" in sys.argv:
            print(out)


if __name__ == "__main__":
    main()
