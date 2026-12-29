"""vidaa/test_package.py - Exercise the unsigned packager with isolated synthetic inputs."""

import hashlib
import json
import os
import struct
import subprocess
import tempfile
import unittest
import zlib
from pathlib import Path
from unittest.mock import patch

import package


def icon(size=140):
    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))

    header = struct.pack(">IIBBBBB", size, size, 8, 0, 0, 0, 0)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header)
            + chunk(b"IDAT", zlib.compress(bytes(size * (size + 1)))) + chunk(b"IEND", b""))


class PackageTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()
        self.inputs = self.root / "out/vidaa"
        self.inputs.mkdir(parents=True)
        self.app = dict(name="PS Remote Play", id="99123876", version="1.2.3",
                        package="tv.example.hotaru", register="ExampleHotaru")
        (self.root / "vidaa").mkdir()
        (self.root / "vidaa/app.json").write_text(json.dumps(self.app))
        (self.root / "LICENSE").write_text("Fixture license")
        (self.root / "LICENSES").mkdir()
        (self.root / "LICENSES/qrcodegen.txt").write_text("Fixture QR license")
        (self.root / "out/vidaa-deps/include").mkdir(parents=True)
        self.ca = self.root / "out/vidaa-deps/include/vidaa-ca.pem"
        self.ca.write_bytes(b"CA fixture")
        self.enterContext(patch.object(package, "CA_SHA256", hashlib.sha256(self.ca.read_bytes()).hexdigest()))
        (self.root / "vidaa/THIRD_PARTY_NOTICES.md").write_text("Fixture credits")
        self.licenses = self.root / "out/vidaa-deps/licenses"
        self.licenses.mkdir(parents=True)
        for name in package.LICENSES:
            (self.licenses / name).write_text("License")
        (self.inputs / "font-license.txt").write_text("Fixture font license")
        (self.inputs / "icon.png").write_bytes(icon())
        self.elf = bytearray(52)
        self.elf[:7] = b"\x7fELF\x01\x01\x01"
        struct.pack_into("<HH", self.elf, 16, 2, 40)
        struct.pack_into("<I", self.elf, 36, 0x05000400)
        self.elf += b"PS Remote Play/1.2.3\0ExampleHotaru\0"
        (self.inputs / "hotaru").write_bytes(self.elf)
        self.base = "APPS/pkgs/tv.example.hotaru"
        self.central = "APPS/pkgs/appconfigs/99123876_config.json"

    def test_vidaa_package_identity(self):
        app = package.read_app(package.ROOT)
        self.assertEqual(app["name"], "PS Remote Play")
        self.assertEqual(app["package"], "tv.kraster.hotaru")
        self.assertEqual(app["register"], "KrasterHotaru")
        self.assertEqual(app["id"], "99010404")
        self.assertEqual(package.START, "start_hotaru.sh")
        self.assertEqual(package.launcher(app["package"]).splitlines()[-1],
                         b"exec /APPS/pkgs/tv.kraster.hotaru/hotaru")
        self.assertIn(b"unset HOTARU_DATA_DIR\n", package.launcher(app["package"]))

    def test_hotaru_access_control_in_both_installed_configs(self):
        app = package.read_app(package.ROOT)
        binary = self.elf.replace(b"PS Remote Play", app["name"].encode()).replace(b"1.2.3", app["version"].encode()).replace(b"ExampleHotaru", app["register"].encode())
        (self.inputs / "hotaru").write_bytes(binary)
        (self.inputs / "libhotaru-core.so").write_bytes(b"\x7fELF\x01\x01\x01core_init")
        (self.inputs / "core-notices.txt").write_text("Core licenses")
        control, files = package.package_entries(self.root, app)
        local = files["APPS/pkgs/tv.kraster.hotaru/appconfig.json"]
        central = files["APPS/pkgs/appconfigs/99010404_config.json"]
        self.assertEqual((local.mode, local.owner), (0o644, 0))
        self.assertEqual(central, package.Entry(local.data, 0o751, 314))
        self.assertEqual(json.loads(local.data).get("Permissions"),
                         {"AccessControl": {"Required": [], "AppLevel": "system_core"}})
        self.assertIn("APPS/pkgs/tv.kraster.hotaru/libhotaru-core.so", files)
        self.assertIn("APPS/pkgs/tv.kraster.hotaru/licenses/chiaki-ng-core.txt", files)
        self.assertNotIn("APPS/pkgs/tv.kraster.hotaru.beta/appconfig.json", files)
        self.assertNotIn("APPS/pkgs/appconfigs/99010405_config.json", files)
        package.verify(package.build(control, files), control, files)

    def test_profile_does_not_follow_a_different_identity(self):
        for field in ("package", "id"):
            with self.subTest(field=field):
                app = {**self.app, field: package.read_app(package.ROOT)[field]}
                _, files = package.package_entries(self.root, app)
                config = files[f"APPS/pkgs/{app['package']}/appconfig.json"]
                self.assertNotIn("Permissions", json.loads(config.data))

    def test_build_reproducible_with_licenses(self):
        (self.inputs / "private.key").write_text("never include")
        validator = os.getenv("VIDAA_TEST_VALIDATOR")
        result = package.package(self.root, validator)
        self.assertEqual(result.name, "UNSIGNED--tv.example.hotaru_1.2.3_mtk9655.ipk")
        before = result.read_bytes()
        (self.inputs / "private.key").write_text("still private")
        os.utime(self.inputs / "hotaru", (1000000000, 1000000000))
        self.assertEqual(package.package(self.root).read_bytes(), before)
        control, files = package.package_entries(self.root, self.app)
        self.assertEqual(files[self.base + "/licenses/opus.txt"].data, b"License")
        self.assertEqual(files[self.base + "/licenses/font-license.txt"].data, b"Fixture font license")
        self.assertNotIn(self.base + "/private.key", files)
        package.verify(before, control, files)

    def test_identity_permissions_and_launch(self):
        control, files = package.package_entries(self.root, self.app)
        fields = dict(line.split(": ", 1) for line in control["control"].data.decode().splitlines())
        info = json.loads(files[self.base + "/packageinfo.json"].data)
        local = files[self.base + "/appconfig.json"]
        config = json.loads(local.data)
        self.assertEqual(local.mode, 0o644)
        self.assertEqual(files[self.central], package.Entry(local.data, 0o751, 314))
        self.assertNotIn("Permissions", config)
        self.assertEqual(fields["Package"], info["Id"])
        self.assertEqual(info["Id"], config["PackageName"])
        self.assertEqual(config["PackageName"], self.app["package"])
        self.assertEqual(config["Name"], self.app["name"])
        for obj in [fields, info, config]:
            self.assertEqual(obj["AppId"], self.app["id"])
            self.assertEqual(obj["Version"], self.app["version"])
        for obj in [fields, info]:
            self.assertEqual(obj["AppName"], self.app["name"])
            self.assertEqual(obj["Section"], "native")
            self.assertEqual(obj["PackageType"], "Entry")
            self.assertEqual(obj["Architecture"], "mtk9655")
        portal, = config["Portals"]
        self.assertEqual(portal["Runtime"], "Native")
        self.assertEqual(portal["StartCfg"]["Type"], "nativeType")
        self.assertEqual(portal["StartCfg"]["RegisterName"], self.app["register"])
        navigation = ["0xf000", "0xf001", "0xf002", "0xf003", "0xf00b", "0xf048"]
        self.assertEqual(portal["StartCfg"]["KeySet"], navigation + [f"0x3{i}" for i in range(10)])
        script = files[self.base + "/" + config["Main"]]
        self.assertEqual(script.mode, 0o755)
        self.assertTrue(script.data.startswith(b"#!/bin/sh\n"))
        self.assertTrue(script.data.endswith(b"exec /APPS/pkgs/tv.example.hotaru/hotaru\n"))
        self.assertNotIn(b"HOTARU_DATA_DIR=", script.data)
        self.assertEqual(files[self.base + "/hotaru"], package.Entry(bytes(self.elf), 0o755))

    def test_elf_identity_and_abi(self):
        for data in [b"bad", self.elf.replace(b"1.2.3", b"1.2.30"), self.elf.replace(b"Example", b"Wrong"),
                     self.elf.replace(b"PS Remote Play", b"Hotaru")]:
            with self.assertRaises(ValueError):
                package.check_elf(data, self.app)
        for offset in [4, 5, 16, 18, 37, 39]:
            bad = self.elf.copy()
            bad[offset] = 0
            with self.subTest(offset=offset), self.assertRaises(ValueError):
                package.check_elf(bad, self.app)

    def test_reject_changed_trust_store(self):
        self.ca.write_bytes(b"Unexpected")
        with self.assertRaisesRegex(ValueError, "CA bundle"):
            package.package(self.root)

    def test_reject_foreign_license(self):
        (self.licenses / "author-key.pem").write_text("test")
        with self.assertRaisesRegex(ValueError, "Unexpected license"):
            package.package(self.root)

    def test_missing_license(self):
        (self.licenses / "opus.txt").unlink()
        with self.assertRaisesRegex(ValueError, "missing dependency license"):
            package.package(self.root)

    def test_reject_wrong_icon(self):
        (self.inputs / "icon.png").write_bytes(icon(80))
        with self.assertRaisesRegex(ValueError, "140x140"):
            package.package(self.root)

    def test_detect_malformed_or_modified_archive(self):
        control, files = package.package_entries(self.root, self.app)
        ipk = package.build(control, files)
        for data in [ipk[:-1], ipk + b"\n", ipk[1:]]:
            with self.assertRaises(ValueError):
                package.verify(data, control, files)
        for entry in [package.Entry(b"modified", 0o751, 314), package.Entry(files[self.central].data, 0o644)]:
            data = package.build(control, {**files, self.central: entry})
            with self.assertRaisesRegex(ValueError, "Incorrect"):
                package.verify(data, control, files)

    def test_failed_validator_preserves_previous_artifact(self):
        previous = package.package(self.root)
        before = previous.read_bytes()
        (self.root / "LICENSE").write_text("Updated")
        with patch("package.subprocess.run", side_effect=subprocess.CalledProcessError(1, ["node"])) as run:
            with self.assertRaises(subprocess.CalledProcessError):
                package.package(self.root, "validator.cjs")
            self.assertEqual(run.call_args.args[0][:4], ["node", "validator.cjs", "check", "--ipk"])
        self.assertEqual(previous.read_bytes(), before)


if __name__ == "__main__":
    unittest.main()
