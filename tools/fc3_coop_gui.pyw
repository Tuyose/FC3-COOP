"""Far Cry 3 Campaign Co-op - All-in-One GUI (with GitHub Releases Auto-Updater).

One self-contained window (and single-file .exe) for everything:
- Pick/auto-detect Far Cry 3 folder
- 1-click Install / Update (save backup + 4 GB LAA crash fix + native 32-bit dinput8.dll)
- Choose Host or Join, configure Cutscene Skip keybind (all-players consensus, default F8)
- Launch Far Cry 3 directly
- Restore originals cleanly
- Collect diagnostic report & open logs/backups
- Auto-update from GitHub Releases (sockmilk1/FC3-Campaign-Coop) with SHA-256 verification
"""
from __future__ import annotations

import io
import os
import re
import socket
import struct
import subprocess
import sys
import threading
import time
import tkinter as tk
import webbrowser
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path
from tkinter import filedialog, messagebox, scrolledtext, ttk

HERE = Path(__file__).resolve().parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

import fc3_setup  # noqa: E402
import fc3_updater  # noqa: E402

EXE_DIR = Path(sys.executable).resolve().parent if getattr(sys, "frozen", False) else HERE

CANDIDATES = (
    EXE_DIR.parent / "AnkerGames/Games/Far Cry 3-671/Far Cry 3",
    HERE.parent / "AnkerGames/Games/Far Cry 3-671/Far Cry 3",
    Path(r"E:\Far Cry\AnkerGames\Games\Far Cry 3-671\Far Cry 3"),
    Path(r"C:\Program Files (x86)\Steam\steamapps\common\Far Cry 3"),
    Path(r"C:\Program Files (x86)\Ubisoft\Ubisoft Game Launcher\games\Far Cry 3"),
    Path(r"D:\SteamLibrary\steamapps\common\Far Cry 3"),
    Path(r"E:\SteamLibrary\steamapps\common\Far Cry 3"),
)

SKIP_KEY_CHOICES = ("F6", "F7", "F8", "F9", "F10", "F11", "F12", "K", "BACKSPACE")


def looks_like_game(p: Path) -> bool:
    return (
        (p / "bin/FC3.dll").is_file()
        and (p / "data_win32/patch.fat").is_file()
        and ((p / "bin/farcry3.exe").is_file() or (p / "bin/farcry3_d3d11.exe").is_file())
    )


def detect_ips() -> list[tuple[str, str]]:
    out = []
    try:
        creationflags = getattr(subprocess, "CREATE_NO_WINDOW", 0)
        text = subprocess.check_output(["ipconfig"], text=True, errors="ignore", timeout=5, creationflags=creationflags)
    except Exception:
        return out
    adapter = ""
    for line in text.splitlines():
        if line and not line.startswith(" ") and line.strip().endswith(":"):
            adapter = line.strip().rstrip(":")
        m = re.search(r"IPv4.*?(\d+\.\d+\.\d+\.\d+)", line)
        if m and not m.group(1).startswith(("127.", "169.254.")):
            ip = m.group(1)
            kind = "Radmin VPN" if "radmin" in adapter.lower() or ip.startswith("26.") else \
                   "Tailscale" if ip.startswith("100.") else "LAN"
            out.append((kind, ip))
    return out


class App(tk.Tk):
    def __init__(self, *, auto_check_updates: bool = True):
        super().__init__()
        self.title(f"Far Cry 3 - Campaign Co-op v{fc3_updater.APP_VERSION} (up to 4 players)")
        self.geometry("780x690")
        self.minsize(720, 640)
        cfg = fc3_setup.load_config()
        saved_dir = cfg.get("game_dir", "")
        if not saved_dir or not looks_like_game(Path(saved_dir)):
            saved_dir = self.autodetect()
        self.game_var = tk.StringVar(value=saved_dir)
        self.name_var = tk.StringVar(value=cfg.get("player_name", os.environ.get("USERNAME", "Player")))
        self.role_var = tk.StringVar(value="host" if cfg.get("role") == "host" else "join")
        host_ip = cfg.get("host_ip", "")
        self.ip_var = tk.StringVar(value="" if host_ip == "127.0.0.1" else host_ip)
        self.skip_key_var = tk.StringVar(value=cfg.get("cutscene_skip_key", "F8"))
        self.loopback_var = tk.BooleanVar(value=bool(cfg.get("loopback_mode", False)))
        self.update_var = tk.StringVar(value=f"v{fc3_updater.APP_VERSION} (checking GitHub...)" if auto_check_updates else f"v{fc3_updater.APP_VERSION}")
        self.pending_update: fc3_updater.UpdateInfo | None = None
        self.status_vars = {k: tk.StringVar(value="...") for k in ("game", "install", "laa", "running", "session")}
        bundled = fc3_setup.find_native_dll()
        self._bundled_dll_sha = fc3_setup.sha256(bundled) if bundled else ""
        self.buttons: list[ttk.Button] = []
        self.build_ui()
        self.refresh_status()
        self.after(2000, self.poll)
        if auto_check_updates:
            self.after(400, lambda: self.check_updates_async(silent=True))

    def autodetect(self) -> str:
        for c in CANDIDATES:
            if looks_like_game(c):
                return str(c)
        return ""

    # ---------- UI ----------
    def build_ui(self):
        pad = {"padx": 10, "pady": 4}

        upd = ttk.LabelFrame(self, text=f"Updates ({fc3_updater.GITHUB_REPO})")
        upd.pack(fill="x", **pad)
        ttk.Label(upd, textvariable=self.update_var, font=("Segoe UI", 9, "bold")).pack(side="left", padx=8, pady=5)
        self.btn_apply_update = ttk.Button(upd, text="Download & Restart", command=self.do_apply_update)
        self.btn_apply_update.state(["disabled"])
        self.btn_apply_update.pack(side="right", padx=6, pady=4)
        self.btn_check_update = ttk.Button(upd, text="Check for Updates", command=lambda: self.check_updates_async(silent=False))
        self.btn_check_update.pack(side="right", padx=6, pady=4)

        f = ttk.LabelFrame(self, text="1. Far Cry 3 game folder (contains bin and data_win32)")
        f.pack(fill="x", **pad)
        ttk.Entry(f, textvariable=self.game_var).pack(side="left", fill="x", expand=True, padx=6, pady=6)
        ttk.Button(f, text="Browse...", command=self.browse).pack(side="left", padx=6)

        st = ttk.LabelFrame(self, text="Status")
        st.pack(fill="x", **pad)
        for i, (key, label) in enumerate((("game", "Game folder"), ("install", "Co-op mod installed"),
                                          ("laa", "4 GB crash fix"), ("running", "Far Cry 3 running"))):
            ttk.Label(st, text=label + ":").grid(row=i // 2, column=(i % 2) * 2, sticky="e", padx=6, pady=2)
            ttk.Label(st, textvariable=self.status_vars[key], font=("Segoe UI", 9, "bold")).grid(
                row=i // 2, column=(i % 2) * 2 + 1, sticky="w", padx=6)
        ttk.Label(st, text="Live session:").grid(row=2, column=0, sticky="e", padx=6, pady=2)
        ttk.Label(st, textvariable=self.status_vars["session"], font=("Consolas", 9)).grid(
            row=2, column=1, columnspan=3, sticky="w", padx=6)

        inst = ttk.LabelFrame(self, text="2. Install / update (instant native install - backs up saves & original files first)")
        inst.pack(fill="x", **pad)
        self.add_button(inst, "Install / Update", self.do_install, side="left")
        self.add_button(inst, "Restore originals", self.do_restore, side="right")

        play = ttk.LabelFrame(self, text="3. Play")
        play.pack(fill="x", **pad)
        row = ttk.Frame(play)
        row.pack(fill="x", padx=6, pady=4)
        ttk.Label(row, text="Your name:").pack(side="left")
        ttk.Entry(row, textvariable=self.name_var, width=16).pack(side="left", padx=6)
        ttk.Radiobutton(row, text="Host (I run the world)", variable=self.role_var, value="host",
                        command=self.role_changed).pack(side="left", padx=8)
        ttk.Radiobutton(row, text="Join a friend", variable=self.role_var, value="join",
                        command=self.role_changed).pack(side="left")
        ttk.Label(row, text="Skip cutscene key:").pack(side="left", padx=(14, 4))
        ttk.Combobox(row, textvariable=self.skip_key_var, values=SKIP_KEY_CHOICES, width=10, state="readonly").pack(side="left")

        self.join_row = ttk.Frame(play)
        self.join_row.pack(fill="x", padx=6, pady=2)
        ttk.Label(self.join_row, text="Host's IP address:").pack(side="left")
        ttk.Entry(self.join_row, textvariable=self.ip_var, width=22).pack(side="left", padx=6)
        ttk.Button(self.join_row, text="Test Host (UDP)", command=self.do_test_host).pack(side="left", padx=4)

        self.host_row = ttk.Frame(play)
        self.host_row.pack(fill="x", padx=6, pady=2)
        ips = detect_ips()
        self.my_ip = next((ip for k, ip in ips if k == "Radmin VPN"), ips[0][1] if ips else "")
        ttk.Label(self.host_row, text="Give friends this IP: " +
                  (", ".join(f"{ip} ({k})" for k, ip in ips) or "none found")).pack(side="left")
        ttk.Button(self.host_row, text="Copy", width=6, command=self.copy_ip).pack(side="left", padx=8)
        ttk.Checkbutton(
            self.host_row,
            text="Solo Test Mode (spawn SimGrant partner)",
            variable=self.loopback_var,
        ).pack(side="right", padx=6)

        launch_row = ttk.Frame(play)
        launch_row.pack(fill="x", padx=6, pady=2)
        self.add_button(launch_row, "Launch Far Cry 3", self.do_launch, side="left")
        ttk.Label(
            launch_row,
            text="Hotkeys: F7=Save | Skip Key (F8)=Vote Skip Cutscene (all players) | F9=TP to Host | F10=Status",
        ).pack(side="left", padx=8)

        tools = ttk.LabelFrame(self, text="Help")
        tools.pack(fill="x", **pad)
        self.add_button(tools, "Collect report (Desktop\\fc3_report.txt)", self.do_report, side="left")
        self.add_button(tools, "Open co-op log", self.open_log, side="left")
        self.add_button(tools, "Open save backups", self.open_saves, side="left")

        self.log = scrolledtext.ScrolledText(self, height=9, state="disabled", font=("Consolas", 9))
        self.log.pack(fill="both", expand=True, **pad)
        self.role_changed()

    def add_button(self, parent, text, cmd, side="left"):
        b = ttk.Button(parent, text=text, command=cmd)
        b.pack(side=side, padx=6, pady=6)
        self.buttons.append(b)
        return b

    def role_changed(self):
        if self.role_var.get() == "host":
            self.join_row.pack_forget()
            self.host_row.pack(fill="x", padx=6, pady=2)
        else:
            self.host_row.pack_forget()
            self.join_row.pack(fill="x", padx=6, pady=2)

    # ---------- auto-updater ----------
    def check_updates_async(self, *, silent: bool):
        self.btn_check_update.state(["disabled"])
        if not silent:
            self.update_var.set("Checking GitHub Releases...")

        def work():
            info = None
            err = None
            try:
                info = fc3_updater.check_for_update()
            except Exception as e:  # noqa: BLE001
                err = str(e)
            self.after(0, lambda: self._on_update_checked(info, err, silent=silent))

        threading.Thread(target=work, daemon=True).start()

    def _on_update_checked(self, info: fc3_updater.UpdateInfo | None, err: str | None, *, silent: bool):
        self.btn_check_update.state(["!disabled"])
        if err:
            self.update_var.set(f"v{fc3_updater.APP_VERSION} (offline / check failed)")
            if not silent:
                self.say(f"Update check failed: {err}")
            return
        if info is None:
            self.update_var.set(f"v{fc3_updater.APP_VERSION} (no release published yet)")
            return
        if info.is_update:
            self.pending_update = info
            self.update_var.set(f"Update available: v{info.version} (current: v{fc3_updater.APP_VERSION})")
            self.btn_apply_update.state(["!disabled"])
            self.say(f"New release {info.tag} is available on GitHub! Click 'Download & Restart' to auto-update.")
        else:
            self.pending_update = None
            self.btn_apply_update.state(["disabled"])
            self.update_var.set(f"v{fc3_updater.APP_VERSION} (up to date)")
            if not silent:
                self.say(f"You are on the latest version (v{fc3_updater.APP_VERSION}).")

    def do_apply_update(self):
        info = self.pending_update
        if not info:
            return
        if not fc3_updater.is_frozen_exe():
            if messagebox.askyesno(
                "Update available",
                f"Release {info.tag} is available. You are running from Python source; open the GitHub Release page?",
            ):
                webbrowser.open(info.release_url or f"https://github.com/{fc3_updater.GITHUB_REPO}/releases/latest")
            return

        current_exe = Path(sys.executable).resolve()
        new_exe = current_exe.with_name(current_exe.name + ".new")
        self.btn_apply_update.state(["disabled"])
        self.btn_check_update.state(["disabled"])
        self.say(f"Downloading {info.tag} from GitHub Releases...")

        def work():
            err = None
            try:
                def progress(done: int, total: int):
                    if total > 0:
                        pct = int(done * 100 / total)
                        self.after(0, lambda p=pct: self.update_var.set(f"Downloading v{info.version}... {p}%"))

                fc3_updater.download_and_verify_update(info, new_exe, progress_cb=progress)
            except Exception as e:  # noqa: BLE001
                err = str(e)
            self.after(0, lambda: self._on_update_downloaded(current_exe, new_exe, info, err))

        threading.Thread(target=work, daemon=True).start()

    def _on_update_downloaded(self, current_exe: Path, new_exe: Path, info: fc3_updater.UpdateInfo, err: str | None):
        if err:
            self.say(f"Auto-update failed: {err}")
            self.update_var.set(f"Update failed (v{fc3_updater.APP_VERSION})")
            self.btn_apply_update.state(["!disabled"])
            self.btn_check_update.state(["!disabled"])
            messagebox.showerror("Update failed", err)
            return
        self.say(f"Verified SHA-256 for v{info.version}. Restarting into updated app...")
        fc3_updater.launch_self_replace_and_restart(current_exe, new_exe)
        self.destroy()
        sys.exit(0)

    # ---------- helpers ----------
    def game(self) -> Path | None:
        p = Path(self.game_var.get().strip().strip('"'))
        if not looks_like_game(p):
            messagebox.showerror("Game folder", "Pick the Far Cry 3 folder that contains bin and data_win32.")
            return None
        return p

    def browse(self):
        d = filedialog.askdirectory(title="Select the Far Cry 3 folder")
        if d:
            self.game_var.set(d)
            self.refresh_status()

    def copy_ip(self):
        self.clipboard_clear()
        self.clipboard_append(self.my_ip)
        self.say(f"Copied {self.my_ip}")

    def say(self, text):
        self.log.configure(state="normal")
        self.log.insert("end", text.rstrip() + "\n")
        self.log.see("end")
        self.log.configure(state="disabled")

    def refresh_status(self):
        p = Path(self.game_var.get().strip().strip('"'))
        ok = looks_like_game(p)
        self.status_vars["game"].set("found" if ok else "not set")
        if ok:
            dll_path = p / "bin/dinput8.dll"
            has_backup = (p / fc3_setup.BACKUP).is_dir()
            if dll_path.is_file() and has_backup:
                if self._bundled_dll_sha and fc3_setup.sha256(dll_path) != self._bundled_dll_sha:
                    self.status_vars["install"].set("update ready (click Install / Update)")
                else:
                    self.status_vars["install"].set("yes (up to date)")
            else:
                self.status_vars["install"].set("no")
            laa = []
            for exe in fc3_setup.EXES:
                try:
                    with (p / exe).open("rb") as f:
                        hdr = f.read(0x40)
                        if len(hdr) >= 0x40 and hdr[:2] == b"MZ":
                            pe_off = int.from_bytes(hdr[0x3C:0x40], "little")
                            f.seek(pe_off + 22)
                            chars = int.from_bytes(f.read(2), "little")
                            laa.append(bool(chars & 0x0020))
                except OSError:
                    pass
            self.status_vars["laa"].set("on" if laa and all(laa) else "off")
        else:
            self.status_vars["install"].set("-")
            self.status_vars["laa"].set("-")
        try:
            creationflags = getattr(subprocess, "CREATE_NO_WINDOW", 0)
            tasks = subprocess.check_output(
                ["tasklist", "/FO", "CSV", "/NH"], errors="ignore", timeout=5, creationflags=creationflags
            ).lower()
            running = '"farcry3.exe"' in tasks or '"farcry3_d3d11.exe"' in tasks
        except Exception:
            running = False
        self.status_vars["running"].set("yes" if running else "no")
        self._refresh_live_session(p, running)

    def _refresh_live_session(self, game_dir: Path, running: bool):
        if not running or not looks_like_game(game_dir):
            self.status_vars["session"].set("idle (launch game to connect)")
            return
        log_path = game_dir / "bin/fc3_coop.log"
        if not log_path.is_file():
            self.status_vars["session"].set("running (waiting for co-op log...)")
            return
        try:
            tail = log_path.read_text(encoding="utf-8", errors="ignore").splitlines()[-25:]
            for line in reversed(tail):
                if "[Director] F10 Status:" in line:
                    self.status_vars["session"].set(line.split("Status:", 1)[1].strip())
                    return
                if "[Tick]" in line:
                    m = re.search(r"loaded=(\d+).*slot=(\d+)\s+peers=(\d+)", line)
                    if m:
                        self.status_vars["session"].set(
                            f"in-game={m.group(1)} | slot={m.group(2)} | peers={m.group(3)}"
                        )
                        return
            self.status_vars["session"].set("running (initializing...)")
        except OSError:
            self.status_vars["session"].set("running")

    def do_test_host(self):
        raw_ip = self.ip_var.get().strip()
        if not raw_ip:
            messagebox.showwarning("Host IP", "Enter the Host's IP address first.")
            return
        self.say(f"Testing Protocol v3 UDP reachability to {raw_ip}:{fc3_setup.DEFAULT_PORT}...")

        def probe():
            try:
                ip = socket.gethostbyname(raw_ip)
                s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
                s.settimeout(1.5)
                # Send Protocol v3 Hello probe (build_id=0) to check live Host reachability & version
                hello = struct.pack("<HII32s", 3, 0, 0xCAFEBABE, b"LobbyProbe")
                ts_ms = int(time.monotonic() * 1000) & 0xFFFFFFFF
                hdr = struct.pack("<IHBBBBHHHII", 0x46433343, 3, 1, 0, 0xFF, 0, len(hello), 1, 0, 0, ts_ms)
                t0 = time.monotonic()
                s.sendto(hdr + hello, (ip, fc3_setup.DEFAULT_PORT))
                data, _ = s.recvfrom(512)
                rtt = (time.monotonic() - t0) * 1000.0
                if len(data) >= 26 and struct.unpack_from("<I", data, 0)[0] == 0x46433343:
                    wstatus, slot = data[24], data[25]
                    if wstatus == 0:
                        disc = struct.pack("<BB", slot, 0)
                        dhdr = struct.pack("<IHBBBBHHHII", 0x46433343, 3, 17, 0, slot, 0, len(disc), 2, 0, 0, ts_ms)
                        s.sendto(dhdr + disc, (ip, fc3_setup.DEFAULT_PORT))
                        msg = f"Host {ip}:{fc3_setup.DEFAULT_PORT} REACHABLE! (RTT={rtt:.1f} ms, Protocol v3 OK)"
                    elif wstatus == 1:
                        msg = f"Host {ip} rejected probe: Protocol version mismatch (update both PCs)."
                    elif wstatus == 2:
                        msg = f"Host {ip} is REACHABLE (RTT={rtt:.1f} ms), but session is FULL."
                    else:
                        msg = f"Host {ip} replied with status={wstatus} (RTT={rtt:.1f} ms)."
                else:
                    msg = f"Unexpected UDP reply from {ip}:{fc3_setup.DEFAULT_PORT}."
                s.close()
            except socket.timeout:
                msg = f"No reply from {raw_ip}:{fc3_setup.DEFAULT_PORT} (Host not in-game yet or UDP 47353 blocked)."
            except OSError as e:
                msg = f"Network error probing {raw_ip}: {e}"
            self.after(0, lambda m=msg: self.say(m))

        threading.Thread(target=probe, daemon=True).start()

    def poll(self):
        self.refresh_status()
        self.after(3000, self.poll)

    def run_task(self, fn, done_msg):
        for b in self.buttons:
            b.state(["disabled"])
        buf = io.StringIO()

        def work():
            err = None
            try:
                with redirect_stdout(buf), redirect_stderr(buf):
                    fn()
            except SystemExit as e:
                if e.code not in (None, 0):
                    err = str(e.code)
            except Exception as e:  # noqa: BLE001
                err = f"{type(e).__name__}: {e}"
            self.after(0, lambda: self.finish(buf.getvalue(), err, done_msg))

        threading.Thread(target=work, daemon=True).start()

    def finish(self, output, err, done_msg):
        if output.strip():
            self.say(output)
        if err:
            self.say("ERROR: " + err)
            messagebox.showerror("Something went wrong", err)
        else:
            self.say(done_msg)
        for b in self.buttons:
            b.state(["!disabled"])
        self.refresh_status()

    # ---------- actions ----------
    def do_install(self):
        g = self.game()
        if not g:
            return
        self.say("Installing 4 GB crash fix, save backup, and native 4-player co-op DLL...")
        self.run_task(lambda: fc3_setup.setup(g, patch_archives=False), "Install finished.")

    def do_restore(self):
        g = self.game()
        if not g:
            return
        if not messagebox.askyesno("Restore", "Put the original game files back and remove the co-op mod?"):
            return
        self.run_task(lambda: fc3_setup.restore_game(g), "Restore finished.")

    def do_launch(self):
        g = self.game()
        if not g:
            return
        host = self.role_var.get() == "host"
        ip = self.ip_var.get().strip()
        if not host:
            try:
                ip = socket.gethostbyname(ip)
            except (OSError, UnicodeError):
                messagebox.showerror("Host IP", "Enter the host's IP address (for example the Radmin VPN one).")
                return
        if not (g / "bin/dinput8.dll").is_file():
            messagebox.showwarning("Not installed", "Click Install / Update first.")
            return
        name = self.name_var.get().strip() or "Player"
        skip_key = self.skip_key_var.get().strip() or "F8"
        loopback = bool(self.loopback_var.get()) if host else False
        self.run_task(
            lambda: fc3_setup.launch_game(g, name, host, ip, cutscene_skip_key=skip_key, loopback_mode=loopback),
            "Launching Far Cry 3...",
        )

    def do_report(self):
        script = fc3_setup.resource_path("fc3_report.ps1")
        if not script.is_file():
            script = fc3_setup.resource_path("FC3_Report.ps1")
        g = self.game_var.get().strip()
        out = Path.home() / "Desktop" / "fc3_report.txt"

        def work():
            creationflags = getattr(subprocess, "CREATE_NO_WINDOW", 0)
            subprocess.run(
                ["powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", str(script),
                 "-NoPrompt", "-GameDir", g, "-OutFile", str(out)],
                check=False,
                creationflags=creationflags,
            )
            print(f"Saved {out}")
        self.run_task(work, "Report done. Send that file if asked.")

    def open_log(self):
        g = self.game()
        if g:
            log = g / "bin/fc3_coop.log"
            crash = g / "bin/fc3_coop_crash.log"
            target = crash if crash.is_file() else log
            if target.is_file():
                os.startfile(target)
            else:
                messagebox.showinfo("Log", "No log yet. Start the game once first.")

    def open_saves(self):
        g = self.game()
        if g:
            d = g / fc3_setup.SAVE_BACKUPS
            if d.is_dir():
                os.startfile(d)
            else:
                messagebox.showinfo("Saves", "No save backups yet. Install makes one.")


if __name__ == "__main__":
    App().mainloop()
