import io
import socket
import sys
import tempfile
import threading
import time
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
import bridge  # noqa: E402


def free_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


class BridgeTest(unittest.TestCase):
    def test_parse_rejects_bad_input(self):
        self.assertEqual(bridge.parse(b"1 -2.5 3e1\n"), (1.0, -2.5, 30.0))
        for bad in (b"", b"1 2 3", b"1 2\n", b"1 2 3 4\n", b"a b c\n", b"nan 2 3\n",
                    b"1 inf 3\n", b"1 2 3" + b" " * 200 + b"\n", b"\xff\xfe 2 3\n"):
            self.assertIsNone(bridge.parse(bad), bad)

    def test_end_of_input_is_not_enter(self):
        for text, expected in (("", False), ("\n", True)):
            event = threading.Event()
            bridge.watch_enter(event, io.StringIO(text)).join(1)
            self.assertEqual(event.is_set(), expected, repr(text))

    def test_heartbeat_only(self):
        with tempfile.TemporaryDirectory() as da, tempfile.TemporaryDirectory() as db:
            pa, pb = free_port(), free_port()
            a = bridge.Peer("127.0.0.1", Path(da), pa, pb)
            b = bridge.Peer("127.0.0.1", Path(db), pb, pa)
            try:
                for _ in range(5):  # no game on either side
                    a.step()
                    b.step()
                    time.sleep(0.01)
                self.assertEqual(a.shown["network"], "friend's helper: reached")
                self.assertEqual(a.shown["position"], "friend's helper reached but their game is not sending")
                self.assertNotIn("own", a.shown)  # still in the 3 s grace
                self.assertFalse((Path(da) / "fc3_puppet_pos.txt").exists())

                a.start -= 4
                a.last_packet -= 4
                a.step()
                self.assertIn("not reached", a.shown["network"])
                self.assertEqual(a.shown["own"], "your game: not running, paused, or no story loaded")
                self.assertNotIn("position", a.shown)
            finally:
                a.close()
                b.close()

    def test_loopback_exchange(self):
        with tempfile.TemporaryDirectory() as da, tempfile.TemporaryDirectory() as db:
            a_bin, b_bin = Path(da), Path(db)
            (a_bin / "fc3_player_pos.txt").write_bytes(b"1 2 3\n")
            (b_bin / "fc3_player_pos.txt").write_bytes(b"4 5 6\n")
            pa, pb = free_port(), free_port()
            a = bridge.Peer("127.0.0.1", a_bin, pa, pb)
            b = bridge.Peer("127.0.0.1", b_bin, pb, pa)
            try:
                for _ in range(5):  # before Enter: positions arrive but nothing is written
                    a.step()
                    b.step()
                    time.sleep(0.01)
                self.assertEqual(a.shown["position"], "receiving friend's position")
                self.assertFalse((a_bin / "fc3_puppet_pos.txt").exists())
                a.enter.set()
                b.enter.set()
                for _ in range(10):
                    a.step()
                    b.step()
                    time.sleep(0.01)
                self.assertEqual((a_bin / "fc3_puppet_pos.txt").read_bytes(), b"4.000 5.000 6.000\n")
                self.assertEqual((b_bin / "fc3_puppet_pos.txt").read_bytes(), b"1.000 2.000 3.000\n")

                self.assertEqual(a.shown["position"], "receiving friend's position")
                self.assertEqual(a.shown["own"], "your game: sending your position")

                # friend's game stops but their helper keeps beating: the target file disappears
                (b_bin / "fc3_player_pos.txt").unlink()
                a.step()
                a.last_position -= 4
                b.next_heartbeat = 0
                b.step()
                time.sleep(0.01)
                a.step()
                self.assertFalse((a_bin / "fc3_puppet_pos.txt").exists())
                self.assertEqual(a.shown["network"], "friend's helper: reached")
                self.assertEqual(a.shown["position"], "friend's helper reached but their game is not sending")
            finally:
                a.close()
                b.close()
            self.assertFalse((b_bin / "fc3_puppet_pos.txt").exists())


if __name__ == "__main__":
    unittest.main()
