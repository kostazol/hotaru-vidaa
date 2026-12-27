"""vidaa/deps_state.py - bind staged ARM dependencies to the fork's current build inputs."""

import argparse
import hashlib
import json
import os
import re
from pathlib import Path
import subprocess
import sys
import tempfile


ROOT = Path(__file__).resolve().parents[1]
STAMP = "deps-state.json"
OUTPUTS = ("include", "lib", "licenses", "link.txt", "work-dir")


def build_key(root):
    # Read the index, including upgrades staged for testing before their commit.
    entry = subprocess.check_output(
        ["git", "-C", root, "ls-files", "--stage", "--", "chiaki-ng"], text=True
    ).split()
    if len(entry) != 4 or entry[0] != "160000" or entry[2:] != ["0", "chiaki-ng"]:
        raise ValueError("Expected one resolved chiaki-ng gitlink in the index")
    digest = hashlib.sha256(entry[1].encode("ascii"))
    for name in ("deps.lock", "deps.sh", "deps_state.py"):
        digest.update(hashlib.sha256((root / "vidaa" / name).read_bytes()).digest())
    directory = root / "vidaa/patches/chiaki"
    patches = sorted(directory.glob("*.patch"))
    if directory.is_symlink() or not patches:
        raise ValueError("Missing local chiaki patch series")
    for patch in patches:
        if patch.is_symlink() or not re.fullmatch(r"[0-9]{2}-[a-z0-9-]+\.patch", patch.name):
            raise ValueError(f"Unexpected chiaki patch: {patch.name}")
        digest.update(patch.name.encode("ascii") + b"\0")
        digest.update(hashlib.sha256(patch.read_bytes()).digest())
    return digest.hexdigest()


def inventory(folder):
    hashes = {}
    for name in OUTPUTS:
        item = folder / name
        if item.is_symlink():
            raise ValueError(f"Unexpected symlink in dependencies: {name}")
        files = item.rglob("*") if item.is_dir() else [item]
        for path in files:
            relative = path.relative_to(folder).as_posix()
            if path.is_symlink():
                raise ValueError(f"Unexpected symlink in dependencies: {relative}")
            # build.sh stages this independently after the dependency build.
            if path.is_dir() or relative == "licenses/boost.txt":
                continue
            hashes[relative] = hashlib.sha256(path.read_bytes()).hexdigest()
    return hashes


def check(root, out):
    stamp = json.loads((out / STAMP).read_text())
    if not isinstance(stamp, dict) or stamp.get("key") != build_key(root):
        raise ValueError("The indexed chiaki-ng revision or dependency recipe changed")
    if stamp.get("files") != inventory(out):
        raise ValueError("The staged dependency files changed")


def publish(root, key, snapshot):
    if key != build_key(root):
        raise ValueError("Dependency inputs changed during the build")
    if snapshot.is_symlink() or not snapshot.name.startswith(".stage."):
        raise ValueError("Expected a private staging directory")
    out = snapshot.parent
    if not (snapshot / "work-dir").read_text().strip().endswith("/sets/" + key):
        raise ValueError("Incorrect build directory for the dependency key")
    files = inventory(snapshot)
    if not {"include/chiaki/config.h", "lib/libchiaki.a", "licenses/chiaki-ng.txt", "link.txt"} <= files.keys():
        raise ValueError("Incomplete dependency output")
    stamp = {"key": key, "files": files}
    (snapshot / STAMP).write_text(json.dumps(stamp, sort_keys=True) + "\n")
    # Leave unrelated files untouched. Retire the stamp first, publish a new one last.
    # Never merge include trees: a header removed upstream must also disappear here.
    previous = None
    for name in (STAMP, *OUTPUTS):
        old = out / name
        if old.exists() or old.is_symlink():
            if previous is None:
                previous = Path(tempfile.mkdtemp(prefix=".previous.", dir=out))
            old.rename(previous / name)
    for name in (*OUTPUTS, STAMP):
        (snapshot / name).rename(out / name)
    snapshot.rmdir()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="action", required=True)
    commands.add_parser("key")
    commands.add_parser("check")
    write = commands.add_parser("publish")
    write.add_argument("key")
    write.add_argument("snapshot", type=Path)
    args = parser.parse_args()
    out = Path(os.environ.get("HOTARU_DEPS_OUT") or ROOT / "out/vidaa-deps")
    try:
        if args.action == "key":
            print(build_key(ROOT))
        elif args.action == "check":
            check(ROOT, out)
        else:
            if args.snapshot.parent != out:
                raise ValueError("Staging directory must be under the build output")
            publish(ROOT, args.key, args.snapshot)
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        sys.exit(f"Dependency check failed: {error}. Run bash vidaa/deps.sh")


if __name__ == "__main__":
    main()
