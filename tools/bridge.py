"""Move positions between the puppet mod's text files and a friend's PC.

    python tools/bridge.py circle             puppet walks a circle (local test)
    python tools/bridge.py peer <friend_ip>   puppet shows where the friend is
"""
import argparse
import math
import os
import socket
import sys
import threading
import time
from pathlib import Path

GAME_BIN = Path(__file__).resolve().parent.parent / "AnkerGames/Games/Far Cry 3-671/Far Cry 3/bin"
PORT = 47353
MAX_BYTES = 100
PERIOD = 0.05
HEARTBEAT = b"hb\n"  # sent even without a position, so network and game problems look different


def parse(data: bytes):
    """"x y z\\n" -> three finite floats, else None. No newline means a half-written file."""
    if len(data) > MAX_BYTES or not data.endswith(b"\n"):
        return None
    try:
        values = tuple(map(float, data.split()))
    except ValueError:
        return None
    return values if len(values) == 3 and all(map(math.isfinite, values)) else None


PROMPT = ("When you can walk around in the story, press Enter here to show the other player. "
          "Before loading any save or dying again, stop with Ctrl+C.")


def watch_enter(event: threading.Event, stream=None) -> threading.Thread:
    """Set event when a line arrives on stdin; EOF (empty read) is not Enter."""
    def read():
        if (stream or sys.stdin).readline():
            event.set()
    thread = threading.Thread(target=read, daemon=True)
    thread.start()
    return thread


def writable(game_bin: Path) -> bool:
    probe = game_bin / "fc3_bridge_probe.tmp"
    try:
        probe.write_bytes(b"")
        probe.unlink()
    except OSError:
        return False
    return True


def read_player(game_bin: Path):
    """Raw bytes of a valid, fresh player position, else None (a stale file means no game running)."""
    path = game_bin / "fc3_player_pos.txt"
    try:
        if time.time() - path.stat().st_mtime > 2:
            return None
        data = path.read_bytes()
    except OSError:
        return None
    return data if parse(data) else None


def write_target(game_bin: Path, position) -> None:
    tmp = game_bin / "fc3_puppet_pos.tmp"
    try:
        tmp.write_bytes(("%.3f %.3f %.3f\n" % position).encode())
        os.replace(tmp, game_bin / "fc3_puppet_pos.txt")
    except PermissionError:
        pass  # the game has it open; the next write is 50 ms away


def remove_target(game_bin: Path) -> None:
    for name in ("fc3_puppet_pos.txt", "fc3_puppet_pos.tmp"):
        for _ in range(20):
            try:
                (game_bin / name).unlink(missing_ok=True)
                break
            except PermissionError:
                time.sleep(0.01)


class Peer:
    # shortcut: no authentication beyond the source IP, add a shared key if used over the open internet
    def __init__(self, friend_ip: str, game_bin: Path, port: int = PORT, friend_port: int = PORT):
        self.game_bin = game_bin
        self.friend = (socket.gethostbyname(friend_ip), friend_port)
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind(("", port))
        self.sock.setblocking(False)
        self.start = time.monotonic()
        self.last_packet = self.last_position = self.last_own = -math.inf
        self.next_heartbeat = self.start
        self.has_target = False
        self.enter = threading.Event()  # the target is written only once this is set
        self.shown = {}
        remove_target(game_bin)

    def show(self, topic: str, text: str) -> None:
        if self.shown.get(topic) != text:
            self.shown[topic] = text
            print(text, flush=True)

    def send(self, data: bytes) -> None:
        try:
            self.sock.sendto(data, self.friend)
        except OSError:
            pass  # network briefly unreachable

    def step(self) -> None:
        own = read_player(self.game_bin)
        if own:
            self.send(own)
        if time.monotonic() >= self.next_heartbeat:
            self.send(HEARTBEAT)
            self.next_heartbeat = time.monotonic() + 1

        latest, heard = None, False
        for _ in range(100):  # bounded, so a flood cannot stall sending
            try:
                data, address = self.sock.recvfrom(2048)
            except BlockingIOError:
                break
            except OSError:
                continue  # Windows: ConnectionResetError (friend not listening) or oversized datagram
            if address[0] == self.friend[0]:
                position = parse(data)
                latest = position or latest
                heard = heard or bool(position) or data == HEARTBEAT

        now = time.monotonic()
        if heard:
            self.last_packet = now
        if own:
            self.last_own = now
        if latest:
            self.last_position = now
        if latest and self.enter.is_set():
            self.has_target = True
            write_target(self.game_bin, latest)
        elif self.has_target and now - self.last_position > 3:
            self.has_target = False
            remove_target(self.game_bin)
        self.report(now)

    def report(self, now: float) -> None:
        # 3 s of grace everywhere: a half-written file or a lost packet is not a change of state.
        settled = now - self.start > 3
        reached = now - self.last_packet <= 3
        if reached or settled:
            self.show("network", "friend's helper: reached" if reached else
                      f"friend's helper: not reached - check both helpers are running, IPs, firewall UDP {PORT}")
        if reached:
            self.show("position", "receiving friend's position" if now - self.last_position <= 3 else
                      "friend's helper reached but their game is not sending")
        else:
            self.shown.pop("position", None)
        sending = now - self.last_own <= 3
        if sending or settled:
            self.show("own", "your game: sending your position" if sending else
                      "your game: not running, paused, or no story loaded")

    def close(self) -> None:
        self.sock.close()
        remove_target(self.game_bin)


def circle(game_bin: Path) -> None:
    remove_target(game_bin)
    print(PROMPT, flush=True)
    enter = threading.Event()
    watch_enter(enter)
    while not enter.is_set():  # polling keeps Ctrl+C working on Windows
        time.sleep(PERIOD)
    print("waiting for the game to write fc3_player_pos.txt", flush=True)
    while not (data := read_player(game_bin)):
        time.sleep(PERIOD)
    x, y, z = parse(data)
    print("circling around", x, y, z, "- Ctrl+C to stop", flush=True)
    start = time.monotonic()
    try:
        while True:
            angle = (time.monotonic() - start) / 10 * math.tau
            write_target(game_bin, (x + 4 * math.cos(angle), y + 4 * math.sin(angle), z))
            time.sleep(PERIOD)
    finally:
        remove_target(game_bin)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("mode", choices=("circle", "peer"))
    parser.add_argument("friend_ip", nargs="?")
    parser.add_argument("--game-bin", type=Path, default=GAME_BIN)
    args = parser.parse_args()
    if (args.mode == "peer") != bool(args.friend_ip):
        parser.error("peer needs <friend_ip>; circle takes none")
    if not args.game_bin.is_dir():
        parser.error(f"game bin not found: {args.game_bin}")
    if not writable(args.game_bin):
        parser.error(f"cannot write to {args.game_bin} - run this as administrator")

    try:
        if args.mode == "circle":
            circle(args.game_bin)
        else:
            peer = Peer(args.friend_ip, args.game_bin)
            print(f"UDP port {PORT}, waiting for {peer.friend[0]} - Ctrl+C to stop", flush=True)
            print(PROMPT, flush=True)
            watch_enter(peer.enter)
            try:
                while True:
                    peer.step()
                    time.sleep(PERIOD)
            finally:
                peer.close()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
