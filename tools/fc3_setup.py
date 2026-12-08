"""Player setup / restore / play for the unpacked friend/co-op package (see make_friend_package.py).

Installs the patched campaign archive (with Skip Cutscenes + NPC fixes), deploys the 32-bit native
dinput8.dll + fc3_coop.ini, snapshots save files, enables the 4 GB LARGE_ADDRESS_AWARE flag on both
game executables, and launches Far Cry 3 directly with no external Python bridge window.
"""
import datetime as dt
import hashlib
import json
import os
import shutil
import socket
import struct
import subprocess
import sys
import zipfile
from pathlib import Path

try:
    import puppet_proof
except ImportError:
    puppet_proof = None  # optional for native-only .exe installs

HERE = Path(__file__).resolve().parent


def resource_path(rel: str) -> Path:
    base = Path(getattr(sys, "_MEIPASS", HERE))
    p = base / rel
    if p.exists():
        return p
    return HERE / rel


def find_native_dll() -> Path | None:
    candidates = (
        resource_path("dinput8.dll"),
        HERE / "dinput8.dll",
        HERE.parent / "build/native_x86/bin/Release/dinput8.dll",
    )
    for c in candidates:
        if c.is_file():
            return c
    return None


def _default_config_path() -> Path:
    if getattr(sys, "frozen", False):
        root = Path(os.environ.get("LOCALAPPDATA") or Path.home()) / "FC3CampaignCoop"
        root.mkdir(parents=True, exist_ok=True)
        return root / "gui_config.json"
    return HERE / "config.json"


CONFIG = _default_config_path()
BACKUP = "_fc3_coop_backup"
SAVE_BACKUPS = "_fc3_save_backups"
# dat before fat: puppet_proof takes the backup as source once its patch.fat exists
FILES = ("data_win32/patch.dat", "data_win32/patch.fat")
EXES = ("bin/farcry3.exe", "bin/farcry3_d3d11.exe")
NATIVE_DLL_REL = "bin/dinput8.dll"
COOP_INI_REL = "bin/fc3_coop.ini"
KNOWN_FAT = "39dc4178723bfd4e2f9f512d42401790b80a3f4ea305d4ab38889f546780b39f"
DOTNET_MISSING = (0x80008083, 0x80008096)  # apphost exit codes: no runtime / wrong runtime version
DEFAULT_PORT = 47353


def sha256(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def load_config() -> dict:
    try:
        return json.loads(CONFIG.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return {}


def save_config(**values) -> None:
    CONFIG.parent.mkdir(parents=True, exist_ok=True)
    CONFIG.write_text(json.dumps({**load_config(), **values}, indent=2), encoding="utf-8")


def ask(question: str, default: str = "") -> str:
    try:
        answer = input(f"{question}{f' [{default}]' if default else ''}: ").strip().strip('"').strip()
    except EOFError:
        return default
    return answer or default


def check_game_closed() -> None:
    creationflags = getattr(subprocess, "CREATE_NO_WINDOW", 0)
    tasks = subprocess.check_output(["tasklist", "/FO", "CSV", "/NH"], errors="ignore", creationflags=creationflags).lower()
    if '"farcry3.exe"' in tasks or '"farcry3_d3d11.exe"' in tasks:
        sys.exit("Far Cry 3 is running. Close the game and try again.")


def has_game_exe(game: Path) -> bool:
    return any((game / exe).is_file() for exe in EXES)


def check_game_dir(game: Path) -> None:
    if not all((game / rel).is_file() for rel in FILES) or not (game / "bin").is_dir() or not has_game_exe(game):
        sys.exit(
            f"Not a playable Far Cry 3 folder (needs bin\\farcry3.exe or farcry3_d3d11.exe, "
            f"data_win32\\patch.fat and patch.dat): {game}"
        )


def backup_saves(game: Path) -> Path | None:
    saves = sorted(p for p in (game / "bin").rglob("*.save") if p.is_file())
    if not saves:
        return None
    stamp = dt.datetime.now().strftime("%Y%m%d_%H%M%S")
    dest_root = game / SAVE_BACKUPS / stamp
    for sf in saves:
        dst = dest_root / sf.relative_to(game / "bin")
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(sf, dst)
    return dest_root


def enable_pe_laa_bytes(raw: bytes) -> tuple[bytes, bool]:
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


def write_coop_ini(
    game: Path,
    *,
    is_host: bool,
    host_ip: str,
    player_name: str,
    port: int = DEFAULT_PORT,
    cutscene_skip_key: str = "F8",
    loopback_mode: bool = False,
) -> None:
    ini = game / COOP_INI_REL
    content = (
        "[General]\n"
        f"PlayerName={player_name}\n"
        "DebugLog=1\n\n"
        "[CampaignCoop]\n"
        "Enabled=1\n"
        "TetherRadiusMeters=110\n"
        f"CutsceneSkipKey={cutscene_skip_key or 'F8'}\n\n"
        "[Network]\n"
        f"IsHost={1 if is_host else 0}\n"
        f"HostIP={host_ip or '127.0.0.1'}\n"
        f"SyncPort={port}\n"
        "MaxPlayers=4\n"
        f"LoopbackMode={1 if (is_host and loopback_mode) else 0}\n"
    )
    tmp = ini.with_name(ini.name + ".new")
    try:
        tmp.write_text(content, encoding="utf-8")
        os.replace(tmp, ini)
    finally:
        tmp.unlink(missing_ok=True)


def load_manifest(game: Path) -> dict:
    path = game / BACKUP / "backup_manifest.json"
    if not path.is_file():
        return {"backed_up": {}, "added": []}
    try:
        manifest = json.loads(path.read_text(encoding="utf-8"))
        assert all(isinstance(meta["sha256"], str) for meta in manifest["backed_up"].values())
        assert isinstance(manifest["added"], list)
    except (ValueError, KeyError, TypeError, AttributeError, AssertionError):
        sys.exit(f"The backup list is damaged: {path}\nNothing was changed. Verify the game files in your "
                 f"store client, then move the {BACKUP} folder away and run Setup.bat again.")
    return manifest


def check_backups(game: Path, manifest: dict) -> None:
    for rel, meta in manifest["backed_up"].items():
        copy = game / BACKUP / "files" / rel
        if not copy.is_file() or sha256(copy) != meta["sha256"]:
            sys.exit(f"Backup is missing or damaged: {copy}\nNothing was changed. Verify the game files in your store client.")


def replace_file(src: Path, dst: Path) -> None:
    """Copy via a temp name, so dst is never half written."""
    tmp = dst.with_name(dst.name + ".new")
    try:
        shutil.copy2(src, tmp)
        if sha256(tmp) != sha256(src):
            raise OSError(f"copy of {dst} does not match its source")
        os.replace(tmp, dst)
    finally:
        tmp.unlink(missing_ok=True)


def write_bytes_atomic(data: bytes, dst: Path) -> None:
    tmp = dst.with_name(dst.name + ".new")
    try:
        tmp.write_bytes(data)
        if hashlib.sha256(data).hexdigest() != sha256(tmp):
            raise OSError(f"write of {dst} failed hash check")
        os.replace(tmp, dst)
    finally:
        tmp.unlink(missing_ok=True)


def save_manifest(game: Path, manifest: dict) -> None:
    path = game / BACKUP / "backup_manifest.json"
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_name(path.name + ".new")
    try:
        tmp.write_text(json.dumps(manifest, indent=2), encoding="utf-8")
        os.replace(tmp, path)
    finally:
        tmp.unlink(missing_ok=True)


def check_live(game: Path, manifest: dict, *, only_rels: set[str] | None = None) -> None:
    """Only overwrite a backed up file if it is that original or something this tool installed."""
    for rel, meta in manifest["backed_up"].items():
        if only_rels is not None and rel not in only_rels:
            continue
        if (game / rel).is_file():
            known = [meta["sha256"], *manifest.get("installed", {}).get(rel, [])]
            if rel in EXES:
                bkp_file = game / BACKUP / "files" / rel
                if bkp_file.is_file():
                    laa_bytes, _ = enable_pe_laa_bytes(bkp_file.read_bytes())
                    known.append(hashlib.sha256(laa_bytes).hexdigest())
            if sha256(game / rel) not in known:
                sys.exit(f"{game / rel} was changed by something else (game update or another mod).\n"
                         f"Nothing was changed. Verify the game files in your store client, then move the "
                         f"{BACKUP} folder away and run Setup again.")


def record_installed_hash(manifest: dict, rel: str, digest: str) -> None:
    hashes = manifest.setdefault("installed", {}).setdefault(rel, [])
    if digest not in hashes:
        hashes.append(digest)


def skip_base(original_fat: Path, skip_zip: Path, work: Path, tools: Path) -> Path:
    """Skip Cutscenes archive with the host's two corrections, laid out as a game folder to patch."""
    shutil.rmtree(work, ignore_errors=True)
    download, mod, orig, base = work / "zip", work / "mod", work / "orig", work / "base"
    download.mkdir(parents=True)
    try:
        with zipfile.ZipFile(skip_zip) as archive:
            for name in ("patch.dat", "patch.fat"):
                with archive.open(f"Far Cry 3/data_win32/{name}") as src, (download / name).open("wb") as dst:
                    shutil.copyfileobj(src, dst)
    except (KeyError, zipfile.BadZipFile) as error:
        sys.exit(f"{skip_zip.name} is damaged: {error}\nExtract the package again. The game was not changed.")
    if sha256(download / "patch.fat") == sha256(original_fat):
        sys.exit("Your game already has Skip Cutscenes installed by hand. Verify the game files in your store "
                 "client, then run Setup.bat again. The game was not changed.")
    unpack = tools / "Gibbed.Dunia2.Unpack.exe"
    puppet_proof.run(unpack, "-o", download / "patch.fat", mod)
    puppet_proof.run(unpack, "-o", original_fat, orig)
    shutil.copyfile(orig / puppet_proof.SCRIPT, mod / puppet_proof.SCRIPT)
    (mod / "worlds/fc3_main/generated/spawnpointslibrary.fcb").unlink(missing_ok=True)
    (base / "data_win32").mkdir(parents=True)
    puppet_proof.run(tools / "Gibbed.Dunia2.Pack.exe", base / "data_win32/patch.fat", mod)
    for folder in (download, mod, orig):
        shutil.rmtree(folder)
    return base


def build(game: Path, original_fat: Path, work: Path, built: Path, tools: Path = HERE / "dunia2",
          skip_zip: Path = HERE / "SkipCutscenes.zip") -> None:
    """Write the patched patch.fat/.dat to built. Changes nothing in the game folder."""
    if skip_zip.is_file():
        game = skip_base(original_fat, skip_zip, work / "skip", tools)
    puppet_proof.main(game=game, work=work, dist=built, tools=tools)


def setup(game: Path, *, patch_archives: bool = False) -> None:
    check_game_dir(game)
    check_game_closed()
    # Clean leftover legacy text files
    for stale in ("bin/fc3_puppet_pos.txt", "bin/fc3_puppet_pos.tmp", "bin/fc3_player_pos.txt"):
        (game / stale).unlink(missing_ok=True)

    manifest = load_manifest(game)
    before = json.dumps(manifest, sort_keys=True)
    check_backups(game, manifest)
    # In native-only mode we never touch data_win32/patch.dat or patch.fat, so don't fail on them.
    live_scope = None if patch_archives else {*EXES, NATIVE_DLL_REL, COOP_INI_REL}
    check_live(game, manifest, only_rels=live_scope)

    save_bkp = backup_saves(game)
    if save_bkp:
        print(f"Backed up save files to {save_bkp}")

    native_dll_src = find_native_dll()
    if native_dll_src is None:
        sys.exit("Bundled 32-bit dinput8.dll not found. Rebuild or redownload FC3_Campaign_Coop.exe.")

    work, built = HERE / "work", HERE / "built"
    if patch_archives:
        have = [rel in manifest["backed_up"] for rel in FILES]
        if any(have) and not all(have):
            sys.exit(f"The backup in {game / BACKUP} is incomplete. Nothing was changed.")
        original = (game / BACKUP / "files" if all(have) else game) / "data_win32/patch.fat"
        if sha256(original) != KNOWN_FAT:
            print("WARNING: your patch.fat differs from the tested version. Continuing; use Restore if the game breaks.")
        work.mkdir(exist_ok=True)

    try:
        if patch_archives:
            try:
                build(game, original, work, built)
            except subprocess.CalledProcessError as error:
                if error.returncode & 0xFFFFFFFF in DOTNET_MISSING:
                    sys.exit("Install the .NET 9 Runtime (x64) and try again. Nothing was changed.")
                sys.exit(f"The archive tool failed (code {error.returncode}, see above). Check free disk space "
                         "(about 2 GB). The game was not changed.")
            except AssertionError as error:
                sys.exit(f"Cannot patch this game: {error}\nVerify the game files in your store client. Nothing was changed.")

            # 1. Back up original archives
            for rel in FILES:
                if rel not in manifest["backed_up"]:
                    copy = game / BACKUP / "files" / rel
                    copy.parent.mkdir(parents=True, exist_ok=True)
                    replace_file(game / rel, copy)
                    manifest["backed_up"][rel] = {"sha256": sha256(copy), "size": copy.stat().st_size}
                record_installed_hash(manifest, rel, sha256(built / rel))

        # 2. Prepare 4 GB (LARGE_ADDRESS_AWARE) backups & hashes for game executables
        pending_exe_writes: list[tuple[Path, bytes]] = []
        for exe_rel in EXES:
            exe_path = game / exe_rel
            if not exe_path.is_file():
                continue
            raw = exe_path.read_bytes()
            patched, changed = enable_pe_laa_bytes(raw)
            before4gb = Path(str(exe_path) + ".before4gb")
            if exe_rel not in manifest["backed_up"]:
                if changed:
                    copy = game / BACKUP / "files" / exe_rel
                    copy.parent.mkdir(parents=True, exist_ok=True)
                    replace_file(exe_path, copy)
                    manifest["backed_up"][exe_rel] = {"sha256": sha256(copy), "size": copy.stat().st_size}
                elif before4gb.is_file():
                    copy = game / BACKUP / "files" / exe_rel
                    copy.parent.mkdir(parents=True, exist_ok=True)
                    replace_file(before4gb, copy)
                    manifest["backed_up"][exe_rel] = {"sha256": sha256(copy), "size": copy.stat().st_size}
                    record_installed_hash(manifest, exe_rel, sha256(exe_path))
            if changed:
                record_installed_hash(manifest, exe_rel, hashlib.sha256(patched).hexdigest())
                pending_exe_writes.append((exe_path, patched))

        # 3. Prepare native dinput8.dll & fc3_coop.ini tracking in manifest before writing
        dll_dst = game / NATIVE_DLL_REL
        if NATIVE_DLL_REL not in manifest["backed_up"] and NATIVE_DLL_REL not in manifest["added"]:
            if dll_dst.is_file() and sha256(dll_dst) != sha256(native_dll_src):
                copy = game / BACKUP / "files" / NATIVE_DLL_REL
                copy.parent.mkdir(parents=True, exist_ok=True)
                replace_file(dll_dst, copy)
                manifest["backed_up"][NATIVE_DLL_REL] = {"sha256": sha256(copy), "size": copy.stat().st_size}
            else:
                manifest["added"].append(NATIVE_DLL_REL)
        if NATIVE_DLL_REL in manifest["backed_up"]:
            record_installed_hash(manifest, NATIVE_DLL_REL, sha256(native_dll_src))

        if COOP_INI_REL not in manifest["added"] and COOP_INI_REL not in manifest["backed_up"]:
            manifest["added"].append(COOP_INI_REL)

        if json.dumps(manifest, sort_keys=True) != before:
            save_manifest(game, manifest)
        save_config(game_dir=str(game))

        # 4. Commit all file writes atomically
        if patch_archives:
            for rel in FILES:
                replace_file(built / rel, game / rel)
        for exe_path, patched_bytes in pending_exe_writes:
            write_bytes_atomic(patched_bytes, exe_path)
        replace_file(native_dll_src, game / NATIVE_DLL_REL)
        cfg = load_config()
        write_coop_ini(
            game,
            is_host=(cfg.get("role", "join") == "host"),
            host_ip=cfg.get("host_ip", cfg.get("friend_ip", "127.0.0.1")),
            player_name=cfg.get("player_name", os.environ.get("USERNAME", "Player")),
            cutscene_skip_key=cfg.get("cutscene_skip_key", "F8"),
        )
    finally:
        if patch_archives:
            shutil.rmtree(work, ignore_errors=True)
            shutil.rmtree(built, ignore_errors=True)
    print("Installed (4 GB patch + native 4-player co-op DLL + consensus cutscene skip). Vanilla archives preserved.")


def restore(game: Path) -> None:
    while True:
        answer = ask(f"Restore the original files in {game}\nType y to confirm, or another folder, or Enter to cancel")
        if answer.lower() == "y":
            break
        if not answer:
            sys.exit("Cancelled, nothing was changed.")
        game = Path(answer)
    restore_game(game)


def restore_game(game: Path) -> None:
    """Non-interactive restore (used by Restore.bat after confirmation and by the GUI)."""
    check_game_closed()
    manifest = load_manifest(game)
    if not manifest["backed_up"] and not manifest["added"]:
        print("No backup found, nothing to restore.")
        return
    check_backups(game, manifest)
    check_live(game, manifest)
    for rel, meta in manifest["backed_up"].items():
        replace_file(game / BACKUP / "files" / rel, game / rel)
        if sha256(game / rel) != meta["sha256"]:
            sys.exit(f"Restore failed for {rel}; the backup is kept.")
    for rel in manifest["added"]:
        (game / rel).unlink(missing_ok=True)
    for runtime_artifact in ("bin/fc3_coop.log", "bin/fc3_puppet.log", "bin/fc3_player_pos.txt", "bin/fc3_puppet_pos.txt"):
        (game / runtime_artifact).unlink(missing_ok=True)
    shutil.rmtree(game / BACKUP)
    print("Original files restored and verified.")


def play(game: Path) -> None:
    check_game_dir(game)
    cfg = load_config()
    default_name = cfg.get("player_name", os.environ.get("USERNAME", "Player"))
    name = ask("Your player name", default_name)

    default_role = cfg.get("role", "join")
    role_raw = ask("Role - type 'host' or 'join'", default_role).lower()
    if role_raw not in ("host", "join"):
        sys.exit("Role must be 'host' or 'join'.")
    is_host = (role_raw == "host")

    host_ip = cfg.get("host_ip", cfg.get("friend_ip", "127.0.0.1"))
    if not is_host:
        host_ip = ask("Host's IP address (Radmin VPN / LAN)", host_ip if host_ip != "127.0.0.1" else "")
        try:
            if not host_ip:
                raise OSError
            host_ip = socket.gethostbyname(host_ip)
        except (OSError, UnicodeError):
            sys.exit(f"Not a usable IPv4 address: {host_ip!r}")
    else:
        host_ip = "127.0.0.1"

    launch_game(game, name, is_host, host_ip)


def launch_game(
    game: Path,
    name: str,
    is_host: bool,
    host_ip: str,
    cutscene_skip_key: str = "F8",
    loopback_mode: bool = False,
) -> None:
    """Write fc3_coop.ini and start the game (used by Play.bat and the GUI)."""
    check_game_dir(game)
    check_game_closed()
    if is_host:
        host_ip = "127.0.0.1"
    save_config(
        player_name=name,
        role="host" if is_host else "join",
        host_ip=host_ip,
        cutscene_skip_key=cutscene_skip_key or "F8",
        loopback_mode=bool(loopback_mode),
    )
    write_coop_ini(
        game,
        is_host=is_host,
        host_ip=host_ip,
        player_name=name,
        cutscene_skip_key=cutscene_skip_key or "F8",
        loopback_mode=loopback_mode,
    )
    print(f"Configured bin\\fc3_coop.ini ({'HOST' if is_host else 'GUEST -> ' + host_ip}, UDP {DEFAULT_PORT}, Skip={cutscene_skip_key}).")

    exe = game / "bin/farcry3.exe"
    if not exe.is_file():
        exe = game / "bin/farcry3_d3d11.exe"
    if not exe.is_file():
        sys.exit(f"Game executable not found in {game / 'bin'}")

    print(f"Launching {exe.name} - no external helper window needs to stay open!")
    print(f"In-game hotkeys: F7=QuickSave, {cutscene_skip_key}=Vote Skip Cutscene (all players), F9=Teleport to Host, F10=Status.")
    subprocess.Popen([str(exe)], cwd=str(exe.parent))


def main() -> None:
    command = sys.argv[1] if len(sys.argv) > 1 else "setup"
    saved = load_config().get("game_dir", "")
    given = sys.argv[2].strip().strip('"') if len(sys.argv) > 2 else ""
    if command == "play":
        if not saved:
            sys.exit("Run Setup.bat first.")
        game = Path(saved)
    elif command == "restore" and saved:
        game = Path(given or saved)
    else:
        folder = given or ask("Far Cry 3 game folder (the one containing bin and data_win32)", saved)
        if not folder:
            sys.exit("No folder given.")
        game = Path(folder)
    try:
        {"setup": setup, "restore": restore, "play": play}[command](game)
    except PermissionError as error:
        sys.exit(f"Access denied: {error}\nClose the game; if it is under Program Files, run this as administrator.\n"
                 "Then run Restore.bat to make sure the game is back to its original files.")
    except OSError as error:
        sys.exit(f"Disk or file error: {error}\nCheck free disk space, then run Restore.bat to make sure the game "
                 "is back to its original files.")
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
