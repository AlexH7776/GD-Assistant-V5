"""Tests helper/devtools.py (Claude changing the mod) against a local git repo standing in for GitHub."""
import os
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "helper"))
import devtools  # noqa: E402


def git(*args, cwd=None):
    return subprocess.run(["git", "-c", "user.name=t", "-c", "user.email=t@t", "-c", "init.defaultBranch=main", *args],
                          cwd=cwd, check=True, capture_output=True, text=True).stdout


def main():
    root = tempfile.mkdtemp()
    # like a PC where Git was never set up: no global name/email
    empty = os.path.join(root, "empty-gitconfig")
    open(empty, "w").close()
    os.environ["GIT_CONFIG_GLOBAL"] = empty
    os.environ["GIT_CONFIG_NOSYSTEM"] = "1"
    origin = os.path.join(root, "origin.git")
    git("init", "-q", "--bare", "-b", "main", origin)
    seed = os.path.join(root, "seed")
    git("clone", "-q", origin, seed)
    os.makedirs(os.path.join(seed, "mod", "src"))
    os.makedirs(os.path.join(seed, "helper"))
    with open(os.path.join(seed, "mod", "mod.json"), "w") as f:
        f.write('{\n\t"geode": "6.0.0",\n\t"version": "v2.4.0",\n\t"id": "local.gd-build-assistant"\n}\n')
    with open(os.path.join(seed, "mod", "src", "main.cpp"), "w") as f:
        f.write("int main() {\n    return 0;\n}\n")
    with open(os.path.join(seed, "helper", "updater.py"), "w") as f:
        f.write("# updater\n")
    git("add", "-A", cwd=seed)
    git("-c", "user.name=t", "-c", "user.email=t@t", "commit", "-q", "-m", "init", cwd=seed)
    git("push", "-q", "origin", "main", cwd=seed)
    good = git("rev-parse", "HEAD", cwd=seed).strip()

    logs = []
    dev = devtools.Dev({"source_remote": origin}, os.path.join(root, "app"), logs.append, "someone/repo")
    ok, why = dev.available()
    assert ok, why
    dev.ensure("job1")
    assert os.path.isfile(os.path.join(dev.dir, "mod", "src", "main.cpp"))

    # reading
    files = [f["path"] for f in dev.files()["files"]]
    assert "mod/src/main.cpp" in files and not any(p.startswith(".git") for p in files), files
    assert [f["path"] for f in dev.files("mod", "*.cpp")["files"]] == ["mod/src/main.cpp"]
    r = dev.read("mod/src/main.cpp", 2, 1)
    assert r["text"] == "2\t    return 0;" and r["total_lines"] == 4, r
    assert dev.search(r"return \d")["matches"] == ["mod/src/main.cpp:2:     return 0;"]

    # paths can't escape the repo
    for bad in ("../x", "/etc/passwd", "C:/x", ".git/config", "mod/../../x"):
        try:
            dev.read(bad)
            raise SystemExit(f"{bad} should be refused")
        except devtools.DevError:
            pass

    # protected files
    try:
        dev.edit("helper/updater.py", "# updater", "# broken")
        raise SystemExit("protected file was editable")
    except devtools.DevError as e:
        assert "protected" in str(e)
    try:
        dev.write(".github/workflows/build.yml", "x")
        raise SystemExit("workflow was writable")
    except devtools.DevError as e:
        assert "protected" in str(e)

    # editing
    dev.edit("mod/src/main.cpp", "return 0;", "return 1;")
    try:
        dev.edit("mod/src/main.cpp", "nope", "x")
        raise SystemExit("missing text should fail")
    except devtools.DevError as e:
        assert "wasn't found" in str(e)
    dev.write("mod/src/New.cpp", "// new file\n")
    d = dev.diff()
    assert "return 1;" in d["diff"] and "New.cpp" in d["status"], d

    # publishing: commits, bumps the mod version, pushes
    res = dev.publish("Make main return 1")
    assert res["pushed"] and res["mod_version"] == "v2.4.1", res
    assert git("log", "-1", "--format=%s %an", "main", cwd=origin).strip() == "Make main return 1 Build Assistant (Claude)"
    assert '"version": "v2.4.1"' in git("show", "main:mod/mod.json", cwd=origin)
    try:
        dev.publish("nothing")
        raise SystemExit("publishing nothing should fail")
    except devtools.DevError as e:
        assert "no changes" in str(e)

    # an explicit version bump isn't bumped again
    with open(os.path.join(dev.dir, "mod", "mod.json")) as f:
        text = f.read()
    dev.write("mod/mod.json", text.replace("v2.4.1", "v2.5.0"))
    dev.edit("mod/src/main.cpp", "return 1;", "return 2;")
    res = dev.publish("Bigger change")
    assert "mod_version" not in res and '"version": "v2.5.0"' in git("show", "main:mod/mod.json", cwd=origin)

    # someone else pushed meanwhile: publish rebases and still works
    git("pull", "-q", "origin", "main", cwd=seed)
    with open(os.path.join(seed, "README.md"), "w") as f:
        f.write("hi\n")
    git("add", "-A", cwd=seed)
    git("-c", "user.name=t", "-c", "user.email=t@t", "commit", "-q", "-m", "readme", cwd=seed)
    git("push", "-q", "origin", "main", cwd=seed)
    dev.edit("mod/src/main.cpp", "return 2;", "return 3;")
    dev.publish("After someone else pushed")
    assert "return 3;" in git("show", "main:mod/src/main.cpp", cwd=origin)
    assert "README.md" in git("ls-tree", "--name-only", "main", cwd=origin)

    # a new message syncs a clean clone with GitHub
    git("pull", "-q", "origin", "main", cwd=seed)
    with open(os.path.join(seed, "mod", "src", "Other.cpp"), "w") as f:
        f.write("// from GitHub\n")
    git("add", "-A", cwd=seed)
    git("-c", "user.name=t", "-c", "user.email=t@t", "commit", "-q", "-m", "other", cwd=seed)
    git("push", "-q", "origin", "main", cwd=seed)
    dev.ensure("job2")
    assert os.path.isfile(os.path.join(dev.dir, "mod", "src", "Other.cpp"))

    # restore keeps the protected files as they are now
    with open(os.path.join(seed, "helper", "updater.py"), "w") as f:
        f.write("# updater v2 (newer than the known-good commit)\n")
    git("pull", "-q", "origin", "main", cwd=seed)
    git("add", "-A", cwd=seed)
    git("-c", "user.name=t", "-c", "user.email=t@t", "commit", "-q", "-m", "updater v2", cwd=seed)
    git("push", "-q", "origin", "main", cwd=seed)

    # restore: back to the known-good commit's mod/helper/tests, as a new commit
    res = dev.restore(good, "the last change crashed GD")
    main_cpp = git("show", "main:mod/src/main.cpp", cwd=origin)
    assert "return 0;" in main_cpp, main_cpp
    assert "New.cpp" not in git("ls-tree", "-r", "--name-only", "main", cwd=origin)
    assert "README.md" in git("ls-tree", "--name-only", "main", cwd=origin), "files outside mod/helper/tests stay"
    assert git("log", "-1", "--format=%s", "main", cwd=origin).startswith("Restore the mod to")
    assert "updater v2" in git("show", "main:helper/updater.py", cwd=origin), "protected files must not be rolled back"

    # turned off in the config
    off = devtools.Dev({"allow_self_modify": False}, os.path.join(root, "app3"), logs.append, "someone/repo")
    assert not off.available()[0]
    print("DEVTOOLS TESTS PASSED")


if __name__ == "__main__":
    main()
