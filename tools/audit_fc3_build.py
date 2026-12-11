"""Fingerprint a Far Cry 3 install before applying version-specific hooks.

This tool is intentionally read-only against the game directory. It records the exact
binary identity needed to build a versioned engine profile and refuses to label a build
as supported based only on a folder name.
"""
from __future__ import annotations

import argparse
import hashlib
import json
from datetime import datetime, timezone
from pathlib import Path

import pefile


FILES = (
    "bin/farcry3.exe",
    "bin/farcry3_d3d11.exe",
    "bin/FC3.dll",
    "bin/FC3_d3d11.dll",
    "data_win32/patch.fat",
    "data_win32/patch.dat",
)

# The existing project profile is 1.06. This is a comparison guard, not a 1.05 claim.
KNOWN_106 = {
    "bin/FC3.dll": {"size": 40_720_424},
    "bin/FC3_d3d11.dll": {"size": 40_869_416},
    "data_win32/patch.fat": {
        "sha256": "39dc4178723bfd4e2f9f512d42401790b80a3f4ea305d4ab38889f546780b39f"
    },
}


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def pe_info(path: Path) -> dict[str, object]:
    pe = pefile.PE(str(path), fast_load=True)
    try:
        sections = []
        for section in pe.sections:
            sections.append(
                {
                    "name": section.Name.rstrip(b"\x00").decode("ascii", "replace"),
                    "virtual_address": f"0x{section.VirtualAddress:08X}",
                    "virtual_size": section.Misc_VirtualSize,
                    "raw_size": section.SizeOfRawData,
                    "raw_pointer": f"0x{section.PointerToRawData:08X}",
                }
            )
        return {
            "machine": f"0x{pe.FILE_HEADER.Machine:04X}",
            "timestamp": datetime.fromtimestamp(
                pe.FILE_HEADER.TimeDateStamp, timezone.utc
            ).isoformat(),
            "image_base": f"0x{pe.OPTIONAL_HEADER.ImageBase:08X}",
            "entry_point_rva": f"0x{pe.OPTIONAL_HEADER.AddressOfEntryPoint:08X}",
            "size_of_image": pe.OPTIONAL_HEADER.SizeOfImage,
            "sections": sections,
        }
    finally:
        pe.close()


def audit(game_dir: Path) -> dict[str, object]:
    files: dict[str, object] = {}
    for relative in FILES:
        path = game_dir / relative
        if not path.is_file():
            files[relative] = {"present": False}
            continue
        record: dict[str, object] = {
            "present": True,
            "size": path.stat().st_size,
            "sha256": sha256(path),
        }
        if path.suffix.lower() in {".exe", ".dll"}:
            record["pe"] = pe_info(path)
        files[relative] = record

    matches_106: dict[str, bool] = {}
    for relative, expected in KNOWN_106.items():
        actual = files.get(relative)
        matches_106[relative] = bool(
            isinstance(actual, dict)
            and actual.get("present")
            and all(actual.get(key) == value for key, value in expected.items())
        )

    return {
        "schema_version": 1,
        "audited_at_utc": datetime.now(timezone.utc).isoformat(),
        "game_dir": str(game_dir),
        "target_profile": "FC3_105_candidate",
        "files": files,
        "matches_known_106_fingerprint": matches_106,
    }


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("game_dir", type=Path)
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()

    result = audit(args.game_dir.resolve())
    encoded = json.dumps(result, indent=2) + "\n"
    print(encoded, end="")
    if args.output:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(encoded, encoding="utf-8")


if __name__ == "__main__":
    main()

