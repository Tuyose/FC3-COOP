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

APP_VERSION = "2.0.0"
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


def parse_version(tag: str) -> tuple[tuple[int, ...], int, tuple[int, ...]]:
    """Parse SemVer-like tag into (base_nums, release_rank, prerelease_nums).

    Final releases get release_rank=1; pre-releases (-alpha, -beta, -rc) get
    release_rank=0 so e.g. 2.0.0 > 2.0.0-rc2 > 2.0.0-rc1 > 2.0.0-alpha.5.
    """
    cleaned = (tag or "").strip().lstrip("vV")
    if "-" in cleaned:
        base_str, pre_str = cleaned.split("-", 1)
        rank = 0
        pre_nums = tuple(int(m) for m in re.findall(r"\d+", pre_str))
    else:
        base_str, rank, pre_nums = cleaned, 1, ()
    base_nums = tuple(int(m) for m in re.findall(r"\d+", base_str)) or (0,)
    return (base_nums, rank, pre_nums)


def is_newer(remote_tag: str, current_version: str = APP_VERSION) -> bool:
    r_base, r_rank, r_pre = parse_version(remote_tag)
    c_base, c_rank, c_pre = parse_version(current_version)
    n = max(len(r_base), len(c_base))
    r_b = r_base + (0,) * (n - len(r_base))
    c_b = c_base + (0,) * (n - len(c_base))
    if r_b != c_b:
        return r_b > c_b
    if r_rank != c_rank:
        return r_rank > c_rank
    m = max(len(r_pre), len(c_pre))
    return (r_pre + (0,) * (m - len(r_pre))) > (c_pre + (0,) * (m - len(c_pre)))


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


def _clean_env_for_relaunch() -> dict[str, str]:
    """Strip PyInstaller onefile env vars so the relaunched .exe unpacks its own _MEIPASS."""
    drop_prefixes = ("_PYI_", "_MEI", "TCL_LIBRARY", "TK_LIBRARY", "PYTHONHOME", "PYTHONPATH")
    return {k: v for k, v in os.environ.items() if not k.upper().startswith(drop_prefixes)}


def launch_self_replace_and_restart(current_exe: Path, new_exe: Path, pid: int | None = None) -> None:
    """Spawn a detached PowerShell helper to wait for exit (child + PyInstaller bootloader), swap, and relaunch."""
    pid = pid or os.getpid()
    ppid = os.getppid() if is_frozen_exe() else 0
    ps1 = Path(tempfile.gettempdir()) / f"fc3_coop_update_{pid}.ps1"
    cur_s = str(current_exe.resolve()).replace("'", "''")
    new_s = str(new_exe.resolve()).replace("'", "''")
    cur_dir = str(current_exe.resolve().parent).replace("'", "''")
    script = (
        f"$pids = @({pid}, {ppid}) | Where-Object {{ $_ -gt 0 }}\r\n"
        "for ($i = 0; $i -lt 40; $i++) {\r\n"
        "    $alive = $false\r\n"
        "    foreach ($p in $pids) {\r\n"
        "        if (Get-Process -Id $p -ErrorAction SilentlyContinue) { $alive = $true }\r\n"
        "    }\r\n"
        "    if (-not $alive) { break }\r\n"
        "    Start-Sleep -Milliseconds 250\r\n"
        "}\r\n"
        "Start-Sleep -Milliseconds 300\r\n"
        "$swapped = $false\r\n"
        "for ($i = 0; $i -lt 20; $i++) {\r\n"
        "    try {\r\n"
        f"        Move-Item -LiteralPath '{new_s}' -Destination '{cur_s}' -Force -ErrorAction Stop\r\n"
        "        $swapped = $true\r\n"
        "        break\r\n"
        "    } catch {\r\n"
        "        Start-Sleep -Milliseconds 300\r\n"
        "    }\r\n"
        "}\r\n"
        f"Start-Process -FilePath '{cur_s}' -WorkingDirectory '{cur_dir}'\r\n"
        "Remove-Item -LiteralPath $PSCommandPath -Force -ErrorAction SilentlyContinue\r\n"
    )
    ps1.write_text(script, encoding="utf-8")
    # Never combine CREATE_NO_WINDOW with DETACHED_PROCESS (invalid on Windows CreateProcess)
    creationflags = getattr(subprocess, "CREATE_NO_WINDOW", 0) | getattr(subprocess, "CREATE_NEW_PROCESS_GROUP", 0)
    subprocess.Popen(
        ["powershell.exe", "-NoProfile", "-WindowStyle", "Hidden", "-ExecutionPolicy", "Bypass", "-File", str(ps1)],
        creationflags=creationflags,
        env=_clean_env_for_relaunch(),
        close_fds=True,
    )
