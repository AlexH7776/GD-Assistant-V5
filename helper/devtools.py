"""
Lets the in-editor Claude change the mod (and helper) itself.

It works on a local git clone of your GitHub repo, through these MCP tools
(no shell, nothing outside the clone):

  source_files / source_read / source_search      look around the code
  source_write / source_edit / source_delete      change files (some are protected)
  source_diff                                      see uncommitted changes
  source_publish                                   commit + push to GitHub (starts a build)
  source_build_status                              wait for the build; shows compiler errors
  source_restore                                   go back to the last version that worked
  sdk_search / sdk_read                            Geode SDK headers + GD bindings, for correct APIs

Pushing uses your own git sign-in (Git Credential Manager or `gh auth setup-git`).
When a build succeeds, the auto-updater installs it; restart GD to load it.
"""
from __future__ import annotations

import fnmatch
import json
import os
import re
import shutil
import subprocess
import threading
import time
import urllib.request

PROTECTED = (
    "helper/updater.py",          # installs updates + keeps backups: a broken one can't fix itself
    "helper/backups.py",
    "helper/devtools.py",
    ".github/workflows/",
)
SKIP_DIRS = {".git", "__pycache__", "node_modules", "build"}
TEXT_EXT = {".cpp", ".hpp", ".h", ".c", ".py", ".md", ".json", ".txt", ".yml", ".yaml", ".bat", ".cmake", ".bro", ".fnt"}
MAX_READ_LINES = 1500
MAX_FILE = 600_000
GIT_TIMEOUT = 180

SDK_REPOS = {
    # name: (url, ref, subdirs to search)
    "geode": ("https://github.com/geode-sdk/geode", "v6.0.0", ["loader/include"]),
    "bindings": ("https://github.com/geode-sdk/bindings", "main", ["bindings/2.2091"]),
}


class DevError(Exception):
    pass


def _norm(rel: str) -> str:
    rel = str(rel or "").replace("\\", "/").strip()
    while rel.startswith("./"):
        rel = rel[2:]
    if not rel or rel.startswith("/") or re.match(r"^[A-Za-z]:", rel):
        raise DevError("use a path relative to the repo, like mod/src/main.cpp")
    parts = [p for p in rel.split("/") if p not in ("", ".")]
    if any(p == ".." for p in parts) or (parts and parts[0] == ".git"):
        raise DevError("that path is outside the repo")
    return "/".join(parts)


def _run(cmd: list[str], cwd: str | None = None, timeout: int = GIT_TIMEOUT) -> str:
    env = dict(os.environ)
    env["GIT_TERMINAL_PROMPT"] = "0"    # never hang on a terminal prompt (GUI sign-in still works)
    try:
        r = subprocess.run(cmd, cwd=cwd, capture_output=True, text=True, timeout=timeout, env=env,
                           encoding="utf-8", errors="replace",
                           creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
    except FileNotFoundError:
        raise DevError(f"'{cmd[0]}' isn't installed (install Git for Windows: https://git-scm.com/download/win)")
    except subprocess.TimeoutExpired:
        raise DevError(f"'{' '.join(cmd[:3])}' took too long")
    if r.returncode != 0:
        msg = (r.stderr or r.stdout or "").strip()
        raise DevError(f"{' '.join(cmd[:3])} failed: {msg[-1500:]}")
    return r.stdout


class Dev:
    def __init__(self, cfg: dict, appdir: str, log, repo: str, get_updater=None):
        self.cfg = cfg
        self.log = log
        self.repo = repo                    # owner/name
        self.branch = str(cfg.get("source_branch") or "main")
        self.dir = str(cfg.get("source_dir") or os.path.join(appdir, "repo"))
        self.remote = str(cfg.get("source_remote") or f"https://github.com/{repo}.git")
        self.sdk_dir = os.path.join(appdir, "sdk")
        self.get_updater = get_updater or (lambda: None)
        self.lock = threading.Lock()
        self.synced_for: str | None = None   # job id we synced the clone for
        self.last_commit = ""

    # ------------------------------------------------------------------ setup
    def available(self) -> tuple[bool, str]:
        if not self.cfg.get("allow_self_modify", True):
            return False, "Changing the mod is turned off (allow_self_modify in the helper's config.json)."
        if not self.repo:
            return False, "The helper doesn't know your GitHub repo (set update_repo in config.json)."
        if not shutil.which("git"):
            return False, "Git isn't installed on this PC (https://git-scm.com/download/win)."
        return True, ""

    def ensure(self, job_id: str | None = None) -> None:
        ok, why = self.available()
        if not ok:
            raise DevError(why)
        with self.lock:
            url = self.remote
            if not os.path.isdir(os.path.join(self.dir, ".git")):
                os.makedirs(os.path.dirname(self.dir), exist_ok=True)
                self.log(f"Cloning {url} for source changes...")
                _run(["git", "clone", "--branch", self.branch, url, self.dir], timeout=600)
                self._identity()
                self.synced_for = job_id
                return
            self._identity()
            if job_id and self.synced_for == job_id:
                return
            # start of a message: catch up with GitHub, unless there's unpublished work
            self.synced_for = job_id
            if self._git("status", "--porcelain").strip():
                return
            self._git("fetch", "origin", self.branch)
            self._git("merge", "--ff-only", f"origin/{self.branch}")

    def prefetch(self) -> None:
        """Gets the repo clone and SDK headers ready in the background, so Claude doesn't wait for them."""
        time.sleep(20)
        if not self.available()[0]:
            return
        try:
            self.ensure(None)
            self._ensure_sdk()
        except Exception as e:  # noqa: BLE001
            self.log(f"(Couldn't prepare the source code copy yet: {str(e)[:200]})")

    def _identity(self) -> None:
        # commits and rebases need a name even if Git was never set up on this PC
        self._git("config", "user.name", "Build Assistant (Claude)")
        self._git("config", "user.email", "build-assistant@users.noreply.github.com")

    def _git(self, *args: str, timeout: int = GIT_TIMEOUT) -> str:
        return _run(["git", "-C", self.dir, *args], timeout=timeout)

    def _path(self, rel: str) -> tuple[str, str]:
        rel = _norm(rel)
        return rel, os.path.join(self.dir, *rel.split("/"))

    # ------------------------------------------------------------------ reading
    def files(self, rel: str = "", pattern: str = "") -> dict:
        base = self.dir if not rel else self._path(rel)[1]
        if not os.path.isdir(base):
            raise DevError(f"no folder '{rel}'")
        out = []
        for root, dirs, files in os.walk(base):
            dirs[:] = sorted(d for d in dirs if d not in SKIP_DIRS)
            for f in sorted(files):
                full = os.path.join(root, f)
                r = os.path.relpath(full, self.dir).replace("\\", "/")
                if pattern and not fnmatch.fnmatch(r, pattern) and not fnmatch.fnmatch(f, pattern):
                    continue
                out.append({"path": r, "bytes": os.path.getsize(full)})
                if len(out) >= 400:
                    return {"files": out, "truncated": True}
        return {"files": out}

    def read(self, rel: str, offset: int = 1, limit: int = 400) -> dict:
        rel, full = self._path(rel)
        if not os.path.isfile(full):
            raise DevError(f"no file '{rel}'")
        with open(full, "r", encoding="utf-8", errors="replace") as f:
            lines = f.read().split("\n")
        offset = max(1, int(offset or 1))
        limit = max(1, min(int(limit or 400), MAX_READ_LINES))
        chunk = lines[offset - 1:offset - 1 + limit]
        text = "\n".join(f"{i}\t{l}" for i, l in enumerate(chunk, start=offset))
        res = {"path": rel, "total_lines": len(lines), "from": offset, "to": offset + len(chunk) - 1, "text": text}
        if offset - 1 + limit < len(lines):
            res["more"] = f"call again with offset={offset + limit}"
        return res

    @staticmethod
    def _search(roots: list[tuple[str, str]], pattern: str, glob: str, limit: int) -> dict:
        try:
            rx = re.compile(pattern)
        except re.error as e:
            raise DevError(f"bad regex: {e}")
        hits = []
        for label, root in roots:
            for dirpath, dirs, files in os.walk(root):
                dirs[:] = sorted(d for d in dirs if d not in SKIP_DIRS)
                for f in sorted(files):
                    if os.path.splitext(f)[1].lower() not in TEXT_EXT:
                        continue
                    full = os.path.join(dirpath, f)
                    rel = os.path.relpath(full, root).replace("\\", "/")
                    shown = f"{label}{rel}"
                    if glob and not fnmatch.fnmatch(shown, glob) and not fnmatch.fnmatch(f, glob):
                        continue
                    try:
                        with open(full, "r", encoding="utf-8", errors="replace") as fh:
                            for i, line in enumerate(fh, start=1):
                                if rx.search(line):
                                    hits.append(f"{shown}:{i}: {line.rstrip()[:240]}")
                                    if len(hits) >= limit:
                                        return {"matches": hits, "truncated": True}
                    except OSError:
                        continue
        return {"matches": hits}

    def search(self, pattern: str, glob: str = "", limit: int = 80) -> dict:
        return self._search([("", self.dir)], pattern, glob, max(1, min(int(limit or 80), 300)))

    # ------------------------------------------------------------------ writing
    @staticmethod
    def _protected(rel: str) -> bool:
        return any(rel == p or (p.endswith("/") and rel.startswith(p)) for p in PROTECTED)

    def _check_writable(self, rel: str) -> None:
        if self._protected(rel):
            raise DevError(f"{rel} is protected: it runs the auto-updater and the backups, and a broken version "
                           "couldn't be fixed automatically. Ask the user to make this change in the main Claude chat.")

    def write(self, rel: str, content: str) -> dict:
        rel, full = self._path(rel)
        self._check_writable(rel)
        if not isinstance(content, str) or len(content.encode("utf-8")) > MAX_FILE:
            raise DevError("content must be text under 600 KB")
        os.makedirs(os.path.dirname(full), exist_ok=True)
        existed = os.path.exists(full)
        with open(full, "w", encoding="utf-8", newline="\n") as f:
            f.write(content)
        return {"path": rel, "created" if not existed else "updated": True, "lines": content.count("\n") + 1}

    def edit(self, rel: str, old: str, new: str, replace_all: bool = False) -> dict:
        rel, full = self._path(rel)
        self._check_writable(rel)
        if not os.path.isfile(full):
            raise DevError(f"no file '{rel}'")
        with open(full, "r", encoding="utf-8", errors="replace") as f:
            text = f.read()
        n = text.count(old) if old else 0
        if n == 0:
            raise DevError("old_text wasn't found (it must match exactly, including spaces); read the file again")
        if n > 1 and not replace_all:
            raise DevError(f"old_text appears {n} times; include more surrounding text or set replace_all")
        text = text.replace(old, new) if replace_all else text.replace(old, new, 1)
        with open(full, "w", encoding="utf-8", newline="\n") as f:
            f.write(text)
        return {"path": rel, "replaced": n if replace_all else 1}

    def delete(self, rel: str) -> dict:
        rel, full = self._path(rel)
        self._check_writable(rel)
        if not os.path.isfile(full):
            raise DevError(f"no file '{rel}'")
        os.remove(full)
        return {"deleted": rel}

    def diff(self) -> dict:
        status = self._git("status", "--porcelain")
        diff = self._git("diff", "--stat") + "\n" + self._git("diff")
        if len(diff) > 30000:
            diff = diff[:30000] + "\n... (diff cut off)"
        return {"status": status.strip() or "(no changes)", "diff": diff.strip()}

    # ------------------------------------------------------------------ publishing
    def _bump_mod_version(self) -> str | None:
        """Bumps mod.json's patch version when mod/ changed but the version didn't."""
        if not self._git("status", "--porcelain", "--", "mod").strip():
            return None
        path = os.path.join(self.dir, "mod", "mod.json")
        with open(path, encoding="utf-8") as f:
            text = f.read()
        try:
            current = json.loads(text).get("version")
            before = json.loads(self._git("show", "HEAD:mod/mod.json")).get("version")
        except (ValueError, DevError):
            return None
        if current != before:
            return None
        m = re.search(r'"version"\s*:\s*"v(\d+)\.(\d+)\.(\d+)"', text)
        if not m:
            return None
        new = f"v{m.group(1)}.{m.group(2)}.{int(m.group(3)) + 1}"
        text = text[:m.start()] + f'"version": "{new}"' + text[m.end():]
        with open(path, "w", encoding="utf-8", newline="\n") as f:
            f.write(text)
        return new

    def publish(self, message: str) -> dict:
        message = str(message or "").strip()
        if not message:
            raise DevError("give a short commit message saying what changed")
        if not self._git("status", "--porcelain").strip():
            raise DevError("there are no changes to publish")
        for line in self._git("status", "--porcelain").splitlines():
            rel = line[3:].strip().strip('"').split(" -> ")[-1]
            if self._protected(rel):
                raise DevError(f"{rel} is protected and was changed; undo that change first")
        bumped = self._bump_mod_version()
        self._git("add", "-A")
        self._git("-c", "user.name=Build Assistant (Claude)", "-c", "user.email=build-assistant@users.noreply.github.com",
                  "commit", "-q", "-m", message[:2000])
        sha = self._git("rev-parse", "HEAD").strip()
        try:
            self._git("push", "origin", f"HEAD:{self.branch}", timeout=300)
        except DevError as e:
            # most often: GitHub changed meanwhile, or sign-in is needed
            try:
                self._git("pull", "--rebase", "origin", self.branch)
                self._git("push", "origin", f"HEAD:{self.branch}", timeout=300)
                sha = self._git("rev-parse", "HEAD").strip()
            except DevError:
                raise DevError(f"{e}\nThe change is committed locally; if this is a sign-in problem, run "
                               "'gh auth login' then 'gh auth setup-git' (or sign in when Git asks), then publish again.")
        self.last_commit = sha
        out = {"commit": sha, "pushed": True,
               "next": "call source_build_status to wait for the build (about 10 minutes)"}
        if bumped:
            out["mod_version"] = bumped
        return out

    # ------------------------------------------------------------------ builds
    def _api(self, path: str):
        gh = shutil.which("gh")
        if gh:
            try:
                return json.loads(_run([gh, "api", path], timeout=60))
            except (DevError, ValueError):
                pass
        req = urllib.request.Request(f"https://api.github.com/{path}",
                                     headers={"User-Agent": "GDBuildAssistant", "Accept": "application/vnd.github+json"})
        with urllib.request.urlopen(req, timeout=30) as r:
            return json.loads(r.read().decode("utf-8"))

    def _job_errors(self, job_id: int) -> str:
        gh = shutil.which("gh")
        if not gh:
            return ""
        try:
            log = _run([gh, "api", f"repos/{self.repo}/actions/jobs/{job_id}/logs"], timeout=90)
        except DevError:
            return ""
        lines = [l.split("Z ", 1)[-1] for l in log.splitlines()]
        keep = [l for l in lines if re.search(r"\berror\b|error:|Error:|FAILED|AssertionError|Traceback", l)
                and "warning" not in l.lower()]
        seen, out = set(), []
        for l in keep:
            if l not in seen:
                seen.add(l)
                out.append(l[:400])
        return "\n".join(out[:40])

    def build_status(self, commit: str = "", wait: int = 120) -> dict:
        commit = (commit or self.last_commit or self._git("rev-parse", "HEAD").strip())
        deadline = time.time() + max(0, min(int(wait or 0), 150))
        while True:
            runs = self._api(f"repos/{self.repo}/actions/runs?head_sha={commit}&per_page=5").get("workflow_runs", [])
            if runs:
                run = runs[0]
                if run.get("status") == "completed" or time.time() >= deadline:
                    break
            elif time.time() >= deadline:
                return {"commit": commit, "status": "not started yet", "next": "call again in a minute"}
            time.sleep(15)
        jobs = self._api(f"repos/{self.repo}/actions/runs/{run['id']}/jobs").get("jobs", [])
        out = {"commit": commit, "status": run.get("status"), "conclusion": run.get("conclusion"),
               "url": run.get("html_url"),
               "jobs": [{"name": j.get("name"), "status": j.get("status"), "conclusion": j.get("conclusion")} for j in jobs]}
        if run.get("status") != "completed":
            out["next"] = "still building; call again"
            return out
        failed = [j for j in jobs if j.get("conclusion") == "failure"]
        if failed:
            errs = {j.get("name"): self._job_errors(j["id"]) for j in failed}
            out["errors"] = {k: v or "(couldn't read the log: install the GitHub CLI and run 'gh auth login')"
                             for k, v in errs.items()}
            out["next"] = "fix the errors, then source_publish again"
            return out
        if run.get("conclusion") == "success":
            upd = self.get_updater()
            if upd is not None:
                upd.check_now("build finished")
                st = upd.state()
                out["installed"] = bool(st.get("mod_installed"))
                out["next"] = ("The new mod is in the user's mods folder: tell them to restart Geometry Dash to load it."
                               if st.get("mod_installed") else
                               "Published. The helper installs it within a few minutes; the user restarts GD when told.")
        return out

    # ------------------------------------------------------------------ restore
    def restore(self, commit: str, reason: str) -> dict:
        """Puts the repo's files back to `commit` (a version known to work) as a new commit, and pushes it."""
        if not commit:
            raise DevError("no known-good version is recorded yet (one is recorded once an update has started fine)")
        self._git("fetch", "origin", self.branch)
        self._git("reset", "--hard", f"origin/{self.branch}")
        self._git("cat-file", "-e", f"{commit}^{{commit}}")
        for d in ("mod", "helper", "tests"):
            # exactly that version's files: drop newer ones, bring back the old ones
            self._git("rm", "-r", "-q", "--ignore-unmatch", "--", d)
            try:
                self._git("cat-file", "-e", f"{commit}:{d}")
            except DevError:
                continue
            self._git("checkout", commit, "--", d)
        # the updater/backups/dev tools stay as they are now (an old copy could lose these safety nets)
        for p in PROTECTED:
            p = p.rstrip("/")
            try:
                self._git("cat-file", "-e", f"HEAD:{p}")
            except DevError:
                continue
            self._git("checkout", "HEAD", "--", p)
        if not self._git("status", "--porcelain").strip():
            return {"restored": commit, "note": "the files already match that version"}
        self._git("add", "-A")
        self._git("-c", "user.name=Build Assistant (Claude)", "-c", "user.email=build-assistant@users.noreply.github.com",
                  "commit", "-q", "-m", f"Restore the mod to {commit[:10]} ({reason[:200]})")
        self._git("push", "origin", f"HEAD:{self.branch}", timeout=300)
        sha = self._git("rev-parse", "HEAD").strip()
        self.last_commit = sha
        return {"restored_from": commit, "commit": sha, "next": "call source_build_status to wait for the build"}

    # ------------------------------------------------------------------ SDK
    def _ensure_sdk(self) -> list[tuple[str, str]]:
        roots = []
        with self.lock:
            for name, (url, ref, subdirs) in SDK_REPOS.items():
                d = os.path.join(self.sdk_dir, name)
                if not os.path.isdir(os.path.join(d, ".git")):
                    self.log(f"Downloading {name} headers for reference (once)...")
                    os.makedirs(self.sdk_dir, exist_ok=True)
                    _run(["git", "clone", "--depth", "1", "--branch", ref, url, d], timeout=900)
                for sub in subdirs:
                    roots.append((f"{name}/{sub}/", os.path.join(d, *sub.split("/"))))
        return roots

    def sdk_search(self, pattern: str, glob: str = "", limit: int = 60) -> dict:
        return self._search(self._ensure_sdk(), pattern, glob, max(1, min(int(limit or 60), 200)))

    def sdk_read(self, rel: str, offset: int = 1, limit: int = 300) -> dict:
        rel = _norm(rel)
        roots = self._ensure_sdk()
        for label, root in roots:
            if rel.startswith(label):
                full = os.path.join(root, *rel[len(label):].split("/"))
                if os.path.isfile(full):
                    with open(full, "r", encoding="utf-8", errors="replace") as f:
                        lines = f.read().split("\n")
                    offset = max(1, int(offset or 1))
                    limit = max(1, min(int(limit or 300), MAX_READ_LINES))
                    chunk = lines[offset - 1:offset - 1 + limit]
                    return {"path": rel, "total_lines": len(lines),
                            "text": "\n".join(f"{i}\t{l}" for i, l in enumerate(chunk, start=offset))}
        raise DevError(f"no SDK file '{rel}' (paths look like geode/loader/include/Geode/ui/Popup.hpp or "
                       "bindings/bindings/2.2091/GeometryDash.bro)")
