"""
Stand-in for the `claude` CLI used by test_helper_e2e.py. It behaves like
`claude -p --output-format stream-json`: reads the prompt from stdin, connects
to the MCP server named in --mcp-config over HTTP, calls tools depending on
words in the prompt, and prints stream-json events. Its final "result" is a
JSON log of what it saw, which the test checks.
"""
import json
import os
import sys
import urllib.request
import uuid


def arg(name):
    a = sys.argv
    return a[a.index(name) + 1] if name in a else None


def out(obj):
    sys.stdout.write(json.dumps(obj) + "\n")
    sys.stdout.flush()


def main():
    cfg = json.load(open(arg("--mcp-config")))
    srv = cfg["mcpServers"]["gd"]
    url, headers = srv["url"], dict(srv.get("headers", {}))
    headers["Content-Type"] = "application/json"
    headers["Accept"] = "application/json, text/event-stream"
    prompt = sys.stdin.read()
    full_prompt = prompt
    if prompt.startswith("[Memory"):  # the helper's memory note quotes old messages: don't act on them
        prompt = prompt.split("]\n\n", 1)[-1]
    assert arg("--tools") == "", "built-in tools should be disabled"
    assert arg("--allowedTools") == "mcp__gd__*"
    assert "--strict-mcp-config" in sys.argv
    session = arg("--resume") or str(uuid.uuid4())
    n = [0]

    def rpc(method, params=None, notify=False):
        body = {"jsonrpc": "2.0", "method": method, "params": params or {}}
        if not notify:
            n[0] += 1
            body["id"] = n[0]
        req = urllib.request.Request(url, data=json.dumps(body).encode(), headers=headers, method="POST")
        with urllib.request.urlopen(req, timeout=120) as r:
            raw = r.read()
            if notify:
                assert r.status == 202, r.status
                return None
            return json.loads(raw)

    init = rpc("initialize", {"protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "fake", "version": "0"}})
    assert init["result"]["capabilities"]["tools"] is not None
    rpc("notifications/initialized", notify=True)
    tools = [t["name"] for t in rpc("tools/list")["result"]["tools"]]
    out({"type": "system", "subtype": "init", "session_id": session,
         "mcp_servers": [{"name": "gd", "status": "connected"}], "tools": ["mcp__gd__" + t for t in tools]})

    def call_raw(name, args):
        out({"type": "assistant", "session_id": session, "message": {"content": [
            {"type": "tool_use", "id": "t" + str(n[0]), "name": "mcp__gd__" + name, "input": args}]}})
        r = rpc("tools/call", {"name": name, "arguments": args})["result"]
        return r["content"], r.get("isError", False)

    def call(name, args):
        content, err = call_raw(name, args)
        t = content[0]["text"]
        try:
            return json.loads(t), err
        except json.JSONDecodeError:
            return t, err

    log = {"resumed": arg("--resume"), "api_key": os.environ.get("ANTHROPIC_API_KEY"), "prompt": prompt}
    log["effort"] = arg("--effort")
    log["max_turns"] = arg("--max-turns")
    log["prompt_head"] = prompt[:60]
    log["memory_note"] = full_prompt[:len(full_prompt) - len(prompt)]
    info, _ = call("level_info", {})
    log["info"] = info

    if "build" in prompt:
        r, e = call("add_objects", {"objects": [{"id": 8, "x": 15 + 30 * i, "y": 15} for i in range(3)]})
        log["add"] = r
        h = r["uids"][0]
        r, e = call("edit_objects", {"edits": [{"uids": [h], "set": {"rot": 90}}]})
        r2, e2 = call("get_objects", {"uids": [h]})
        log["after_edit"] = r2
        r, e = call("edit_objects", {"edits": [{"uids": [h], "move": {"dx": 30}}]})
        r3, _ = call("get_objects", {"uids": [h]})
        log["after_second_edit"] = r3
        call("select_objects", {"uids": log["add"]["uids"]})
        content, err = call_raw("view_level", {"target": "my_work"})
        log["view_types"] = [c["type"] for c in content]
        log["view_info"] = json.loads(content[1]["text"])
        content, err = call_raw("view_level", {"region": {"min_x": 0, "max_x": 300, "min_y": 0, "max_y": 150},
                                               "method": "compare", "colors_at_x": 120})
        log["compare_types"] = [c["type"] for c in content]
        log["compare_texts"] = [c["text"] for c in content if c["type"] == "text"]
    if "edit" in prompt:
        sel = info["selected_objects"]
        r, e = call("edit_objects", {"edits": [{"uids": [sel[0]["uid"]], "set": {"rot": 90}, "move": {"dx": 30}}]})
        log["edit"] = r
        r, e = call("delete_objects", {"uids": [sel[1]["uid"]]})
        log["delete"] = r
        r, e = call("transform_objects", {"uids": [sel[2]["uid"]], "rotate": 90, "pivot": {"x": 0, "y": 0}})
        r, _ = call("get_objects", {"uids": [sel[0]["uid"], sel[2]["uid"], sel[1]["uid"]]})
        log["after"] = r
    if "tool" in prompt:
        r, e = call("create_tool", {"recipe": {
            "id": "spike-row", "name": "Spike row", "label": "Spikes", "icon": 8, "selection": "required",
            "params": [{"id": "n", "label": "Count", "type": "int", "default": 3, "min": 1, "max": 50}],
            "run": [{"do": "for_each", "var": "o", "body": [{"do": "repeat", "count": "n", "var": "i", "body": [
                {"do": "add", "props": {"id": 8, "x": "o.x + 30*(i+1)", "y": "o.y"}}]}]}]}})
        log["tool"] = r
        r, e = call("create_tool", {"recipe": {"id": "BAD", "name": "x", "run": []}})
        assert e and "id must be" in r, r
        r, e = call("test_tool", {"tool_id": "spike-row", "params": {"n": 2}, "apply": True})
        log["test"] = r
    if "colors" in prompt:
        r, e = call("set_colors", {"channels": [{"id": 1, "color": "#ff0000"}, {"id": 1000, "color": "112233", "opacity": 0.5}]})
        log["set_colors"] = r
        r, e = call("set_colors", {"channels": [{"id": 5000, "color": "#fff"}]})
        log["bad_color"] = (r, e)
        r, e = call("get_colors", {})
        log["colors"] = r
    if "selectonly" in prompt:
        r, e = call("select_objects", {"uids": [info["selected_objects"][0]["uid"]]})
        log["select_only"] = r
    if "uirules" in prompt:
        content, err = call_raw("view_ui", {"mark": ["editor-buttons-menu/copy-button", "nope"]})
        log["view_ui"] = [c["type"] for c in content]
        log["view_ui_info"] = json.loads(content[1]["text"])
        r, e = call("get_ui", {"depth": 2})
        log["get_ui"] = r
        r, e = call("edit_ui", {"set": [{"id": "small", "target": "editor-buttons-menu/copy-button", "scale": 0.8},
                                        {"id": "gone", "target": "missing", "hide": True}]})
        log["edit_ui"] = r
        r, e = call("edit_ui", {"set": [{"id": "small", "target": "editor-buttons-menu/copy-button", "scale": 0.7}],
                                "remove": ["gone", "never"]})
        log["edit_ui2"] = r
        r, e = call("get_ui", {})
        log["rules_after"] = r["ui_rules"]
        r, e = call("edit_ui", {"set": [{"target": "x"}]})
        log["edit_ui_bad"] = (r, e)
        r, e = call("revert_my_changes", {})
        log["ui_revert"] = r
    if "refs" in prompt:
        content, err = call_raw("view_reference_images", {})
        log["refs"] = [c["type"] for c in content]
    if "preview" in prompt:
        content, err = call_raw("preview_objects", {"ids": [1, 8, 39]})
        log["preview"] = [c["type"] for c in content]
        r, e = call("find_object_ids", {"query": "spike"})
        log["find"] = r
    if "revert" in prompt:
        call("add_objects", {"objects": [{"id": 1, "x": 500, "y": 15}]})
        r, e = call("revert_my_changes", {})
        log["revert"] = r
        r, e = call("level_info", {})
        log["after_revert"] = r
    if "bad" in prompt:
        r, e = call("add_objects", {"objects": [{"x": 1}]})
        assert e and "needs an id" in r, r
        r, e = call("edit_objects", {"edits": [{"uids": [999999], "set": {"x": 1}}]})
        log["bad_edit"] = (r, e)
    if "script" in prompt:
        sel = info["selected_objects"]
        # replace an object with a normal edit first: its handle now aliases a new real uid
        h = sel[2]["uid"]
        call("edit_objects", {"edits": [{"uids": [h], "set": {"rot": 10}}]})
        r, e = call("run_script", {"code": "--fake print hi\n--fake add 2\n", "dry_run": True})
        log["script_dry"] = r
        r, e = call("run_script", {"code": f"--fake print hello\n--fake add 2\n--fake replace {h}\n--fake remove {sel[1]['uid']}\n"})
        log["script"] = r
        r, _ = call("get_objects", {"uids": [h]})
        log["after_script"] = r
        r, e = call("run_script", {"code": "--fake print before\n--fake error attempt to index a nil value"})
        log["script_error"] = (r, e)
        r, e = call("create_tool", {"recipe": {"id": "pairs", "name": "Pairs", "script": "function run(p) end\n--fake add 1",
                                               "params": [{"id": "g", "type": "group", "count": 2,
                                                           "button": {"label": "Next", "call": "next_free"}}]}})
        log["script_tool"] = r
        r, e = call("create_tool", {"recipe": {"id": "broken", "name": "Broken", "script": "SYNTAX("}})
        log["script_tool_bad"] = (r, e)
        r, e = call("test_tool", {"tool_id": "pairs", "params": {"g": 4}, "apply": True})
        log["script_tool_run"] = r
        r, e = call("source_files", {})
        log["source_unavailable"] = (r, e)
    if "memory" in prompt:
        log["remember"] = call("remember", {"note": "likes neon purple deco"})
        call("remember", {"note": "working on Skyline Rush"})
        log["forget"] = call("remember", {"forget": "skyline"})
        log["recall"] = call("recall", {"query": "build revert"})
        log["recall_all"] = call("recall", {})
    if "slow" in prompt:
        import time
        time.sleep(30)

    out({"type": "assistant", "session_id": session, "message": {"content": [{"type": "text", "text": "All done!"}]}})
    out({"type": "result", "subtype": "success", "is_error": False, "result": "Done. " + json.dumps(log),
         "session_id": session, "total_cost_usd": 0.01})


if __name__ == "__main__":
    main()
