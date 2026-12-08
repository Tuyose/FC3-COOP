#!/usr/bin/env python3
"""
Automated Far Cry 3 installation detector and PE binary/archive auditor.
Uses only Python 3 standard library — no external dependencies required.
"""

from __future__ import annotations

import argparse
import datetime as dt
import hashlib
import json
import os
import re
import struct
import sys
from pathlib import Path
from typing import Any

try:
    import winreg
except ImportError:
    winreg = None  # type: ignore

KNOWN_PATCH_FAT_VANILLA_PREFIX = "39dc4178"
KNOWN_TIMESTAMPS = {
    "2018-05-02": "1.05 (Steam legacy multiplayer depot 220241)",
    "2022-10-03": "1.06 (Current Steam / Ubisoft Connect)",
}


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def parse_pe_info(path: Path) -> dict[str, Any]:
    """Minimal pure-Python PE parser for Machine, TimeDateStamp, and export count."""
    info: dict[str, Any] = {"is_pe": False}
    try:
        data = path.read_bytes()
    except OSError as exc:
        info["error"] = str(exc)
        return info

    if len(data) < 0x40 or data[:2] != b"MZ":
        return info

    pe_off = struct.unpack_from("<I", data, 0x3C)[0]
    if pe_off + 24 > len(data) or data[pe_off : pe_off + 4] != b"PE\x00\x00":
        return info

    machine, num_sections, timestamp, _, _, opt_size, _ = struct.unpack_from(
        "<HHIIIHH", data, pe_off + 4
    )
    ts_utc = dt.datetime.fromtimestamp(timestamp, tz=dt.timezone.utc)
    arch = {0x014C: "x86", 0x8664: "x64"}.get(machine, f"0x{machine:04X}")

    info.update(
        {
            "is_pe": True,
            "arch": arch,
            "timestamp_unix": timestamp,
            "timestamp_utc": ts_utc.strftime("%Y-%m-%dT%H:%M:%SZ"),
            "build_date": ts_utc.strftime("%Y-%m-%d"),
            "sections": num_sections,
        }
    )

    # Parse optional header & export directory if present
    opt_off = pe_off + 24
    if opt_off + 2 <= len(data):
        magic = struct.unpack_from("<H", data, opt_off)[0]
        dd_off = opt_off + (96 if magic == 0x10B else 112 if magic == 0x20B else 0)
        if dd_off and dd_off + 8 <= len(data):
            exp_rva, exp_size = struct.unpack_from("<II", data, dd_off)
            if exp_rva and exp_size:
                # Map RVA -> file offset using section headers
                sec_off = opt_off + opt_size
                sections = []
                for i in range(num_sections):
                    s = sec_off + i * 40
                    if s + 40 > len(data):
                        break
                    vsize, vaddr, rsize, rptr = struct.unpack_from("<IIII", data, s + 8)
                    sections.append((vaddr, max(vsize, rsize), rptr))

                def rva_to_off(rva: int) -> int | None:
                    for vaddr, span, rptr in sections:
                        if vaddr <= rva < vaddr + span:
                            return rptr + (rva - vaddr)
                    return None

                exp_file_off = rva_to_off(exp_rva)
                if exp_file_off is not None and exp_file_off + 40 <= len(data):
                    num_names = struct.unpack_from("<I", data, exp_file_off + 24)[0]
                    names_rva = struct.unpack_from("<I", data, exp_file_off + 32)[0]
                    info["export_count"] = num_names
                    names_off = rva_to_off(names_rva)
                    sample_exports: list[str] = []
                    if names_off is not None:
                        for idx in range(min(num_names, 25)):
                            if names_off + idx * 4 + 4 > len(data):
                                break
                            nrva = struct.unpack_from("<I", data, names_off + idx * 4)[0]
                            noff = rva_to_off(nrva)
                            if noff is not None and noff < len(data):
                                end = data.find(b"\x00", noff, min(len(data), noff + 256))
                                if end != -1:
                                    sample_exports.append(
                                        data[noff:end].decode("ascii", errors="replace")
                                    )
                    info["sample_exports"] = sample_exports
    return info


def parse_steam_libraries() -> list[Path]:
    libs: list[Path] = []
    steam_roots = [
        Path(r"C:\Program Files (x86)\Steam"),
        Path(r"C:\Program Files\Steam"),
    ]
    for root in steam_roots:
        vdf = root / "steamapps" / "libraryfolders.vdf"
        if not vdf.is_file():
            continue
        try:
            text = vdf.read_text(encoding="utf-8", errors="ignore")
        except OSError:
            continue
        for match in re.finditer(r'"path"\s+"([^"]+)"', text):
            raw = match.group(1).replace("\\\\", "\\")
            p = Path(raw)
            if p not in libs:
                libs.append(p)
    return libs


def detect_game_dirs(workspace_root: Path) -> list[Path]:
    candidates: list[Path] = [
        workspace_root / "game",
        workspace_root / "Far Cry 3",
    ]
    for lib in parse_steam_libraries():
        candidates.append(lib / "steamapps" / "common" / "Far Cry 3")

    if winreg is not None:
        for reg_path in (
            r"SOFTWARE\WOW6432Node\Ubisoft\Far Cry 3",
            r"SOFTWARE\Ubisoft\Far Cry 3",
        ):
            try:
                with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, reg_path) as key:
                    val, _ = winreg.QueryValueEx(key, "InstallDir")
                    if val:
                        candidates.append(Path(val))
            except OSError:
                pass

    for drive in ("C", "D", "E", "F", "G", "H"):
        candidates.append(
            Path(f"{drive}:\\Program Files (x86)\\Ubisoft\\Ubisoft Game Launcher\\games\\Far Cry 3")
        )
        candidates.append(Path(f"{drive}:\\Games\\Far Cry 3"))

    found: list[Path] = []
    seen: set[str] = set()
    for c in candidates:
        try:
            norm = str(c.resolve()).lower()
        except OSError:
            norm = str(c).lower()
        if norm in seen:
            continue
        seen.add(norm)
        if (c / "bin").is_dir() and (c / "data_win32").is_dir():
            found.append(c)
    return found


def audit_directory(game_dir: Path) -> dict[str, Any]:
    targets = [
        "bin/farcry3.exe",
        "bin/farcry3_d3d11.exe",
        "bin/FC3.dll",
        "bin/FC3_d3d11.dll",
        "data_win32/patch.fat",
        "data_win32/patch.dat",
    ]
    files_info: dict[str, Any] = {}
    detected_version = "unknown"

    for rel in targets:
        full = game_dir / rel
        if not full.is_file():
            files_info[rel] = {"exists": False}
            continue
        entry: dict[str, Any] = {
            "exists": True,
            "size": full.stat().st_size,
            "sha256": sha256_file(full),
        }
        if rel.endswith((".dll", ".exe")):
            pe = parse_pe_info(full)
            entry["pe"] = pe
            bdate = pe.get("build_date")
            if bdate in KNOWN_TIMESTAMPS and detected_version == "unknown":
                detected_version = KNOWN_TIMESTAMPS[bdate]
        elif rel == "data_win32/patch.fat":
            entry["is_vanilla_patch_fat"] = entry["sha256"].startswith(
                KNOWN_PATCH_FAT_VANILLA_PREFIX
            )
        files_info[rel] = entry

    return {
        "game_dir": str(game_dir),
        "detected_version": detected_version,
        "audited_utc": dt.datetime.now(tz=dt.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "files": files_info,
    }


def main() -> int:
    parser = argparse.ArgumentParser(description="Audit Far Cry 3 installation and binaries.")
    parser.add_argument("--game-dir", type=Path, default=None, help="Explicit Far Cry 3 install path")
    parser.add_argument(
        "--output",
        type=Path,
        default=Path(__file__).resolve().parent.parent / "build" / "game_manifest.json",
        help="Path to write JSON manifest",
    )
    parser.add_argument(
        "--require-game",
        action="store_true",
        help="Exit with code 1 if no Far Cry 3 installation is found",
    )
    args = parser.parse_args()

    workspace_root = Path(__file__).resolve().parent.parent
    game_dir = args.game_dir
    if game_dir is None:
        found = detect_game_dirs(workspace_root)
        if found:
            game_dir = found[0]

    if game_dir is None or not game_dir.is_dir():
        msg = {
            "game_dir": None,
            "detected_version": None,
            "status": "not_found",
            "message": "Far Cry 3 install not found. Pass --game-dir <path> or place game files in e:\\Far Cry\\game.",
        }
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(msg, indent=2), encoding="utf-8")
        print(msg["message"])
        return 1 if args.require_game else 0

    manifest = audit_directory(game_dir)
    manifest["status"] = "ok"
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    print(f"[OK] Audited Far Cry 3 at: {game_dir}")
    print(f"     Detected version : {manifest['detected_version']}")
    print(f"     Manifest written : {args.output}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
