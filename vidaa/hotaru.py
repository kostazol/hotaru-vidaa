"""Offline review of Hotaru changes and verification of the fork's direct inputs."""
import argparse
import json
from pathlib import Path
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
DIRECT = {
    "src/chiaki/session_real.c": "PSN OAuth definitions: resources.py, psn.c, test_psn.c. Review session changes separately.",
    "src/vendor/qrcodegen.c": "QR encoding: draw.c, test_draw.c",
    "src/vendor/qrcodegen.h": "QR encoding: draw.c, test_draw.c",
    "LICENSES/qrcodegen.txt": "package.py, THIRD_PARTY_NOTICES.md",
    "src/media/feeder.c": "hotaru_queue.c, compat/SDL.h, test_hotaru_queue.c",
    "src/media/feeder.h": "hotaru_queue.c, test_hotaru_queue.c",
    "src/media/pacer.c": "remote.c, adaptive stream pacing",
    "src/media/pacer.h": "remote.c, adaptive stream pacing",
    "chiaki-ng": "deps.sh, remote.c, test_remote.c, test_pad.c, THIRD_PARTY_NOTICES.md",
    "LICENSE": "package.py, THIRD_PARTY_NOTICES.md",
}
# Hints for human review, never a filter for applying patches.
ROUTES = [
    (("src/chiaki/", "src/app."), "LAN session: remote.c, search.c, model.c, test_remote.c, test_model.c"),
    (("src/input/",), "controller: pad.c, remote.c, test_pad.c"),
    (("src/media/",), "timing and playback: hotaru_queue.c, media.c, software.c, test_media.c, test_software.c"),
    (("src/config/",), "storage and migration: settings.c, test_storage.c, test_model.c"),
    (("src/ui/",), "UI behaviour: model.c, draw.c, test_model.c, test_draw.c"),
    (("src/main.", "src/platform/"), "TV lifecycle: main.c, display.c, lifecycle.cpp and their tests"),
    (("src/net/",), "online services: outside LAN scope, review for shared behaviour only"),
    (("tests/", "sim/", "rplab/"), "regression cases: adapt relevant scenarios in vidaa/test_*"),
    (("scripts/chiaki-", ".gitmodules", "LICENSES/", "THIRD_PARTY_NOTICES"),
     "dependencies: deps.sh, deps.lock, THIRD_PARTY_NOTICES.md"),
    (("docs/", "README", "release-notes/"), "documentation and hardware evidence"),
    ((".github/", "scripts/", "cmake/", "CMakeLists.txt", "build.sh", "appinfo.json", "mise.toml"),
     "webOS build and release: review separately from VIDAA packaging"),
]


def route(path):
    if path in DIRECT:
        return "DIRECT: " + DIRECT[path]
    for prefixes, hint in ROUTES:
        if path.startswith(prefixes):
            return hint
    return "UNCLASSIFIED: inspect manually"


def git(root, *args):
    result = subprocess.run(["git", "-C", str(root), *args], capture_output=True)
    if result.returncode:
        raise ValueError(result.stderr.decode(errors="replace").strip() or f"git {args[0]} failed")
    return result.stdout


def manifest(root):
    data = json.loads((root / "vidaa/hotaru.json").read_text(encoding="utf-8"))
    inputs = data["inputs"]
    if not isinstance(inputs, dict) or inputs.keys() != DIRECT.keys():
        raise ValueError("Check the direct inputs in hotaru.json and hotaru.py")
    for value in [data["reviewed"], *inputs.values()]:
        if not isinstance(value, str) or not re.fullmatch("[0-9a-f]{40}", value):
            raise ValueError("Use full Git object IDs in hotaru.json")
    return data


def check(root, inputs):
    # The index allows testing a deliberate gitlink update before committing it.
    # No upstream remote or full history is required for a normal build.
    entries = git(root, "ls-files", "--stage", "--", *inputs).decode().splitlines()
    expected = []
    for path, oid in inputs.items():
        mode = "160000" if path == "chiaki-ng" else "100644"
        expected.append(f"{mode} {oid} 0\t{path}")
    if sorted(entries) != sorted(expected):
        diff = sorted(set(expected) - set(entries))
        raise ValueError("Unexpected index, review hotaru.json. Expected " + ", ".join(diff or expected))
    for path, oid in inputs.items():
        file = root / path
        if file.is_symlink():
            raise ValueError(f"Unexpected symlink: {path}")
        if path == "chiaki-ng":
            if not (file / ".git").exists() or git(file, "rev-parse", "HEAD").decode().strip() != oid:
                raise ValueError("Initialize chiaki-ng at the pinned gitlink (see vidaa/README.md)")
        elif file.read_bytes().replace(b"\r\n", b"\n") != git(root, "cat-file", "blob", oid):
            raise ValueError(f"Local change in {path}. Keep VIDAA changes in the adapter")


def resolve(root, ref):
    return git(root, "rev-parse", "--verify", "--end-of-options", ref + "^{commit}").decode().strip()


def report(root, data, target, since=None):
    base = resolve(root, since or data["reviewed"])
    tip = resolve(root, target)
    try:
        git(root, "merge-base", "--is-ancestor", base, tip)
    except ValueError as exc:
        raise ValueError("Target does not descend from review base. Check history and fetch depth") from exc
    lines = [f"Hotaru {base}..{tip}"]
    if base == tip:
        lines.append("No new commits in this range.")
    else:
        span = base + ".." + tip
        lines.append(git(root, "log", "--reverse", "--topo-order", "--format=%h %s", span, "--")
                     .decode(errors="replace").rstrip())
        # Treat renames as both a deletion and an addition so both routes get reviewed.
        fields = git(root, "diff", "--no-ext-diff", "--no-renames", "--ignore-submodules=none",
                     "--name-status", "-z", base, tip, "--").decode(errors="replace").split("\0")
        groups = {}
        for status, path in zip(fields[::2], fields[1::2]):
            groups.setdefault(route(path), []).append(f"  {status} {path!r}")
        for hint, paths in groups.items():
            lines.extend([hint, *paths])
    # Deferred updates stay visible after the review cursor has moved.
    tree = git(root, "ls-tree", tip, "--", *DIRECT).decode().splitlines()
    objects = {row.split("\t")[1]: row.split()[2] for row in tree}
    for path, current in data["inputs"].items():
        proposed = objects.get(path, "MISSING")
        if proposed != current:
            lines.append(f"PIN {path}  {current} -> {proposed}")
    return "\n".join(lines)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("check", help="verify the index, working files and checked-out chiaki-ng")
    review = commands.add_parser("report", help="compare two local Hotaru commits without applying changes")
    review.add_argument("target", nargs="?", default="upstream/main")
    review.add_argument("--since", help="override the review base for a one-off comparison")
    args = parser.parse_args()
    data = manifest(ROOT)
    if args.command == "check":
        check(ROOT, data["inputs"])
        print("Hotaru inputs OK")
    else:
        print(report(ROOT, data, args.target, args.since))


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError, TypeError) as error:
        sys.exit(f"Hotaru: {error}")
