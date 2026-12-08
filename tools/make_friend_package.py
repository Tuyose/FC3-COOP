"""Build dist/FriendPackage and dist/FC3_Friend.zip.

Bundles the third-party Skip Cutscenes download as is, for private sharing with one friend.
"""
import shutil
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PACKAGE = ROOT / "dist/FriendPackage"
ZIP = ROOT / "dist/FC3_Friend.zip"
SKIP_ZIP = Path.home() / "Desktop/Skip Cutscenes-260-1-1-1656621455.zip"

BAT = """@echo off
cd /d "%~dp0"
set "PY=python"
where py >nul 2>nul && set "PY=py -3"
%PY% fc3_setup.py {command}
if errorlevel 1 echo Something went wrong, read the message above. Is Python 3 installed?
pause
"""

README = """FC3 friend package: see each other's position in the single player campaign.

You need your own copy of Far Cry 3.
Setup also installs the bundled Skip Cutscenes mod (not ours): do not share this zip further.

1. Install Python 3 from python.org.
2. Install the .NET 9 Runtime (x64) from dotnet.microsoft.com.
3. Back up your save games.
4. Extract this whole zip to a normal folder (do not run it from inside the zip).
5. Close the game, run Setup.bat and paste your game folder (it contains bin and data_win32).
6. Get on the same LAN, or the same Radmin VPN / ZeroTier network.
7. Allow UDP port 47353 in Windows Firewall, for LAN/VPN only.
   Never forward this port to the internet.
8. Start the game, load the campaign, run Play.bat and enter your friend's IP.
   Your friend does the same with your IP. Keep the window open while playing.
9. When you can walk around in the story, press Enter in that window.
   Only then does your friend's body appear. Before loading any save, or
   before you might die again, stop it with Ctrl+C, then start Play.bat again.
   Do not just close the window: that can leave the body switched on.

Undo: close the game, run Restore.bat and type y. Keep this folder until you have done that.

Limits:
- A body shows only when your friend is within 100 m of you.
- One friend only.
- No animations, no combat, no shared missions.

Archive tools are Gibbed.Dunia2 by Rick (gibbed), see GIBBED_LICENSE.txt.
"""


def build() -> Path:
    if PACKAGE.exists():
        shutil.rmtree(PACKAGE)
    PACKAGE.mkdir(parents=True)
    for name in ("puppet_proof.py", "bridge.py", "fc3_setup.py"):
        shutil.copy2(ROOT / "tools" / name, PACKAGE / name)
    # "Far Cry 3.json" holds this PC's absolute path (the tool recreates it); pdb files are not needed.
    shutil.copytree(ROOT / "tools/dunia2", PACKAGE / "dunia2",
                    ignore=shutil.ignore_patterns("*.pdb", "Far Cry 3.json"))
    shutil.copy2(ROOT / "refs/Gibbed.Dunia2/license.txt", PACKAGE / "GIBBED_LICENSE.txt")
    for name, command in (("Setup", "setup"), ("Restore", "restore"), ("Play", "play")):
        (PACKAGE / f"{name}.bat").write_text(BAT.format(command=command), encoding="ascii", newline="\r\n")
    (PACKAGE / "README.txt").write_text(README, encoding="ascii", newline="\r\n")
    shutil.copyfile(SKIP_ZIP, PACKAGE / "SkipCutscenes.zip")
    with zipfile.ZipFile(ZIP, "w", zipfile.ZIP_DEFLATED) as archive:
        for path in sorted(PACKAGE.rglob("*")):
            name = path.relative_to(PACKAGE).as_posix()
            # already compressed: store it as is
            archive.write(path, name, zipfile.ZIP_STORED if name == "SkipCutscenes.zip" else None)
    return ZIP


if __name__ == "__main__":
    print("built", build())
