#!/usr/bin/env python3
"""Automated unit & integration tests for audit_game, fc3_coop_launcher, and Gibbed.Dunia2."""

from __future__ import annotations

import datetime as dt
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "scripts"))
sys.path.insert(0, str(ROOT / "launcher"))

import audit_game  # noqa: E402
import fc3_coop_launcher as launcher  # noqa: E402


def make_minimal_pe(path: Path, build_date_utc: str = "2022-10-03") -> None:
    """Create a minimal valid x86 PE header with a specific TimeDateStamp."""
    ts = int(
        dt.datetime.strptime(build_date_utc, "%Y-%m-%d")
        .replace(tzinfo=dt.timezone.utc)
        .timestamp()
    )
    buf = bytearray(0x200)
    buf[0:2] = b"MZ"
    struct.pack_into("<I", buf, 0x3C, 0x80)
    buf[0x80:0x84] = b"PE\x00\x00"
    # Machine=0x014C (x86), NumSections=1, TimeDateStamp=ts, OptHeaderSize=0xE0
    struct.pack_into("<HHIIIHH", buf, 0x84, 0x014C, 1, ts, 0, 0, 0xE0, 0x0102)
    struct.pack_into("<H", buf, 0x98, 0x10B)  # PE32 optional header magic
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(bytes(buf))


class TestAuditAndLauncher(unittest.TestCase):
    def test_audit_detects_version_106(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            game_dir = Path(tmp) / "Far Cry 3"
            make_minimal_pe(game_dir / "bin" / "FC3.dll", "2022-10-03")
            make_minimal_pe(game_dir / "bin" / "FC3_d3d11.dll", "2022-10-03")
            (game_dir / "data_win32").mkdir(parents=True, exist_ok=True)
            (game_dir / "data_win32" / "patch.fat").write_bytes(b"FAT2_VANILLA")
            (game_dir / "data_win32" / "patch.dat").write_bytes(b"DAT_VANILLA")

            manifest = audit_game.audit_directory(game_dir)
            self.assertIn("1.06", manifest["detected_version"])
            self.assertTrue(manifest["files"]["bin/FC3.dll"]["pe"]["is_pe"])
            self.assertEqual(manifest["files"]["bin/FC3.dll"]["pe"]["arch"], "x86")
            self.assertEqual(manifest["files"]["bin/FC3.dll"]["pe"]["build_date"], "2022-10-03")

    def test_install_and_restore_vanilla_roundtrip(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            game_dir = tmp_path / "game"
            mod_dir = tmp_path / "mod"

            # Vanilla files
            (game_dir / "data_win32").mkdir(parents=True)
            (game_dir / "bin").mkdir(parents=True)
            vanilla_fat = b"VANILLA_PATCH_FAT_BYTES_12345"
            vanilla_dat = b"VANILLA_PATCH_DAT_BYTES_67890"
            (game_dir / "data_win32" / "patch.fat").write_bytes(vanilla_fat)
            (game_dir / "data_win32" / "patch.dat").write_bytes(vanilla_dat)

            # Mod overlay (overwrites patch.fat/dat + adds new bgfc3.dll)
            (mod_dir / "data_win32").mkdir(parents=True)
            (mod_dir / "bin").mkdir(parents=True)
            (mod_dir / "data_win32" / "patch.fat").write_bytes(b"MODDED_FAT")
            (mod_dir / "data_win32" / "patch.dat").write_bytes(b"MODDED_DAT")
            (mod_dir / "bin" / "bgfc3_test.dll").write_bytes(b"ADDED_BY_MOD")

            # Install twice to verify original vanilla backup is never overwritten
            res1 = launcher.install_mod(game_dir, mod_dir)
            self.assertEqual(res1["installed_count"], 3)
            self.assertEqual((game_dir / "data_win32" / "patch.fat").read_bytes(), b"MODDED_FAT")
            self.assertTrue((game_dir / "bin" / "bgfc3_test.dll").is_file())

            (mod_dir / "data_win32" / "patch.fat").write_bytes(b"MODDED_FAT_V2")
            launcher.install_mod(game_dir, mod_dir)
            self.assertEqual((game_dir / "data_win32" / "patch.fat").read_bytes(), b"MODDED_FAT_V2")

            # Restore vanilla
            rest = launcher.restore_vanilla(game_dir)
            self.assertEqual(rest["status"], "restored")
            self.assertEqual(rest["restored"], 2)
            self.assertEqual(rest["removed"], 1)
            self.assertEqual((game_dir / "data_win32" / "patch.fat").read_bytes(), vanilla_fat)
            self.assertEqual((game_dir / "data_win32" / "patch.dat").read_bytes(), vanilla_dat)
            self.assertFalse((game_dir / "bin" / "bgfc3_test.dll").exists())
            self.assertFalse((game_dir / launcher.BACKUP_DIR_NAME).exists())

    def test_dunia2_pack_unpack_roundtrip(self) -> None:
        pack_exe = ROOT / "tools" / "dunia2" / "Gibbed.Dunia2.Pack.exe"
        unpack_exe = ROOT / "tools" / "dunia2" / "Gibbed.Dunia2.Unpack.exe"
        if not (pack_exe.is_file() and unpack_exe.is_file()):
            self.skipTest("Gibbed.Dunia2 tools not built yet")

        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            src = tmp_path / "src_tree"
            (src / "testfolder").mkdir(parents=True)
            payload = b"<xml>FarCry3CoopTestPayload</xml>\n"
            (src / "testfolder" / "sample.xml").write_bytes(payload)

            out_fat = tmp_path / "test_patch.fat"
            unpacked = tmp_path / "unpacked"

            p1 = subprocess.run([str(pack_exe), str(out_fat), str(src)], capture_output=True, text=True)
            self.assertEqual(p1.returncode, 0, msg=p1.stdout + p1.stderr)
            self.assertTrue(out_fat.is_file())
            self.assertTrue(out_fat.with_suffix(".dat").is_file())

            p2 = subprocess.run([str(unpack_exe), "-o", str(out_fat), str(unpacked)], capture_output=True, text=True)
            self.assertEqual(p2.returncode, 0, msg=p2.stdout + p2.stderr)

            extracted_files = [f for f in unpacked.rglob("*") if f.is_file()]
            self.assertEqual(len(extracted_files), 1)
            self.assertEqual(extracted_files[0].read_bytes(), payload)

    def test_domino_patcher_unlocks_fcxcoop_and_validates_lua(self) -> None:
        sys.path.insert(0, str(ROOT / "tools"))
        import domino_patcher  # noqa: E402

        sample = (
            "function export:Init(cbox)\n"
            "    local l0;\n"
            "    l0 = Boxes[GetPathID('Domino/System/GetCurrentGameMode.lua')];\n"
            "    l0.FCXSingle = self.f_15_FCXSingle;\n"
            "    l0.FCXCoop = DummyFunction;\n"
            "    l0:In();\n"
            "end;\n"
        )
        patched, rules = domino_patcher.patch_lua_text(sample)
        self.assertIn("unlock_fcxcoop_gate:1", rules)
        self.assertIn("l0.FCXCoop = self.f_15_FCXSingle;", patched)
        domino_patcher.validate_lua_syntax(patched, "sample.lua")

        # Verify idempotency: running again makes no additional changes
        patched2, rules2 = domino_patcher.patch_lua_text(patched)
        self.assertEqual(rules2, [])
        self.assertEqual(patched2, patched)

    def test_native_dinput8_dll_exports(self) -> None:
        dll = ROOT / "dist" / "FC3SeamlessCoop" / "mod" / "bin" / "dinput8.dll"
        if not dll.is_file():
            dll = ROOT / "build" / "native_x86" / "bin" / "Release" / "dinput8.dll"
        if not dll.is_file():
            self.skipTest("Native dinput8.dll not built yet")
        sys.path.insert(0, str(ROOT / "tests"))
        import verify_native_dll  # noqa: E402

        verify_native_dll.verify_dll(dll)

    def test_coop_playlist_patcher_sets_solo_start(self) -> None:
        sys.path.insert(0, str(ROOT / "tools"))
        import patch_coop_playlists  # noqa: E402

        sample_xml = (
            '<object name="Playlist">\n'
            '  <field name="name" value-String="Private Coop" type="String">Private Coop</field>\n'
            '  <field name="minPlayersInRound" value-Int32="2" type="BinHex">02000000</field>\n'
            '  <field name="maxPlayersInRound" value-Int32="4" type="BinHex">04000000</field>\n'
            '  <field name="matchCountdownInSecs" value-Int32="30" type="BinHex">1E000000</field>\n'
            '</object>\n'
        )
        patched, changes = patch_coop_playlists.patch_playlist_xml_text(sample_xml)
        self.assertEqual(len(changes), 1)
        self.assertIn('name="minPlayersInRound" value-Int32="1" type="BinHex">01000000<', patched)
        self.assertIn('name="maxPlayersInRound" value-Int32="4" type="BinHex">04000000<', patched)
        self.assertIn('name="matchCountdownInSecs" value-Int32="5" type="BinHex">05000000<', patched)

    def test_domino_patcher_wires_campaign_controller_into_enable_initial_spawn(self) -> None:
        sys.path.insert(0, str(ROOT / "tools"))
        import domino_patcher  # noqa: E402

        eis_path = ROOT / "work" / "owcoop_patch" / "domino" / "system" / "coop" / "allplayers" / "enableinitialspawn.lua"
        if not eis_path.is_file():
            self.skipTest("OpenWorldCoop enableinitialspawn.lua not unpacked")
        raw = eis_path.read_text(encoding="utf-8", errors="replace")
        patched, rules = domino_patcher.patch_lua_text(raw)
        self.assertIn("base_game_ammo_progression", rules)
        self.assertIn("boot_jas020_via_cmissionmanager", rules)
        self.assertIn("CAPI_Entity.TeleportEntity", patched)
        self.assertNotIn("CoopTeleportPlayer", patched)
        self.assertIn("FC3_CAMPAIGN_CHAIN", patched)
        self.assertIn("fc3_coop_campaign_state.txt", patched)
        domino_patcher.validate_lua_syntax(patched, "enableinitialspawn.lua")
        # Idempotency check
        patched2, rules2 = domino_patcher.patch_lua_text(patched)
        self.assertEqual(rules2, [])
        self.assertEqual(patched2, patched)

    def test_domino_patcher_fixes_waitingplaygame_and_missionblock_v2(self) -> None:
        sys.path.insert(0, str(ROOT / "tools"))
        import domino_patcher  # noqa: E402

        wpg_path = ROOT / "work" / "fc3_main" / "domino" / "system" / "waitingplaygame.lua"
        mb_path = ROOT / "work" / "fc3_main" / "domino" / "system" / "mission_flow" / "missionblock_v2.lua"
        if not (wpg_path.is_file() and mb_path.is_file()):
            self.skipTest("fc3_main waitingplaygame.lua / missionblock_v2.lua not unpacked")

        wpg_patched, wpg_rules = domino_patcher.patch_lua_text(wpg_path.read_text(encoding="utf-8", errors="replace"))
        self.assertIn("fix_waitingplaygame_fcxcoop", wpg_rules)
        self.assertIn('GetCurrentGameModeName() == "FCXCoop"', wpg_patched)
        domino_patcher.validate_lua_syntax(wpg_patched, "waitingplaygame.lua")
        self.assertEqual(domino_patcher.patch_lua_text(wpg_patched)[1], [])

        mb_patched, mb_rules = domino_patcher.patch_lua_text(mb_path.read_text(encoding="utf-8", errors="replace"))
        self.assertIn("auto_register_unscanned_missionblock", mb_rules)
        self.assertIn("RegisterMissionBlock", mb_patched)
        domino_patcher.validate_lua_syntax(mb_patched, "missionblock_v2.lua")
        self.assertEqual(domino_patcher.patch_lua_text(mb_patched)[1], [])

    def test_gamemodes_patcher_enables_sp_services_and_validates_xml(self) -> None:
        sys.path.insert(0, str(ROOT / "tools"))
        import patch_gamemodes  # noqa: E402

        gm_path = ROOT / "work" / "owcoop_patch" / "engine" / "gamemodes" / "gamemodesconfig.xml"
        if not gm_path.is_file():
            self.skipTest("OpenWorldCoop gamemodesconfig.xml not unpacked")
        raw = gm_path.read_text(encoding="utf-8", errors="replace")
        patched, changes = patch_gamemodes.patch_gamemodes_xml_text(raw)
        self.assertIn("enable_CAnimalService", changes)
        self.assertIn("enable_CAgentService", changes)


if __name__ == "__main__":
    unittest.main()
