"""Interactive Player 2 Controller for 1-PC live co-op testing against a running Far Cry 3 Host.

Connects over real UDP protocol v2 to 127.0.0.1:47353, spawns Player 2 beside the Host,
and lets you move Player 2 with W/A/S/D or on-screen buttons, toggle crouch, teleport to Host,
and cast consensus cutscene skip votes.
"""
from __future__ import annotations

import math
import socket
import struct
import threading
import time
import tkinter as tk
from tkinter import ttk

MAGIC = 0x46433343
VER = 3
BUILD = 0x20261209
HDR_FMT = "<IHBBBBHHHII"
HDR_SIZE = struct.calcsize(HDR_FMT)


class Player2App(tk.Tk):
    def __init__(self, host_ip: str = "127.0.0.1", port: int = 47353):
        super().__init__()
        self.title("Far Cry 3 - Player 2 Live Controller (UDP 47353)")
        self.geometry("380x310")
        self.resizable(False, False)
        self.attributes("-topmost", True)

        self.addr = (host_ip, port)
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.setblocking(False)
        self.seq = 1
        self.running = True

        self.slot: int | None = None
        self.host_pos: list[float] | None = None
        self.pos: list[float] | None = None
        self.yaw = 0.0
        self.stance = 0
        self.keys: set[str] = set()

        self.status_var = tk.StringVar(value="Connecting to Host (127.0.0.1:47353)...")
        self.pos_var = tk.StringVar(value="Pos: waiting for Host...")
        self.stance_var = tk.StringVar(value="Stance: Stand")

        self._build_ui()
        self.bind("<KeyPress>", self._on_key_down)
        self.bind("<KeyRelease>", self._on_key_up)
        self.protocol("WM_DELETE_WINDOW", self._on_close)

        threading.Thread(target=self._net_loop, daemon=True).start()
        self.after(100, self._update_labels)

    def _build_ui(self):
        pad = {"padx": 10, "pady": 4}
        ttk.Label(self, textvariable=self.status_var, font=("Segoe UI", 9, "bold")).pack(anchor="w", **pad)
        ttk.Label(self, textvariable=self.pos_var, font=("Consolas", 9)).pack(anchor="w", **pad)
        ttk.Label(self, textvariable=self.stance_var).pack(anchor="w", **pad)

        ttk.Label(self, text="Hold W/A/S/D (or click buttons) to move Player 2:").pack(anchor="w", **pad)
        grid = ttk.Frame(self)
        grid.pack(pady=4)
        self._hold_btn(grid, "W (North)", "w", 0, 1)
        self._hold_btn(grid, "A (West)", "a", 1, 0)
        self._hold_btn(grid, "S (South)", "s", 1, 1)
        self._hold_btn(grid, "D (East)", "d", 1, 2)
        self._hold_btn(grid, "Q (Up)", "q", 0, 0)
        self._hold_btn(grid, "E (Down)", "e", 0, 2)

        btns = ttk.Frame(self)
        btns.pack(fill="x", padx=10, pady=8)
        ttk.Button(btns, text="Teleport to Host", command=self.teleport_to_host).pack(side="left", padx=4)
        ttk.Button(btns, text="Toggle Crouch", command=self.toggle_crouch).pack(side="left", padx=4)
        ttk.Button(btns, text="Vote Skip (F8)", command=self.vote_skip).pack(side="left", padx=4)

    def _hold_btn(self, parent, text, key, r, c):
        b = ttk.Button(parent, text=text, width=10)
        b.grid(row=r, column=c, padx=3, pady=3)
        b.bind("<ButtonPress-1>", lambda _e: self.keys.add(key))
        b.bind("<ButtonRelease-1>", lambda _e: self.keys.discard(key))

    def _on_key_down(self, event):
        k = (event.keysym or "").lower()
        if k in ("w", "a", "s", "d", "q", "e", "up", "down", "left", "right"):
            self.keys.add({"up": "w", "down": "s", "left": "a", "right": "d"}.get(k, k))

    def _on_key_up(self, event):
        k = (event.keysym or "").lower()
        self.keys.discard({"up": "w", "down": "s", "left": "a", "right": "d"}.get(k, k))

    def teleport_to_host(self):
        if self.host_pos:
            self.pos = [self.host_pos[0] + 2.5, self.host_pos[1], self.host_pos[2]]

    def toggle_crouch(self):
        self.stance = 0 if self.stance else 1

    def vote_skip(self):
        if self.slot is not None:
            payload = struct.pack("<BIB", self.slot, 0, 1)
            self._send_pkt(12, self.slot, payload, flags=1)
            self.status_var.set(f"Connected (Slot {self.slot}) - Sent Cutscene Skip Vote!")

    def _send_pkt(self, ptype: int, slot: int, payload: bytes, flags: int = 0):
        ts_ms = int(time.monotonic() * 1000) & 0xFFFFFFFF
        hdr = struct.pack(
            HDR_FMT, MAGIC, VER, ptype, flags, slot, 0, len(payload), self.seq & 0xFFFF, 0, 0, ts_ms
        )
        self.seq += 1
        try:
            self.sock.sendto(hdr + payload, self.addr)
        except OSError:
            pass

    def _net_loop(self):
        hello = struct.pack("<HII32s", VER, BUILD, 0x22224444, b"Player2")
        last_hb = 0.0
        last_send = 0.0
        last_rx = 0.0
        frame = 1

        while self.running:
            for _ in range(16):
                try:
                    data, _ = self.sock.recvfrom(2048)
                    if len(data) >= HDR_SIZE:
                        magic, _ver, ptype, _flags, _ss, _res, plen, _sseq, _ack, _abits, _ts = struct.unpack_from(HDR_FMT, data, 0)
                        payload = data[HDR_SIZE : HDR_SIZE + plen]
                        if magic == MAGIC:
                            last_rx = time.time()
                        if magic == MAGIC and ptype == 2 and len(payload) >= 9 and payload[0] == 0:
                            self.slot = payload[1]
                        elif magic == MAGIC and ptype == 17:
                            self.slot = None
                        elif magic == MAGIC and ptype == 4 and len(payload) >= 52:
                            sl, fl, _st, _arch, _fr, x, y, z, *_ = struct.unpack_from("<BBBBI3f3f3ffI", payload, 0)
                            if sl == 0 and (fl & 1):
                                self.host_pos = [x, y, z]
                                if self.pos is None:
                                    self.pos = [x + 2.5, y, z]
                except BlockingIOError:
                    break
                except OSError:
                    break

            now = time.time()
            if self.slot is not None and last_rx > 0.0 and (now - last_rx) > 4.0:
                self.slot = None
            if self.slot is None:
                if now - last_hb >= 0.5:
                    last_hb = now
                    self._send_pkt(1, 0xFF, hello)
            else:
                if now - last_hb >= 1.0:
                    last_hb = now
                    self._send_pkt(10, self.slot, b"\x01")
                if self.pos is not None and now - last_send >= 0.033:
                    dt = min(now - last_send, 0.1) if last_send else 0.033
                    last_send = now
                    vx = vy = vz = 0.0
                    move_speed = 4.2
                    if "w" in self.keys:
                        vy += move_speed
                    if "s" in self.keys:
                        vy -= move_speed
                    if "d" in self.keys:
                        vx += move_speed
                    if "a" in self.keys:
                        vx -= move_speed
                    if "q" in self.keys:
                        vz += move_speed * 0.5
                    if "e" in self.keys:
                        vz -= move_speed * 0.5
                    if vx != 0.0 or vy != 0.0:
                        self.yaw = math.atan2(vy, vx)
                    self.pos[0] += vx * dt
                    self.pos[1] += vy * dt
                    self.pos[2] += vz * dt
                    tf = struct.pack(
                        "<BBBBI3f3f3ffI",
                        self.slot, 1, self.stance, self.slot, frame,
                        self.pos[0], self.pos[1], self.pos[2],
                        0.0, 0.0, self.yaw,
                        vx, vy, vz,
                        100.0, 0,
                    )
                    frame += 1
                    self._send_pkt(4, self.slot, tf)
            time.sleep(0.008)

    def _update_labels(self):
        if self.slot is not None:
            self.status_var.set(f"Connected to Host! (Player 2 = Slot {self.slot})")
        else:
            self.status_var.set("Waiting for Host (127.0.0.1:47353)...")
        if self.pos is not None:
            self.pos_var.set(f"P2 Pos: ({self.pos[0]:.1f}, {self.pos[1]:.1f}, {self.pos[2]:.1f})")
        self.stance_var.set("Stance: Crouch" if self.stance else "Stance: Stand")
        if self.running:
            self.after(100, self._update_labels)

    def _on_close(self):
        self.running = False
        if self.slot is not None:
            try:
                self._send_pkt(17, self.slot, struct.pack("<BB", self.slot, 0))
            except OSError:
                pass
        try:
            self.sock.close()
        except OSError:
            pass
        self.destroy()


if __name__ == "__main__":
    Player2App().mainloop()
