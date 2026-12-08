"""Builds the friend package and runs setup/restore on a temporary fake game folder. Close the game first."""
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import fc3_setup  # noqa: E402
import make_friend_package  # noqa: E402
import puppet_proof  # noqa: E402

# Read only: the originals are copied into a temp folder.
ORIGINALS = ROOT / "AnkerGames/Games/Far Cry 3-671/Far Cry 3/_fc3_coop_backup/files"


class FriendPackageTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.zip = make_friend_package.build()

    @unittest.skipUnless((ORIGINALS / "data_win32/patch.fat").is_file(), "original patch not available")
    def test_friend_build_matches_host_build(self):
        """Builds only (nothing installed), so it also runs while the game is open."""
        host = ROOT / "dist/PuppetProofSkip/data_win32/patch.fat"
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            package = tmp / "friend package"
            zipfile.ZipFile(self.zip).extractall(package)
            code = ("import sys; from pathlib import Path; sys.path.insert(0, sys.argv[1]); import fc3_setup; "
                    "o, w, b = map(Path, sys.argv[2:]); fc3_setup.build(o.parents[1], o, w, b)")

            def build(original):
                (tmp / "work").mkdir(exist_ok=True)
                return subprocess.run([sys.executable, "-c", code, str(package), str(original),
                                       str(tmp / "work"), str(tmp / "built")], capture_output=True, text=True)

            result = build(ORIGINALS / "data_win32/patch.fat")
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

            def unpacked(fat, name):
                puppet_proof.run(package / "dunia2/Gibbed.Dunia2.Unpack.exe", "-o", fat, tmp / name)
                return {p.relative_to(tmp / name).as_posix(): fc3_setup.sha256(p)
                        for p in (tmp / name).rglob("*") if p.is_file()}

            self.assertEqual(unpacked(tmp / "built/data_win32/patch.fat", "friend"), unpacked(host, "host"))

            # the mod copied in by hand must not be taken for the original game
            with zipfile.ZipFile(package / "SkipCutscenes.zip") as mod:
                for name in ("patch.dat", "patch.fat"):
                    (tmp / name).write_bytes(mod.read(f"Far Cry 3/data_win32/{name}"))
            result = build(tmp / "patch.fat")
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("already has Skip Cutscenes", result.stderr)

    def test_zip_has_no_game_files(self):
        archive = zipfile.ZipFile(self.zip)
        self.assertEqual(archive.getinfo("SkipCutscenes.zip").compress_type, zipfile.ZIP_STORED)
        names = archive.namelist()
        for bad in (".fat", ".dat", ".lua", ".bik", ".pdb", "/Far Cry 3.json"):
            self.assertEqual([n for n in names if n.lower().endswith(bad.lower())], [], bad)
        self.assertNotIn("config.json", names)
        for needed in (
            "Setup.bat",
            "Restore.bat",
            "Play.bat",
            "Report.bat",
            "FC3_Report.ps1",
            "dinput8.dll",
            "README.txt",
            "dunia2/projects/current.txt",
        ):
            self.assertIn(needed, names)

    @unittest.skipUnless((ORIGINALS / "data_win32/patch.fat").is_file(), "original patch not available")
    def test_setup_then_restore(self):
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            package, game, stub = tmp / "friend package", tmp / "Far Cry 3", tmp / "stub"
            zipfile.ZipFile(self.zip).extractall(package)
            (game / "bin").mkdir(parents=True)
            (game / "data_win32").mkdir()
            (game / "bin/fc3_puppet_pos.txt").write_text("1 2 3\n")
            (game / "bin/ApiLocalStorage/46").mkdir(parents=True)
            (game / "bin/ApiLocalStorage/46/0x1.save").write_bytes(b"SAVE_DATA_1")

            # Add non-LAA farcry3.exe and pre-4GB-patched farcry3_d3d11.exe (+ .before4gb)
            def make_pe(chars: int) -> bytes:
                buf = bytearray(0x200)
                buf[0:2] = b"MZ"
                struct.pack_into("<I", buf, 0x3C, 0x80)
                buf[0x80:0x84] = b"PE\x00\x00"
                struct.pack_into("<HHIIIHH", buf, 0x84, 0x014C, 1, 0x633A0000, 0, 0, 0xE0, chars)
                struct.pack_into("<H", buf, 0x98, 0x010B)
                return bytes(buf)

            orig_dx9 = make_pe(0x0102)
            orig_dx11 = make_pe(0x0102)
            laa_dx11 = make_pe(0x0122)
            (game / "bin/farcry3.exe").write_bytes(orig_dx9)
            (game / "bin/farcry3_d3d11.exe.before4gb").write_bytes(orig_dx11)
            (game / "bin/farcry3_d3d11.exe").write_bytes(laa_dx11)

            for rel in fc3_setup.FILES:
                shutil.copyfile(ORIGINALS / rel, game / rel)
            original = {rel: fc3_setup.sha256(game / rel) for rel in fc3_setup.FILES}
            self.assertEqual(original["data_win32/patch.fat"], fc3_setup.KNOWN_FAT)
            # the friend has no luaparser
            stub.mkdir()
            (stub / "luaparser.py").write_text("raise ImportError('not installed')\n")

            def run(*args, answer=""):
                return subprocess.run([sys.executable, str(package / "fc3_setup.py"), *args], capture_output=True,
                                      input=answer, text=True, env={**os.environ, "PYTHONPATH": str(stub)})

            def hashes():
                return {rel: fc3_setup.sha256(game / rel) for rel in fc3_setup.FILES}

            backup = game / fc3_setup.BACKUP
            leftover = game / "bin/fc3_puppet_pos.txt"
            for attempt in range(2):  # the second run must build from the backup, not the patched file
                if attempt:  # the tool's cached list path must not break a moved package
                    self.assertTrue((package / "dunia2/projects/Far Cry 3.json").is_file())
                    package = package.rename(tmp / "moved package")
                result = run("setup", f'"{game}"')
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertNotIn("WARNING", result.stdout)
                self.assertFalse(leftover.exists())
                for rel in fc3_setup.FILES:
                    self.assertEqual(fc3_setup.sha256(backup / "files" / rel), original[rel])
                self.assertNotEqual(fc3_setup.sha256(game / "data_win32/patch.fat"), fc3_setup.KNOWN_FAT)
                self.assertTrue((game / "bin/dinput8.dll").is_file())
                self.assertTrue((game / "bin/fc3_coop.ini").is_file())
                self.assertTrue(any((game / "_fc3_save_backups").rglob("0x1.save")))
                self.assertEqual(struct.unpack_from("<H", (game / "bin/farcry3.exe").read_bytes(), 0x80 + 22)[0], 0x0122)

            # patched game without its backup: refuse, and record nothing as "original"
            backup.rename(tmp / "saved backup")
            result = run("setup", str(game))
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("already patched", result.stderr)
            self.assertFalse(backup.exists())
            (tmp / "saved backup").rename(backup)

            manifest = backup / "backup_manifest.json"
            good = manifest.read_bytes()
            manifest.write_bytes(good[:20])
            for command in ("setup", "restore"):
                result = run(command, str(game), answer="y\n")
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("damaged", result.stderr)
                self.assertNotIn("Traceback", result.stderr)
            manifest.write_bytes(good)

            # a game update or another mod: neither setup nor restore may overwrite it
            installed = (game / "data_win32/patch.fat").read_bytes()
            (game / "data_win32/patch.fat").write_bytes(installed + b"x")
            changed = hashes()
            for command in ("setup", "restore"):
                result = run(command, str(game), answer="y\n")
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("changed by something else", result.stderr)
                self.assertEqual(hashes(), changed)

            # half finished install (original fat, patched dat) is accepted
            shutil.copyfile(ORIGINALS / "data_win32/patch.fat", game / "data_win32/patch.fat")
            result = run("setup", str(game))
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertEqual(list(game.rglob("*.new")), [])

            patched = hashes()
            self.assertNotEqual(run("restore", answer="\n").returncode, 0)  # not confirmed
            self.assertEqual(hashes(), patched)
            result = run("restore", answer="y\n")
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertEqual(hashes(), original)
            self.assertEqual((game / "bin/farcry3.exe").read_bytes(), orig_dx9)
            self.assertEqual((game / "bin/farcry3_d3d11.exe").read_bytes(), orig_dx11)
            self.assertFalse((game / "bin/dinput8.dll").exists())
            self.assertFalse((game / "bin/fc3_coop.ini").exists())
            self.assertTrue(any((game / "_fc3_save_backups").rglob("0x1.save")))
            self.assertFalse(backup.exists())


if __name__ == "__main__":
    unittest.main()
