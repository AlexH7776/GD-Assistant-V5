"""Tests helper/updater.py against a local stand-in for the GitHub release."""
import hashlib
import http.server
import json
import os
import sys
import tempfile
import threading
import time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "helper"))
import updater  # noqa: E402


def main():
    root = tempfile.mkdtemp()
    rel = os.path.join(root, "release")
    os.makedirs(rel)
    geode = b"PK fake geode v2"
    exe = b"MZ fake helper v2" + b"\0" * 100
    with open(os.path.join(rel, updater.ASSET_GEODE), "wb") as f:
        f.write(geode)
    with open(os.path.join(rel, updater.ASSET_EXE), "wb") as f:
        f.write(exe)
    info = {"mod_version": "v9.9.9", "helper_version": "9.9.9", "commit": "new", "mod_tree": "m2", "helper_tree": "h2",
            "geode_sha256": hashlib.sha256(geode).hexdigest(), "exe_sha256": hashlib.sha256(exe).hexdigest()}
    with open(os.path.join(rel, updater.ASSET_INFO), "w") as f:
        json.dump(info, f)

    handler = lambda *a, **k: http.server.SimpleHTTPRequestHandler(*a, directory=rel, **k)  # noqa: E731
    http.server.SimpleHTTPRequestHandler.log_message = lambda *a: None
    srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    os.environ["GDBA_UPDATE_BASE"] = f"http://127.0.0.1:{srv.server_address[1]}"

    mods = os.path.join(root, "mods")
    os.makedirs(mods)
    with open(os.path.join(mods, updater.ASSET_GEODE), "wb") as f:
        f.write(b"PK old geode")
    saved = {}
    logs = []
    exits = []

    u = updater.Updater({"auto_update": True}, {"repo": "someone/repo", "commit": "old", "helper_tree": "h1"}, logs.append,
                        save_setting=lambda k, v: saved.__setitem__(k, v), is_busy=lambda: True,
                        shutdown=lambda: exits.append("shutdown"))
    assert u.enabled and u.repo == "someone/repo"

    # the mod reports its folder -> mod file gets replaced
    u.set_mods_dir(mods)               # starts a check in the background
    assert saved["mods_dir"] == mods
    for _ in range(100):
        if u.last_check and not u.lock.locked():
            break
        time.sleep(0.05)
    with open(os.path.join(mods, updater.ASSET_GEODE), "rb") as f:
        assert f.read() == geode
    assert u.state()["mod_installed"] == "v9.9.9", u.state()
    assert not os.path.exists(os.path.join(mods, updater.ASSET_GEODE + ".download"))
    assert saved["installed_mod_tree"] == "m2"

    # up to date -> no re-download
    u.mod_installed = ""
    u.check_now("again")
    assert u.state()["mod_installed"] == "", u.state()

    # helper self-update (pretend we're the frozen exe on Windows)
    fake_exe = os.path.join(root, "BuildAssistantHelper.exe")
    with open(fake_exe, "wb") as f:
        f.write(b"MZ old helper")
    real_exe = sys.executable
    sys.executable = fake_exe
    try:
        u.frozen = True
        u.check_now("helper")
        with open(fake_exe, "rb") as f:
            assert f.read() == exe
        assert os.path.exists(fake_exe + ".old")
        assert u.helper_pending
        u.restart_if_pending()          # busy -> must not restart
        assert not exits
        u._cleanup_old_exe()
        assert not os.path.exists(fake_exe + ".old")
    finally:
        sys.executable = real_exe

    # a rebuild of the same mod source (new .geode hash, same tree) -> left alone
    with open(os.path.join(rel, updater.ASSET_INFO), "w") as f:
        json.dump({**info, "geode_sha256": "1" * 64, "commit": "newer"}, f)
    u.check_now("same tree")
    with open(os.path.join(mods, updater.ASSET_GEODE), "rb") as f:
        assert f.read() == geode
    assert u.state()["error"] == "", u.state()

    # same helper source -> no helper download
    u.helper_pending = False
    u.helper_tree = "h2"
    sys.executable = fake_exe
    try:
        with open(fake_exe, "wb") as f:
            f.write(b"MZ current")
        u.check_now("same helper")
        assert not u.helper_pending
    finally:
        sys.executable = real_exe

    # changed mod source with a bad hash -> nothing replaced
    with open(os.path.join(rel, updater.ASSET_INFO), "w") as f:
        json.dump({**info, "geode_sha256": "0" * 64, "commit": "newest", "mod_tree": "m3"}, f)
    with open(os.path.join(mods, updater.ASSET_GEODE), "wb") as f:
        f.write(b"PK local")
    u.check_now("bad")
    with open(os.path.join(mods, updater.ASSET_GEODE), "rb") as f:
        assert f.read() == b"PK local"
    assert "didn't match" in u.state()["error"], u.state()

    # disabled without a repo
    u2 = updater.Updater({}, {}, logs.append, lambda k, v: None, lambda: False, lambda: None)
    assert not u2.enabled
    srv.shutdown()
    print("UPDATER TESTS PASSED")


if __name__ == "__main__":
    main()
