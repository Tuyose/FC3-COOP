"""Build the self-contained single-file Windows GUI executable: dist/FC3_Campaign_Coop.exe.

Bundles:
- tools/fc3_coop_gui.pyw (Tkinter GUI + GitHub Releases auto-updater)
- tools/fc3_setup.py (save backup + 4 GB LAA patcher + atomic installer/restorer)
- tools/fc3_updater.py (GitHub Releases SHA-256 verified auto-updater)
- build/native_x86/bin/Release/dinput8.dll (32-bit native co-op proxy DLL)
- tools/fc3_report.ps1 (diagnostic report generator)
"""
from __future__ import annotations

import hashlib
import os
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
NATIVE_DLL = ROOT / "build/native_x86/bin/Release/dinput8.dll"
REPORT_PS1 = ROOT / "tools/fc3_report.ps1"
GUI_ENTRY = ROOT / "tools/fc3_coop_gui.pyw"
DIST_DIR = ROOT / "dist"
BUILD_DIR = ROOT / "build/pyinstaller"
EXE_NAME = "FC3_Campaign_Coop"


def pick_python() -> str:
    """Prefer Python 3.13 (proven PyInstaller wheel compatibility) if available, else current Python."""
    py313 = Path(r"C:\Python313\python.exe")
    if py313.is_file():
        return str(py313)
    return sys.executable


def ensure_pyinstaller(py: str) -> None:
    check = subprocess.run([py, "-m", "PyInstaller", "--version"], capture_output=True, text=True)
    if check.returncode == 0:
        print(f"[build_exe] Using PyInstaller {check.stdout.strip()} ({py})")
        return
    print(f"[build_exe] Installing PyInstaller into {py}...")
    subprocess.run([py, "-m", "pip", "install", "--quiet", "pyinstaller"], check=True)


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest().lower()


def build() -> tuple[Path, Path]:
    if not NATIVE_DLL.is_file():
        raise FileNotFoundError(f"Native 32-bit dinput8.dll not found: {NATIVE_DLL}")
    if not REPORT_PS1.is_file():
        raise FileNotFoundError(f"Report script not found: {REPORT_PS1}")

    py = pick_python()
    ensure_pyinstaller(py)

    DIST_DIR.mkdir(parents=True, exist_ok=True)
    if BUILD_DIR.exists():
        shutil.rmtree(BUILD_DIR, ignore_errors=True)
    BUILD_DIR.mkdir(parents=True, exist_ok=True)

    cmd = [
        py, "-m", "PyInstaller",
        "--noconfirm",
        "--clean",
        "--onefile",
        "--windowed",
        "--name", EXE_NAME,
        "--distpath", str(DIST_DIR),
        "--workpath", str(BUILD_DIR / "work"),
        "--specpath", str(BUILD_DIR),
        "--paths", str(ROOT / "tools"),
        "--add-data", f"{NATIVE_DLL}{os.pathsep}.",
        "--add-data", f"{REPORT_PS1}{os.pathsep}.",
        "--hidden-import", "fc3_setup",
        "--hidden-import", "fc3_updater",
        str(GUI_ENTRY),
    ]
    print("[build_exe] Running:", " ".join(cmd))
    subprocess.run(cmd, check=True, cwd=str(ROOT))

    exe_path = DIST_DIR / f"{EXE_NAME}.exe"
    if not exe_path.is_file():
        raise RuntimeError(f"Expected output not found: {exe_path}")

    digest = sha256_file(exe_path)
    sums_path = DIST_DIR / "SHA256SUMS.txt"
    sums_path.write_text(f"{digest}  {exe_path.name}\n", encoding="utf-8", newline="\n")
    print(f"[build_exe] Built {exe_path} ({exe_path.stat().st_size:,} bytes)")
    print(f"[build_exe] SHA-256: {digest}")
    return exe_path, sums_path


if __name__ == "__main__":
    build()
