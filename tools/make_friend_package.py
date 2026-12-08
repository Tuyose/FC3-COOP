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
SKIP_ZIP_CANDIDATES = (
    Path.home() / "Desktop/Skip Cutscenes-260-1-1-1656621455.zip",
    ROOT / "build/SkipCutscenes.zip",
)
NATIVE_DLL = ROOT / "build/native_x86/bin/Release/dinput8.dll"

BAT = """@echo off
cd /d "%~dp0"
set "PY=python"
where py >nul 2>nul && set "PY=py -3"
%PY% fc3_setup.py {command}
if errorlevel 1 echo Something went wrong, read the message above. Is Python 3 installed?
pause
"""

GUI_BAT = """@echo off
cd /d "%~dp0"
where pyw >nul 2>nul && (start "" pyw -3 fc3_coop_gui.pyw & exit /b)
where pythonw >nul 2>nul && (start "" pythonw fc3_coop_gui.pyw & exit /b)
echo Python 3 was not found. Install it from python.org and run this again.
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
4. Close Far Cry 3 and double-click FC3_Coop.bat. This opens the co-op window:
   a. Pick your Far Cry 3 folder (found automatically if possible).
   b. Click Install / Update (backs up saves and original files, enables the 4 GB fix).
   c. Host: choose Host and give friends the IP shown. Friends: choose Join a friend and enter that IP.
   d. Click Launch Far Cry 3, then load the solo campaign.
   The old Setup.bat / Play.bat / Restore.bat still work as a text-mode fallback.
5. Connect to the same Radmin VPN / Tailscale / ZeroTier / LAN network and allow UDP port 47353
   in Windows Firewall (Private / VPN only - never forward it to the internet).
6. In game: F9 on a guest teleports beside the host; F10 writes status to bin\\fc3_coop.log.

Help: the window has Collect report, Open co-op log, and Open save backups buttons.
Undo: close the game and click Restore originals (or run Restore.bat).

Archive tools are Gibbed.Dunia2 by Rick (gibbed), see GIBBED_LICENSE.txt.
"""


def build() -> Path:
    if not NATIVE_DLL.is_file():
        raise FileNotFoundError(f"Native 32-bit dinput8.dll must be built before packaging: {NATIVE_DLL}")
    if PACKAGE.exists():
        shutil.rmtree(PACKAGE)
    PACKAGE.mkdir(parents=True)
    for name in ("puppet_proof.py", "bridge.py", "fc3_setup.py", "fc3_updater.py", "fc3_coop_gui.pyw"):
        shutil.copy2(ROOT / "tools" / name, PACKAGE / name)
    (PACKAGE / "FC3_Coop.bat").write_text(GUI_BAT, encoding="ascii", newline="\r\n")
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
    skip_zip = next((p for p in SKIP_ZIP_CANDIDATES if p.is_file()), None)
    if skip_zip is None:
        raise FileNotFoundError(f"SkipCutscenes.zip not found in any of: {SKIP_ZIP_CANDIDATES}")
    shutil.copyfile(skip_zip, PACKAGE / "SkipCutscenes.zip")
    with zipfile.ZipFile(ZIP, "w", zipfile.ZIP_DEFLATED) as archive:
        for path in sorted(PACKAGE.rglob("*")):
            name = path.relative_to(PACKAGE).as_posix()
            archive.write(path, name, zipfile.ZIP_STORED if name == "SkipCutscenes.zip" else None)
    return ZIP


if __name__ == "__main__":
    print("built", build())
