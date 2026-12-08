"""Unit tests for the GitHub Releases auto-updater (tools/fc3_updater.py)."""
from __future__ import annotations

import hashlib
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

TOOLS = Path(__file__).resolve().parent.parent / "tools"
if str(TOOLS) not in sys.path:
    sys.path.insert(0, str(TOOLS))

import fc3_updater  # noqa: E402


class UpdaterTest(unittest.TestCase):
    def test_version_comparison(self):
        self.assertTrue(fc3_updater.is_newer("v0.2.1", "0.2.0"))
        self.assertTrue(fc3_updater.is_newer("1.0.0", "0.9.9"))
        self.assertTrue(fc3_updater.is_newer("v2.0.0", "2.0.0-rc2"))
        self.assertTrue(fc3_updater.is_newer("v2.0.0-rc2", "2.0.0-rc1"))
        self.assertFalse(fc3_updater.is_newer("v2.0.0-rc2", "2.0.0"))
        self.assertFalse(fc3_updater.is_newer("v0.2.0", "0.2.0"))
        self.assertFalse(fc3_updater.is_newer("v0.1.9", "0.2.0"))

    def test_parse_sha256sums(self):
        digest = "a" * 64
        text = f"# checksums\n{digest}  FC3_Campaign_Coop.exe\n"
        self.assertEqual(fc3_updater.parse_sha256sums(text, "FC3_Campaign_Coop.exe"), digest)
        self.assertIsNone(fc3_updater.parse_sha256sums(text, "other.exe"))

    def test_parse_release_payload(self):
        payload = {
            "tag_name": "v0.3.0",
            "html_url": "https://github.com/sockmilk1/FC3-Campaign-Coop/releases/tag/v0.3.0",
            "body": "Stage 3 update",
            "assets": [
                {"name": "FC3_Campaign_Coop.exe", "browser_download_url": "https://example.com/app.exe"},
                {"name": "SHA256SUMS.txt", "browser_download_url": "https://example.com/SHA256SUMS.txt"},
            ],
        }
        info = fc3_updater.parse_release_payload(payload, current_version="0.2.0")
        self.assertIsNotNone(info)
        self.assertTrue(info.is_update)
        self.assertEqual(info.version, "0.3.0")
        self.assertEqual(info.exe_url, "https://example.com/app.exe")
        self.assertEqual(info.sha256_url, "https://example.com/SHA256SUMS.txt")

    def test_download_verifies_sha256_and_rejects_mismatch(self):
        fake_exe = b"MZ_FAKE_EXE_PAYLOAD"
        good_hash = hashlib.sha256(fake_exe).hexdigest()
        bad_hash = "0" * 64

        class FakeResp:
            def __init__(self, data: bytes):
                self._data = data
                self._pos = 0
                self.headers = {"Content-Length": str(len(data))}

            def read(self, n: int = -1) -> bytes:
                if self._pos >= len(self._data):
                    return b""
                if n < 0:
                    out = self._data[self._pos :]
                    self._pos = len(self._data)
                    return out
                out = self._data[self._pos : self._pos + n]
                self._pos += len(out)
                return out

            def __enter__(self):
                return self

            def __exit__(self, *args):
                return False

        with tempfile.TemporaryDirectory() as td:
            dest = Path(td) / "FC3_Campaign_Coop.exe.new"
            info = fc3_updater.UpdateInfo(
                tag="v0.3.0",
                version="0.3.0",
                exe_url="https://example.com/app.exe",
                sha256_url="https://example.com/SHA256SUMS.txt",
                release_url="",
                notes="",
                is_update=True,
            )

            with mock.patch.object(fc3_updater, "_http_get_bytes", return_value=f"{good_hash}  FC3_Campaign_Coop.exe\n".encode()), \
                 mock.patch.object(fc3_updater.urllib.request, "urlopen", return_value=FakeResp(fake_exe)):
                out = fc3_updater.download_and_verify_update(info, dest)
                self.assertEqual(out.read_bytes(), fake_exe)

            dest.unlink()
            with mock.patch.object(fc3_updater, "_http_get_bytes", return_value=f"{bad_hash}  FC3_Campaign_Coop.exe\n".encode()), \
                 mock.patch.object(fc3_updater.urllib.request, "urlopen", return_value=FakeResp(fake_exe)):
                with self.assertRaises(ValueError):
                    fc3_updater.download_and_verify_update(info, dest)
                self.assertFalse(dest.exists())


if __name__ == "__main__":
    unittest.main()
