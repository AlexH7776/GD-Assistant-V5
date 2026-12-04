"""
Keeps the helper and the Geode mod up to date from the "latest" release that
the GitHub Actions workflow publishes on your repo (see .github/workflows),
and keeps backups so a bad update can be undone.

- The mod tells the helper where Geode's mods folder is (POST /hello). When
  the release has a new version of the mod, the helper backs up the installed
  one and puts the new one in place; restart Geometry Dash to load it.
- Once GD has run an update (the mod says hello), it's marked "known good".
  If an update crashes GD or fails to load instead, the helper puts the newest
  known-good version back by itself and won't install that build again.
- When running as BuildAssistantHelper.exe, the helper replaces itself with the
  release's exe and restarts (only while Claude isn't working). If the new exe
  doesn't start properly, it switches back to the previous one.

Nothing is uploaded anywhere; it only downloads the release files from
https://github.com/<repo>/releases/download/latest/. Turn it off with
"auto_update": false in config.json.
"""
from __future__ import annotations

import glob
import hashlib
import json
import os
import re
import subprocess
import sys
import threading
import time
import urllib.request

ASSET_GEODE = "local.gd-build-assistant.geode"
ASSET_EXE = "BuildAssistantHelper.exe"
ASSET_INFO = "version.json"
MOD_ID = "local.gd-build-assistant"
CHECK_EVERY = 20 * 60   # seconds between update checks
HEALTH_EVERY = 10       # seconds between crash checks after an update
PROBATION = 24 * 3600   # how long after an update a crash in the mod still rolls it back


def read_build_info(path: str) -> dict:
    """build_info.json is written by the workflow and bundled into the exe."""
    try:
        with open(path, "r", encoding="utf-8") as f:
            data = json.load(f)
        return data if isinstance(data, dict) else {}
    except (OSError, ValueError):
        return {}


def sha256_file(path: str) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def crash_mentions_mod(text: str) -> bool:
    """True if a Geode crash log blames this mod (not just lists it among installed mods)."""
    cut = len(text)
    for marker in ("== Installed Mods", "Installed Mods", "== Mods", "== Loaded Mods"):
        i = text.find(marker)
        if i != -1:
            cut = min(cut, i)
    head = text[:cut].lower()
    return "gd-build-assistant" in head


LOAD_FAIL = re.compile(r"(failed|unable) to (load|enable)[^\n]*gd-build-assistant|gd-build-assistant[^\n]*(failed|unable) to (load|enable)",
                       re.IGNORECASE)


class Updater:
    def __init__(self, cfg: dict, build_info: dict, log, save_setting, is_busy, shutdown,
                 backups=None, port: int = 0):
        self.cfg = cfg
        self.repo = str(cfg.get("update_repo") or build_info.get("repo") or "").strip().strip("/")
        self.commit = str(build_info.get("commit") or "")
        self.helper_tree = str(build_info.get("helper_tree") or "")  # git tree hash of helper/ this exe was built from
        self.enabled = bool(cfg.get("auto_update", True)) and bool(self.repo)
        self.mods_dir = str(cfg.get("mods_dir") or "")
        self.installed_mod_tree = str(cfg.get("installed_mod_tree") or "")
        self.installed_mod_version = str(cfg.get("installed_mod_version") or "")
        self.installed_mod_commit = str(cfg.get("installed_mod_commit") or "")
        self.bad_mod_trees: list[str] = [t for t in (cfg.get("bad_mod_trees") or []) if isinstance(t, str)]
        self.pending: dict | None = cfg.get("pending_mod") if isinstance(cfg.get("pending_mod"), dict) else None
        self.running_mod_version = ""
        self.backups = backups
        self.port = int(port or cfg.get("port") or 0)
        self.log = log
        self.save_setting = save_setting
        self.is_busy = is_busy
        self.shutdown = shutdown
        self.lock = threading.Lock()
        self.mod_installed = ""     # version of a mod update installed while GD was running
        self.helper_pending = False
        self.pending_helper_commit = ""
        self.rolled_back: dict | None = None   # last automatic/manual rollback, for the mod and Claude
        self.rollback_for_claude: dict | None = None
        self.last_error = ""
        self.last_check = 0.0
        self.frozen = bool(getattr(sys, "frozen", False)) and os.name == "nt"

    # ---------------- info for the mod ----------------
    def state(self) -> dict:
        return {"enabled": self.enabled, "repo": self.repo, "mod_installed": self.mod_installed,
                "helper_pending": self.helper_pending, "error": self.last_error,
                "rolled_back": self.rolled_back, "installed_version": self.installed_mod_version,
                "paused_builds": len(self.bad_mod_trees)}

    def take_rollback_note(self) -> dict | None:
        """A rollback Claude hasn't been told about yet (it may have caused it)."""
        note, self.rollback_for_claude = self.rollback_for_claude, None
        return note

    # ---------------- startup / background ----------------
    def start(self) -> None:
        if not self.enabled:
            if not self.repo:
                self.log("Auto-update is off (no GitHub repo known; set update_repo in config.json).")
            threading.Thread(target=self._health_loop, daemon=True).start()
            return
        self.log(f"Auto-update is on: watching https://github.com/{self.repo}/releases/tag/latest")
        threading.Thread(target=self._loop, daemon=True).start()

    def _loop(self) -> None:
        while True:
            self.check_now("startup" if not self.last_check else "timer")
            for i in range(CHECK_EVERY):
                time.sleep(1)
                self.restart_if_pending()
                if i % HEALTH_EVERY == 0:
                    self.check_health()

    def _health_loop(self) -> None:
        while True:
            time.sleep(HEALTH_EVERY)
            self.check_health()

    def hello(self, mods_dir: str, mod_version: str = "") -> None:
        """The mod is running (so the installed version works) and says where Geode's mods folder is."""
        mod_version = str(mod_version or "").strip()
        if mod_version:
            self.running_mod_version = mod_version
        path = str(mods_dir or "").strip()
        changed = bool(path and path != self.mods_dir and os.path.isdir(path))
        if changed:
            self.mods_dir = path
            self.save_setting("mods_dir", path)
            self.log(f"Geode mods folder: {path}")
        # back up the running version (it works) before any update replaces it
        if self.lock.acquire(timeout=5):
            try:
                self._mark_running_version_good()
            finally:
                self.lock.release()
        if changed and self.enabled:
            threading.Thread(target=self.check_now, args=("mod connected",), daemon=True).start()

    # older name, used by tests
    def set_mods_dir(self, path: str) -> None:
        self.hello(path)

    def _mark_running_version_good(self) -> None:
        if not self.mods_dir or not self.running_mod_version:
            return
        geode = os.path.join(self.mods_dir, ASSET_GEODE)
        if self.pending and self.pending.get("version") == self.running_mod_version:
            if not self.pending.get("started"):
                self.log(f"Mod {self.running_mod_version} started fine; keeping it as a known-good version.")
                self.pending["started"] = True
                self.save_setting("pending_mod", self.pending)
                self.save_setting("known_good_commit", self.installed_mod_commit)
            if self.backups and os.path.isfile(geode):
                self.backups.save(geode, self.running_mod_version, self.installed_mod_tree, self.installed_mod_commit,
                                  known_good=True)
            return
        if self.backups and os.path.isfile(geode) and not self.pending:
            if not self.installed_mod_version:
                self.installed_mod_version = self.running_mod_version
                self.save_setting("installed_mod_version", self.installed_mod_version)
            if self.installed_mod_version == self.running_mod_version:
                tree = self.installed_mod_tree or f"manual-{self.running_mod_version}"
                self.backups.save(geode, self.running_mod_version, tree, self.installed_mod_commit, known_good=True)

    # ---------------- checking ----------------
    def _url(self, name: str) -> str:
        base = os.environ.get("GDBA_UPDATE_BASE") or f"https://github.com/{self.repo}/releases/download/latest"
        return f"{base.rstrip('/')}/{name}"

    def _fetch(self, name: str, timeout: float) -> bytes:
        req = urllib.request.Request(self._url(name), headers={"User-Agent": "GDBuildAssistant-updater",
                                                               "Cache-Control": "no-cache"})
        with urllib.request.urlopen(req, timeout=timeout) as r:
            return r.read()

    def check_now(self, reason: str = "") -> None:
        if not self.enabled or not self.lock.acquire(blocking=False):
            return
        try:
            self.last_check = time.time()
            try:
                info = json.loads(self._fetch(ASSET_INFO, 20).decode("utf-8"))
            except Exception as e:  # noqa: BLE001
                self.last_error = f"couldn't check for updates: {e}"
                return
            self.last_error = ""
            self._update_mod(info)
            self._update_helper(info)
        finally:
            self.lock.release()
        self.restart_if_pending()

    def _remember_install(self, tree: str, version: str, commit: str) -> None:
        self.installed_mod_tree, self.installed_mod_version, self.installed_mod_commit = tree, version, commit
        self.save_setting("installed_mod_tree", tree)
        self.save_setting("installed_mod_version", version)
        self.save_setting("installed_mod_commit", commit)

    def _update_mod(self, info: dict) -> None:
        want = str(info.get("geode_sha256") or "")
        tree = str(info.get("mod_tree") or "")   # changes only when mod/ changes, unlike the .geode's hash
        version = str(info.get("mod_version") or "")
        commit = str(info.get("commit") or "")
        if not self.mods_dir or not os.path.isdir(self.mods_dir) or not want:
            return
        if tree and tree in self.bad_mod_trees:
            return   # this build crashed or was rolled back: wait for a newer one
        path = os.path.join(self.mods_dir, ASSET_GEODE)
        try:
            if os.path.exists(path):
                if tree and tree == self.installed_mod_tree:
                    return
                if sha256_file(path) == want:
                    self._remember_install(tree, version, commit)
                    return
            data = self._fetch(ASSET_GEODE, 120)
            if hashlib.sha256(data).hexdigest() != want:
                self.last_error = "the downloaded mod file didn't match the release (try again later)"
                return
            if self.backups and os.path.exists(path):
                old_tree = self.installed_mod_tree or f"manual-{self.installed_mod_version or self.running_mod_version or 'unknown'}"
                self.backups.save(path, self.installed_mod_version or self.running_mod_version, old_tree,
                                  self.installed_mod_commit)
            tmp = path + ".download"
            with open(tmp, "wb") as f:
                f.write(data)
            os.replace(tmp, path)
        except PermissionError:
            self.last_error = "couldn't replace the mod file (it's in use); close Geometry Dash and restart the helper"
            return
        except Exception as e:  # noqa: BLE001
            self.last_error = f"mod update failed: {e}"
            return
        self._remember_install(tree, version, commit)
        self.pending = {"tree": tree, "version": version, "commit": commit, "at": time.time()}
        self.save_setting("pending_mod", self.pending)
        self.mod_installed = version or "new version"
        self.log(f"Installed Build Assistant mod {self.mod_installed}. Restart Geometry Dash to load it.")

    # ---------------- crash checks + rollback ----------------
    def _geode_dir(self) -> str:
        return os.path.dirname(os.path.normpath(self.mods_dir)) if self.mods_dir else ""

    def _problem_since(self, since: float) -> str:
        gdir = self._geode_dir()
        if not gdir:
            return ""
        for path in sorted(glob.glob(os.path.join(gdir, "crashlogs", "*"))):
            try:
                if os.path.getmtime(path) <= since:
                    continue
                with open(path, "r", encoding="utf-8", errors="replace") as f:
                    text = f.read(400_000)
            except OSError:
                continue
            if crash_mentions_mod(text):
                lines = [l.strip() for l in text.splitlines() if l.strip()][:40]
                return "Geometry Dash crashed in the mod. Crash log start:\n" + "\n".join(lines)
        for path in sorted(glob.glob(os.path.join(gdir, "logs", "*.log"))):
            try:
                if os.path.getmtime(path) <= since:
                    continue
                with open(path, "r", encoding="utf-8", errors="replace") as f:
                    text = f.read(2_000_000)
            except OSError:
                continue
            m = LOAD_FAIL.search(text)
            if m:
                start = text.rfind("\n", 0, m.start()) + 1
                end = text.find("\n", m.end())
                return "Geode couldn't load the mod: " + text[start:end if end != -1 else None].strip()[:600]
        return ""

    def check_health(self) -> None:
        p = self.pending
        if not p or not self.mods_dir:
            return
        if time.time() - float(p.get("at") or 0) > PROBATION:
            self.pending = None
            self.save_setting("pending_mod", None)
            return
        problem = self._problem_since(float(p.get("at") or 0))
        if problem:
            self.roll_back(reason=problem, automatic=True)

    def roll_back(self, reason: str, automatic: bool, entry: dict | None = None) -> dict:
        """Puts a backed-up mod version back (default: the newest known-good one)."""
        if not self.backups or not self.mods_dir:
            raise RuntimeError("no backups or mods folder known yet")
        bad_tree = (self.pending or {}).get("tree") or self.installed_mod_tree
        bad_version = (self.pending or {}).get("version") or self.installed_mod_version
        bad_commit = (self.pending or {}).get("commit") or self.installed_mod_commit
        if entry is None:
            entry = self.backups.newest_good(exclude_tree=bad_tree)
        if entry is None:
            self.last_error = "an update failed, but there's no known-good backup to go back to"
            self.log(self.last_error)
            raise RuntimeError(self.last_error)
        self.backups.restore_to(entry, os.path.join(self.mods_dir, ASSET_GEODE))
        if bad_tree and bad_tree != entry.get("tree"):
            self.backups.mark_bad(bad_tree)
        if bad_tree and bad_tree != entry.get("tree") and bad_tree not in self.bad_mod_trees:
            self.bad_mod_trees.append(bad_tree)
            self.save_setting("bad_mod_trees", self.bad_mod_trees)
        self._remember_install(str(entry.get("tree") or ""), str(entry.get("version") or ""), str(entry.get("commit") or ""))
        self.pending = None
        self.save_setting("pending_mod", None)
        self.mod_installed = ""
        info = {"from": bad_version, "from_commit": bad_commit, "to": entry.get("version"), "to_commit": entry.get("commit"),
                "automatic": automatic, "reason": reason[:3000], "at": int(time.time())}
        self.rolled_back = info
        self.rollback_for_claude = info
        self.log(f"Rolled the mod back from {bad_version} to {entry.get('version')}: {reason.splitlines()[0][:200]}")
        return info

    def resume(self) -> None:
        """Allows builds that were rolled back to be installed again."""
        self.bad_mod_trees = []
        self.save_setting("bad_mod_trees", [])
        threading.Thread(target=self.check_now, args=("resume",), daemon=True).start()

    # ---------------- the helper itself ----------------
    def _update_helper(self, info: dict) -> None:
        if not self.frozen or self.helper_pending:
            return
        release_commit = str(info.get("commit") or "")
        want = str(info.get("exe_sha256") or "")
        if not release_commit or not want or release_commit == self.commit:
            return
        if release_commit == str(self.cfg.get("bad_helper_commit") or ""):
            return   # this build didn't start last time
        tree = str(info.get("helper_tree") or "")
        if tree and self.helper_tree and tree == self.helper_tree:
            return  # only the mod (or docs) changed
        exe = sys.executable
        try:
            if sha256_file(exe) == want:
                return
            data = self._fetch(ASSET_EXE, 300)
            if hashlib.sha256(data).hexdigest() != want or not data.startswith(b"MZ"):
                self.last_error = "the downloaded helper didn't match the release (try again later)"
                return
            new = exe + ".new"
            with open(new, "wb") as f:
                f.write(data)
            prev = exe + ".previous"
            if os.path.exists(prev):
                os.remove(prev)
            os.replace(exe, prev)   # Windows lets a running exe be renamed, not overwritten
            os.replace(new, exe)
        except Exception as e:  # noqa: BLE001
            self.last_error = f"helper update failed: {e}"
            return
        self.helper_pending = True
        self.pending_helper_commit = release_commit
        self.log(f"Downloaded helper {info.get('helper_version', '')}; restarting as soon as Claude isn't working...")

    def _wait_healthy(self, child, seconds: float) -> bool:
        deadline = time.time() + seconds
        url = f"http://127.0.0.1:{self.port}/status"
        while time.time() < deadline:
            if child.poll() is not None:
                return False
            try:
                req = urllib.request.Request(url, headers={"X-Claude-GD": "1"})
                with urllib.request.urlopen(req, timeout=3) as r:
                    if r.status == 200:
                        return True
            except Exception:  # noqa: BLE001
                pass
            time.sleep(1)
        return False

    def restart_if_pending(self) -> None:
        if not self.helper_pending or self.is_busy():
            return
        self.helper_pending = False
        self.log("Restarting with the updated helper...")
        try:
            self.shutdown()
        except Exception:  # noqa: BLE001
            pass
        exe = sys.executable
        child = None
        try:
            child = subprocess.Popen([exe] + sys.argv[1:])
        except OSError as e:
            self.log(f"Couldn't start the updated helper ({e}).")
        if child is not None and (not self.port or self._wait_healthy(child, 45)):
            os._exit(0)
        # the new helper didn't come up: switch back to the previous one
        self.log("The updated helper didn't start properly; going back to the previous version.")
        try:
            if child is not None and child.poll() is None:
                child.kill()
        except OSError:
            pass
        try:
            if os.path.exists(exe + ".previous"):
                bad = exe + ".bad"
                if os.path.exists(bad):
                    os.remove(bad)
                os.replace(exe, bad)
                os.replace(exe + ".previous", exe)
            self.save_setting("bad_helper_commit", self.pending_helper_commit)
            subprocess.Popen([exe] + sys.argv[1:])
        except OSError as e:
            self.log(f"Couldn't switch back ({e}); start BuildAssistantHelper.exe again yourself.")
        os._exit(0)
