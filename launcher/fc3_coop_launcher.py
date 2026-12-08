#!/usr/bin/env python3
"""
Far Cry 3 Seamless P2P Co-op Launcher & Mod Manager.
Zero external dependencies (Python 3 stdlib + optional tkinter GUI).

Features:
- Auto-detects Far Cry 3 install (Steam, Ubisoft Connect, local workspace).
- SHA-256 verified backup before modifying any vanilla file.
- One-click Install Mod and Restore Vanilla.
- Auto-detects LAN / ZeroTier / Tailscale / Radmin VPN IPv4 addresses for P2P hosting.
- Launches DX11 or DX9 cleanly.
"""

from __future__ import annotations

import argparse
import datetime as dt
import hashlib
import json
import os
import re
import shutil
import socket
import struct
import subprocess
import sys
from pathlib import Path
from typing import Any

# Allow importing audit_game from either launcher/ or scripts/
_THIS_DIR = Path(__file__).resolve().parent
_ROOT_DIR = _THIS_DIR.parent
for _p in (_THIS_DIR, _ROOT_DIR / "scripts"):
    if str(_p) not in sys.path:
        sys.path.insert(0, str(_p))

import audit_game  # noqa: E402

BACKUP_DIR_NAME = "_fc3_coop_backup"
SAVE_BACKUP_DIR_NAME = "_fc3_save_backups"
MANIFEST_NAME = "backup_manifest.json"
GAME_EXES = ("bin/farcry3.exe", "bin/farcry3_d3d11.exe")


def is_game_running() -> bool:
    if os.name != "nt":
        return False
    try:
        tasks = subprocess.check_output(["tasklist", "/FO", "CSV", "/NH"], errors="ignore", timeout=5).lower()
        return '"farcry3.exe"' in tasks or '"farcry3_d3d11.exe"' in tasks
    except Exception:
        return False


def backup_saves(game_dir: Path) -> Path | None:
    """Snapshot all *.save files under game_dir/bin into game_dir/_fc3_save_backups/<timestamp>/."""
    bin_dir = game_dir / "bin"
    if not bin_dir.is_dir():
        return None
    saves = sorted(p for p in bin_dir.rglob("*.save") if p.is_file())
    if not saves:
        return None
    stamp = dt.datetime.now().strftime("%Y%m%d_%H%M%S")
    dest_root = game_dir / SAVE_BACKUP_DIR_NAME / stamp
    for sf in saves:
        rel = sf.relative_to(bin_dir)
        dst = dest_root / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(sf, dst)
    return dest_root


def enable_pe_laa_bytes(raw: bytes) -> tuple[bytes, bool]:
    """Return (patched_bytes, changed) with IMAGE_FILE_LARGE_ADDRESS_AWARE (0x0020) set on valid PE32."""
    if len(raw) < 0x100 or raw[:2] != b"MZ":
        return raw, False
    pe_off = struct.unpack_from("<I", raw, 0x3C)[0]
    if pe_off < 0 or pe_off + 24 > len(raw) or raw[pe_off : pe_off + 4] != b"PE\x00\x00":
        return raw, False
    chars = struct.unpack_from("<H", raw, pe_off + 22)[0]
    if chars & 0x0020:
        return raw, False
    buf = bytearray(raw)
    struct.pack_into("<H", buf, pe_off + 22, chars | 0x0020)
    return bytes(buf), True


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def load_saved_game_dir() -> Path | None:
    cfg_path = _THIS_DIR / "config.json"
    if cfg_path.is_file():
        try:
            data = json.loads(cfg_path.read_text(encoding="utf-8-sig"))
            raw = data.get("game_dir")
            if raw and Path(raw).is_dir():
                return Path(raw)
        except Exception:
            pass
    return None


def find_mod_payload_dir() -> Path:
    """Locate the packaged mod directory relative to this launcher."""
    for candidate in (
        _ROOT_DIR / "dist" / "CampaignCoop",
        _ROOT_DIR / "dist" / "PuppetProofSkip",
        _ROOT_DIR / "mod",
    ):
        if candidate.is_dir():
            return candidate
    return _ROOT_DIR / "dist" / "CampaignCoop"


def detect_network_addresses() -> list[dict[str, str]]:
    """Detect local LAN and Virtual LAN (ZeroTier, Tailscale, Radmin) IPv4 addresses."""
    results: list[dict[str, str]] = []
    seen: set[str] = set()

    if os.name == "nt":
        try:
            out = subprocess.check_output(
                ["ipconfig"], text=True, errors="ignore", timeout=5
            )
            current_adapter = "Unknown"
            for line in out.splitlines():
                if line and not line.startswith(" ") and line.strip().endswith(":"):
                    current_adapter = line.strip().rstrip(":")
                elif "IPv4" in line:
                    m = re.search(r"(\d+\.\d+\.\d+\.\d+)", line)
                    if m:
                        ip = m.group(1)
                        if ip.startswith("127.") or ip.startswith("169.254.") or ip in seen:
                            continue
                        seen.add(ip)
                        tag = classify_ip(current_adapter, ip)
                        results.append({"adapter": current_adapter, "ip": ip, "type": tag})
        except Exception:
            pass

    if not results:
        try:
            hostname = socket.gethostname()
            ip = socket.gethostbyname(hostname)
            if ip and not ip.startswith("127."):
                results.append({"adapter": hostname, "ip": ip, "type": "LAN"})
        except OSError:
            pass

    return results


def classify_ip(adapter_name: str, ip: str) -> str:
    lower = adapter_name.lower()
    if "radmin" in lower or ip.startswith("26."):
        return "Radmin VPN (P2P)"
    if "tailscale" in lower or ip.startswith("100."):
        return "Tailscale (P2P)"
    if "zerotier" in lower:
        return "ZeroTier (P2P)"
    if "hamachi" in lower or ip.startswith("25."):
        return "Hamachi (P2P)"
    return "LAN"


def install_mod(game_dir: Path, mod_payload_dir: Path, *, apply_4gb: bool = True) -> dict[str, Any]:
    """
    Safely apply all files from mod_payload_dir into game_dir.
    Refuses if Far Cry 3 is running, snapshots saves, backs up every overwritten vanilla file,
    records every newly added file, and enables 4 GB LARGE_ADDRESS_AWARE on game executables.
    """
    if not game_dir.is_dir():
        raise FileNotFoundError(f"Game directory not found: {game_dir}")
    if not mod_payload_dir.is_dir():
        raise FileNotFoundError(f"Mod payload directory not found: {mod_payload_dir}")
    if is_game_running():
        raise PermissionError("Far Cry 3 is currently running. Close the game completely before installing.")

    save_bkp = backup_saves(game_dir)

    backup_root = game_dir / BACKUP_DIR_NAME
    manifest_path = backup_root / MANIFEST_NAME
    if manifest_path.is_file():
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    else:
        backup_root.mkdir(parents=True, exist_ok=True)
        manifest = {"backed_up": {}, "added": []}

    # Clean up legacy Phase-0 text bridge files so stale coordinates cannot linger
    for stale in ("bin/fc3_puppet_pos.txt", "bin/fc3_puppet_pos.tmp", "bin/fc3_player_pos.txt"):
        (game_dir / stale).unlink(missing_ok=True)

    installed_files: list[str] = []
    for src in sorted(mod_payload_dir.rglob("*")):
        if not src.is_file():
            continue
        rel = src.relative_to(mod_payload_dir).as_posix()
        dst = game_dir / rel
        dst.parent.mkdir(parents=True, exist_ok=True)

        # Record original state only once (preserve true vanilla)
        if rel not in manifest["backed_up"] and rel not in manifest["added"]:
            if dst.is_file():
                bkp = backup_root / "files" / rel
                bkp.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(dst, bkp)
                manifest["backed_up"][rel] = {
                    "sha256": sha256_file(dst),
                    "size": dst.stat().st_size,
                }
            else:
                manifest["added"].append(rel)

        # Skip re-copying huge unchanged archives on incremental updates
        if dst.is_file() and src.stat().st_size > 50_000_000 and dst.stat().st_size == src.stat().st_size and abs(dst.stat().st_mtime - src.stat().st_mtime) < 2:
            installed_files.append(rel)
            continue

        try:
            shutil.copy2(src, dst)
        except PermissionError as exc:
            raise PermissionError(
                f"Cannot overwrite {rel} because Far Cry 3 is currently running. "
                "Please close the game completely and try again."
            ) from exc
        installed_files.append(rel)

    laa_patched: list[str] = []
    if apply_4gb:
        for exe_rel in GAME_EXES:
            exe_path = game_dir / exe_rel
            if not exe_path.is_file():
                continue
            raw = exe_path.read_bytes()
            patched, changed = enable_pe_laa_bytes(raw)
            if changed:
                if exe_rel not in manifest["backed_up"] and exe_rel not in manifest["added"]:
                    before4gb = Path(str(exe_path) + ".before4gb")
                    orig_src = before4gb if before4gb.is_file() else exe_path
                    bkp = backup_root / "files" / exe_rel
                    bkp.parent.mkdir(parents=True, exist_ok=True)
                    shutil.copy2(orig_src, bkp)
                    manifest["backed_up"][exe_rel] = {
                        "sha256": sha256_file(bkp),
                        "size": bkp.stat().st_size,
                    }
                exe_path.write_bytes(patched)
                laa_patched.append(exe_rel)

    manifest_path.write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    return {
        "installed_count": len(installed_files),
        "installed_files": installed_files,
        "laa_patched": laa_patched,
        "save_backup_dir": str(save_bkp) if save_bkp else None,
        "backup_dir": str(backup_root),
    }


def restore_vanilla(game_dir: Path) -> dict[str, Any]:
    """Restore all backed-up vanilla files (verifying SHA-256) and remove mod-added files."""
    if is_game_running():
        raise PermissionError("Far Cry 3 is currently running. Close the game completely before restoring.")
    backup_root = game_dir / BACKUP_DIR_NAME
    manifest_path = backup_root / MANIFEST_NAME
    if not manifest_path.is_file():
        return {"restored": 0, "removed": 0, "status": "no_backup_found"}

    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    restored = 0
    removed = 0

    for rel, meta in manifest.get("backed_up", {}).items():
        bkp = backup_root / "files" / rel
        dst = game_dir / rel
        if not bkp.is_file():
            raise FileNotFoundError(f"Backup file missing: {bkp}")
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(bkp, dst)
        actual_hash = sha256_file(dst)
        if actual_hash != meta["sha256"]:
            raise RuntimeError(f"SHA-256 mismatch restoring {rel}: {actual_hash} != {meta['sha256']}")
        restored += 1

    for rel in manifest.get("added", []):
        dst = game_dir / rel
        if dst.is_file():
            dst.unlink()
            removed += 1

    shutil.rmtree(backup_root, ignore_errors=True)
    return {"restored": restored, "removed": removed, "status": "restored"}


def write_coop_ini(
    game_dir: Path,
    *,
    is_host: bool = True,
    host_ip: str = "127.0.0.1",
    player_name: str = "Player",
    loopback: bool = False,
    sync_port: int = 47353,
    max_players: int = 4,
) -> Path:
    """Write bin/fc3_coop.ini for our native dinput8.dll FC3CampaignCoop plugin."""
    ini_path = game_dir / "bin" / "fc3_coop.ini"
    ini_path.parent.mkdir(parents=True, exist_ok=True)
    content = (
        "[General]\n"
        f"PlayerName={player_name}\n"
        "DebugLog=1\n\n"
        "[CampaignCoop]\n"
        "Enabled=1\n\n"
        "[Network]\n"
        f"IsHost={1 if is_host else 0}\n"
        f"HostIP={host_ip or '127.0.0.1'}\n"
        f"SyncPort={sync_port}\n"
        f"MaxPlayers={max(2, min(4, max_players))}\n"
        f"LoopbackMode={1 if loopback else 0}\n"
    )
    ini_path.write_text(content, encoding="utf-8")
    return ini_path


def launch_game(game_dir: Path, dx11: bool = True, extra_args: list[str] | None = None) -> int:
    exe_name = "farcry3_d3d11.exe" if dx11 else "farcry3.exe"
    exe_path = game_dir / "bin" / exe_name
    if not exe_path.is_file():
        raise FileNotFoundError(f"Executable not found: {exe_path}")
    cmd = [str(exe_path)] + (extra_args or [])
    subprocess.Popen(cmd, cwd=str(exe_path.parent))
    return 0


def run_gui(initial_game_dir: Path | None) -> int:
    import tkinter as tk
    from tkinter import filedialog, messagebox

    root = tk.Tk()
    root.title("Far Cry 3 — Seamless 4-Player Campaign Co-op Launcher")
    root.geometry("640x520")
    root.resizable(False, False)

    game_var = tk.StringVar(value=str(initial_game_dir) if initial_game_dir else "")
    dx11_var = tk.BooleanVar(value=False)
    loopback_var = tk.BooleanVar(value=False)
    role_var = tk.StringVar(value="host")
    host_ip_var = tk.StringVar(value="127.0.0.1")
    player_var = tk.StringVar(value=os.environ.get("USERNAME", "Player"))
    status_var = tk.StringVar(value="Ready.")

    tk.Label(root, text="Far Cry 3 Install Directory:", font=("Segoe UI", 10, "bold")).pack(
        anchor="w", padx=14, pady=(12, 2)
    )
    path_frame = tk.Frame(root)
    path_frame.pack(fill="x", padx=14)
    tk.Entry(path_frame, textvariable=game_var, width=68).pack(side="left", fill="x", expand=True)

    def browse() -> None:
        chosen = filedialog.askdirectory(title="Select Far Cry 3 Install Directory")
        if chosen:
            game_var.set(chosen)

    tk.Button(path_frame, text="Browse...", command=browse).pack(side="left", padx=(6, 0))

    # Detected P2P / LAN IPs
    tk.Label(root, text="Detected P2P / LAN Addresses (Share with Friends to Host):", font=("Segoe UI", 10, "bold")).pack(
        anchor="w", padx=14, pady=(12, 2)
    )
    ips = detect_network_addresses()
    ip_box = tk.Text(root, height=4, width=72, state="normal")
    ip_box.pack(padx=14)
    if ips:
        for item in ips:
            ip_box.insert("end", f"[{item['type']}] {item['ip']}  ({item['adapter']})\n")
    else:
        ip_box.insert("end", "No active LAN/VPN IPv4 address detected.\n")
    ip_box.configure(state="disabled")

    # Campaign Co-op Options (writes bin/fc3_coop.ini automatically)
    opts_frame = tk.Frame(root)
    opts_frame.pack(fill="x", padx=14, pady=(10, 2))
    tk.Checkbutton(opts_frame, text="DirectX 11 (uncheck for DX9)", variable=dx11_var).pack(side="left")
    tk.Checkbutton(opts_frame, text="Local Loopback Test", variable=loopback_var).pack(side="left", padx=12)

    role_frame = tk.Frame(root)
    role_frame.pack(fill="x", padx=14, pady=(4, 2))
    tk.Label(role_frame, text="Role:").pack(side="left")
    tk.Radiobutton(role_frame, text="Host (Authoritative)", variable=role_var, value="host").pack(side="left", padx=6)
    tk.Radiobutton(role_frame, text="Client (Join Host)", variable=role_var, value="client").pack(side="left", padx=6)
    tk.Label(role_frame, text="Name:").pack(side="left", padx=(12, 4))
    tk.Entry(role_frame, textvariable=player_var, width=16).pack(side="left")

    join_frame = tk.Frame(root)
    join_frame.pack(fill="x", padx=14, pady=(4, 8))
    tk.Label(join_frame, text="Host IP (LAN / VPN / 127.0.0.1):").pack(side="left")
    tk.Entry(join_frame, textvariable=host_ip_var, width=28).pack(side="left", padx=8)

    def _sync_ini(gd: Path) -> None:
        write_coop_ini(
            gd,
            is_host=(role_var.get() == "host"),
            host_ip=host_ip_var.get().strip() or "127.0.0.1",
            player_name=player_var.get().strip() or "Player",
            loopback=loopback_var.get(),
        )

    def _get_game_path() -> Path | None:
        raw = game_var.get().strip()
        if not raw or not Path(raw).is_dir():
            messagebox.showerror("Missing Game Directory", "Please select a valid Far Cry 3 folder first.")
            return None
        return Path(raw)

    def do_install() -> None:
        gd = _get_game_path()
        if not gd:
            return
        try:
            res = install_mod(gd, find_mod_payload_dir())
            status_var.set(f"Installed {res['installed_count']} mod file(s). Vanilla backed up.")
            messagebox.showinfo("Mod Installed", f"Applied {res['installed_count']} file(s).\nBackup: {res['backup_dir']}")
        except Exception as exc:
            messagebox.showerror("Install Failed", str(exc))

    def do_restore() -> None:
        gd = _get_game_path()
        if not gd:
            return
        try:
            res = restore_vanilla(gd)
            status_var.set(f"Restored {res['restored']} vanilla file(s), removed {res['removed']} added file(s).")
            messagebox.showinfo("Vanilla Restored", str(res))
        except Exception as exc:
            messagebox.showerror("Restore Failed", str(exc))

    def do_launch() -> None:
        gd = _get_game_path()
        if not gd:
            return
        try:
            _sync_ini(gd)
            launch_game(gd, dx11=dx11_var.get())
            status_var.set(f"Wrote fc3_coop.ini ({role_var.get().upper()}) and launched Far Cry 3.")
        except Exception as exc:
            messagebox.showerror("Launch Failed", str(exc))

    btn_frame = tk.Frame(root)
    btn_frame.pack(fill="x", padx=14, pady=(10, 4))
    tk.Button(btn_frame, text="1. Install / Update Mod", width=22, command=do_install).pack(side="left", padx=4)
    tk.Button(btn_frame, text="2. Launch Far Cry 3", width=22, command=do_launch).pack(side="left", padx=4)
    tk.Button(btn_frame, text="Restore Vanilla", width=16, command=do_restore).pack(side="right", padx=4)

    tk.Label(root, textvariable=status_var, anchor="w", fg="#1f6feb").pack(fill="x", padx=14, pady=(6, 10))
    root.mainloop()
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="Far Cry 3 P2P Co-op Launcher & Mod Manager")
    parser.add_argument("--game-dir", type=Path, default=None, help="Far Cry 3 install directory")
    parser.add_argument("--mod-dir", type=Path, default=None, help="Mod payload directory")
    parser.add_argument("--cli", action="store_true", help="Run in CLI mode without GUI")
    parser.add_argument("--install", action="store_true", help="Install mod overlay (with vanilla backup)")
    parser.add_argument("--restore", action="store_true", help="Restore vanilla files from backup")
    parser.add_argument("--launch", action="store_true", help="Launch Far Cry 3")
    parser.add_argument("--dx9", action="store_true", help="Use DX9 instead of DX11")
    parser.add_argument("--dx11", action="store_true", help="Use DX11 instead of DX9")
    parser.add_argument("--role", choices=("host", "client"), default=None, help="Write fc3_coop.ini role")
    parser.add_argument("--host-ip", type=str, default="127.0.0.1", help="Host IPv4 for client mode")
    parser.add_argument("--name", type=str, default=os.environ.get("USERNAME", "Player"), help="Player display name")
    parser.add_argument("--loopback", action="store_true", help="Enable single-PC SimGrant loopback peer")
    parser.add_argument("--show-ips", action="store_true", help="Print detected P2P/LAN IP addresses")
    args = parser.parse_args()

    game_dir = args.game_dir or load_saved_game_dir()
    if game_dir is None:
        found = audit_game.detect_game_dirs(_ROOT_DIR)
        if found:
            game_dir = found[0]

    if args.show_ips:
        for item in detect_network_addresses():
            print(f"[{item['type']}] {item['ip']} ({item['adapter']})")
        return 0

    if args.cli or args.install or args.restore or args.launch or args.role:
        if game_dir is None:
            print("[ERROR] Far Cry 3 install directory not found. Pass --game-dir <path>.")
            return 1
        if args.install:
            res = install_mod(game_dir, args.mod_dir or find_mod_payload_dir())
            print(f"[OK] Installed {res['installed_count']} file(s), 4GB patched={res['laa_patched']}. Backup at {res['backup_dir']}")
        if args.role:
            ini = write_coop_ini(
                game_dir,
                is_host=(args.role == "host"),
                host_ip=args.host_ip,
                player_name=args.name,
                loopback=args.loopback,
            )
            print(f"[OK] Wrote {ini} (role={args.role}, host_ip={args.host_ip}, loopback={args.loopback})")
        if args.restore:
            res = restore_vanilla(game_dir)
            print(f"[OK] Restore result: {res}")
        if args.launch:
            use_dx11 = bool(args.dx11) and not bool(args.dx9)
            launch_game(game_dir, dx11=use_dx11)
            print(f"[OK] Launched Far Cry 3 ({'DX11' if use_dx11 else 'DX9'}).")
        return 0

    return run_gui(game_dir)


if __name__ == "__main__":
    sys.exit(main())
