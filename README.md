# Far Cry 3 — Campaign Co-op 2.0 (`v2.0.0`)

Host-authoritative **Campaign Co-op 2.0** for the original **Far Cry 3** solo campaign (`fc3_main`, Patch 1.06, DX9 & DX11) — 2-player-first cooperative campaign architecture (wire-ready up to 4 players), packaged as a single self-updating Windows app.

## Download & Play (No Python or .NET Needed)
1. Download **`FC3_Campaign_Coop.exe`** from the [Latest Release](https://github.com/sockmilk1/FC3-Campaign-Coop/releases/latest).
2. Close Far Cry 3, double-click **`FC3_Campaign_Coop.exe`**, and pick your Far Cry 3 folder (auto-detected if possible).
3. Click **Install / Update** (backs up saves & executables, applies the 4 GB LAA crash fix, and installs the 32-bit native `dinput8.dll` while keeping vanilla game archives untouched).
4. Choose **Host** (share your Radmin VPN / Tailscale / LAN IP) or **Join a friend** (enter the Host's IP), allow UDP port `47353`, and click **Launch Far Cry 3**.
5. Future updates download and apply automatically via **Check for Updates → Download & Restart** (SHA-256 verified against `SHA256SUMS.txt`).

### 1-PC Two-Instance Playtesting
- Double-click **`Launch_2_Instances.bat`** to launch Host + Guest side-by-side on a single PC (`FC3_COOP_MULTI_INSTANCE=1` mutex isolation, automatic window tiling, separate logs `fc3_coop_p1.log` / `fc3_coop_p2.log`).

### In-Game Controls & Hotkeys
| Key | Action |
|---|---|
| Hold `E` or `F6` *(2.5 s within 3.5 m)* | Revive a knocked/downed teammate (45 s bleedout; if all players are downed, everyone respawns normally) |
| `F7` | Quick-save shared `campaign_save.json` & personal profile |
| `F8` *(configurable)* | Vote to skip cutscene (keybind-only; requires **all** connected players to vote) |
| `F9` | Guests: teleport beside Host |
| `F10` | Write connection, slot, peer count, RTT/loss & vote status to `bin\fc3_coop.log` |

## Architecture
- `native/fc3_campaign_coop/` — 32-bit x86 `dinput8.dll` proxy (vendored MinHook, zero external build dependencies):
  - Verified DX9 (`FC3.dll`) & DX11 (`FC3_d3d11.dll`) `CTimer::Update` tick and zero-recompile direct closure invocation on Dunia 2's live Lua 5.1 VM (`≤ 6` locals/fn).
  - Dual-channel Protocol v3 UDP transport (`CoopNet` + `ReliableChannel`, port `47353`): 30 Hz unreliable sequenced transforms fed into `SnapshotBuffer` (adaptive jitter-buffered cubic Hermite interpolation), plus selective-ACK reliable delivery with RTT/jitter/loss telemetry for combat (`Die` / `DamagePawn`), mission layer sync (`CMissionManager`), cutscene start/skip consensus, world time, and rejoin catch-up.
  - Atomic versioned `SaveStore` (`format_version: 2`) with FNV-1a checksum and `.bak` corruption recovery.
  - Heap-free unhandled crash reporter (`bin\fc3_coop_crash.log` + `.dmp`) with 4 GB LAA and live network breadcrumbs.
- `docs/` — [Architecture Audit](docs/ARCHITECTURE_AUDIT.md), [2.0 Architecture](docs/ARCHITECTURE.md), [Verified Engine RE](docs/ENGINE_REVERSE_ENGINEERING.md), and [78-Mission Compatibility Matrix](docs/MISSION_COMPATIBILITY.md).
- `tools/fc3_coop_gui.pyw`, `tools/fc3_setup.py`, `tools/fc3_updater.py` — All-in-one GUI with UDP Host reachability probe, live session telemetry, instant native installer/restorer, and GitHub Releases SHA-256 auto-updater.
- `tools/build_exe.py` & `tools/publish_release.py` — One-command PyInstaller `.exe` packager and GitHub Release publisher.
- `.github/workflows/release.yml` — Automated Windows CI build & release workflow on `v*` tags.

## Building & Running All Tests
```powershell
$cmake = "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
& $cmake -S native\fc3_campaign_coop -B build\native_x86 -G "Visual Studio 17 2022" -A Win32
& $cmake --build build\native_x86 --config Release

.\build\native_x86\bin\Release\fc3_net_test.exe
python tests\verify_native_dll.py build\native_x86\bin\Release\dinput8.dll
python -m unittest discover -s tests -p "test_*.py" -v
python tools\build_exe.py
```
