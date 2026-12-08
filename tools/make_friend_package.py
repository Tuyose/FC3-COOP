"""Build dist/FriendPackage and dist/FC3_Friend.zip.

Bundles the Phase 1 native dinput8.dll, unified 4 GB / diagnostic report script, Gibbed.Dunia2 tools,
and the third-party Skip Cutscenes archive (for private sharing among co-op friends only).
"""
import shutil
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PACKAGE = ROOT / "dist/FriendPackage"
ZIP = ROOT / "dist/FC3_Friend.zip"
SKIP_ZIP = Path.home() / "Desktop/Skip Cutscenes-260-1-1-1656621455.zip"
NATIVE_DLL = ROOT / "build/native_x86/bin/Release/dinput8.dll"

BAT = """@echo off
cd /d "%~dp0"
set "PY=python"
where py >nul 2>nul && set "PY=py -3"
%PY% fc3_setup.py {command}
if errorlevel 1 echo Something went wrong, read the message above. Is Python 3 installed?
pause
"""

REPORT_BAT = """@echo off
cd /d "%~dp0"
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0FC3_Report.ps1"
pause
"""

README = """FC3 Campaign Co-op Package (Phase 1 Native Foundation - up to 4 players)

You need your own copy of Far Cry 3 (Patch 1.06).
Setup also applies the bundled Skip Cutscenes mod (with NPC fixes) and the 4 GB stability patch:
do not share this zip publicly.

1. Install Python 3 from python.org (if not already installed).
2. Install the .NET 9 Runtime (x64) from dotnet.microsoft.com (if not already installed).
3. Extract this whole zip to a normal folder (do not run from inside the zip).
4. Close Far Cry 3 completely, run Setup.bat, and paste your Far Cry 3 game folder
   (the folder containing bin and data_win32).
   - Setup automatically backs up your save games to _fc3_save_backups,
     backs up original game files, enables the 4 GB crash fix, and installs the co-op DLL.
5. Connect to the same Radmin VPN / Tailscale / ZeroTier / LAN network.
6. Allow UDP port 47353 in Windows Firewall (Private / VPN only - never forward to the internet).
7. Run Play.bat:
   - Host types 'host'.
   - Guests (players 2-4) type 'join' and enter the Host's VPN/LAN IP.
   - Far Cry 3 launches directly. No background Python window needs to stay open!
8. Load into the solo campaign on each PC:
   - Press F9 on a Guest PC at any time to teleport directly beside the Host.
   - Press F10 to write connection status to bin\\fc3_coop.log.

Diagnostics: run Report.bat to save Desktop\\fc3_report.txt.
Undo / Uninstall: close the game, run Restore.bat, and type y.

Archive tools are Gibbed.Dunia2 by Rick (gibbed), see GIBBED_LICENSE.txt.
"""


def build() -> Path:
    if not NATIVE_DLL.is_file():
        raise FileNotFoundError(f"Native 32-bit dinput8.dll must be built before packaging: {NATIVE_DLL}")
    if PACKAGE.exists():
        shutil.rmtree(PACKAGE)
    PACKAGE.mkdir(parents=True)
    for name in ("puppet_proof.py", "bridge.py", "fc3_setup.py"):
        shutil.copy2(ROOT / "tools" / name, PACKAGE / name)
    shutil.copy2(NATIVE_DLL, PACKAGE / "dinput8.dll")
    shutil.copy2(ROOT / "tools/fc3_report.ps1", PACKAGE / "FC3_Report.ps1")
    # "Far Cry 3.json" holds this PC's absolute path (the tool recreates it); pdb files are not needed.
    shutil.copytree(ROOT / "tools/dunia2", PACKAGE / "dunia2",
                    ignore=shutil.ignore_patterns("*.pdb", "Far Cry 3.json"))
    shutil.copy2(ROOT / "refs/Gibbed.Dunia2/license.txt", PACKAGE / "GIBBED_LICENSE.txt")
    for name, command in (("Setup", "setup"), ("Restore", "restore"), ("Play", "play")):
        (PACKAGE / f"{name}.bat").write_text(BAT.format(command=command), encoding="ascii", newline="\r\n")
    (PACKAGE / "Report.bat").write_text(REPORT_BAT, encoding="ascii", newline="\r\n")
    (PACKAGE / "README.txt").write_text(README, encoding="ascii", newline="\r\n")
    shutil.copyfile(SKIP_ZIP, PACKAGE / "SkipCutscenes.zip")
    with zipfile.ZipFile(ZIP, "w", zipfile.ZIP_DEFLATED) as archive:
        for path in sorted(PACKAGE.rglob("*")):
            name = path.relative_to(PACKAGE).as_posix()
            archive.write(path, name, zipfile.ZIP_STORED if name == "SkipCutscenes.zip" else None)
    return ZIP


if __name__ == "__main__":
    print("built", build())
