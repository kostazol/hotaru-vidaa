"""Offline review of Hotaru changes and verification of the fork's direct inputs."""
import argparse
import json
from pathlib import Path
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
DIRECT = {
    "src/input/haptic.c": "haptic samples to rumble: remote.c, test_remote.c",
    "src/input/haptic.h": "haptic samples to rumble: remote.c, test_remote.c",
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
    hints = []
    if path in DIRECT:
        hints.append("DIRECT: " + DIRECT[path])
    for prefixes, hint in ROUTES:
        if path.startswith(prefixes):
            hints.append(hint)
    return " | ".join(hints) or "UNCLASSIFIED: inspect manually"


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


def behaviors(root, reviewed):
    """A pinned source proves provenance, not that any given feature is wired up."""
    data = json.loads((root / "vidaa/behaviors.json").read_text(encoding="utf-8"))
    if data["revision"] != reviewed:
        raise ValueError("Review behavior coverage before advancing reviewed")
    rows = data["scenarios"]
    if not isinstance(rows, list) or not rows:
        raise ValueError("Missing behavior coverage")
    seen = set()
    for row in rows:
        key, status = row["id"], row["status"]
        if not re.fullmatch(r"[a-z][a-z0-9-]*", key) or key in seen or not row["behavior"].strip():
            raise ValueError(f"Bad or duplicate scenario: {key}")
        seen.add(key)
        if status not in {"direct", "adapted", "deferred", "excluded"}:
            raise ValueError(f"{key}: unsupported status")
        if status in {"deferred", "excluded"} and not row.get("reason", "").strip():
            raise ValueError(f"{key}: missing reason or revisit condition")
        if row["tv"] not in {"pending", "passed", "failed", "n/a"} or (
                row["tv"] in {"passed", "failed"} and not row.get("evidence", "").strip()):
            raise ValueError(f"{key}: missing TV result or evidence")
        for field in ("source", "adapters", "tests"):
            paths = row[field]
            if not isinstance(paths, list) or (not paths and (field == "source" or status != "excluded")):
                raise ValueError(f"{key}: missing {field}")
            for name in paths:
                if not re.fullmatch(r"[\w./-]+", name) or name.startswith("/") or ".." in name:
                    raise ValueError(f"{key}: invalid path {name}")
                if field == "source":
                    if status == "direct" and name not in DIRECT:
                        raise ValueError(f"{key}: direct source is not pinned: {name}")
                    continue  # Reviewed sources need not be checked out in this port.
                path = root / "vidaa" / name
                if not path.is_file() or path.is_symlink() or name.startswith("test_") != (field == "tests"):
                    raise ValueError(f"{key}: check {field} path {name}")
    return rows


def report(root, data, target, since=None, scenarios=()):
    base = resolve(root, since or data["reviewed"])
    tip = resolve(root, target)
    try:
        git(root, "merge-base", "--is-ancestor", base, tip)
    except ValueError as exc:
        raise ValueError("Target does not descend from review base. Check history and fetch depth") from exc
    lines = [f"Hotaru {base}..{tip}"]
    touched = set()
    if base == tip:
        lines.append("No new commits in this range.")
    else:
        span = base + ".." + tip
        # A later revert can hide an important fix in a cumulative diff.
        touched.update(git(root, "log", "--format=", "--name-only", "--no-renames", "-m", span, "--")
                       .decode(errors="replace").splitlines())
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
    if scenarios:
        # The source commit may be absent from a shallow build checkout.
        # Validate source paths here, where a history review already requires it.
        sources = {path for row in scenarios for path in row["source"]}
        actual = git(root, "ls-tree", "--name-only", data["reviewed"], "--", *sorted(sources))
        missing = sources.difference(actual.decode().splitlines())
        if missing:
            raise ValueError("Missing source at reviewed revision: " + ", ".join(sorted(missing)))
        lines.append(f"Behavior review: {len(scenarios)} scenarios in vidaa/behaviors.json")
        for row in scenarios:
            changed = touched.intersection(row["source"])
            if changed:
                lines.append(f"REVIEW {row['id']} ({', '.join(sorted(changed))}) -> "
                             f"{', '.join(row['tests']) or row['reason']}")
            if row["status"] in {"deferred", "excluded"}:
                lines.append(f"{row['status'].upper()} {row['id']}: {row['reason']}")
        for state in ("pending", "failed"):
            names = [row["id"] for row in scenarios if row["tv"] == state]
            if names:
                lines.append(f"TV {state}: {', '.join(names)}")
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
    scenarios = behaviors(ROOT, data["reviewed"])
    if args.command == "check":
        check(ROOT, data["inputs"])
        print(f"Hotaru inputs OK, {len(scenarios)} behavior entries checked")
    else:
        print(report(ROOT, data, args.target, args.since, scenarios))


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError, TypeError) as error:
        sys.exit(f"Hotaru: {error}")
