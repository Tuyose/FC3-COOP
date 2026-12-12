"""Discover conservative FC3 1.05 native/binding address candidates.

This is an offline, read-only PE analysis tool. It does not attach to or launch
the game and it never labels a binding callback as a safe native hook. In
particular, a Lua/console binding can have a completely different ABI from the
1.06 native accessor used by the bridge.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import struct
from datetime import datetime, timezone
from pathlib import Path

import pefile


TARGET_NAMES = (
    "CTimer",
    "DoConsoleCommand",
    "GetLocalPlayerId",
    "GetEntityPosition",
    "GetEntityAngles",
)


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def section_for_rva(pe: pefile.PE, rva: int) -> pefile.SectionStructure | None:
    for section in pe.sections:
        start = section.VirtualAddress
        span = max(section.Misc_VirtualSize, section.SizeOfRawData)
        if start <= rva < start + span:
            return section
    return None


def find_all(data: bytes, needle: bytes) -> list[int]:
    offsets: list[int] = []
    start = 0
    while True:
        offset = data.find(needle, start)
        if offset < 0:
            return offsets
        offsets.append(offset)
        start = offset + 1


def scan_binding_pairs(
    pe: pefile.PE,
    text_data: bytes,
    text_file_offset: int,
    text_rva: int,
    string_va_to_name: dict[int, str],
) -> dict[str, list[dict[str, object]]]:
    """Find `push callback; push name; call registrar` pairs in executable code."""
    found: dict[str, list[dict[str, object]]] = {name: [] for name in TARGET_NAMES}
    pattern_len = 5 + 5 + 5
    for index in range(0, len(text_data) - pattern_len + 1):
        if text_data[index] != 0x68 or text_data[index + 5] != 0x68 or text_data[index + 10] != 0xE8:
            continue

        callback_va = struct.unpack_from("<I", text_data, index + 1)[0]
        string_va = struct.unpack_from("<I", text_data, index + 6)[0]
        name = string_va_to_name.get(string_va)
        if name is None:
            continue

        call_rva = text_rva + index + 10
        call_target = pe.OPTIONAL_HEADER.ImageBase + call_rva + 5 + struct.unpack_from(
            "<i", text_data, index + 11
        )[0]
        callback_rva = callback_va - pe.OPTIONAL_HEADER.ImageBase
        callback_section = section_for_rva(pe, callback_rva)
        try:
            callback_offset = pe.get_offset_from_rva(callback_rva)
            callback_bytes = pe.__data__[callback_offset : callback_offset + 16].hex(" ")
        except (pefile.PEFormatError, ValueError):
            callback_bytes = ""
        found[name].append(
            {
                "registration_rva": f"0x{call_rva:08X}",
                "callback_rva": f"0x{callback_rva:08X}",
                "callback_in_executable_section": bool(
                    callback_section is not None
                    and bool(callback_section.Characteristics & 0x20000000)
                ),
                "registrar_va": f"0x{call_target:08X}",
                "raw_offset": f"0x{text_file_offset + index:08X}",
                "callback_first_bytes": callback_bytes,
            }
        )
    return found


def scan_nearby_callbacks(
    pe: pefile.PE,
    text_data: bytes,
    text_rva: int,
    image_base: int,
    strings: dict[str, list[dict[str, object]]],
) -> dict[str, list[dict[str, object]]]:
    """Find executable `push callback` values immediately before name xrefs.

    FC3's 1.05 binder emits more than one registration shape. This heuristic
    keeps candidates separate from the stricter two-push registration scan and
    reports every executable candidate instead of guessing when there is more
    than one.
    """
    found: dict[str, list[dict[str, object]]] = {name: [] for name in TARGET_NAMES}
    for name, entries in strings.items():
        seen: set[tuple[int, int]] = set()
        for entry in entries:
            string_rva = int(str(entry["rva"]), 16)
            string_va = image_base + string_rva
            string_needle = struct.pack("<I", string_va)
            for string_xref_offset in find_all(text_data, string_needle):
                for push_offset in range(max(0, string_xref_offset - 32), string_xref_offset):
                    if text_data[push_offset] != 0x68:
                        continue
                    callback_va = struct.unpack_from("<I", text_data, push_offset + 1)[0]
                    callback_rva = callback_va - image_base
                    callback_section = section_for_rva(pe, callback_rva)
                    if callback_section is None or not (callback_section.Characteristics & 0x20000000):
                        continue
                    key = (string_xref_offset, callback_rva)
                    if key in seen:
                        continue
                    seen.add(key)
                    try:
                        callback_offset = pe.get_offset_from_rva(callback_rva)
                        callback_bytes = pe.__data__[callback_offset : callback_offset + 16].hex(" ")
                    except (pefile.PEFormatError, ValueError):
                        callback_bytes = ""
                    found[name].append(
                        {
                            "string_xref_rva": f"0x{text_rva + string_xref_offset:08X}",
                            "callback_rva": f"0x{callback_rva:08X}",
                            "distance_bytes": string_xref_offset - push_offset,
                            "callback_first_bytes": callback_bytes,
                        }
                    )
    return found


def discover_module(path: Path) -> dict[str, object]:
    pe = pefile.PE(str(path), fast_load=True)
    try:
        image_base = int(pe.OPTIONAL_HEADER.ImageBase)
        text_section = next(
            section
            for section in pe.sections
            if section.Name.rstrip(b"\x00") == b".text"
        )
        text_file_offset = int(text_section.PointerToRawData)
        text_rva = int(text_section.VirtualAddress)
        text_end = text_file_offset + int(text_section.SizeOfRawData)
        text_data = pe.__data__[text_file_offset:text_end]

        strings: dict[str, list[dict[str, object]]] = {}
        string_va_to_name: dict[int, str] = {}
        for name in TARGET_NAMES:
            offsets = find_all(pe.__data__, name.encode("ascii") + b"\x00")
            entries: list[dict[str, object]] = []
            for offset in offsets:
                rva = pe.get_rva_from_offset(offset)
                va = image_base + rva
                string_va_to_name[va] = name
                entries.append(
                    {
                        "rva": f"0x{rva:08X}",
                        "raw_offset": f"0x{offset:08X}",
                    }
                )
            strings[name] = entries

        binding_pairs = scan_binding_pairs(
            pe,
            text_data,
            text_file_offset,
            text_rva,
            string_va_to_name,
        )

        direct_xrefs: dict[str, list[str]] = {name: [] for name in TARGET_NAMES}
        for name, entries in strings.items():
            for entry in entries:
                rva = int(str(entry["rva"]), 16)
                needle = struct.pack("<I", image_base + rva)
                for offset in find_all(text_data, needle):
                    direct_xrefs[name].append(f"0x{text_rva + offset:08X}")

        nearby_callbacks = scan_nearby_callbacks(
            pe, text_data, text_rva, image_base, strings
        )

        exports: dict[str, str] = {}
        pe.parse_data_directories(
            directories=[pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_EXPORT"]]
        )
        for symbol in getattr(getattr(pe, "DIRECTORY_ENTRY_EXPORT", None), "symbols", ()):
            if symbol.name:
                name = symbol.name.decode("ascii", "replace")
                if name in {"TickDuniaEngine", "PrintToConsole", "FCS_Server_ExecuteConsole", "FCE_Engine_IsConsoleOpen"}:
                    exports[name] = f"0x{int(symbol.address):08X}"

        return {
            "path": str(path),
            "size": path.stat().st_size,
            "sha256": sha256(path),
            "timestamp": datetime.fromtimestamp(
                pe.FILE_HEADER.TimeDateStamp, timezone.utc
            ).isoformat(),
            "image_base": f"0x{image_base:08X}",
            "text_rva": f"0x{text_rva:08X}",
            "text_raw_size": len(text_data),
            "exports": exports,
            "strings": strings,
            "direct_text_xrefs": direct_xrefs,
            "binding_pairs": binding_pairs,
            "nearby_callback_candidates": nearby_callbacks,
        }
    finally:
        pe.close()


def discover(game_dir: Path) -> dict[str, object]:
    modules = {}
    for relative in ("bin/FC3.dll", "bin/FC3_d3d11.dll"):
        path = game_dir / relative
        modules[relative] = (
            discover_module(path) if path.is_file() else {"present": False}
        )
    return {
        "schema_version": 1,
        "game_dir": str(game_dir),
        "profile": "FC3_105_candidate",
        "modules": modules,
    }


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("game_dir", type=Path)
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    result = discover(args.game_dir.resolve())
    encoded = json.dumps(result, indent=2) + "\n"
    print(encoded, end="")
    if args.output:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(encoded, encoding="utf-8")


if __name__ == "__main__":
    main()
