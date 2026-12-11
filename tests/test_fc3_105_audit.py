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


if __name__ == "__main__":
    unittest.main()
