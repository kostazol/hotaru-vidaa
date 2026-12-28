"""vidaa/package.py - Build and inspect an unsigned native VIDAA development IPK."""

import argparse
import gzip
import hashlib
import io
import json
import re
import struct
import subprocess
import tarfile
import tempfile
from dataclasses import dataclass
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
ARCH = "mtk9655"
START = "start_hotaru.sh"
AR_MAGIC = b"!<arch>\n"
MAX_IPK = 32 * 1024 * 1024
CA_SHA256 = "e356a5219f234da64b8589947e3a6f1ed9fc0906358c8d354d804bf3c0ff2f12"
LICENSES = {name + ".txt" for name in (
    "boost", "chiaki-ng", "curl", "ffmpeg", "gf-complete", "jerasure", "json-c",
    "libevent", "miniupnpc", "nanopb", "openssl", "opus",
)}


@dataclass(frozen=True)
class Entry:
    data: bytes | None
    mode: int = 0o644
    owner: int = 0


def read_file(path):
    if path.resolve(strict=True) != path.absolute() or not path.is_file():
        raise ValueError(f"Expected a regular file without links: {path.name}")
    data = path.read_bytes()
    if not data:
        raise ValueError(f"Empty input: {path.name}")
    return data


def read_app(root):
    app = json.loads(read_file(root / "vidaa/app.json"))
    patterns = {
        "id": r"[1-9][0-9]{7}",
        "package": r"[a-z][a-z0-9_]*(?:\.[a-z0-9_]+){1,5}",
        "name": r"[A-Za-z][A-Za-z0-9 ]{0,31}",
        "register": r"[A-Za-z][A-Za-z0-9_]{0,62}",
        "version": r"[0-9]+(?:\.[0-9]+){2,3}",
    }
    for key, pattern in patterns.items():
        if not re.fullmatch(pattern, app[key]):
            raise ValueError(f"Invalid app.json field: {key}")
    return app


def check_elf(elf, app):
    if len(elf) < 52 or elf[:7] != b"\x7fELF\x01\x01\x01":
        raise ValueError("Expected a little-endian ELF32 executable")
    kind, machine = struct.unpack_from("<HH", elf, 16)
    flags, = struct.unpack_from("<I", elf, 36)
    if kind not in (2, 3) or machine != 40 or flags & 0xFF000600 != 0x05000400:
        raise ValueError("Expected an ARM EABI5 hard-float executable")
    marker = (app["name"] + "/" + app["version"]).encode()
    if not re.search(re.escape(marker) + rb"(?![.0-9])", elf) or app["register"].encode() + b"\0" not in elf:
        raise ValueError("ELF version or registration differs from app.json")


def launcher(package):
    # settings.c selects and verifies the private directory unless the runtime supplies one.
    isolated = "unset HOTARU_DATA_DIR\n" if package == "tv.kraster.hotaru.beta" else ""
    return (
        "#!/bin/sh\n"
        "umask 077\n"
        "export LD_LIBRARY_PATH=/basic/lib/directfb:/basic/lib:/basic:/usr/local/lib:/lib:"
        "/vendor/lib:/vendor/lib/appipc:/vendor/lib/utopia:/vendor/lib/utopia/mi_ipc_client:"
        "/vendor/lib/aipq:/opt/mmlib:/opt/hisenseUI/lib\n"
        f"{isolated}"
        f"exec /APPS/pkgs/{package}/hotaru\n"
    ).encode()


def json_bytes(obj):
    return (json.dumps(obj, sort_keys=True, indent=2) + "\n").encode()


def package_entries(root, app):
    build = root / "out/vidaa"
    binary = read_file(build / "hotaru")
    check_elf(binary, app)
    icon = read_file(build / "icon.png")
    ca = read_file(root / "out/vidaa-deps/include/vidaa-ca.pem")
    if hashlib.sha256(ca).hexdigest() != CA_SHA256:
        raise ValueError("Unexpected public CA bundle")
    if not icon.startswith(b"\x89PNG\r\n\x1a\n\0\0\0\rIHDR" + struct.pack(">II", 140, 140)):
        raise ValueError("Expected a 140x140 PNG icon")

    pkg = app["package"]
    info = {
        "Id": pkg, "AppId": app["id"], "AppName": app["name"], "Version": app["version"],
        "Format": 1, "Architecture": ARCH, "PackageType": "Entry", "Section": "native", "Persistent": False,
    }
    fields = {"Package": pkg, **info, "Description": "Local console streaming client"}
    del fields["Id"]
    fields["Persistent"] = "false"
    control = "".join(f"{key}: {value}\n" for key, value in fields.items()).encode()

    start = {
        "Type": "nativeType", "IsNetworkRequired": True, "RegisterName": app["register"],
        "KeySet": ["0xf000", "0xf001", "0xf002", "0xf003", "0xf00b", "0xf048",
                   *(hex(ord(digit)) for digit in "0123456789")],
    }
    manifest = {
        "PackageName": pkg, "AppId": app["id"], "Version": app["version"], "Name": app["name"],
        "Main": START, "Packaged": True, "Format": 3, "ConfigVersion": 3,
        "Portals": [{"Id": "main", "Runtime": "Native", "StartCfg": start}],
    }
    # The operator assigned this native profile to this package and AppId together.
    if (pkg, app["id"]) == ("tv.kraster.hotaru.beta", "99010405"):
        manifest["Permissions"] = {"AccessControl": {"Required": [], "AppLevel": "system_core"}}
    config = json_bytes(manifest)
    base = f"APPS/pkgs/{pkg}"
    files = {
        base: Entry(None, 0o755),
        f"{base}/appconfig.json": Entry(config),
        f"APPS/pkgs/appconfigs/{app['id']}_config.json": Entry(config, 0o751, 314),
        f"{base}/packageinfo.json": Entry(json_bytes(info)),
        f"{base}/{START}": Entry(launcher(pkg), 0o755),
        f"{base}/hotaru": Entry(binary, 0o755),
        f"{base}/icon.png": Entry(icon),
        f"{base}/ca.pem": Entry(ca),
        f"{base}/licenses/qrcodegen.txt": Entry(read_file(root / "LICENSES/qrcodegen.txt")),
        f"{base}/LICENSE": Entry(read_file(root / "LICENSE")),
        f"{base}/THIRD_PARTY_NOTICES.md": Entry(read_file(root / "vidaa/THIRD_PARTY_NOTICES.md")),
        f"{base}/licenses": Entry(None, 0o755),
        f"{base}/licenses/font-license.txt": Entry(read_file(build / "font-license.txt")),
    }
    licenses = root / "out/vidaa-deps/licenses"
    if not licenses.is_dir() or {p.name for p in licenses.iterdir()} != LICENSES:
        raise ValueError("Unexpected license file or missing dependency license")
    for path in sorted(licenses.iterdir()):
        data = read_file(path)
        if b"\x00" in data or b"PRIVATE KEY" in data:
            raise ValueError(f"Invalid license text: {path.name}")
        files[f"{base}/licenses/{path.name}"] = Entry(data)
    if (pkg, app["id"]) == ("tv.kraster.hotaru.beta", "99010405"):
        core = read_file(build / "libhotaru-core.so")
        if not core.startswith(b"\x7fELF\x01\x01\x01") or b"core_init" not in core:
            raise ValueError("Missing ARM32 Chiaki-ng Core bridge")
        files[f"{base}/libhotaru-core.so"] = Entry(core, 0o755)
        files[f"{base}/licenses/chiaki-ng-core.txt"] = Entry(read_file(build / "core-notices.txt"))
    return {"control": Entry(control)}, files


def make_tar(entries):
    buf = io.BytesIO()
    with gzip.GzipFile(fileobj=buf, mode="wb", mtime=0) as gz:
        with tarfile.open(fileobj=gz, mode="w", format=tarfile.USTAR_FORMAT) as tar:
            for name, entry in sorted(entries.items()):
                item = tarfile.TarInfo(name)
                item.uid = item.gid = entry.owner
                item.mode = entry.mode
                if entry.data is None:
                    item.type = tarfile.DIRTYPE
                    tar.addfile(item)
                else:
                    item.size = len(entry.data)
                    tar.addfile(item, io.BytesIO(entry.data))
    return buf.getvalue()


def build(control, files):
    result = io.BytesIO()
    result.write(AR_MAGIC)
    for name, data in [("debian-binary", b"2.0\n"), ("control.tar.gz", make_tar(control)), ("data.tar.gz", make_tar(files))]:
        header = f"{name + '/':<16}{0:<12}{0:<6}{0:<6}{'100644':<8}{len(data):<10}`\n"
        result.write(header.encode("ascii"))
        result.write(data)
        if len(data) % 2:
            result.write(b"\n")
    return result.getvalue()


def verify(ipk, control, files):
    """Unpack in memory and compare every path, mode, owner and byte against the build inputs."""
    src = io.BytesIO(ipk)
    if len(ipk) > MAX_IPK or src.read(8) != AR_MAGIC:
        raise ValueError("Invalid or oversized IPK")
    for name, expected in [("debian-binary", None), ("control.tar.gz", control), ("data.tar.gz", files)]:
        h = src.read(60)
        if h[:16].rstrip() != (name + "/").encode() or h[58:] != b"`\n":
            raise ValueError(f"Invalid ar member: {name}")
        size = int(h[48:58])
        payload = src.read(size)
        if len(payload) != size or (size % 2 and src.read(1) != b"\n"):
            raise ValueError(f"Truncated member: {name}")
        if expected is None:
            if payload != b"2.0\n":
                raise ValueError("Invalid IPK version")
            continue
        pending = expected.copy()
        with tarfile.open(fileobj=io.BytesIO(gzip.decompress(payload))) as archive:
            for item in archive:
                entry = pending.pop(item.name, None)
                if entry is None or item.type != (tarfile.DIRTYPE if entry.data is None else tarfile.REGTYPE):
                    raise ValueError(f"Unexpected entry: {item.name}")
                if (item.uid, item.gid, item.mode, item.mtime) != (entry.owner, entry.owner, entry.mode, 0):
                    raise ValueError(f"Incorrect metadata: {item.name}")
                if entry.data is not None and archive.extractfile(item).read() != entry.data:
                    raise ValueError(f"Incorrect content: {item.name}")
        if pending:
            raise ValueError(f"Missing files: {sorted(pending)}")
    if src.read(1):
        raise ValueError("Unexpected trailing IPK data")


def package(root, validator=None):
    app = read_app(root)
    control, files = package_entries(root, app)
    ipk = build(control, files)
    target = root / "dist" / f"UNSIGNED--{app['package']}_{app['version']}_{ARCH}.ipk"
    target.parent.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=target.parent) as tmp:
        candidate = Path(tmp) / target.name
        candidate.write_bytes(ipk)
        verify(candidate.read_bytes(), control, files)
        if validator:
            subprocess.run(["node", str(validator), "check", "--ipk", str(candidate)], check=True)
            if candidate.read_bytes() != ipk:
                raise ValueError("Validator modified the IPK")
        candidate.replace(target)
    return target


if __name__ == "__main__":
    import deps_state
    import hotaru

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--validator", type=Path, help="Optional path to the author CLI, used only for offline check")
    args = parser.parse_args()
    try:
        hotaru.check(ROOT, hotaru.manifest(ROOT)["inputs"])
        deps_state.check(ROOT, ROOT / "out/vidaa-deps")
    except (OSError, ValueError, KeyError, TypeError, subprocess.CalledProcessError) as error:
        parser.error(f"Review the source pins and rebuild VIDAA dependencies. {error}")
    result = package(ROOT, args.validator)
    print(result)
    print("SHA-256", hashlib.sha256(result.read_bytes()).hexdigest())
