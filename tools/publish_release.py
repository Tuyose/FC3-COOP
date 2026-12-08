"""One-command build, verify, git push, and GitHub Release publisher.

Builds 32-bit dinput8.dll, runs native C++ & Python tests, packages dist/FC3_Campaign_Coop.exe
with SHA256SUMS.txt, pushes to origin master, and creates/updates the GitHub Release v<APP_VERSION>.
"""
from __future__ import annotations

import argparse
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import build_exe  # noqa: E402
import fc3_updater  # noqa: E402

CMAKE_CANDIDATES = (
    Path(r"C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"),
    Path(r"C:\Program Files\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"),
    Path(r"C:\Program Files\CMake\bin\cmake.exe"),
)


def find_cmake() -> str:
    found = shutil.which("cmake")
    if found:
        return found
    for c in CMAKE_CANDIDATES:
        if c.is_file():
            return str(c)
    raise FileNotFoundError("cmake.exe not found")


def run(cmd: list[str], *, check: bool = True) -> subprocess.CompletedProcess:
    print("[publish]", " ".join(cmd))
    return subprocess.run(cmd, cwd=str(ROOT), check=check)


def main() -> None:
    parser = argparse.ArgumentParser(description="Build, test, and publish FC3_Campaign_Coop.exe to GitHub Releases")
    parser.add_argument("--repo", default=fc3_updater.GITHUB_REPO)
    parser.add_argument("--tag", default=f"v{fc3_updater.APP_VERSION}")
    parser.add_argument("--notes", default="")
    parser.add_argument("--skip-push", action="store_true")
    args = parser.parse_args()

    # 1. Build 32-bit Release dinput8.dll + fc3_net_test.exe
    cmake = find_cmake()
    if not (ROOT / "build/native_x86/CMakeCache.txt").is_file():
        run([cmake, "-S", "native/fc3_campaign_coop", "-B", "build/native_x86", "-G", "Visual Studio 17 2022", "-A", "Win32"])
    run([cmake, "--build", "build/native_x86", "--config", "Release"])

    # 2. Run native C++ integration tests & DLL export verification
    run([str(ROOT / "build/native_x86/bin/Release/fc3_net_test.exe")])
    run([sys.executable, "tests/verify_native_dll.py", "build/native_x86/bin/Release/dinput8.dll"])
    run([sys.executable, "-m", "unittest", "tests/test_engine_signatures.py", "tests/test_updater.py", "tests/test_gui.py", "-v"])

    # 3. Package single-file FC3_Campaign_Coop.exe + SHA256SUMS.txt
    exe_path, sums_path = build_exe.build()

    # 4. Push branch & publish GitHub Release
    if not args.skip_push:
        run(["git", "push", "-u", "origin", "master"])

    notes = args.notes or (
        f"## Far Cry 3 Campaign Co-op {args.tag}\n\n"
        "### What's inside `FC3_Campaign_Coop.exe`\n"
        "- **All-in-one Windows GUI** (no Python or .NET required) with bundled 32-bit `dinput8.dll`, UDP Host reachability probe, live telemetry, and diagnostic report tool\n"
        "- **Automatic GitHub Releases updater** with SHA-256 verification and proper SemVer pre-release upgrade support\n"
        "- **Protocol v3 Dual-Channel Transport:** 30 Hz unreliable sequenced transforms with monotonic `SnapshotBuffer` interpolation + selective-ACK reliable delivery with RTT/jitter/loss telemetry\n"
        "- **Host-Authoritative World Synchronization:** Shared 6-DOF vehicles + vehicle seating, nearby NPC/animal snapshots + global kill sync, doors & outpost alarms, weapons & gunfire, mission layer sync, world time, and consensus cutscene skip (`F8`)\n"
        "- **Cooperative Downed / Revive System:** Getting knocked intercepts death while a teammate is alive; hold `E` or `F6` within `3.5 m` for `2.5 s` to revive; if all players are downed (or 45 s bleedout expires), everyone triggers Far Cry 3's normal death & respawn\n"
        "- **Atomic Checksummed Saves (`F7`), F9 Teleport-to-Host, F10 Status, 4 GB Crash Fix, and 1-PC 2-Instance Playtesting (`Launch_2_Instances.bat`)**\n"
    )

    exists = subprocess.run(
        ["gh", "release", "view", args.tag, "--repo", args.repo],
        capture_output=True,
        text=True,
    )
    if exists.returncode == 0:
        run(["gh", "release", "upload", args.tag, str(exe_path), str(sums_path), "--repo", args.repo, "--clobber"])
        run(["gh", "release", "edit", args.tag, "--repo", args.repo, "--notes", notes])
    else:
        run([
            "gh", "release", "create", args.tag,
            str(exe_path), str(sums_path),
            "--repo", args.repo,
            "--title", f"Far Cry 3 Campaign Co-op {args.tag}",
            "--notes", notes,
        ])
    print(f"[publish] Release {args.tag} is live at https://github.com/{args.repo}/releases/tag/{args.tag}")


if __name__ == "__main__":
    main()
