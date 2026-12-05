#!/usr/bin/env python3
"""
GD Build Assistant helper
================

Runs on your PC next to Geometry Dash. The "Build Assistant" Geode mod
talks to it over http://127.0.0.1:47823. For each chat message the helper runs
Claude Code (`claude -p`, signed in with your own Claude Pro/Max account) and
gives Claude a small set of level-editing tools over MCP. When Claude finishes,
the helper sends the mod the reply and the list of level changes.

The helper never sees or stores your Claude credentials: sign-in is handled by
Claude Code itself (run `claude` once in a terminal and use /login).

Only the Python standard library is used.
"""

from __future__ import annotations

import argparse
import datetime as _dt
import json
import os
import secrets
import shutil
import signal
import subprocess
import sys
import threading
import time
import traceback
from collections import OrderedDict
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlparse, parse_qs

HERE = os.path.dirname(os.path.abspath(__file__))
if HERE not in sys.path:
    sys.path.insert(0, HERE)

import recipe_engine as RE  # noqa: E402
import images  # noqa: E402
import backups  # noqa: E402
import devtools  # noqa: E402
import live  # noqa: E402
import memory  # noqa: E402
import updater  # noqa: E402

VERSION = "2.4.0"
DEFAULT_PORT = 47823
MOD_HEADER = "X-Claude-GD"

# ---------------------------------------------------------------------------
# Paths / config
# ---------------------------------------------------------------------------


def app_dir() -> str:
    if os.name == "nt":
        base = os.environ.get("LOCALAPPDATA") or os.path.expanduser("~")
        d = os.path.join(base, "GDBuildAssistant")
    else:
        d = os.path.join(os.path.expanduser("~"), ".gd-build-assistant")
    os.makedirs(d, exist_ok=True)
    return d


def resource_path(name: str) -> str:
    base = getattr(sys, "_MEIPASS", HERE)
    return os.path.join(base, name)


DEFAULT_CONFIG = OrderedDict([
    ("port", DEFAULT_PORT),
    ("claude_path", ""),
    ("model", ""),
    ("max_turns", 120),
    ("timeout_seconds", 1500),
    ("max_new_objects_per_message", 20000),
    ("use_api_key_env", False),
    ("extra_claude_args", []),
    ("effort", ""),
    ("auto_update", True),
    ("update_repo", ""),
    ("mods_dir", ""),
    ("installed_mod_tree", ""),
    ("installed_mod_version", ""),
    ("installed_mod_commit", ""),
    ("known_good_commit", ""),
    ("bad_mod_trees", []),
    ("pending_mod", None),
    ("bad_helper_commit", ""),
    ("allow_self_modify", True),
    ("source_dir", ""),
    ("source_branch", "main"),
])


def load_config(path: str) -> dict:
    cfg = dict(DEFAULT_CONFIG)
    if os.path.exists(path):
        try:
            with open(path, "r", encoding="utf-8") as f:
                user = json.load(f)
            if isinstance(user, dict):
                cfg.update({k: v for k, v in user.items() if k in DEFAULT_CONFIG})
        except Exception as e:  # noqa: BLE001
            log(f"Couldn't read {path}: {e} (using defaults)")
    else:
        try:
            with open(path, "w", encoding="utf-8") as f:
                json.dump(DEFAULT_CONFIG, f, indent=2)
        except OSError:
            pass
    return cfg


def save_setting(path: str, key: str, value) -> None:
    """Updates one key in config.json, keeping everything else."""
    try:
        data = {}
        if os.path.exists(path):
            with open(path, "r", encoding="utf-8") as f:
                data = json.load(f)
        if not isinstance(data, dict):
            data = {}
        data[key] = value
        with open(path, "w", encoding="utf-8") as f:
            json.dump(data, f, indent=2)
    except (OSError, ValueError) as e:
        log(f"Couldn't save {key} to {path}: {e}")


_log_lock = threading.Lock()
_log_file = None


def log(msg: str) -> None:
    line = f"[{_dt.datetime.now().strftime('%H:%M:%S')}] {msg}"
    with _log_lock:
        try:
            print(line, flush=True)
        except Exception:  # noqa: BLE001  (console encoding issues on Windows)
            print(line.encode("ascii", "replace").decode(), flush=True)
        if _log_file:
            try:
                _log_file.write(line + "\n")
                _log_file.flush()
            except Exception:  # noqa: BLE001
                pass


def find_claude(configured: str = "") -> str | None:
    if configured:
        if os.path.exists(configured):
            return configured
        found = shutil.which(configured)
        if found:
            return found
    found = shutil.which("claude")
    if found:
        return found
    home = os.path.expanduser("~")
    candidates = [
        os.path.join(home, ".local", "bin", "claude.exe"),
        os.path.join(home, ".local", "bin", "claude"),
        os.path.join(home, ".claude", "local", "claude"),
        os.path.join(home, ".claude", "local", "claude.exe"),
    ]
    appdata = os.environ.get("APPDATA")
    if appdata:
        candidates.append(os.path.join(appdata, "npm", "claude.cmd"))
    local = os.environ.get("LOCALAPPDATA")
    if local:
        candidates.append(os.path.join(local, "Programs", "claude", "claude.exe"))
    for c in candidates:
        if os.path.exists(c):
            return c
    return None


# How hard Claude works on a message (the mod's "Effort" setting). Sets Claude
# Code's --effort level, how many steps and how long it may take, and tells
# Claude how thorough to be.
EFFORT = {
    "low": {"turns": 40, "timeout": 900, "note":
            "Effort: low. Work fast: do what was asked directly, look at the level at most once, skip polish "
            "passes and keep your reply short."},
    "medium": {"turns": 80, "timeout": 1200, "note":
               "Effort: medium. Do a solid job: look before you start and once at the result, and fix obvious problems."},
    "high": {"turns": 120, "timeout": 1500, "note":
             "Effort: high. Be careful and thorough: look before you start, check your work afterwards and fix what's off."},
    "xhigh": {"turns": 200, "timeout": 2400, "note":
              "Effort: extra high. Take your time: plan first, build in passes, check each pass with view_level and refine "
              "the details until it looks right."},
    "max": {"turns": 300, "timeout": 3600, "note":
            "Effort: maximum. Polish as far as it usefully goes: plan, build in passes, review closely (several views, "
            "zoomed-in details) and keep refining details, consistency and gameplay readability until you can't improve it."},
}


class Helper:
    def __init__(self, cfg: dict, appdir: str, token: str):
        self.cfg = cfg
        self.appdir = appdir
        self.token = token
        self.updater: "updater.Updater | None" = None
        self.dev: "devtools.Dev | None" = None
        self.lock = threading.Lock()
        self.current: live.Job | None = None
        self.jobs: "OrderedDict[str, live.Job]" = OrderedDict()
        self.memory = memory.Memory(appdir)
        self.session_id: str | None = self.memory.load_session()  # survives restarts
        self.catalog: dict[int, str] = {}
        self.references: list[dict] = []  # reference images for this conversation
        self.workspace = os.path.join(appdir, "workspace")
        os.makedirs(self.workspace, exist_ok=True)
        self.prompt_path = os.path.join(appdir, "system_prompt.md")
        self.mcp_path = os.path.join(appdir, "mcp_config.json")
        self._write_support_files()
        self.claude_path = find_claude(cfg.get("claude_path", ""))

    def _write_support_files(self) -> None:
        try:
            with open(resource_path("system_prompt.md"), "r", encoding="utf-8") as f:
                prompt = f.read()
        except OSError:
            prompt = "You are Claude, helping the user edit a Geometry Dash level with the gd tools."
        with open(self.prompt_path, "w", encoding="utf-8") as f:
            f.write(prompt)
        cfg = {"mcpServers": {"gd": {
            "type": "http",
            "url": f"http://127.0.0.1:{self.cfg['port']}/mcp",
            "headers": {"X-Claude-GD-Token": self.token},
        }}}
        with open(self.mcp_path, "w", encoding="utf-8") as f:
            json.dump(cfg, f, indent=2)

    # ---------------- status ----------------
    def status(self) -> dict:
        if not self.claude_path:
            self.claude_path = find_claude(self.cfg.get("claude_path", ""))
        return {
            "ok": True,
            "version": VERSION,
            "claude_found": bool(self.claude_path),
            "claude_path": self.claude_path or "",
            "busy": bool(self.current and self.current.state == "running"),
            "needs_catalog": not self.catalog,
            "has_session": bool(self.session_id),
            "update": self.updater.state() if self.updater else None,
            "self_modify": self.dev.available()[0] if self.dev else False,
        }

    # ---------------- jobs ----------------
    def versions(self) -> dict:
        u = self.updater
        return {"backups": u.backups.listing() if u and u.backups else [],
                "installed": u.installed_mod_version if u else "",
                "rolled_back": u.rolled_back if u else None,
                "paused_builds": len(u.bad_mod_trees) if u else 0}

    def rollback(self, body: dict) -> dict:
        u = self.updater
        if not u or not u.backups:
            raise RuntimeError("backups aren't available")
        entry = None
        if body.get("file"):
            entry = u.backups.by_file(str(body["file"]))
        elif body.get("n"):
            entry = u.backups.by_number(int(body["n"]))
        if body.get("file") or body.get("n"):
            if entry is None:
                raise ValueError("no such backup")
        return u.roll_back(reason=str(body.get("reason") or "restored by the user"), automatic=False, entry=entry)

    def start(self, payload: dict) -> live.Job:
        message = str(payload.get("message", "")).strip()
        attachments = payload.get("attachments") or []
        if not message and not attachments:
            raise ValueError("empty message")
        user_text = message
        with self.lock:
            if self.current and self.current.state == "running":
                raise RuntimeError("Claude is still working on the previous message")
            added = []
            for a in attachments[:4]:
                if not isinstance(a, dict):
                    continue
                img = images.prepare(str(a.get("name") or "image"), str(a.get("data") or ""))
                self.references.append(img)
                added.append(len(self.references) - 1)
            while len(self.references) > 8:
                self.references.pop(0)
                added = [i - 1 for i in added if i - 1 >= 0]
            if added:
                names = ", ".join(f"#{i} {self.references[i]['name']}" for i in added)
                message = (f"[The user attached reference image(s): {names}. Look at them with view_reference_images.]\n\n"
                           + (message or "Use the attached image as a reference."))
            model = str(payload.get("model") or self.cfg.get("model") or "").strip()
            try:
                max_new = int(payload.get("max_new") or self.cfg.get("max_new_objects_per_message", 20000))
            except (TypeError, ValueError):
                max_new = 20000
            effort = str(payload.get("effort") or self.cfg.get("effort") or "").strip().lower()
            if effort not in EFFORT:
                effort = ""
            if effort:
                message = f"[{EFFORT[effort]['note']}]\n\n{message}"
            if not self.session_id:
                pre = self.memory.preamble()
                if pre:
                    message = f"{pre}\n\n{message}"
            note = self.updater.take_rollback_note() if self.updater else None
            if note:
                how = "automatically" if note.get("automatic") else "by the user"
                message = (f"[Note from the helper: the mod was rolled back {how} from {note.get('from')} "
                           f"(commit {str(note.get('from_commit') or '?')[:10]}) to {note.get('to')}. "
                           f"Reason: {note.get('reason')}\nIf one of your source changes caused this, fix it (and tell "
                           f"the user what happened) before changing anything else.]\n\n{message}")
            job = live.Job(message, payload.get("tools") or [], model, max(100, min(max_new, 200000)))
            job.effort = effort
            job.user_text = user_text
            self.current = job
            self.jobs[job.id] = job
            while len(self.jobs) > 8:
                self.jobs.popitem(last=False)
        threading.Thread(target=self._run_job, args=(job,), daemon=True).start()
        return job

    def cancel(self) -> bool:
        job = self.current
        if not job or job.state != "running":
            return False
        job.cancelled = True
        self._kill(job)
        return True

    def reset(self) -> None:
        self.cancel()
        self.session_id = None
        self.memory.save_session(None)  # the chat log and notes are kept
        self.references = []

    def _kill(self, job: live.Job) -> None:
        p = job.proc
        if not p or p.poll() is not None:
            return
        try:
            if os.name == "nt":
                subprocess.run(["taskkill", "/PID", str(p.pid), "/T", "/F"],
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            else:
                os.killpg(os.getpgid(p.pid), signal.SIGTERM)
        except Exception:  # noqa: BLE001
            try:
                p.kill()
            except Exception:  # noqa: BLE001
                pass

    def _max_turns(self, job: live.Job) -> int:
        e = EFFORT.get(getattr(job, "effort", ""))
        return int(e["turns"]) if e else int(self.cfg.get("max_turns", 120))

    def _timeout_seconds(self, job: live.Job) -> float:
        e = EFFORT.get(getattr(job, "effort", ""))
        base = float(self.cfg.get("timeout_seconds", 1500))
        return max(base, float(e["timeout"])) if e else base

    def _build_cmd(self, job: live.Job) -> list[str]:
        exe = self.claude_path
        cmd = [exe]
        if exe.lower().endswith(".py"):
            cmd = [sys.executable, exe]
        cmd += [
            "-p",
            "--output-format", "stream-json",
            "--verbose",
            "--mcp-config", self.mcp_path,
            "--strict-mcp-config",
            "--system-prompt-file", self.prompt_path,
            "--permission-mode", "dontAsk",
            "--max-turns", str(self._max_turns(job)),
            "--tools", "",
            "--allowedTools", "mcp__gd__*",
        ]
        if job.model:
            cmd += ["--model", job.model]
        if getattr(job, "effort", ""):
            cmd += ["--effort", job.effort]
        if self.session_id:
            cmd += ["--resume", self.session_id]
        extra = self.cfg.get("extra_claude_args") or []
        if isinstance(extra, list):
            cmd += [str(a) for a in extra]
        return cmd

    def _run_job(self, job: live.Job) -> None:
        try:
            self._run_job_inner(job)
        except Exception as e:  # noqa: BLE001
            log("Job crashed:\n" + traceback.format_exc())
            job.finish("error", {"error": f"Helper error: {e}"})

    def _run_job_inner(self, job: live.Job) -> None:
        if not self.claude_path:
            self.claude_path = find_claude(self.cfg.get("claude_path", ""))
        if not self.claude_path:
            job.finish("error", {"error": (
                "Claude Code isn't installed (or isn't on PATH). Install it from "
                "https://code.claude.com, run `claude` once in a terminal to sign in, "
                "then restart the helper. You can also set claude_path in "
                + os.path.join(self.appdir, "config.json") + ".")})
            return

        cmd = self._build_cmd(job)
        env = dict(os.environ)
        if not self.cfg.get("use_api_key_env"):
            # Make sure Claude Code uses the signed-in Pro/Max account, not a stray API key.
            env.pop("ANTHROPIC_API_KEY", None)
            env.pop("ANTHROPIC_AUTH_TOKEN", None)
        env.setdefault("MCP_TIMEOUT", "30000")
        env.setdefault("MCP_TOOL_TIMEOUT", "180000")
        env.setdefault("MAX_MCP_OUTPUT_TOKENS", "60000")
        log(f"> {job.message[:120]!r}{' (resuming)' if self.session_id else ''}")
        job.event("status", "Starting Claude...")

        popen_kw = dict(stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                        cwd=self.workspace, env=env)
        if os.name == "nt":
            popen_kw["creationflags"] = getattr(subprocess, "CREATE_NO_WINDOW", 0)
        else:
            popen_kw["start_new_session"] = True
        try:
            proc = subprocess.Popen(cmd, **popen_kw)
        except OSError as e:
            job.finish("error", {"error": f"Couldn't start Claude Code ({self.claude_path}): {e}"})
            return
        job.proc = proc

        stderr_buf: list[str] = []

        def read_err():
            for raw in proc.stderr:
                stderr_buf.append(raw.decode("utf-8", "replace"))
                if len(stderr_buf) > 200:
                    del stderr_buf[:100]

        threading.Thread(target=read_err, daemon=True).start()
        try:
            proc.stdin.write(job.message.encode("utf-8"))
            proc.stdin.close()
        except OSError:
            pass

        timer = threading.Timer(self._timeout_seconds(job), lambda: self._timeout(job))
        timer.daemon = True
        timer.start()

        final = None
        session = None
        try:
            for raw in proc.stdout:
                line = raw.decode("utf-8", "replace").strip()
                if not line:
                    continue
                try:
                    msg = json.loads(line)
                except json.JSONDecodeError:
                    continue
                t = msg.get("type")
                if msg.get("session_id"):
                    session = msg["session_id"]
                if t == "system":
                    st = msg.get("subtype")
                    if st == "init":
                        for s in msg.get("mcp_servers") or []:
                            if s.get("name") == "gd" and s.get("status") not in ("connected", "pending"):
                                job.event("error", f"Claude Code couldn't connect to the helper's tools ({s.get('status')}).")
                        job.event("status", "Claude is thinking...")
                    elif st == "api_retry":
                        job.event("status", f"Claude API busy, retrying (attempt {msg.get('attempt')})...")
                elif t == "assistant":
                    for block in (msg.get("message") or {}).get("content") or []:
                        if block.get("type") == "text" and block.get("text", "").strip():
                            job.event("text", block["text"].strip())
                        elif block.get("type") == "tool_use":
                            job.event("tool", live.describe_tool_use(block.get("name", ""), block.get("input") or {}))
                elif t == "result":
                    final = msg
        finally:
            proc.wait()
            timer.cancel()

        if session:
            self.session_id = session
            self.memory.save_session(session)

        if job.cancelled:
            job.finish("cancelled", {"error": "Stopped.", "summary": job.summary()})
            log("  (cancelled)")
            return

        if final is None:
            err = "".join(stderr_buf).strip()[-1500:]
            hint = auth_hint(err)
            if self.session_id and "No conversation found" in err:
                self.session_id = None
                self.memory.save_session(None)
                hint = "The previous conversation couldn't be resumed; send your message again to start a new one."
            job.finish("error", {"error": (hint or "Claude Code exited without a reply.") + (f"\n\n{err}" if err and not hint else "")})
            log(f"  Claude Code exited ({proc.returncode}) without a result: {err[:300]}")
            return

        reply = str(final.get("result") or "").strip()
        is_err = bool(final.get("is_error")) or (final.get("subtype") not in (None, "success"))
        if is_err:
            hint = auth_hint(reply)
            sub = final.get("subtype")
            if sub == "error_max_turns":
                reply = (reply + "\n\n" if reply else "") + "(Stopped: hit the max_turns limit. Changes made so far are kept.)"
            elif hint:
                job.finish("error", {"error": hint + (f"\n\n{reply}" if reply else "")})
                return
            elif not reply:
                reply = f"Claude Code reported an error ({sub})."

        # Go To: what Claude changed and what it selected
        areas = [a for a in (job.work, getattr(job, "select_area", None) if job.final_select else None) if a]
        work = None
        if areas:
            work = {"min_x": min(a[0] for a in areas), "max_x": max(a[1] for a in areas),
                    "min_y": min(a[2] for a in areas), "max_y": max(a[3] for a in areas)}
        result = {
            "reply": reply or "(no reply)",
            "summary": job.summary(),
            "select": [job.real(h) for h in job.final_select] if job.final_select else None,
            "work_area": work,
            "tools": {"upsert": list(job.tool_upserts.values()), "delete": sorted(job.tool_deletes)},
            "cost_usd": final.get("total_cost_usd"),
        }
        job.finish("done", result)
        self.memory.log_exchange(getattr(job, "user_text", job.message), result["reply"],
                                 getattr(job, "level_name", ""))
        s = result["summary"]
        log(f"< done: +{s['added']} ~{s['modified']} -{s['deleted']}, {s['colors']} color(s), "
            f"{len(job.tool_upserts)} tool(s) saved, {job.tool_calls} tool call(s)")

    def _timeout(self, job: live.Job) -> None:
        if job.state == "running":
            job.event("error", "Timed out.")
            job.cancelled = True
            self._kill(job)


def _j(x) -> str:
    return json.dumps(x, separators=(",", ":"), ensure_ascii=False)


def auth_hint(text: str) -> str | None:
    t = (text or "").lower()
    if any(s in t for s in ("/login", "not logged in", "invalid api key", "authentication", "oauth", "please run claude")):
        return ("Claude Code isn't signed in. Open a terminal, run `claude`, type /login and sign in "
                "with your Claude Pro/Max account, then try again.")
    if "rate limit" in t or "usage limit" in t:
        return "Your Claude plan's usage limit was reached. Try again later."
    return None


def handle_mcp(helper: Helper, req):
    """Returns a JSON-RPC response dict, or None for notifications."""
    if not isinstance(req, dict):
        return {"jsonrpc": "2.0", "id": None, "error": {"code": -32600, "message": "Invalid Request"}}
    rid = req.get("id")
    method = req.get("method")
    params = req.get("params") or {}
    if rid is None:
        return None  # notification
    if method == "initialize":
        return {"jsonrpc": "2.0", "id": rid, "result": {
            "protocolVersion": params.get("protocolVersion", "2025-06-18"),
            "capabilities": {"tools": {"listChanged": False}},
            "serverInfo": {"name": "gd-build-assistant", "version": VERSION},
            "instructions": "Tools for editing the user's Geometry Dash level and creating editor tools.",
        }}
    if method == "ping":
        return {"jsonrpc": "2.0", "id": rid, "result": {}}
    if method == "tools/list":
        return {"jsonrpc": "2.0", "id": rid, "result": {"tools": live.TOOLS}}
    if method == "tools/call":
        name = params.get("name", "")
        args = params.get("arguments") or {}
        job = helper.current
        if job is None or job.state != "running":
            content, is_err = [{"type": "text", "text": "No chat message is being processed right now."}], True
        else:
            try:
                content, is_err = live.call_tool(helper, job, name, args if isinstance(args, dict) else {})
            except Exception as e:  # noqa: BLE001
                log(f"Tool {name} crashed:\n" + traceback.format_exc())
                content, is_err = [{"type": "text", "text": f"Error: internal helper error ({type(e).__name__}: {e})"}], True
        return {"jsonrpc": "2.0", "id": rid, "result": {"content": content, "isError": is_err}}
    return {"jsonrpc": "2.0", "id": rid, "error": {"code": -32601, "message": f"Method not found: {method}"}}


# ---------------------------------------------------------------------------
# HTTP
# ---------------------------------------------------------------------------
class Handler(BaseHTTPRequestHandler):
    server_version = "GDBuildAssistant/" + VERSION
    protocol_version = "HTTP/1.1"
    helper: Helper = None  # set in main

    def log_message(self, fmt, *args):  # quiet default logging
        pass

    # --- helpers ---
    def _send(self, code: int, body=None, ctype="application/json", headers=None):
        data = b""
        if body is not None:
            data = body if isinstance(body, bytes) else (_j(body) if not isinstance(body, str) else body).encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(data)))
        for k, v in (headers or {}).items():
            self.send_header(k, v)
        self.end_headers()
        if data:
            self.wfile.write(data)

    def _host_ok(self) -> bool:
        host = (self.headers.get("Host") or "").split(":")[0].strip("[]").lower()
        return host in ("127.0.0.1", "localhost", "::1", "")

    def _origin_ok(self) -> bool:
        origin = self.headers.get("Origin")
        if not origin or origin == "null":
            return origin is None
        try:
            h = urlparse(origin).hostname or ""
        except ValueError:
            return False
        return h in ("127.0.0.1", "localhost")

    def _body(self):
        n = int(self.headers.get("Content-Length") or 0)
        if n > 256 * 1024 * 1024:
            raise ValueError("request too large")
        raw = self.rfile.read(n) if n else b""
        if not raw:
            return {}
        return json.loads(raw.decode("utf-8"))

    def _mod_ok(self) -> bool:
        return self.headers.get(MOD_HEADER) == "1" and self._host_ok() and self._origin_ok()

    # --- routes ---
    def do_GET(self):
        u = urlparse(self.path)
        if not self._host_ok():
            return self._send(403, {"error": "forbidden"})
        if u.path == "/":
            return self._send(200, f"GD Build Assistant helper {VERSION} is running.", "text/plain; charset=utf-8")
        if u.path == "/mcp":
            return self._send(405, {"error": "use POST"}, headers={"Allow": "POST"})
        if u.path not in ("/status", "/job", "/versions"):
            return self._send(404, {"error": "not found"})
        if not self._mod_ok():
            return self._send(403, {"error": "missing mod header"})
        if u.path == "/status":
            return self._send(200, self.helper.status())
        if u.path == "/versions":
            return self._send(200, self.helper.versions())
        if u.path == "/job":
            q = parse_qs(u.query)
            jid = (q.get("id") or [""])[0]
            since = int((q.get("since") or ["0"])[0] or 0)
            wait = min(float((q.get("wait") or ["0"])[0] or 0), 30.0)
            job = self.helper.jobs.get(jid)
            if not job:
                return self._send(404, {"error": "unknown job"})
            deadline = time.time() + wait
            with job.cond:
                while job.state == "running" and len(job.events) <= since and not job.has_commands():
                    left = deadline - time.time()
                    if left <= 0:
                        break
                    job.cond.wait(left)
                events = job.events[since:]
                state = job.state
                result = job.result
                commands = job.take_commands() if state == "running" else []
            return self._send(200, {"id": job.id, "state": state, "events": events, "commands": commands,
                                    "next": since + len(events), "result": result if state != "running" else None})
        return self._send(404, {"error": "not found"})

    def do_POST(self):
        u = urlparse(self.path)
        if not self._host_ok():
            return self._send(403, {"error": "forbidden"})
        if u.path == "/mcp":
            if self.headers.get("X-Claude-GD-Token") != self.helper.token or not self._origin_ok():
                return self._send(403, {"error": "forbidden"})
            try:
                body = self._body()
            except Exception:  # noqa: BLE001
                return self._send(400, {"jsonrpc": "2.0", "id": None, "error": {"code": -32700, "message": "Parse error"}})
            if isinstance(body, list):
                out = [r for r in (handle_mcp(self.helper, x) for x in body) if r is not None]
                return self._send(200, out) if out else self._send(202)
            resp = handle_mcp(self.helper, body)
            return self._send(202) if resp is None else self._send(200, resp)
        if not self._mod_ok():
            return self._send(403, {"error": "missing mod header"})
        try:
            body = self._body()
        except Exception as e:  # noqa: BLE001
            return self._send(400, {"error": f"bad JSON: {e}"})
        h = self.helper
        if u.path == "/command":
            job = h.jobs.get(str(body.get("job", "")))
            items = body.get("results")
            if not isinstance(items, list):
                items = [{"id": body.get("id"), "result": body.get("result")}]
            delivered = [bool(job) and isinstance(i, dict) and job.deliver(str(i.get("id", "")), i.get("result"))
                         for i in items]
            return self._send(200, {"ok": bool(delivered) and all(delivered), "delivered": sum(delivered)})
        if u.path == "/chat":
            try:
                job = h.start(body)
            except RuntimeError as e:
                return self._send(409, {"error": str(e)})
            except images.ImageError as e:
                return self._send(400, {"error": str(e)})
            except (ValueError, TypeError, KeyError) as e:
                return self._send(400, {"error": f"Bad request: {e}"})
            return self._send(200, {"job": job.id})
        if u.path == "/catalog":
            cat = {}
            for o in body.get("objects") or []:
                try:
                    cat[int(o["id"])] = str(o.get("frame", ""))
                except (KeyError, TypeError, ValueError):
                    continue
            h.catalog = cat
            log(f"Received the game's object catalog ({len(cat)} objects).")
            return self._send(200, {"ok": True, "count": len(cat)})
        if u.path == "/hello":
            if h.updater:
                h.updater.hello(str(body.get("mods_dir") or ""), str(body.get("mod_version") or ""))
            return self._send(200, h.status())
        if u.path == "/rollback":
            try:
                return self._send(200, {"ok": True, **h.rollback(body)})
            except (RuntimeError, ValueError) as e:
                return self._send(400, {"error": str(e)})
        if u.path == "/resume":
            if h.updater:
                h.updater.resume()
            return self._send(200, {"ok": True})
        if u.path == "/cancel":
            return self._send(200, {"ok": h.cancel()})
        if u.path == "/reset":
            h.reset()
            log("Started a new conversation.")
            return self._send(200, {"ok": True})
        if u.path == "/validate-tool":
            try:
                return self._send(200, {"ok": True, "recipe": RE.validate_recipe(body.get("recipe"))})
            except RE.RecipeError as e:
                return self._send(200, {"ok": False, "error": str(e)})
        return self._send(404, {"error": "not found"})

    def do_DELETE(self):
        if urlparse(self.path).path == "/mcp":
            return self._send(405, headers={"Allow": "POST"})
        return self._send(404, {"error": "not found"})


def main(argv=None) -> int:
    global _log_file
    ap = argparse.ArgumentParser(description="GD Build Assistant helper - connects the Geode mod to Claude Code.")
    ap.add_argument("--port", type=int, help="port to listen on (default 47823)")
    ap.add_argument("--claude", help="path to the claude executable")
    ap.add_argument("--model", help="Claude model alias for Claude Code, e.g. sonnet or opus")
    ap.add_argument("--data-dir", help="where to keep config, logs and the Claude workspace")
    args = ap.parse_args(argv)

    adir = args.data_dir or app_dir()
    os.makedirs(adir, exist_ok=True)
    cfg = load_config(os.path.join(adir, "config.json"))
    if args.port:
        cfg["port"] = args.port
    if args.claude:
        cfg["claude_path"] = args.claude
    if args.model:
        cfg["model"] = args.model
    try:
        _log_file = open(os.path.join(adir, "helper.log"), "a", encoding="utf-8")
    except OSError:
        _log_file = None

    helper = Helper(cfg, adir, secrets.token_hex(16))
    Handler.helper = helper
    cfg_path = os.path.join(adir, "config.json")
    httpd = None
    for attempt in range(20):   # after an auto-update, the old helper may still be letting go of the port
        try:
            httpd = ThreadingHTTPServer(("127.0.0.1", int(cfg["port"])), Handler)
            break
        except OSError as e:
            if attempt == 19:
                log(f"Couldn't listen on port {cfg['port']}: {e}. Is the helper already running?")
                if os.name == "nt" and getattr(sys, "frozen", False) and sys.stdin and sys.stdin.isatty():
                    input("Press Enter to close...")
                return 1
            time.sleep(0.5)
    httpd.daemon_threads = True
    restarting = threading.Event()

    def stop_for_restart():
        restarting.set()
        httpd.shutdown()
        httpd.server_close()

    helper.updater = updater.Updater(
        cfg, updater.read_build_info(resource_path("build_info.json")), log,
        save_setting=lambda k, v: (cfg.__setitem__(k, v), save_setting(cfg_path, k, v)),
        is_busy=lambda: bool(helper.current and helper.current.state == "running"),
        shutdown=stop_for_restart,
        backups=backups.Backups(adir, log),
        port=int(cfg["port"]),
    )
    helper.dev = devtools.Dev(cfg, adir, log, helper.updater.repo, get_updater=lambda: helper.updater)
    threading.Thread(target=helper.dev.prefetch, daemon=True).start()

    log(f"GD Build Assistant helper {VERSION} listening on http://127.0.0.1:{cfg['port']}")
    log(f"Data folder: {adir}")
    if helper.claude_path:
        log(f"Using Claude Code at: {helper.claude_path}")
        log("If you haven't yet, run `claude` once in a terminal and sign in with /login.")
    else:
        log("WARNING: Claude Code wasn't found. Install it from https://code.claude.com, sign in, then restart this helper.")
    helper.updater.start()
    start_console(helper)
    log("Keep this window open while you build. Press Ctrl+C to quit. Type 'help' for backup commands.")
    try:
        httpd.serve_forever(poll_interval=0.5)
    except KeyboardInterrupt:
        pass
    finally:
        if not restarting.is_set():
            helper.cancel()
            httpd.server_close()
    while restarting.is_set():   # the updater is starting the new helper and exits this process
        time.sleep(1)
    return 0


def start_console(helper: "Helper") -> None:
    """Commands typed into the helper window: versions, rollback N, resume, help."""
    if not sys.stdin or not sys.stdin.isatty():
        return

    def loop():
        for line in sys.stdin:
            cmd = line.strip().split()
            if not cmd:
                continue
            try:
                if cmd[0] in ("help", "?"):
                    log("Commands: versions (list mod backups), rollback [N] (put backup N back; default: the newest "
                        "that worked), resume (allow rolled-back builds again)")
                elif cmd[0] == "versions":
                    v = helper.versions()
                    log(f"Installed: {v['installed'] or 'unknown'}")
                    for b in v["backups"]:
                        log(f"  {b['n']}. {b['version']}  {b['saved_at']}  {'(worked)' if b['known_good'] else ''}")
                    if not v["backups"]:
                        log("  (no backups yet)")
                elif cmd[0] == "rollback":
                    body = {"n": int(cmd[1])} if len(cmd) > 1 else {}
                    info = helper.rollback(body)
                    log(f"Restored {info.get('to')}. Restart Geometry Dash to load it.")
                elif cmd[0] == "resume":
                    helper.updater.resume()
                    log("Rolled-back builds may be installed again.")
                else:
                    log(f"Unknown command '{cmd[0]}' (type help)")
            except Exception as e:  # noqa: BLE001
                log(f"Error: {e}")

    threading.Thread(target=loop, daemon=True).start()


if __name__ == "__main__":
    sys.exit(main())
