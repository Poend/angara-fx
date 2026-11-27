"""Verify the Windows release ZIP, including path strings embedded in the DLL.

The only legacy-namespace files allowed are the two compatibility files of the
source payload contract (docs/source_payload_contract.md): they are checked byte for byte.
"""
import argparse
from pathlib import Path
import subprocess
from zipfile import ZipFile

LEGACY_DIR = "addons/niagara_bridge/"
LEGACY_FILES = {
    "addons/niagara_bridge/document/source_payload.gd":
        b'@tool\nextends "res://addons/angara_fx/document/source_payload.gd"\n',
    "addons/niagara_bridge/document/source_payload.gd.uid": b"uid://y8hqedwx8hau\n",
}
REQUIRED = {
    "addons/angara_fx/native/builtin_compute.res",
    "addons/angara_fx/document/source_payload.gd",
    "addons/angara_fx/document/source_payload.gd.uid",
    "addons/angara_fx/native/bin/angara_fx_native.dll",
}


def check(archive):
    repo = Path(__file__).resolve().parents[1]
    files = subprocess.check_output(["git", "-C", str(repo), "ls-files", "-z", "addons"])
    expected = set(files.decode().rstrip("\0").split("\0"))
    expected.update({"addons/angara_fx/LICENSE", "addons/angara_fx/native/bin/angara_fx_native.dll"})
    forbidden = ("niagara_bridge", "niagara-bridge", "niagara bridge", str(repo.resolve()),
                 ":\\users\\", ":/users/", "/home/", "/users/")
    patterns = [s.lower().encode(encoding) for s in forbidden for encoding in ("ascii", "utf-16-le")
                if encoding != "ascii" or s.isascii()]
    with ZipFile(archive) as package:
        names = [entry.filename for entry in package.infolist() if not entry.is_dir()]
        if set(names) != expected or len(names) != len(expected):
            raise SystemExit(f"Unexpected package contents: {sorted(set(names) ^ expected)}")
        missing = REQUIRED - set(names)
        if missing:
            raise SystemExit(f"Required files missing: {sorted(missing)}")
        legacy = {n for n in names if n.lower().startswith(LEGACY_DIR)}
        if legacy != set(LEGACY_FILES):
            raise SystemExit(f"Compatibility folder must hold exactly {sorted(LEGACY_FILES)}, found {sorted(legacy)}")
        for name in names:
            data = package.read(name)
            if name in LEGACY_FILES:
                if data.replace(b"\r\n", b"\n") != LEGACY_FILES[name]:
                    raise SystemExit(f"Compatibility file differs from the contract: {name}")
                continue
            content = name.lower().encode() + data.lower()
            if any(pattern in content for pattern in patterns):
                raise SystemExit(f"Legacy namespace or local build path in {name}")
        cache = repo / "addons/angara_fx/native/builtin_compute.res"
        if package.read("addons/angara_fx/native/builtin_compute.res") != cache.read_bytes():
            raise SystemExit("builtin_compute.res in the package differs from the repository file")
    print(f"Verified {len(names)} Angara FX files in {archive.name}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("archive", type=Path)
    check(parser.parse_args().archive)
