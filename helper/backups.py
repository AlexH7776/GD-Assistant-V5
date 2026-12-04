"""
Backups of the mod (.geode files), so a bad update can be undone.

- Before the updater replaces the mod, the version that's installed is copied here.
- Once Geometry Dash has run a version (the mod says hello), it's marked "known good".
- If an update crashes GD or fails to load, the updater puts the newest known-good
  version back automatically (see Updater.check_health).
- You can also restore any saved version yourself: the mod's Tools > Versions
  button, or type "versions" / "rollback 2" in the helper's window.

Files live in %LOCALAPPDATA%\\GDBuildAssistant\\backups\\mod (the newest 8 are kept,
plus the newest known-good one).
"""
from __future__ import annotations

import json
import os
import shutil
import threading
import time

KEEP = 8


class Backups:
    def __init__(self, appdir: str, log):
        self.dir = os.path.join(appdir, "backups", "mod")
        self.index_path = os.path.join(self.dir, "index.json")
        self.log = log
        self.lock = threading.Lock()
        self.entries: list[dict] = []
        self._load()

    def _load(self) -> None:
        try:
            with open(self.index_path, "r", encoding="utf-8") as f:
                data = json.load(f)
            self.entries = [e for e in data if isinstance(e, dict) and os.path.exists(os.path.join(self.dir, e.get("file", "")))]
        except (OSError, ValueError):
            self.entries = []

    def _save(self) -> None:
        os.makedirs(self.dir, exist_ok=True)
        tmp = self.index_path + ".tmp"
        with open(tmp, "w", encoding="utf-8") as f:
            json.dump(self.entries, f, indent=1)
        os.replace(tmp, self.index_path)

    def _prune(self) -> None:
        newest_good = next((e for e in reversed(self.entries) if e.get("known_good")), None)
        while len(self.entries) > KEEP:
            victim = next((e for e in self.entries if e is not newest_good), None)
            if victim is None:
                break
            self.entries.remove(victim)
            try:
                os.remove(os.path.join(self.dir, victim["file"]))
            except OSError:
                pass

    def find(self, tree: str) -> dict | None:
        return next((e for e in reversed(self.entries) if tree and e.get("tree") == tree), None)

    def save(self, src: str, version: str, tree: str, commit: str, known_good: bool = False) -> dict | None:
        """Copies an installed .geode into the backups (once per mod version)."""
        if not os.path.isfile(src):
            return None
        with self.lock:
            existing = self.find(tree) if tree else None
            if existing:
                if known_good and not existing.get("known_good"):
                    existing["known_good"] = True
                    self._save()
                return existing
            os.makedirs(self.dir, exist_ok=True)
            stamp = time.strftime("%Y%m%d-%H%M%S")
            name = f"{stamp}-{(version or 'unknown').replace('/', '_')}-{(tree or 'x')[:8]}.geode"
            shutil.copy2(src, os.path.join(self.dir, name))
            entry = {"file": name, "version": version or "unknown", "tree": tree, "commit": commit,
                     "saved_at": int(time.time()), "known_good": bool(known_good)}
            self.entries.append(entry)
            self._prune()
            self._save()
            self.log(f"Backed up mod {entry['version']}.")
            return entry

    def mark_good(self, tree: str) -> None:
        with self.lock:
            e = self.find(tree)
            if e and not e.get("known_good"):
                e["known_good"] = True
                self._save()

    def mark_bad(self, tree: str) -> None:
        with self.lock:
            e = self.find(tree)
            if e and e.get("known_good"):
                e["known_good"] = False
                self._save()

    def newest_good(self, exclude_tree: str = "") -> dict | None:
        return next((e for e in reversed(self.entries) if e.get("known_good") and e.get("tree") != exclude_tree), None)

    def listing(self) -> list[dict]:
        out = []
        for i, e in enumerate(reversed(self.entries), start=1):
            out.append({"n": i, "version": e.get("version"), "known_good": bool(e.get("known_good")),
                        "saved_at": time.strftime("%Y-%m-%d %H:%M", time.localtime(e.get("saved_at", 0))),
                        "commit": (e.get("commit") or "")[:10], "file": e["file"]})
        return out

    def by_number(self, n: int) -> dict | None:
        items = list(reversed(self.entries))
        return items[n - 1] if 1 <= n <= len(items) else None

    def by_file(self, name: str) -> dict | None:
        return next((e for e in self.entries if e.get("file") == name), None)

    def restore_to(self, entry: dict, dest: str) -> None:
        src = os.path.join(self.dir, entry["file"])
        tmp = dest + ".restore"
        shutil.copy2(src, tmp)
        os.replace(tmp, dest)
