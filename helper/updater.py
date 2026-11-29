"""
Keeps the helper and the Geode mod up to date from the "latest" release that
the GitHub Actions workflow publishes on your repo (see .github/workflows).

- The mod tells the helper where Geode's mods folder is (POST /hello). When
  the release has a different .geode than the one there, the helper puts the
  new one in place; restart Geometry Dash to load it.
- When running as BuildAssistantHelper.exe, the helper replaces itself with
  the release's exe and restarts (only while Claude isn't working).

Nothing is uploaded anywhere; it only downloads the release files from
https://github.com/<repo>/releases/download/latest/. Turn it off with
"auto_update": false in config.json.
"""
from __future__ import annotations

import hashlib
import json
import os
import subprocess
import sys
import threading
import time
import urllib.request

ASSET_GEODE = "local.gd-build-assistant.geode"
ASSET_EXE = "BuildAssistantHelper.exe"
ASSET_INFO = "version.json"
CHECK_EVERY = 20 * 60  # seconds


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


class Updater:
    def __init__(self, cfg: dict, build_info: dict, log, save_setting, is_busy, shutdown):
        self.cfg = cfg
        self.repo = str(cfg.get("update_repo") or build_info.get("repo") or "").strip().strip("/")
        self.commit = str(build_info.get("commit") or "")
        self.helper_tree = str(build_info.get("helper_tree") or "")  # git tree hash of helper/ this exe was built from
        self.installed_mod_tree = str(cfg.get("installed_mod_tree") or "")
        self.enabled = bool(cfg.get("auto_update", True)) and bool(self.repo)
        self.mods_dir = str(cfg.get("mods_dir") or "")
        self.log = log
        self.save_setting = save_setting
        self.is_busy = is_busy
        self.shutdown = shutdown
        self.lock = threading.Lock()
        self.mod_installed = ""     # version of a mod update installed while GD was running
        self.helper_pending = False
        self.last_error = ""
        self.last_check = 0.0
        self.frozen = bool(getattr(sys, "frozen", False)) and os.name == "nt"

    # ---------------- info for the mod ----------------
    def state(self) -> dict:
        return {"enabled": self.enabled, "repo": self.repo, "mod_installed": self.mod_installed,
                "helper_pending": self.helper_pending, "error": self.last_error}

    # ---------------- startup / background ----------------
    def start(self) -> None:
        self._cleanup_old_exe()
        if not self.enabled:
            if not self.repo:
                self.log("Auto-update is off (no GitHub repo known; set update_repo in config.json).")
            return
        self.log(f"Auto-update is on: watching https://github.com/{self.repo}/releases/tag/latest")
        threading.Thread(target=self._loop, daemon=True).start()

    def _loop(self) -> None:
        while True:
            self.check_now("startup" if not self.last_check else "timer")
            for _ in range(CHECK_EVERY):
                time.sleep(1)
                self.restart_if_pending()

    def set_mods_dir(self, path: str) -> None:
        path = str(path or "").strip()
        if not path or path == self.mods_dir or not os.path.isdir(path):
            return
        self.mods_dir = path
        self.save_setting("mods_dir", path)
        self.log(f"Geode mods folder: {path}")
        if self.enabled:
            threading.Thread(target=self.check_now, args=("mod connected",), daemon=True).start()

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

    def _update_mod(self, info: dict) -> None:
        want = str(info.get("geode_sha256") or "")
        tree = str(info.get("mod_tree") or "")   # changes only when mod/ changes, unlike the .geode's hash
        if not self.mods_dir or not os.path.isdir(self.mods_dir) or not want:
            return
        path = os.path.join(self.mods_dir, ASSET_GEODE)
        try:
            if os.path.exists(path):
                if tree and tree == self.installed_mod_tree:
                    return
                if sha256_file(path) == want:
                    self._remember_mod(tree)
                    return
            data = self._fetch(ASSET_GEODE, 120)
            if hashlib.sha256(data).hexdigest() != want:
                self.last_error = "the downloaded mod file didn't match the release (try again later)"
                return
            tmp = path + ".download"
            with open(tmp, "wb") as f:
                f.write(data)
            os.replace(tmp, path)
            self._remember_mod(tree)
        except PermissionError:
            self.last_error = "couldn't replace the mod file (it's in use); close Geometry Dash and restart the helper"
            return
        except Exception as e:  # noqa: BLE001
            self.last_error = f"mod update failed: {e}"
            return
        self.mod_installed = str(info.get("mod_version") or "new version")
        self.log(f"Installed Build Assistant mod {self.mod_installed}. Restart Geometry Dash to load it.")

    def _remember_mod(self, tree: str) -> None:
        if tree and tree != self.installed_mod_tree:
            self.installed_mod_tree = tree
            self.save_setting("installed_mod_tree", tree)

    def _update_helper(self, info: dict) -> None:
        if not self.frozen or self.helper_pending:
            return
        release_commit = str(info.get("commit") or "")
        want = str(info.get("exe_sha256") or "")
        if not release_commit or not want or release_commit == self.commit:
            return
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
            old = exe + ".old"
            if os.path.exists(old):
                os.remove(old)
            os.replace(exe, old)   # Windows lets a running exe be renamed, not overwritten
            os.replace(new, exe)
        except Exception as e:  # noqa: BLE001
            self.last_error = f"helper update failed: {e}"
            return
        self.helper_pending = True
        self.log(f"Downloaded helper {info.get('helper_version', '')}; restarting as soon as Claude isn't working...")

    def restart_if_pending(self) -> None:
        if not self.helper_pending or self.is_busy():
            return
        self.log("Restarting with the updated helper...")
        try:
            self.shutdown()
        except Exception:  # noqa: BLE001
            pass
        try:
            subprocess.Popen([sys.executable] + sys.argv[1:])
        except OSError as e:
            self.log(f"Couldn't start the updated helper ({e}); please start it again yourself.")
        os._exit(0)

    def _cleanup_old_exe(self) -> None:
        if self.frozen:
            try:
                os.remove(sys.executable + ".old")
            except OSError:
                pass
