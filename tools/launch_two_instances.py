"""Launch TWO live Far Cry 3 instances on 1 PC (Host + Guest) for side-by-side co-op playtesting.

Instance 1 (Host):  IsHost=1, PlayerName=HostP1,  Log=bin/fc3_coop_p1.log, UDP 47353
Instance 2 (Guest): IsHost=0, PlayerName=GuestP2, Log=bin/fc3_coop_p2.log, connects to 127.0.0.1:47353

Both instances run with FC3_COOP_MULTI_INSTANCE=1 so dinput8.dll isolates Far Cry 3's
single-instance mutex per PID, and this script tiles both game windows side-by-side.
"""
from __future__ import annotations

import ctypes
import os
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

import fc3_setup  # noqa: E402

CANDIDATES = (
    ROOT / "AnkerGames/Games/Far Cry 3-671/Far Cry 3",
    Path(r"E:\Far Cry\AnkerGames\Games\Far Cry 3-671\Far Cry 3"),
)

user32 = ctypes.windll.user32


def find_game_dir() -> Path:
    saved = fc3_setup.load_config().get("game_dir", "")
    if saved and (Path(saved) / "bin/farcry3.exe").is_file():
        return Path(saved)
    for c in CANDIDATES:
        if (c / "bin/farcry3.exe").is_file():
            return c
    sys.exit("Could not locate Far Cry 3 folder. Run Launch_FC3_Coop.bat and install first.")


def find_hwnd_for_pid(pid: int) -> int | None:
    found: list[int] = []

    @ctypes.WINFUNCTYPE(ctypes.c_bool, ctypes.c_void_p, ctypes.c_void_p)
    def cb(hwnd, _lparam):
        if not user32.IsWindowVisible(hwnd):
            return True
        wpid = ctypes.c_ulong(0)
        user32.GetWindowThreadProcessId(hwnd, ctypes.byref(wpid))
        if wpid.value == pid:
            found.append(int(hwnd))
            return False
        return True

    user32.EnumWindows(cb, 0)
    return found[0] if found else None


def tile_windows(pid1: int, pid2: int, timeout_s: float = 25.0) -> None:
    sw = user32.GetSystemMetrics(0)
    sh = user32.GetSystemMetrics(1)
    half_w = sw // 2
    win_h = int(sh * 0.85)
    t0 = time.monotonic()
    tiled1 = tiled2 = False
    while time.monotonic() - t0 < timeout_s and not (tiled1 and tiled2):
        if not tiled1:
            h1 = find_hwnd_for_pid(pid1)
            if h1:
                user32.MoveWindow(h1, 0, 40, half_w, win_h, True)
                tiled1 = True
        if not tiled2:
            h2 = find_hwnd_for_pid(pid2)
            if h2:
                user32.MoveWindow(h2, half_w, 40, half_w, win_h, True)
                tiled2 = True
        time.sleep(0.5)


def main() -> None:
    use_dx11 = "--dx11" in sys.argv
    game = find_game_dir()
    bin_dir = game / "bin"
    exe = bin_dir / ("farcry3_d3d11.exe" if use_dx11 else "farcry3.exe")
    if not exe.is_file():
        sys.exit(f"Executable not found: {exe}")
    if not (bin_dir / "dinput8.dll").is_file():
        sys.exit("dinput8.dll not installed in game bin folder. Run Launch_FC3_Coop.bat -> Install / Update first.")

    print(f"Launching 2 side-by-side instances of {exe.name} from {bin_dir}")
    print("Tip: Set Far Cry 3 Video -> Window Mode = Windowed or Borderless for best 1-PC split-screen testing.")

    env_host = os.environ.copy()
    env_host.update({
        "FC3_COOP_MULTI_INSTANCE": "1",
        "FC3_COOP_IS_HOST": "1",
        "FC3_COOP_HOST_IP": "127.0.0.1",
        "FC3_COOP_PLAYER_NAME": "HostP1",
        "FC3_COOP_LOG_NAME": "fc3_coop_p1.log",
    })

    env_guest = os.environ.copy()
    env_guest.update({
        "FC3_COOP_MULTI_INSTANCE": "1",
        "FC3_COOP_IS_HOST": "0",
        "FC3_COOP_HOST_IP": "127.0.0.1",
        "FC3_COOP_PLAYER_NAME": "GuestP2",
        "FC3_COOP_LOG_NAME": "fc3_coop_p2.log",
    })

    p1 = subprocess.Popen([str(exe)], cwd=str(bin_dir), env=env_host)
    print(f"  [1/2] Started HOST  (PID={p1.pid}) -> bin\\fc3_coop_p1.log")
    time.sleep(2.5)
    p2 = subprocess.Popen([str(exe)], cwd=str(bin_dir), env=env_guest)
    print(f"  [2/2] Started GUEST (PID={p2.pid}) -> bin\\fc3_coop_p2.log")

    print("Waiting for game windows to tile side-by-side...")
    tile_windows(p1.pid, p2.pid)
    print("Both instances launched! Load your save in Host (left) and Guest (right).")


if __name__ == "__main__":
    main()
