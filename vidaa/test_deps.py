"""vidaa/test_deps.py - dependency invalidation with a temporary git index, no network."""

from pathlib import Path
import subprocess
import tempfile
import unittest

import deps_state as state


class DependencyTests(unittest.TestCase):
    def setUp(self):
        area = tempfile.TemporaryDirectory()
        self.addCleanup(area.cleanup)
        self.root = Path(area.name)
        self.out = self.root / "out"
        self.out.mkdir()
        self.recipe = self.root / "vidaa"
        self.recipe.mkdir()
        for name in ("deps.sh", "deps.lock", "deps_state.py"):
            (self.recipe / name).write_text(name)
        self.patch = self.recipe / "patches/chiaki/01-first.patch"
        self.patch.parent.mkdir(parents=True)
        self.patch.write_text("test")
        subprocess.run(["git", "init", "-q", self.root], check=True)
        self.pin("1")
        self.key = state.build_key(self.root)

    def pin(self, digit):
        # No HEAD or worktree is needed to exercise a staged submodule update.
        subprocess.run(["git", "-C", self.root, "update-index", "--add", "--cacheinfo",
                        "160000", digit * 40, "chiaki-ng"], check=True)

    def snapshot(self):
        folder = Path(tempfile.mkdtemp(dir=self.out, prefix=".stage."))
        for name in ("include/chiaki/config.h", "lib/libchiaki.a", "licenses/chiaki-ng.txt", "link.txt"):
            (folder / name).parent.mkdir(parents=True, exist_ok=True)
            (folder / name).write_text("fixture")
        (folder / "work-dir").write_text(f"/example/sets/{self.key}\n")
        return folder

    def test_inputs(self):
        state.publish(self.root, self.key, self.snapshot())
        state.check(self.root, self.out)
        for name in ("deps.sh", "deps.lock", "deps_state.py"):
            (self.recipe / name).write_text("changed")
            with self.assertRaises(ValueError):
                state.check(self.root, self.out)
            (self.recipe / name).write_text(name)
        self.pin("2")
        with self.assertRaises(ValueError):
            state.check(self.root, self.out)
        with self.assertRaises(ValueError):
            state.publish(self.root, self.key, self.snapshot())

    def test_patch_series(self):
        state.publish(self.root, self.key, self.snapshot())
        self.patch.write_text("changed")
        with self.assertRaises(ValueError):
            state.check(self.root, self.out)
        self.patch.write_text("test")
        other = self.patch.rename(self.patch.with_name("02-first.patch"))
        with self.assertRaises(ValueError):
            state.check(self.root, self.out)
        other.unlink()
        with self.assertRaises(ValueError):
            state.build_key(self.root)

    def test_snapshot_replaces_obsolete_headers_and_preserves_other_files(self):
        (self.out / "mine").write_text("untouched")
        (self.out / "include").mkdir()
        (self.out / "include/obsolete.h").write_text("legacy")
        (self.out / state.STAMP).write_text("{}")
        with self.assertRaises(ValueError):
            state.check(self.root, self.out)
        state.publish(self.root, self.key, self.snapshot())
        self.assertFalse((self.out / "include/obsolete.h").exists())
        self.assertEqual((self.out / "mine").read_text(), "untouched")
        self.assertEqual(next(self.out.glob(".previous.*/include/obsolete.h")).read_text(), "legacy")
        (self.out / "licenses/boost.txt").write_text("added by build.sh")
        state.check(self.root, self.out)
        (self.out / "lib/libchiaki.a").write_text("stale")
        with self.assertRaises(ValueError):
            state.check(self.root, self.out)

    def test_missing_or_unexpected_output(self):
        with self.assertRaises(FileNotFoundError):
            state.check(self.root, self.out)
        state.publish(self.root, self.key, self.snapshot())
        (self.out / "include/old.h").write_text("stale")
        with self.assertRaises(ValueError):
            state.check(self.root, self.out)


if __name__ == "__main__":
    unittest.main()
