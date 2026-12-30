"""Offline review of Hotaru changes and verification of the fork's direct inputs."""
import argparse
import hashlib
import json
import os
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
    "chiaki-ng-core": "core-build.sh, core_bridge.cpp, test_core_bridge.c, THIRD_PARTY_NOTICES.md",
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
    if "libraries" in data and set(data["libraries"]) != {"chiaki-ng", "chiaki-ng-core"}:
        raise ValueError("Check both library review cursors")
    for value in [data["reviewed"], *inputs.values(), *data.get("libraries", {}).values(),
                  data.get("reviewed_gitlink", inputs["chiaki-ng-core"])]:
        if not isinstance(value, str) or not re.fullmatch("[0-9a-f]{40}", value):
            raise ValueError("Use full Git object IDs in hotaru.json")
    return data


def check(root, inputs):
    # The index allows testing a deliberate gitlink update before committing it.
    # No upstream remote or full history is required for a normal build.
    entries = git(root, "ls-files", "--stage", "--", *inputs).decode().splitlines()
    expected = []
    for path, oid in inputs.items():
        mode = "160000" if path == "chiaki-ng-core" else "100644"
        expected.append(f"{mode} {oid} 0\t{path}")
    if sorted(entries) != sorted(expected):
        diff = sorted(set(expected) - set(entries))
        raise ValueError("Unexpected index, review hotaru.json. Expected " + ", ".join(diff or expected))
    for path, oid in inputs.items():
        file = root / path
        if file.is_symlink():
            raise ValueError(f"Unexpected symlink: {path}")
        if path == "chiaki-ng-core":
            if not (file / ".git").exists() or git(file, "rev-parse", "HEAD").decode().strip() != oid:
                raise ValueError("Initialize chiaki-ng-core at the pinned gitlink (see vidaa/README.md)")
        elif file.read_bytes().replace(b"\r\n", b"\n") != git(root, "cat-file", "blob", oid):
            raise ValueError(f"Local change in {path}. Keep VIDAA changes in the adapter")


def resolve(root, ref):
    return git(root, "rev-parse", "--verify", "--end-of-options", ref + "^{commit}").decode().strip()


def tv_fingerprint(root, row):
    digest = hashlib.sha256()
    for name in sorted(set(row["adapters"] + row["tests"])):
        digest.update(name.encode() + b"\0")
        digest.update(hashlib.sha256((root / "vidaa" / name).read_bytes().replace(b"\r\n", b"\n")).digest())
    return digest.hexdigest()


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
                if not path.is_file() or path.is_symlink() or path.name.startswith("test_") != (field == "tests"):
                    raise ValueError(f"{key}: check {field} path {name}")
        if row["tv"] in {"passed", "failed"} and row.get("fingerprint") != tv_fingerprint(root, row):
            raise ValueError(f"{key}: stale TV result, set pending and retest")
    return rows


def change_rows(root, base, tip, scenarios, library=False):
    """Keep renames, merges, tests and later reversions visible individually."""
    git(root, "merge-base", "--is-ancestor", base, tip)
    span = base + ".." + tip
    for oid in git(root, "rev-list", "--reverse", "--topo-order", span).decode().splitlines():
        names = git(root, "diff-tree", "-m", "-r", "--root", "--no-commit-id", "--name-only",
                    "--no-renames", "-z", oid, "--").decode(errors="replace").split("\0")
        for path in sorted(set(names) - {""}):
            source = "chiaki-ng" if library else path
            matches = [row for row in scenarios if source in row["source"]]
            yield oid, path, matches


def describe(oid, path, matches):
    links = [f"{row['id']} -> {', '.join(row['tests']) or row.get('reason')}" for row in matches]
    return f"{oid} {path!r}  " + (" | ".join(links) or "UNASSIGNED")


def verify_decisions(changes, decisions):
    for oid, path, matches in changes:
        for row in matches or [None]:
            key = row["id"] if row else "file:" + path
            entry = decisions.get(oid, {}).get(key, {})
            if not entry.get("decision", "").strip():
                raise ValueError(f"{oid} {key}: missing review decision")
            if row and row["tests"] and entry.get("test") not in row["tests"]:
                raise ValueError(f"{oid} {key}: record a verified scenario test")
            if not entry.get("result", "").strip():
                raise ValueError(f"{oid} {key}: record the verification result")


def review_update(root, data, scenarios, previous, libraries):
    """Check proposed cursor advances before commit. Builds need no upstream history."""
    if "libraries" not in data:
        raise ValueError("Both library review cursors are required")
    changes = []
    if previous["reviewed"] != data["reviewed"]:
        changes.extend(change_rows(root, previous["reviewed"], data["reviewed"], scenarios))
        pin = git(root, "rev-parse", data["reviewed"] + ":chiaki-ng").decode().strip()
        if pin != data["reviewed_gitlink"]:
            raise ValueError("Reviewed Hotaru gitlink mismatch")
    elif previous.get("reviewed_gitlink", data["reviewed_gitlink"]) != data["reviewed_gitlink"]:
        raise ValueError("Reviewed gitlink changed without Hotaru review")
    for name, tip in data["libraries"].items():
        base = previous.get("libraries", {}).get(name, tip)
        if base != tip:
            if not libraries.get(name):
                raise ValueError(f"Provide local {name} history for review")
            changes.extend(change_rows(libraries[name], base, tip, scenarios, library=True))
    if changes:
        decisions = json.loads((root / "vidaa/behaviors.json").read_text(encoding="utf-8")).get("decisions", {})
        verify_decisions(changes, decisions)


def library_report(data, scenarios, libraries):
    lines = [f"Hotaru gitlink {data['reviewed_gitlink']}, VIDAA Core {data['inputs']['chiaki-ng-core']}"]
    for name, base in data["libraries"].items():
        folder = libraries.get(name)
        if not folder or not (folder / ".git").exists():
            lines.append(f"{name} {base}: NOT CHECKED, provide a local checkout")
            continue
        try:
            tip = resolve(folder, "origin/main")
        except ValueError:
            lines.append(f"{name} {base}: NOT CHECKED, fetch origin/main")
            continue
        lines.append(f"{name} {base}..{tip}")
        if base != tip:
            lines.extend(describe(*change) for change in change_rows(folder, base, tip, scenarios, library=True))
    return "\n".join(lines)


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
        lines.append(git(root, "log", "--reverse", "--topo-order", "--format=%h %s", span, "--")
                     .decode(errors="replace").rstrip())
        for oid, path, matches in change_rows(root, base, tip, scenarios):
            touched.add(path)
            lines.append(describe(oid, path, matches))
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
        # Core is independently pinned. Only compare it if upstream also has a Core pin.
        if path == "chiaki-ng-core" and path not in objects:
            continue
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
    verify = commands.add_parser("check", help="verify inputs and any review cursor edits")
    verify.add_argument("--base-fork", default="HEAD", help="previous VIDAA commit to check review decisions against")
    review = commands.add_parser("report", help="compare two local Hotaru commits without applying changes")
    for command in (verify, review):
        command.add_argument("--chiaki", type=Path, default=ROOT / "chiaki-ng")
        command.add_argument("--core", type=Path, default=os.getenv("HOTARU_CORE", ROOT / "chiaki-ng-core"),
                             help="independent chiaki-ng-core checkout")
    commands.add_parser("fingerprints", help="print hashes to record alongside actual device evidence")
    review.add_argument("target", nargs="?", default="upstream/main")
    review.add_argument("--since", help="override the review base for a one-off comparison")
    args = parser.parse_args()
    data = manifest(ROOT)
    scenarios = behaviors(ROOT, data["reviewed"])
    if args.command == "fingerprints":
        for row in scenarios:
            print(row["id"], tv_fingerprint(ROOT, row))
        return
    libraries = {"chiaki-ng": args.chiaki, "chiaki-ng-core": args.core}
    if args.command == "check":
        check(ROOT, data["inputs"])
        previous = json.loads(git(ROOT, "show", resolve(ROOT, args.base_fork) + ":vidaa/hotaru.json"))
        review_update(ROOT, data, scenarios, previous, libraries)
        print(f"Hotaru inputs OK, {len(scenarios)} behavior entries checked")
    else:
        print(report(ROOT, data, args.target, args.since, scenarios))
        print(library_report(data, scenarios, libraries))


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError, TypeError) as error:
        sys.exit(f"Hotaru: {error}")
