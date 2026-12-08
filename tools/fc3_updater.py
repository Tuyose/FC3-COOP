"""GitHub Releases auto-updater for FC3_Campaign_Coop.exe.

Uses only the Python standard library so it works inside a single-file PyInstaller .exe
with zero external runtime dependencies.
"""
from __future__ import annotations

import dataclasses
import hashlib
import json
import os
import re
import subprocess
import sys
import tempfile
import urllib.error
import urllib.request
from pathlib import Path
from typing import Callable

APP_VERSION = "0.2.0"
GITHUB_REPO = "sockmilk1/FC3-Campaign-Coop"
EXE_ASSET_NAME = "FC3_Campaign_Coop.exe"
CHECKSUM_ASSET_NAME = "SHA256SUMS.txt"


@dataclasses.dataclass(frozen=True)
class UpdateInfo:
    tag: str
    version: str
    exe_url: str
    sha256_url: str
    release_url: str
    notes: str
    is_update: bool


def parse_version(tag: str) -> tuple[int, ...]:
    cleaned = (tag or "").strip().lstrip("vV")
    parts = [int(m) for m in re.findall(r"\d+", cleaned)]
    return tuple(parts) if parts else (0,)


def is_newer(remote_tag: str, current_version: str = APP_VERSION) -> bool:
    r = parse_version(remote_tag)
    c = parse_version(current_version)
    n = max(len(r), len(c))
    r_pad = r + (0,) * (n - len(r))
    c_pad = c + (0,) * (n - len(c))
    return r_pad > c_pad


def parse_sha256sums(text: str, filename: str = EXE_ASSET_NAME) -> str | None:
    target = filename.lower()
    for line in (text or "").splitlines():
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        m = re.match(r"^([0-9a-fA-F]{64})\s+\*?(.+)$", line)
        if m:
            digest = m.group(1).lower()
            name = Path(m.group(2).strip()).name.lower()
            if name == target:
                return digest
    return None


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest().lower()


def _http_get_bytes(url: str, timeout: float = 10.0) -> bytes:
    req = urllib.request.Request(
        url,
        headers={
            "User-Agent": f"FC3CampaignCoop/{APP_VERSION}",
            "Accept": "application/vnd.github+json",
        },
    )
    with urllib.request.urlopen(req, timeout=timeout) as resp:
        return resp.read()


def parse_release_payload(data: dict, current_version: str = APP_VERSION) -> UpdateInfo | None:
    tag = str(data.get("tag_name") or "").strip()
    if not tag:
        return None
    exe_url = ""
    sha256_url = ""
    for asset in data.get("assets") or []:
        name = str(asset.get("name") or "")
        url = str(asset.get("browser_download_url") or "")
        if name.lower() == EXE_ASSET_NAME.lower():
            exe_url = url
        elif name.lower() == CHECKSUM_ASSET_NAME.lower():
            sha256_url = url
    if not exe_url:
        return None
    return UpdateInfo(
        tag=tag,
        version=tag.lstrip("vV"),
        exe_url=exe_url,
        sha256_url=sha256_url,
        release_url=str(data.get("html_url") or ""),
        notes=str(data.get("body") or "").strip(),
        is_update=is_newer(tag, current_version),
    )


def check_for_update(
    repo: str = GITHUB_REPO,
    current_version: str = APP_VERSION,
    timeout: float = 6.0,
) -> UpdateInfo | None:
    url = f"https://api.github.com/repos/{repo}/releases/latest"
    raw = _http_get_bytes(url, timeout=timeout)
    data = json.loads(raw.decode("utf-8"))
    return parse_release_payload(data, current_version=current_version)


def download_and_verify_update(
    info: UpdateInfo,
    dest_path: Path,
    progress_cb: Callable[[int, int], None] | None = None,
    timeout: float = 60.0,
) -> Path:
    expected_sha: str | None = None
    if info.sha256_url:
        sums_text = _http_get_bytes(info.sha256_url, timeout=15.0).decode("utf-8", errors="replace")
        expected_sha = parse_sha256sums(sums_text, EXE_ASSET_NAME)

    req = urllib.request.Request(
        info.exe_url,
        headers={"User-Agent": f"FC3CampaignCoop/{APP_VERSION}"},
    )
    dest_path.parent.mkdir(parents=True, exist_ok=True)
    tmp_path = dest_path.with_suffix(dest_path.suffix + ".part")
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp, tmp_path.open("wb") as out:
            total = int(resp.headers.get("Content-Length") or 0)
            done = 0
            while True:
                chunk = resp.read(1 << 16)
                if not chunk:
                    break
                out.write(chunk)
                done += len(chunk)
                if progress_cb:
                    progress_cb(done, total)

        actual_sha = sha256_file(tmp_path)
        if expected_sha and actual_sha != expected_sha:
            raise ValueError(
                f"SHA-256 mismatch for {EXE_ASSET_NAME}: expected {expected_sha}, got {actual_sha}"
            )
        os.replace(tmp_path, dest_path)
        return dest_path
    finally:
        tmp_path.unlink(missing_ok=True)


def is_frozen_exe() -> bool:
    return bool(getattr(sys, "frozen", False)) and Path(sys.executable).suffix.lower() == ".exe"


def launch_self_replace_and_restart(current_exe: Path, new_exe: Path, pid: int | None = None) -> None:
    """Spawn a detached helper script to wait for exit, swap the .exe, and relaunch."""
    pid = pid or os.getpid()
    bat = Path(tempfile.gettempdir()) / f"fc3_coop_update_{pid}.cmd"
    cur_s = str(current_exe.resolve())
    new_s = str(new_exe.resolve())
    script = (
        "@echo off\r\n"
        "setlocal\r\n"
        f"set PID={pid}\r\n"
        "for /L %%i in (1,1,30) do (\r\n"
        "  tasklist /FI \"PID eq %PID%\" 2>nul | find \"%PID%\" >nul\r\n"
        "  if errorlevel 1 goto swap\r\n"
        "  ping -n 2 127.0.0.1 >nul\r\n"
        ")\r\n"
        ":swap\r\n"
        "for /L %%i in (1,1,10) do (\r\n"
        f"  move /Y \"{new_s}\" \"{cur_s}\" >nul 2>nul\r\n"
        "  if not errorlevel 1 goto launch\r\n"
        "  ping -n 2 127.0.0.1 >nul\r\n"
        ")\r\n"
        ":launch\r\n"
        f"start \"\" \"{cur_s}\"\r\n"
        "del \"%~f0\" >nul 2>nul\r\n"
    )
    bat.write_text(script, encoding="ascii")
    creationflags = getattr(subprocess, "CREATE_NO_WINDOW", 0) | getattr(subprocess, "DETACHED_PROCESS", 0)
    subprocess.Popen(["cmd.exe", "/C", str(bat)], creationflags=creationflags, close_fds=True)
