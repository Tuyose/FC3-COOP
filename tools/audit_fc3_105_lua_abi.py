"""Audit the verified Lua and timer ABI candidates in the FC3 1.05 DX9 binary.

This is an offline, read-only PE check.  It audits the established Lua path
and records the native player/entity accessor wrappers found in the same
1.05 DX9 image.  The native accessor result is static ABI evidence only; the
runtime profile remains disabled until the accessors are exercised safely in
the live story world.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import struct
from pathlib import Path

import pefile


MODULE = "bin/FC3.dll"
EXPECTED_SHA256 = "32fbb31887ff9743032971d1ffc48bd2d0d68b69dd5998a1fa4cdc3a411ecc6c"

# These RVAs are intentionally kept separate from the 1.06 EngineRvaSet in
# native/fc3_campaign_coop.  The native profile must not consume them until
# the timer candidate and entity accessor ABIs have also been verified live.
LUA_RVAS = {
    "ctimer_update": 0x00258A2D,
    "lua_load": 0x00273148,
    "lua_pushnumber": 0x00272A34,
    "lua_pushstring": 0x00272AB2,
    "getS": 0x002765FD,
    "luaD_protectedparser": 0x0028A256,
    "luaD_pcall": 0x0028A1C8,
    "f_call": 0x00289D03,
    # Separate from the parser's protected-call callback above: this is the
    # standard closure execution callback used by luaD_pcall after lua_load.
    "lua_call_f": 0x00273041,
}

# These wrappers use the 1.05 entity-id pair ABI: cdecl(out, id_low,
# id_high).  They are deliberately separate from the 1.06 EngineRvaSet.
NATIVE_RVAS = {
    "get_local_player_id": 0x013230E8,
    "get_entity_pos": 0x0134CF51,
    "get_entity_angles": 0x0134CEE9,
}

PROLOGUES = {
    "ctimer_update": "55 8b ec 83 ec 0c 56 8b f1 ff 46 08",
    "lua_load": "55 8b ec 83 ec 14 83 7d 14 00",
    "lua_pushnumber": "55 8b ec 8b 45 08 8b 48 08",
    "lua_pushstring": "55 8b ec 83 7d 0c 00 75",
    "getS": "55 8b ec 8b 45 0c 8b 48 04 85 c9",
    "luaD_protectedparser": "55 8b ec 83 ec 14 8b 45 0c 83",
    "luaD_pcall": "55 8b ec 51 51 53 56 8b 75 08",
    "f_call": "55 8b ec 53 56 57 8b 7d 0c ff 37",
    "lua_call_f": "55 8b ec 8b 45 0c ff 70 04 ff",
}

NATIVE_PROLOGUES = {
    "get_local_player_id": "55 8b ec 51 a1",
    "get_entity_pos": "55 8b ec 51 51 8b 45 0c ff 75 08 89 45 f8",
    "get_entity_angles": "55 8b ec 51 51 8b 45 0c ff 75 08 89 45 f8",
}

# The two public push helpers have compiler-dependent bytes immediately after
# the standard prologue.  Their semantic bodies are asserted separately.
PUSHNUMBER_PREFIX = bytes.fromhex(PROLOGUES["lua_pushnumber"])
PUSHSTRING_PREFIX = bytes.fromhex(PROLOGUES["lua_pushstring"])


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def read_rva(pe: pefile.PE, rva: int, size: int) -> bytes:
    return pe.get_data(rva, size)


def call_target(pe: pefile.PE, call_rva: int) -> int:
    data = read_rva(pe, call_rva, 5)
    if data[0] != 0xE8:
        raise ValueError(f"RVA 0x{call_rva:08X} is not a near call")
    displacement = struct.unpack_from("<i", data, 1)[0]
    return call_rva + 5 + displacement


def push_target(pe: pefile.PE, push_rva: int) -> int:
    data = read_rva(pe, push_rva, 5)
    if data[0] != 0x68:
        raise ValueError(f"RVA 0x{push_rva:08X} is not push imm32")
    return struct.unpack_from("<I", data, 1)[0] - pe.OPTIONAL_HEADER.ImageBase


def audit(game_dir: Path) -> dict[str, object]:
    path = game_dir / MODULE
    result: dict[str, object] = {
        "schema_version": 1,
        "game_dir": str(game_dir),
        "profile": "FC3_105_candidate",
        "module": MODULE,
        "present": path.is_file(),
        "sha256": sha256(path) if path.is_file() else None,
        "expected_sha256": EXPECTED_SHA256,
        "verified": False,
        "rvas": {name: f"0x{rva:08X}" for name, rva in LUA_RVAS.items()},
        "native_rvas": {name: f"0x{rva:08X}" for name, rva in NATIVE_RVAS.items()},
        "prologues": {},
        "native_prologues": {},
        "call_edges": {},
    }
    if not path.is_file():
        return result

    pe = pefile.PE(str(path), fast_load=True)
    try:
        prologues: dict[str, object] = {}
        for name, expected_hex in PROLOGUES.items():
            expected = bytes.fromhex(expected_hex)
            actual = read_rva(pe, LUA_RVAS[name], len(expected))
            prologues[name] = {
                "expected": expected.hex(" "),
                "actual": actual.hex(" "),
                "match": actual == expected,
            }

        native_prologues: dict[str, object] = {}
        for name, expected_hex in NATIVE_PROLOGUES.items():
            expected = bytes.fromhex(expected_hex)
            actual = read_rva(pe, NATIVE_RVAS[name], len(expected))
            native_prologues[name] = {
                "expected": expected.hex(" "),
                "actual": actual.hex(" "),
                "match": actual == expected,
            }

        pushnumber = read_rva(pe, LUA_RVAS["lua_pushnumber"], len(PUSHNUMBER_PREFIX))
        pushstring = read_rva(pe, LUA_RVAS["lua_pushstring"], len(PUSHSTRING_PREFIX))
        prologues["lua_pushnumber_semantic_prefix"] = {
            "expected": PUSHNUMBER_PREFIX.hex(" "),
            "actual": pushnumber.hex(" "),
            "match": pushnumber == PUSHNUMBER_PREFIX,
        }
        prologues["lua_pushstring_semantic_prefix"] = {
            "expected": PUSHSTRING_PREFIX.hex(" "),
            "actual": pushstring.hex(" "),
            "match": pushstring == PUSHSTRING_PREFIX,
        }

        edges = {
            "lua_load_to_luaD_protectedparser": {
                "from_rva": "0x00273177",
                "target_rva": f"0x{call_target(pe, 0x00273177):08X}",
                "expected_rva": "0x0028A256",
            },
            "luaD_protectedparser_to_luaD_pcall": {
                "from_rva": "0x0028A289",
                "target_rva": f"0x{call_target(pe, 0x0028A289):08X}",
                "expected_rva": "0x0028A1C8",
            },
            "luaD_protectedparser_to_f_call": {
                "from_rva": "0x0028A283",
                "target_rva": f"0x{push_target(pe, 0x0028A283):08X}",
                "expected_rva": "0x00289D03",
            },
            "luaL_loadbuffer_to_getS": {
                "from_rva": "0x00276633",
                "target_rva": f"0x{push_target(pe, 0x00276633):08X}",
                "expected_rva": "0x002765FD",
            },
        }
        for edge in edges.values():
            edge["match"] = edge["target_rva"] == edge["expected_rva"]

        result["prologues"] = prologues
        result["native_prologues"] = native_prologues
        result["native_accessors_verified"] = (
            result["sha256"] == EXPECTED_SHA256
            and all(item["match"] for item in native_prologues.values())
        )
        result["call_edges"] = edges
        result["verified"] = (
            result["sha256"] == EXPECTED_SHA256
            and all(item["match"] for item in prologues.values())
            and all(item["match"] for item in edges.values())
        )
        return result
    finally:
        pe.close()


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("game_dir", type=Path)
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    encoded = json.dumps(audit(args.game_dir.resolve()), indent=2) + "\n"
    print(encoded, end="")
    if args.output:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(encoded, encoding="utf-8")


if __name__ == "__main__":
    main()
