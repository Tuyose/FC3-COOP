#!/usr/bin/env python3
"""Offline checks for the FC3 1.05 candidate fingerprint audit."""

from __future__ import annotations

import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))

import audit_fc3_build  # noqa: E402
import discover_fc3_105_profile  # noqa: E402
import audit_fc3_105_lua_abi  # noqa: E402


GAME_DIR = Path(r"C:\Far Cry 3 Remastered")


@unittest.skipUnless(
    (GAME_DIR / "bin" / "FC3.dll").is_file()
    and (GAME_DIR / "bin" / "FC3_d3d11.dll").is_file(),
    "FC3 1.05 candidate binaries not present",
)
class TestFc3CandidateAudit(unittest.TestCase):
    def test_renderer_exports_are_present_and_fingerprinted(self) -> None:
        result = audit_fc3_build.audit(GAME_DIR)
        self.assertEqual(result["target_profile"], "FC3_105_candidate")
        self.assertFalse(all(result["matches_known_106_fingerprint"].values()))

        for relative in ("bin/FC3.dll", "bin/FC3_d3d11.dll"):
            anchors = result["files"][relative]["pe"]["export_anchors"]
            self.assertEqual(set(anchors), set(audit_fc3_build.EXPORT_ANCHORS))
            for anchor in audit_fc3_build.EXPORT_ANCHORS:
                self.assertRegex(anchors[anchor]["rva"], r"^0x[0-9A-F]{8}$")
                self.assertTrue(anchors[anchor]["first_bytes"])

    def test_local_player_binding_candidate_is_unique_per_renderer(self) -> None:
        result = discover_fc3_105_profile.discover(GAME_DIR)
        for relative in ("bin/FC3.dll", "bin/FC3_d3d11.dll"):
            candidates = result["modules"][relative]["binding_pairs"]["GetLocalPlayerId"]
            self.assertEqual(len(candidates), 1)
            self.assertTrue(candidates[0]["callback_in_executable_section"])

    def test_console_and_entity_binding_candidates_are_unique(self) -> None:
        result = discover_fc3_105_profile.discover(GAME_DIR)
        for relative in ("bin/FC3.dll", "bin/FC3_d3d11.dll"):
            candidates = result["modules"][relative]["nearby_callback_candidates"]
            for name in ("DoConsoleCommand", "GetEntityPosition", "GetEntityAngles"):
                self.assertEqual(len(candidates[name]), 1, (relative, name))

    def test_dx9_lua_load_and_protected_call_path_is_verified(self) -> None:
        result = audit_fc3_105_lua_abi.audit(GAME_DIR)
        self.assertTrue(result["verified"], result)
        self.assertEqual(result["rvas"]["ctimer_update"], "0x00258A2D")
        self.assertEqual(result["rvas"]["luaD_protectedparser"], "0x0028A256")
        self.assertEqual(result["rvas"]["luaD_pcall"], "0x0028A1C8")
        self.assertEqual(result["rvas"]["f_call"], "0x00289D03")
        self.assertEqual(result["rvas"]["lua_call_f"], "0x00273041")

    def test_dx9_native_player_and_entity_wrappers_have_expected_abi(self) -> None:
        result = audit_fc3_105_lua_abi.audit(GAME_DIR)
        self.assertTrue(result["native_accessors_verified"], result)
        self.assertEqual(result["native_rvas"]["get_local_player_id"], "0x013230E8")
        self.assertEqual(result["native_rvas"]["get_entity_pos"], "0x0134CF51")
        self.assertEqual(result["native_rvas"]["get_entity_angles"], "0x0134CEE9")


if __name__ == "__main__":
    unittest.main()
