# Far Cry 3 — 4-Player Campaign Co-op Mod

Host-authoritative co-op mod for up to **4 players** through the original **Far Cry 3** solo campaign (`fc3_main`, Patch 1.06).

## Repository Layout
- [HANDOFF_PROMPT.md](HANDOFF_PROMPT.md) — Current project state, verified binary analysis, safety rules, and Phase 0–5 roadmap.
- [MASTER_PROMPT.md](MASTER_PROMPT.md) — Master specification and phase pass/fail gates.
- `native/fc3_campaign_coop/` — 32-bit x86 `dinput8.dll` proxy with MinHook:
  - Loader-lock-safe `dinput8.dll` forwarding.
  - Heap-free unhandled crash capture (`bin\fc3_coop_crash.log` + `fc3_coop_crash.dmp`) with 32-bit virtual memory / LAA diagnostics and full module table.
  - 4-player host-authoritative UDP transport (`CoopNet`, protocol v2, UDP `47353`) with version handshake, 4-player host transform relay, loopback simulator (`SimGrant`), and shared 64-bit `EntityIdMapper`.
  - Verified `FC3.dll` (DX9) and `FC3_d3d11.dll` (DX11) `CTimer::Update` game-thread tick and zero-file-I/O `DoConsoleCommand("__coop:...")` Lua bridge (`EngineBridge`).
- `tools/fc3_report.ps1` — Single-file system/GPU/crash collector and reversible 4 GB Large Address Aware (`LARGE_ADDRESS_AWARE`) patcher.
- `tools/puppet_proof.py` — Patches `fc3_master.fc3_master.lua` with 4-player zero-I/O native bridge sync (with Phase 0 file fallback) and packs `dist/PuppetProofSkip`.
- `tools/fc3_setup.py` & `tools/make_friend_package.py` — Friend package builder (`dist/FC3_Friend.zip`) with SHA-256 verified backups.
- `launcher/fc3_coop_launcher.py` — Mod installer, SHA-256 vanilla backup/restore manager, `fc3_coop.ini` configurator, and LAN/VPN IP detector.
- `tests/` — Automated unit, PE export, engine prologue signature, 4 GB report tool, and 4-player native UDP relay tests.

## Building & Running Tests
```powershell
$cmake = "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
& $cmake -S native\fc3_campaign_coop -B build\native_x86 -G "Visual Studio 17 2022" -A Win32
& $cmake --build build\native_x86 --config Release

python -m unittest tests.test_puppet_proof tests.test_bridge tests.test_report_tool tests.test_launcher_and_audit tests.test_engine_signatures
```
