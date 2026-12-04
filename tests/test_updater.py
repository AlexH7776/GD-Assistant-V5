"""Tests helper/updater.py + helper/backups.py against a local stand-in for the GitHub release."""
import hashlib
import http.server
import json
import os
import sys
import tempfile
import threading
import time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "helper"))
import backups  # noqa: E402
import updater  # noqa: E402


class Release:
    """Serves a fake 'latest' release from a folder."""

    def __init__(self, root):
        self.dir = os.path.join(root, "release")
        os.makedirs(self.dir)
        handler = lambda *a, **k: http.server.SimpleHTTPRequestHandler(*a, directory=self.dir, **k)  # noqa: E731
        http.server.SimpleHTTPRequestHandler.log_message = lambda *a: None
        self.srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
        threading.Thread(target=self.srv.serve_forever, daemon=True).start()
        os.environ["GDBA_UPDATE_BASE"] = f"http://127.0.0.1:{self.srv.server_address[1]}"

    def publish(self, geode: bytes, version: str, tree: str, commit: str, exe: bytes = b"MZ exe", helper_tree: str = "h1"):
        with open(os.path.join(self.dir, updater.ASSET_GEODE), "wb") as f:
            f.write(geode)
        with open(os.path.join(self.dir, updater.ASSET_EXE), "wb") as f:
            f.write(exe)
        info = {"mod_version": version, "helper_version": "9.9.9", "commit": commit, "mod_tree": tree,
                "helper_tree": helper_tree, "geode_sha256": hashlib.sha256(geode).hexdigest(),
                "exe_sha256": hashlib.sha256(exe).hexdigest()}
        with open(os.path.join(self.dir, updater.ASSET_INFO), "w") as f:
            json.dump(info, f)
        return info


def read(path):
    with open(path, "rb") as f:
        return f.read()


def make(root, cfg=None, build=None, busy=lambda: True, exits=None):
    saved = {}
    logs = []
    app = os.path.join(root, "app")
    os.makedirs(app, exist_ok=True)
    cfg = dict(cfg or {"auto_update": True})

    def save(k, v):
        saved[k] = v
        cfg[k] = v

    u = updater.Updater(cfg, build or {"repo": "someone/repo", "commit": "c0", "helper_tree": "h1"}, logs.append,
                        save_setting=save, is_busy=busy, shutdown=lambda: (exits or []).append("shutdown"),
                        backups=backups.Backups(app, logs.append))
    return u, saved, logs, cfg


def wait_idle(u):
    for _ in range(100):
        if u.last_check and not u.lock.locked():
            return
        time.sleep(0.05)


def main():
    root = tempfile.mkdtemp()
    rel = Release(root)
    gd = os.path.join(root, "GD", "geode")
    mods = os.path.join(gd, "mods")
    os.makedirs(mods)
    os.makedirs(os.path.join(gd, "crashlogs"))
    os.makedirs(os.path.join(gd, "logs"))
    geode_path = os.path.join(mods, updater.ASSET_GEODE)
    with open(geode_path, "wb") as f:
        f.write(b"PK v1 (installed by hand)")

    rel.publish(b"PK v2", "v2.0.0", "m2", "c2")
    u, saved, logs, cfg = make(root)
    assert u.enabled and u.repo == "someone/repo"

    # 1. the mod says hello (v1 runs fine): v1 becomes a known-good backup; then v2 is installed
    u.hello(mods, "v1.0.0")
    wait_idle(u)
    assert saved["mods_dir"] == mods
    assert read(geode_path) == b"PK v2"
    assert u.state()["mod_installed"] == "v2.0.0", u.state()
    assert saved["installed_mod_tree"] == "m2" and saved["installed_mod_version"] == "v2.0.0"
    assert u.pending and u.pending["version"] == "v2.0.0"
    lst = u.backups.listing()
    assert len(lst) == 1 and lst[0]["version"] == "v1.0.0" and lst[0]["known_good"], lst

    # same tree again -> nothing happens
    u.mod_installed = ""
    u.check_now("again")
    assert u.state()["mod_installed"] == ""

    # 2. GD starts with v2 (hello v2) -> v2 is known good too, but stays on probation
    u.hello(mods, "v2.0.0")
    assert u.pending and u.pending.get("started")
    assert [b["version"] for b in u.backups.listing()] == ["v2.0.0", "v1.0.0"]

    # 3. v3 arrives, GD crashes in the mod -> automatic rollback to v2, v3's build is skipped from now on
    rel.publish(b"PK v3", "v3.0.0", "m3", "c3")
    u.check_now("v3")
    assert read(geode_path) == b"PK v3" and u.pending["version"] == "v3.0.0"
    time.sleep(0.05)
    # a crash log that only lists the mod among installed mods doesn't count
    with open(os.path.join(gd, "crashlogs", "crash-1.log"), "w") as f:
        f.write("== Exception Information ==\nFaulty Module: GeometryDash.exe\n== Installed Mods ==\nlocal.gd-build-assistant v3.0.0\n")
    u.check_health()
    assert read(geode_path) == b"PK v3", "a crash that isn't ours must not roll back"
    with open(os.path.join(gd, "crashlogs", "crash-2.log"), "w") as f:
        f.write("== Exception Information ==\nFaulty Module: local.gd-build-assistant.dll\n"
                "- local.gd-build-assistant.dll+0x1234 (cgd::ChatPopup::refresh)\n== Installed Mods ==\n")
    u.check_health()
    assert read(geode_path) == b"PK v2", "should have rolled back to v2"
    rb = u.state()["rolled_back"]
    assert rb["from"] == "v3.0.0" and rb["to"] == "v2.0.0" and rb["automatic"] and "crashed" in rb["reason"], rb
    assert saved["bad_mod_trees"] == ["m3"] and u.pending is None
    note = u.take_rollback_note()
    assert note and note["from_commit"] == "c3" and u.take_rollback_note() is None
    u.check_now("bad build still published")
    assert read(geode_path) == b"PK v2", "a rolled-back build must not be reinstalled"

    # 4. a fixed build (new tree) installs; a load failure in Geode's log rolls it back too
    rel.publish(b"PK v4", "v4.0.0", "m4", "c4")
    u.check_now("v4")
    assert read(geode_path) == b"PK v4"
    time.sleep(0.05)
    with open(os.path.join(gd, "logs", "geode-1.log"), "w") as f:
        f.write("[Geode] Loading local.gd-build-assistant\n[Geode] Failed to load local.gd-build-assistant: missing symbol\n")
    u.check_health()
    assert read(geode_path) == b"PK v2" and u.state()["rolled_back"]["from"] == "v4.0.0"
    assert "Failed to load" in u.state()["rolled_back"]["reason"]

    # 5. manual restore of a specific backup, then resume allows skipped builds again
    v1 = next(b for b in u.backups.listing() if b["version"] == "v1.0.0")
    entry = u.backups.by_file(v1["file"])
    info = u.roll_back("restored by the user", automatic=False, entry=entry)
    assert read(geode_path) == b"PK v1 (installed by hand)" and info["to"] == "v1.0.0" and not info["automatic"]
    u.resume()
    wait_idle(u)
    time.sleep(0.3)
    assert read(geode_path) == b"PK v4", "resume should reinstall the latest build"

    # 6. bad download hash -> nothing replaced
    with open(os.path.join(rel.dir, updater.ASSET_INFO)) as f:
        bad = json.load(f)
    bad.update({"geode_sha256": "0" * 64, "mod_tree": "m5"})
    with open(os.path.join(rel.dir, updater.ASSET_INFO), "w") as f:
        json.dump(bad, f)
    u.check_now("bad hash")
    assert read(geode_path) == b"PK v4" and "didn't match" in u.state()["error"]

    # 7. backups keep at most KEEP files plus the newest known-good one
    b = backups.Backups(os.path.join(root, "app2"), logs.append)
    src = os.path.join(root, "src.geode")
    for i in range(backups.KEEP + 4):
        with open(src, "wb") as f:
            f.write(b"x%d" % i)
        b.save(src, f"v{i}", f"t{i}", f"c{i}", known_good=(i == 0))
    assert len(b.listing()) == backups.KEEP
    assert any(e["version"] == "v0" for e in b.listing()), "the known-good one must be kept"

    # 8. helper self-update: swaps the exe, keeps the previous one, restarts only when idle
    rel.publish(b"PK v4", "v4.0.0", "m4", "c9", exe=b"MZ new helper" + b"\0" * 64, helper_tree="h2")
    fake_exe = os.path.join(root, "BuildAssistantHelper.exe")
    with open(fake_exe, "wb") as f:
        f.write(b"MZ old helper")
    real_exe = sys.executable
    sys.executable = fake_exe
    exits = []
    try:
        u2, saved2, _, _ = make(root, build={"repo": "someone/repo", "commit": "c0", "helper_tree": "h1"}, exits=exits)
        u2.frozen = True
        u2.check_now("helper")
        assert read(fake_exe).startswith(b"MZ new helper")
        assert read(fake_exe + ".previous") == b"MZ old helper"
        assert u2.helper_pending and u2.pending_helper_commit == "c9"
        u2.restart_if_pending()          # busy -> must not restart
        assert not exits
        # a build whose helper didn't start before is skipped
        u3, _, _, _ = make(root, cfg={"auto_update": True, "bad_helper_commit": "c9"})
        u3.frozen = True
        with open(fake_exe, "wb") as f:
            f.write(b"MZ old helper")
        u3.check_now("bad helper")
        assert not u3.helper_pending and read(fake_exe) == b"MZ old helper"
        # same helper source -> no download
        u4, _, _, _ = make(root, build={"repo": "someone/repo", "commit": "c0", "helper_tree": "h2"})
        u4.frozen = True
        u4.check_now("same tree")
        assert not u4.helper_pending
    finally:
        sys.executable = real_exe

    # 9. crash log heuristics
    assert updater.crash_mentions_mod("Faulty Mod: local.gd-build-assistant\n== Installed Mods ==\n")
    assert not updater.crash_mentions_mod("Faulty Mod: some.other\n== Installed Mods ==\nlocal.gd-build-assistant\n")

    # disabled without a repo
    u5 = updater.Updater({}, {}, logs.append, lambda k, v: None, lambda: False, lambda: None)
    assert not u5.enabled
    rel.srv.shutdown()
    print("UPDATER TESTS PASSED")


if __name__ == "__main__":
    main()
