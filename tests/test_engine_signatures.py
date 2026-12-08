#!/usr/bin/env python3
"""Verifies all native engine RVAs, prologues, entitylibrary archetypes, and 4-player C++ loopback tests."""

from __future__ import annotations

import subprocess
import unittest
from pathlib import Path
import pefile

ROOT = Path(__file__).resolve().parent.parent
GAME_BIN = ROOT / "AnkerGames/Games/Far Cry 3-671/Far Cry 3/bin"
ELIB_DIR = ROOT / "work/fc3_main/worlds/fc3_main/generated"
NET_TEST_EXE = ROOT / "build/native_x86/bin/Release/fc3_net_test.exe"

EXPECTED_PROLOGUES = {
    "CTimer_Update": bytes.fromhex("55 8b ec 83 e4 f8 ff 46 08"),
    "Lua_DoConsoleCommand": bytes.fromhex("55 8b ec 83 ec 08 56 57 8b 7d 08"),
    "Native_GetLocalPlayerId": bytes.fromhex("55 8b ec 51 a1"),
    "Native_GetEntityPos": bytes.fromhex("55 8b ec 83 e4 f8 83 ec 08 8b 45 10"),
    "Native_GetEntityAngles": bytes.fromhex("55 8b ec 83 ec 10 8b 08 8b 40 04 53"),
    "Native_SetEntityAngle": bytes.fromhex("55 8b ec 83 e4 f8 83 ec 08 8b 4d 0c 8b 45 08 f3 0f 10 45 14"),
    "Lua_PushStringEsi": bytes.fromhex("55 8b ec 51 8b 45 08 53 57 85 c0 75"),
    "LuaD_ProtectedParser": bytes.fromhex("55 8b ec 83 e4 f8 83 ec 14 53"),
    "Lua_GetS": bytes.fromhex("55 8b ec 8b 45 0c 8b 48 04 85"),
    "LuaD_Pcall": bytes.fromhex("55 8b ec 83 ec 10 53 56 57 8b"),
    "Lua_FCall": bytes.fromhex("55 8b ec 8b 45 0c 8b 48 04 8b"),
}

MODULE_RVAS = {
    "FC3.dll": {
        "CTimer_Update": 0x01627A00,
        "Lua_DoConsoleCommand": 0x00657820,
        "Native_GetLocalPlayerId": 0x00C79CB0,
        "Native_GetEntityPos": 0x00657B80,
        "Native_GetEntityAngles": 0x017C1680,
        "Native_SetEntityAngle": 0x00657B40,
        "Lua_PushStringEsi": 0x016168A0,
        "LuaD_ProtectedParser": 0x01605260,
        "Lua_GetS": 0x01612030,
        "LuaD_Pcall": 0x01604D90,
        "Lua_FCall": 0x01616030,
    },
    "FC3_d3d11.dll": {
        "CTimer_Update": 0x01638970,
        "Lua_DoConsoleCommand": 0x0065EA10,
        "Native_GetLocalPlayerId": 0x00C80190,
        "Native_GetEntityPos": 0x0065ED70,
        "Native_GetEntityAngles": 0x017D22C0,
        "Native_SetEntityAngle": 0x0065ED30,
        "Lua_PushStringEsi": 0x01627800,
        "LuaD_ProtectedParser": 0x016161A0,
        "Lua_GetS": 0x01622F90,
        "LuaD_Pcall": 0x01615CD0,
        "Lua_FCall": 0x01626F90,
    },
}


class TestEngineSignaturesAndNet(unittest.TestCase):
    @unittest.skipUnless((GAME_BIN / "FC3.dll").is_file(), "Game binaries not present")
    def test_fc3_dx9_and_dx11_prologues_match(self) -> None:
        for mod_name, rva_map in MODULE_RVAS.items():
            dll = GAME_BIN / mod_name
            self.assertTrue(dll.is_file(), f"Missing {dll}")
            data = dll.read_bytes()
            pe = pefile.PE(data=data, fast_load=True)
            try:
                text = pe.sections[0]
                for fn_name, rva in rva_map.items():
                    expected = EXPECTED_PROLOGUES[fn_name]
                    off = text.PointerToRawData + (rva - text.VirtualAddress)
                    actual = data[off : off + len(expected)]
                    self.assertEqual(
                        actual,
                        expected,
                        f"{mod_name} {fn_name} @ RVA 0x{rva:08X} mismatch: {actual.hex()} != {expected.hex()}",
                    )
            finally:
                pe.close()

    @unittest.skipUnless((ELIB_DIR / "entitylibrary.fcb").is_file(), "Unpacked entitylibrary.fcb not present")
    def test_character_archetypes_present_in_entity_libraries(self) -> None:
        base_raw = (ELIB_DIR / "entitylibrary.fcb").read_bytes()
        for arch in (
            b"FC3_NPC:Companions/BaseCompanion_FC3.SAM_015_Sam",
            b"FC3_NPC:Companions/BaseCompanion_FC3.WIL_050_Olivier",
            b"FC3_NPC:Merc/BaseMerc_FC3.Rebel_Assaulter.Rebel_Assaulter_Allied",
            b"FC3_NPC:Villagers/BaseVillager_FC3.Villager_Poor_Male",
        ):
            self.assertIn(arch, base_raw, f"{arch.decode()} missing from base entitylibrary.fcb")

        full_fcb = ELIB_DIR / "entitylibrary_full.fcb"
        if full_fcb.is_file():
            full_raw = full_fcb.read_bytes()
            for arch in (
                b"FC3_NPC:Merc/UniqueMerc_FC3.Grant",
                b"FC3_NPC:Villagers/UniqueVillager_FC3.Grant",
                b"FC3_NPC:Companions/BaseCompanion_FC3.DEN_060_Jason",
            ):
                self.assertIn(arch, full_raw, f"{arch.decode()} missing from entitylibrary_full.fcb")

    @unittest.skipUnless(NET_TEST_EXE.is_file(), "fc3_net_test.exe not built yet")
    def test_four_player_native_udp_relay_and_handshake(self) -> None:
        res = subprocess.run([str(NET_TEST_EXE)], capture_output=True, text=True, timeout=20)
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        self.assertIn("ALL NATIVE TESTS PASSED", res.stdout)


if __name__ == "__main__":
    unittest.main()
