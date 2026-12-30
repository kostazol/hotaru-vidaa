"""Exercise review and import checks in throwaway repositories without a network."""
import json
from pathlib import Path
import re
import tempfile
import unittest

import hotaru


class AdapterTests(unittest.TestCase):
    def test_direct_sources_also_get_behavior_routes(self):
        hint = hotaru.route("src/chiaki/session_real.c")
        self.assertIn("PSN OAuth", hint)
        self.assertIn("LAN session", hint)
        self.assertIn("controller:", hotaru.route("src/input/haptic.c"))

    def test_coverage_cannot_drop_core_scenarios(self):
        rows = hotaru.behaviors(hotaru.ROOT, hotaru.manifest(hotaru.ROOT)["reviewed"])
        expected = set("session timing pacing audio storage wake recovery reconnect hdr "
                       "discovery controller menu telemetry touch haptics psn focus quality cpu qr queue "
                       "rumble cancel prohibited loss redundancy verify-address evdev-resync short-tap "
                       "pad-options pad-selection live-save remote-digits".split())
        self.assertLessEqual(expected, {row["id"] for row in rows if row["status"] in {"direct", "adapted"}})
        socket = next(row for row in rows if row["id"] == "socket")
        self.assertEqual(socket["status"], "adapted")
        self.assertIn("test_rx.cpp", socket["tests"])

    def test_upstream_headers_stay_in_their_adapters(self):
        root = hotaru.ROOT / "vidaa"
        includes = re.compile(r'^\s*#\s*include\s*[<"]([^">]+)', re.MULTILINE)
        for path in root.rglob("*"):
            if path.suffix not in {".c", ".h", ".cpp", ".hpp"} or path.name.startswith("test_"):
                continue
            for name in includes.findall(path.read_text(encoding="utf-8")):
                if "src/" in name:
                    self.assertIn((path.name, name), {("hotaru_queue.c", "../src/media/feeder.h"),
                                                     ("remote.c", "../src/input/haptic.h"),
                                                     ("dualsense.c", "../src/input/dstrigger.h"),
                                                     ("draw.c", "../src/vendor/qrcodegen.h")})
                self.assertNotIn("chiaki/", name, path.name)
                self.assertNotEqual(Path(name).name, "SDL.h", path.name)

    def test_vidaa_uses_only_core(self):
        index = hotaru.git(hotaru.ROOT, "ls-files", "-s").decode().splitlines()
        self.assertEqual([row.split("\t")[1] for row in index if row.startswith("160000 ")],
                         ["chiaki-ng-core"])
        root = hotaru.ROOT / "vidaa"
        for script in ("build.sh", "core-link.sh", "core-build.sh", "deps.sh", "test.sh"):
            source = (root / script).read_text(encoding="utf-8")
            self.assertNotIn("src/media/pacer.c", source, script)
            self.assertNotRegex(source, r"(?m)^[^#\n]*(?:chiaki-ng/|libchiaki\.a|-lchiaki\b|patches/chiaki/)")

    def test_chiaki_notice_follows_the_gitlink(self):
        revision = hotaru.manifest(hotaru.ROOT)["inputs"]["chiaki-ng-core"]
        notices = (hotaru.ROOT / "vidaa/THIRD_PARTY_NOTICES.md").read_text(encoding="utf-8")
        self.assertIn("Chiaki-ng Core " + revision[:7], notices)
        core = hotaru.git(hotaru.ROOT, "rev-parse", ":chiaki-ng-core").strip().decode()
        self.assertIn(core, notices)


def commit(root, subject, *parents):
    tree = hotaru.git(root, "write-tree").strip().decode()
    return hotaru.git(root, "-c", "user.name=Test", "-c", "user.email=test@example.invalid",
                      "-c", "commit.gpgsign=false", "commit-tree", tree, "-m", subject, *parents).strip().decode()


class HotaruTests(unittest.TestCase):
    def setUp(self):
        area = tempfile.TemporaryDirectory()
        self.addCleanup(area.cleanup)
        self.root = Path(area.name)
        self.lib = self.root / "chiaki-ng-core"
        hotaru.git(self.root, "init", "-q")
        self.lib.mkdir()
        hotaru.git(self.lib, "init", "-q")
        first = commit(self.lib, "library")
        hotaru.git(self.lib, "update-ref", "HEAD", first)
        self.pin(first)
        self.feeder = self.root / "src/media/feeder.c"
        self.feeder.parent.mkdir(parents=True)
        for name in hotaru.DIRECT:
            if name != "chiaki-ng-core":
                (self.root / name).parent.mkdir(parents=True, exist_ok=True)
                (self.root / name).write_bytes(b"fixture\n")
        self.git("add", "src", "LICENSE", "LICENSES")
        self.base = commit(self.root, "base")
        self.data = {"reviewed": self.base, "inputs": {
            name: self.git("rev-parse", ":" + name).decode().strip() for name in hotaru.DIRECT
        }}
        (self.root / "vidaa").mkdir()
        (self.root / "vidaa/hotaru.json").write_text(json.dumps(self.data))

    def git(self, *args):
        return hotaru.git(self.root, *args)

    def pin(self, oid):
        self.git("update-index", "--add", "--cacheinfo", "160000", oid, "chiaki-ng-core")

    def test_check_files_and_index(self):
        pins = hotaru.manifest(self.root)["inputs"]
        self.feeder.write_bytes(b"fixture\r\n")
        hotaru.check(self.root, pins)
        self.feeder.write_bytes(b"edited")
        with self.assertRaisesRegex(ValueError, "Local change"):
            hotaru.check(self.root, pins)
        self.git("add", "src")
        self.feeder.write_bytes(b"fixture\n")
        with self.assertRaisesRegex(ValueError, "index"):
            hotaru.check(self.root, pins)

    def test_submodule_and_index_must_both_match(self):
        second = commit(self.lib, "update")
        hotaru.git(self.lib, "update-ref", "HEAD", second)
        with self.assertRaisesRegex(ValueError, "Initialize"):
            hotaru.check(self.root, self.data["inputs"])
        self.pin(second)
        with self.assertRaisesRegex(ValueError, "index"):
            hotaru.check(self.root, self.data["inputs"])
        self.data["inputs"]["chiaki-ng-core"] = second
        hotaru.check(self.root, self.data["inputs"])

    def test_report_tracks_deletions_new_modules_and_deferred_updates(self):
        self.feeder.rename(self.root / "src/new queue.c")
        (self.root / "src/chiaki/session.c").write_bytes(b"new")
        self.git("add", "-A", "src")
        self.pin("3" * 40)
        tip = commit(self.root, "upstream update", "-p", self.base)
        index = self.git("write-tree")
        text = hotaru.report(self.root, self.data, tip)
        for expected in ["upstream update", "DIRECT", "D 'src/media/feeder.c'", "UNCLASSIFIED",
                         "A 'src/new queue.c'", "test_remote.c", "MISSING", "PIN chiaki-ng"]:
            self.assertIn(expected, text)
        self.assertEqual(self.git("write-tree"), index)
        self.assertEqual(hotaru.manifest(self.root), self.data)
        deferred = hotaru.report(self.root, self.data, tip, since=tip)
        self.assertIn("No new commits", deferred)
        self.assertIn("PIN chiaki-ng", deferred)
        with self.assertRaisesRegex(ValueError, "does not descend"):
            hotaru.report(self.root, self.data, self.base, since=tip)

    def test_incomplete_pins_are_rejected(self):
        del self.data["inputs"]["LICENSE"]
        (self.root / "vidaa/hotaru.json").write_text(json.dumps(self.data))
        with self.assertRaisesRegex(ValueError, "direct inputs"):
            hotaru.manifest(self.root)

    def test_test_only_and_unassigned_paths_require_review(self):
        test = self.root / "tests/input.c"
        test.parent.mkdir()
        test.touch()
        self.git("add", "tests")
        base = commit(self.root, "fixture", "-p", self.base)
        test.write_text("changed")
        (self.root / "tests/new.c").touch()
        self.git("add", "tests")
        tip = commit(self.root, "only tests", "-p", base)
        row = dict(id="pad", source=["tests/input.c"], status="adapted", tv="pending", tests=["test_pad.c"])
        text = hotaru.report(self.root, dict(self.data, reviewed=base), tip, scenarios=[row])
        self.assertIn(f"{tip} 'tests/input.c'  pad -> test_pad.c", text)
        self.assertIn(f"{tip} 'tests/new.c'  UNASSIGNED", text)
        changes = list(hotaru.change_rows(self.root, base, tip, [row]))
        decisions = {tip: {"file:tests/new.c": {"decision": "excluded", "result": "LG-specific"}}}
        with self.assertRaisesRegex(ValueError, "missing review decision"):
            hotaru.verify_decisions(changes, decisions)
        decisions[tip]["pad"] = {"decision": "adapted", "test": "test_typo.c", "result": "Linux OK"}
        with self.assertRaisesRegex(ValueError, "verified scenario test"):
            hotaru.verify_decisions(changes, decisions)
        decisions[tip]["pad"]["test"] = "test_pad.c"
        hotaru.verify_decisions(changes, decisions)

    def test_library_advances_even_if_hotaru_has_not_moved(self):
        base = self.data["inputs"]["chiaki-ng-core"]
        (self.lib / "library.c").touch()
        hotaru.git(self.lib, "add", "library.c")
        tip = commit(self.lib, "independent library change", "-p", base)
        hotaru.git(self.lib, "update-ref", "refs/remotes/origin/main", tip)
        row = dict(id="session", source=["chiaki-ng"], tests=["test_remote.c"])
        data = dict(self.data, reviewed_gitlink=base, libraries={"chiaki-ng": base, "chiaki-ng-core": base})
        libs = {"chiaki-ng": self.lib}
        text = hotaru.library_report(data, [row], libs)
        self.assertIn(f"{tip} 'library.c'  session -> test_remote.c", text)
        self.assertIn("NOT CHECKED", text)
        updated = dict(data, libraries={**data["libraries"], "chiaki-ng": tip})
        (self.root / "vidaa/behaviors.json").write_text("{}")
        with self.assertRaisesRegex(ValueError, "missing review decision"):
            hotaru.review_update(self.root, updated, [row], data, libs)

    def test_behavior_debt_and_reverted_changes_stay_visible(self):
        row = dict(id="session", behavior="Handle connection errors", status="deferred",
                   source=["src/chiaki/session_real.c"], adapters=["remote.c"], tests=["test_remote.c"],
                   tv="pending", reason="Confirm status codes")
        folder = self.root / "vidaa"
        for name in row["adapters"] + row["tests"]:
            (folder / name).touch()
        def validate(*items):
            (folder / "behaviors.json").write_text(json.dumps(dict(revision=self.base, scenarios=items)))
            return hotaru.behaviors(self.root, self.base)
        rows = validate(row)
        passed = dict(row, tv="passed", evidence="model, firmware, run", fingerprint=hotaru.tv_fingerprint(self.root, row))
        validate(passed)
        (folder / "remote.c").write_text("new adapter")
        with self.assertRaisesRegex(ValueError, "stale TV"):
            validate(passed)
        self.assertIn("DEFERRED session", hotaru.report(self.root, self.data, self.base, scenarios=rows))
        with self.assertRaisesRegex(ValueError, "Missing source"):
            hotaru.report(self.root, self.data, self.base, scenarios=[dict(row, source=["src/typo.c"])])
        source = self.root / row["source"][0]
        source.write_bytes(b"test\n")
        self.git("add", "src")
        interim = commit(self.root, "temporary", "-p", self.base)
        source.write_bytes(b"fixture\n")
        self.git("add", "src")
        tip = commit(self.root, "revert", "-p", interim)
        self.assertIn("REVIEW session", hotaru.report(self.root, self.data, tip, scenarios=rows))
        for change in (dict(tests=[]), dict(tests=["test_gone.c"]), dict(tv="passed"),
                       dict(reason=""), dict(adapters=["../other"]), dict(status="unknown")):
            with self.assertRaises(ValueError):
                validate(dict(row, **change))
        with self.assertRaises(ValueError):
            validate(row, row)
        with self.assertRaisesRegex(ValueError, "advancing"):
            hotaru.behaviors(self.root, tip)
