"""Far Cry 3 Campaign Co-op - GUI.

One window for everything: pick the game folder, install/update (saves backup + 4 GB fix + co-op DLL),
choose Host or Join, launch the game, restore the originals, and collect a diagnostic report.
Runs from the unpacked friend package (next to fc3_setup.py) and from the repo's tools folder.
"""
import io
import json
import os
import re
import subprocess
import sys
import threading
import tkinter as tk
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path
from tkinter import filedialog, messagebox, scrolledtext, ttk

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import fc3_setup  # noqa: E402

CANDIDATES = (
    HERE.parent / "AnkerGames/Games/Far Cry 3-671/Far Cry 3",
    Path(r"C:\Program Files (x86)\Steam\steamapps\common\Far Cry 3"),
    Path(r"C:\Program Files (x86)\Ubisoft\Ubisoft Game Launcher\games\Far Cry 3"),
    Path(r"D:\SteamLibrary\steamapps\common\Far Cry 3"),
    Path(r"E:\SteamLibrary\steamapps\common\Far Cry 3"),
)


def looks_like_game(p: Path) -> bool:
    return (p / "bin/FC3.dll").is_file() and (p / "data_win32/patch.fat").is_file()


def detect_ips() -> list[tuple[str, str]]:
    out = []
    try:
        text = subprocess.check_output(["ipconfig"], text=True, errors="ignore", timeout=5)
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
    def __init__(self):
        super().__init__()
        self.title("Far Cry 3 - Campaign Co-op (up to 4 players)")
        self.geometry("760x640")
        self.minsize(700, 600)
        cfg = fc3_setup.load_config()
        self.game_var = tk.StringVar(value=cfg.get("game_dir", self.autodetect()))
        self.name_var = tk.StringVar(value=cfg.get("player_name", os.environ.get("USERNAME", "Player")))
        self.role_var = tk.StringVar(value="host" if cfg.get("role") == "host" else "join")
        host_ip = cfg.get("host_ip", "")
        self.ip_var = tk.StringVar(value="" if host_ip == "127.0.0.1" else host_ip)
        self.status_vars = {k: tk.StringVar(value="...") for k in ("game", "install", "laa", "running")}
        self.buttons = []
        self.build_ui()
        self.refresh_status()
        self.after(2000, self.poll)

    def autodetect(self) -> str:
        for c in CANDIDATES:
            if looks_like_game(c):
                return str(c)
        return ""

    # ---------- UI ----------
    def build_ui(self):
        pad = {"padx": 10, "pady": 4}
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

        inst = ttk.LabelFrame(self, text="2. Install / update (backs up saves and original files first)")
        inst.pack(fill="x", **pad)
        self.add_button(inst, "Install / Update", self.do_install, side="left")
        self.add_button(inst, "Restore originals", self.do_restore, side="right")

        play = ttk.LabelFrame(self, text="3. Play")
        play.pack(fill="x", **pad)
        row = ttk.Frame(play)
        row.pack(fill="x", padx=6, pady=4)
        ttk.Label(row, text="Your name:").pack(side="left")
        ttk.Entry(row, textvariable=self.name_var, width=18).pack(side="left", padx=6)
        ttk.Radiobutton(row, text="Host (I run the world)", variable=self.role_var, value="host",
                        command=self.role_changed).pack(side="left", padx=10)
        ttk.Radiobutton(row, text="Join a friend", variable=self.role_var, value="join",
                        command=self.role_changed).pack(side="left")
        self.join_row = ttk.Frame(play)
        self.join_row.pack(fill="x", padx=6, pady=2)
        ttk.Label(self.join_row, text="Host's IP address:").pack(side="left")
        ttk.Entry(self.join_row, textvariable=self.ip_var, width=22).pack(side="left", padx=6)
        self.host_row = ttk.Frame(play)
        self.host_row.pack(fill="x", padx=6, pady=2)
        ips = detect_ips()
        self.my_ip = next((ip for k, ip in ips if k == "Radmin VPN"), ips[0][1] if ips else "")
        ttk.Label(self.host_row, text="Give friends this IP: " +
                  (", ".join(f"{ip} ({k})" for k, ip in ips) or "none found")).pack(side="left")
        ttk.Button(self.host_row, text="Copy", width=6, command=self.copy_ip).pack(side="left", padx=8)
        self.add_button(play, "Launch Far Cry 3", self.do_launch, side="left")
        ttk.Label(play, text="In game: F9 = teleport to host (guests), F10 = status to log").pack(side="left", padx=10)

        tools = ttk.LabelFrame(self, text="Help")
        tools.pack(fill="x", **pad)
        self.add_button(tools, "Collect report (Desktop\\fc3_report.txt)", self.do_report, side="left")
        self.add_button(tools, "Open co-op log", self.open_log, side="left")
        self.add_button(tools, "Open save backups", self.open_saves, side="left")

        self.log = scrolledtext.ScrolledText(self, height=10, state="disabled", font=("Consolas", 9))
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
            dll = (p / "bin/dinput8.dll").is_file() and (p / fc3_setup.BACKUP).is_dir()
            self.status_vars["install"].set("yes" if dll else "no")
            laa = []
            for exe in fc3_setup.EXES:
                try:
                    _, changed = fc3_setup.enable_pe_laa_bytes((p / exe).read_bytes())
                    laa.append(not changed)
                except OSError:
                    pass
            self.status_vars["laa"].set("on" if laa and all(laa) else "off")
        else:
            self.status_vars["install"].set("-")
            self.status_vars["laa"].set("-")
        try:
            tasks = subprocess.check_output(["tasklist", "/FO", "CSV", "/NH"], errors="ignore", timeout=5).lower()
            running = '"farcry3.exe"' in tasks or '"farcry3_d3d11.exe"' in tasks
        except Exception:
            running = False
        self.status_vars["running"].set("yes" if running else "no")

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
        self.say("Installing (can take a few minutes: unpacking and repacking the game archive)...")
        self.run_task(lambda: fc3_setup.setup(g), "Install finished.")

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
                import socket
                ip = socket.gethostbyname(ip)
            except (OSError, UnicodeError):
                messagebox.showerror("Host IP", "Enter the host's IP address (for example the Radmin VPN one).")
                return
        if not (g / "bin/dinput8.dll").is_file():
            messagebox.showwarning("Not installed", "Click Install / Update first.")
            return
        name = self.name_var.get().strip() or "Player"
        self.run_task(lambda: fc3_setup.launch_game(g, name, host, ip), "Launching Far Cry 3...")

    def do_report(self):
        script = HERE / "fc3_report.ps1"
        if not script.is_file():
            script = HERE / "FC3_Report.ps1"
        g = self.game_var.get().strip()
        out = Path.home() / "Desktop" / "fc3_report.txt"

        def work():
            subprocess.run(["powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", str(script),
                            "-NoPrompt", "-GameDir", g, "-OutFile", str(out)], check=False)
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
