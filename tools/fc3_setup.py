"""Friend-side setup / restore / play. Runs from the unpacked friend package (see make_friend_package.py).

Not the launcher's install_mod(): that one also writes bgFC3 settings. Same backup folder and manifest.
"""
import hashlib
import json
import os
import shutil
import socket
import subprocess
import sys
import zipfile
from pathlib import Path

import puppet_proof

HERE = Path(__file__).resolve().parent
CONFIG = HERE / "config.json"
BACKUP = "_fc3_coop_backup"
# dat before fat: puppet_proof takes the backup as source once its patch.fat exists
FILES = ("data_win32/patch.dat", "data_win32/patch.fat")
KNOWN_FAT = "39dc4178723bfd4e2f9f512d42401790b80a3f4ea305d4ab38889f546780b39f"
DOTNET_MISSING = (0x80008083, 0x80008096)  # apphost exit codes: no runtime / wrong runtime version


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
    CONFIG.write_text(json.dumps({**load_config(), **values}, indent=2), encoding="utf-8")


def ask(question: str, default: str = "") -> str:
    answer = input(f"{question}{f' [{default}]' if default else ''}: ").strip().strip('"').strip()
    return answer or default


def check_game_closed() -> None:
    tasks = subprocess.check_output(["tasklist", "/FO", "CSV", "/NH"], errors="ignore").lower()
    if '"farcry3.exe"' in tasks or '"farcry3_d3d11.exe"' in tasks:
        sys.exit("Far Cry 3 is running. Close the game and try again.")


def check_game_dir(game: Path) -> None:
    if not all((game / rel).is_file() for rel in FILES) or not (game / "bin").is_dir():
        sys.exit(f"Not a Far Cry 3 folder (needs data_win32\\patch.fat, patch.dat and bin): {game}")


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


def save_manifest(game: Path, manifest: dict) -> None:
    path = game / BACKUP / "backup_manifest.json"
    tmp = path.with_name(path.name + ".new")
    try:
        tmp.write_text(json.dumps(manifest, indent=2), encoding="utf-8")
        os.replace(tmp, path)
    finally:
        tmp.unlink(missing_ok=True)


def check_live(game: Path, manifest: dict) -> None:
    """Only overwrite a backed up patch file if it is that original or something this tool built."""
    for rel in FILES:
        if rel in manifest["backed_up"] and (game / rel).is_file():
            known = [manifest["backed_up"][rel]["sha256"], *manifest.get("installed", {}).get(rel, [])]
            if sha256(game / rel) not in known:
                sys.exit(f"{game / rel} was changed by something else (game update or another mod).\n"
                         f"Nothing was changed. Verify the game files in your store client, then move the "
                         f"{BACKUP} folder away and run Setup.bat again.")


def skip_base(original_fat: Path, skip_zip: Path, work: Path, tools: Path) -> Path:
    """Skip Cutscenes archive with the host's two corrections, laid out as a game folder to patch."""
    shutil.rmtree(work, ignore_errors=True)
    download, mod, orig, base = work / "zip", work / "mod", work / "orig", work / "base"
    download.mkdir(parents=True)
    try:
        with zipfile.ZipFile(skip_zip) as archive:  # only these two names, written to fixed paths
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
    for folder in (download, mod, orig):  # free the space before the next unpack
        shutil.rmtree(folder)
    return base


def build(game: Path, original_fat: Path, work: Path, built: Path, tools: Path = HERE / "dunia2",
          skip_zip: Path = HERE / "SkipCutscenes.zip") -> None:
    """Write the patched patch.fat/.dat to built. Changes nothing in the game folder."""
    if skip_zip.is_file():
        game = skip_base(original_fat, skip_zip, work / "skip", tools)
    puppet_proof.main(game=game, work=work, dist=built, tools=tools)


def setup(game: Path) -> None:
    check_game_dir(game)
    check_game_closed()
    # A leftover target would make the mod spawn during loading.
    (game / "bin/fc3_puppet_pos.txt").unlink(missing_ok=True)
    manifest = load_manifest(game)
    before = json.dumps(manifest, sort_keys=True)
    check_backups(game, manifest)
    check_live(game, manifest)
    have = [rel in manifest["backed_up"] for rel in FILES]
    if any(have) and not all(have):
        sys.exit(f"The backup in {game / BACKUP} is incomplete. Nothing was changed.")

    original = (game / BACKUP / "files" if all(have) else game) / "data_win32/patch.fat"
    if sha256(original) != KNOWN_FAT:
        print("WARNING: your patch.fat differs from the tested version. Continuing; use Restore.bat if the game breaks.")

    work, built = HERE / "work", HERE / "built"
    work.mkdir(exist_ok=True)
    try:
        # Build first: it refuses an already patched source, before anything is recorded as "original".
        try:
            build(game, original, work, built)
        except subprocess.CalledProcessError as error:
            if error.returncode & 0xFFFFFFFF in DOTNET_MISSING:
                sys.exit("Install the .NET 9 Runtime (x64) and run Setup.bat again. Nothing was changed.")
            sys.exit(f"The archive tool failed (code {error.returncode}, see above). Check free disk space "
                     "(about 2 GB). The game was not changed.")
        except AssertionError as error:
            sys.exit(f"Cannot patch this game: {error}\nVerify the game files in your store client. Nothing was changed.")

        for rel in FILES:
            if rel not in manifest["backed_up"]:
                copy = game / BACKUP / "files" / rel
                copy.parent.mkdir(parents=True, exist_ok=True)
                replace_file(game / rel, copy)
                manifest["backed_up"][rel] = {"sha256": sha256(copy), "size": copy.stat().st_size}
        # Recorded before installing, so a half finished install is still recognised.
        for rel in FILES:
            hashes = manifest.setdefault("installed", {}).setdefault(rel, [])
            digest = sha256(built / rel)
            if digest not in hashes:
                hashes.append(digest)
        if json.dumps(manifest, sort_keys=True) != before:
            save_manifest(game, manifest)
        save_config(game_dir=str(game))

        for rel in FILES:
            replace_file(built / rel, game / rel)
    finally:
        shutil.rmtree(work, ignore_errors=True)
        shutil.rmtree(built, ignore_errors=True)
    print("Installed. Start the game, load your campaign, then run Play.bat.")


def restore(game: Path) -> None:
    while True:
        answer = ask(f"Restore the original files in {game}\nType y to confirm, or another folder, or Enter to cancel")
        if answer.lower() == "y":
            break
        if not answer:
            sys.exit("Cancelled, nothing was changed.")
        game = Path(answer)
    check_game_closed()
    manifest = load_manifest(game)
    if not manifest["backed_up"] and not manifest["added"]:
        print("No backup found, nothing to restore.")
        return
    check_backups(game, manifest)  # everything is checked before any game file is touched
    check_live(game, manifest)
    for rel, meta in manifest["backed_up"].items():
        replace_file(game / BACKUP / "files" / rel, game / rel)
        if sha256(game / rel) != meta["sha256"]:
            sys.exit(f"Restore failed for {rel}; the backup is kept.")
    for rel in manifest["added"]:
        (game / rel).unlink(missing_ok=True)
    shutil.rmtree(game / BACKUP)
    print("Original files restored and verified.")


def play(game: Path) -> None:
    ip = ask("Friend's IP address", load_config().get("friend_ip", ""))
    try:
        if not ip:
            raise OSError
        socket.gethostbyname(ip)
    except (OSError, UnicodeError):
        sys.exit(f"Not a usable address: {ip!r}")
    save_config(friend_ip=ip)
    sys.exit(subprocess.call([sys.executable, str(HERE / "bridge.py"), "peer", ip, "--game-bin", str(game / "bin")]))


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
