#!/usr/bin/env python3
"""Automated tests for tools/fc3_report.ps1 (report generation + 4 GB LAA apply/restore)."""

from __future__ import annotations

import struct
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SCRIPT = ROOT / "tools" / "fc3_report.ps1"


def make_pe32(path: Path, characteristics: int = 0x0102) -> bytes:
    buf = bytearray(0x200)
    buf[0:2] = b"MZ"
    struct.pack_into("<I", buf, 0x3C, 0x80)
    buf[0x80:0x84] = b"PE\x00\x00"
    struct.pack_into("<HHIIIHH", buf, 0x84, 0x014C, 1, 0x633A0000, 0, 0, 0xE0, characteristics)
    struct.pack_into("<H", buf, 0x98, 0x010B)
    path.parent.mkdir(parents=True, exist_ok=True)
    raw = bytes(buf)
    path.write_bytes(raw)
    return raw


def read_pe_characteristics(path: Path) -> int:
    b = path.read_bytes()
    pe = struct.unpack_from("<I", b, 0x3C)[0]
    return struct.unpack_from("<H", b, pe + 22)[0]


class TestReportTool(unittest.TestCase):
    def run_ps1(self, *extra_args: str) -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            [
                "powershell.exe",
                "-NoProfile",
                "-ExecutionPolicy",
                "Bypass",
                "-File",
                str(SCRIPT),
                "-NoPrompt",
                *extra_args,
            ],
            capture_output=True,
            text=True,
        )

    def test_report_and_4gb_apply_restore_roundtrip(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            game = tmp_path / "Far Cry 3"
            orig_dx9 = make_pe32(game / "bin" / "farcry3.exe", 0x0102)
            orig_dx11 = make_pe32(game / "bin" / "farcry3_d3d11.exe", 0x0102)
            make_pe32(game / "bin" / "FC3.dll", 0x2102)
            (game / "data_win32").mkdir(parents=True)
            (game / "data_win32" / "patch.fat").write_bytes(b"TEST_FAT")
            (game / "bin" / "fc3_coop.log").write_text("hello coop log\n", encoding="utf-8")

            report = tmp_path / "report1.txt"
            res1 = self.run_ps1("-GameDir", str(game), "-OutFile", str(report))
            self.assertEqual(res1.returncode, 0, res1.stdout + res1.stderr)
            text1 = report.read_text(encoding="utf-8")
            self.assertIn("LAA(4GB)=False", text1)
            self.assertIn("hello coop log", text1)

            # Apply 4 GB flag
            report2 = tmp_path / "report2.txt"
            res2 = self.run_ps1("-GameDir", str(game), "-OutFile", str(report2), "-Apply4GB")
            self.assertEqual(res2.returncode, 0, res2.stdout + res2.stderr)
            self.assertEqual(read_pe_characteristics(game / "bin" / "farcry3.exe"), 0x0122)
            self.assertEqual(read_pe_characteristics(game / "bin" / "farcry3_d3d11.exe"), 0x0122)
            self.assertTrue((game / "bin" / "farcry3.exe.before4gb").is_file())
            self.assertIn("LAA(4GB)=True", report2.read_text(encoding="utf-8"))

            # Restore original 2 GB exe from .before4gb
            report3 = tmp_path / "report3.txt"
            res3 = self.run_ps1("-GameDir", str(game), "-OutFile", str(report3), "-Restore4GB")
            self.assertEqual(res3.returncode, 0, res3.stdout + res3.stderr)
            self.assertEqual((game / "bin" / "farcry3.exe").read_bytes(), orig_dx9)
            self.assertEqual((game / "bin" / "farcry3_d3d11.exe").read_bytes(), orig_dx11)


if __name__ == "__main__":
    unittest.main()
