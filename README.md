# Far Cry 3 — Automated P2P Co-op Mod Pipeline

An automated build pipeline, Dunia 2 archive toolchain, and one-click P2P launcher for **Far Cry 3**.

## Workspace Layout
- `scripts/bootstrap.ps1` — Clones reference repos (`Gibbed.Dunia2`, `Bantila/FarCry3Coop`, `lstrsrt/far_cry_3`) and builds `Gibbed.Dunia2.Unpack.exe` & `Gibbed.Dunia2.Pack.exe` on `.NET 9`.
- `scripts/audit_game.py` — Auto-detects Far Cry 3 installs and audits `FC3.dll`/`FC3_d3d11.dll` PE headers, hashes, and patch version (`1.05` vs `1.06`).
- `build.ps1` — One-command pipeline: unpacks vanilla `patch.fat`, merges `vendor/OpenWorldCoop` + `mod_src/` overrides, repacks and round-trip verifies `patch.fat`/`patch.dat`, bundles `vendor/bgFC3`, and outputs a self-contained release in `dist/FC3SeamlessCoop/`.
- `launcher/fc3_coop_launcher.py` & `Launch_FC3_Coop.bat` — One-click GUI/CLI launcher with SHA-256 verified vanilla backup/restore and LAN/ZeroTier/Tailscale/Radmin IP detection.
- `tests/test_launcher_and_audit.py` — Automated unit and Dunia 2 pack/unpack round-trip tests.

## Quick Start
1. *(Optional/Recommended)* Drop your downloaded vendor archives into:
   - `vendor/bgFC3/` (from `https://bgamer.dev/downloads` — restores LAN/offline co-op without Ubisoft's defunct RendezVous servers)
   - `vendor/OpenWorldCoop/` (from Nexus Mods #220 — open-world Rook Islands co-op base)
2. Run the automated build pointing to your Far Cry 3 install (or place the game in `e:\Far Cry\game`):
   ```powershell
   .\build.ps1 -GameDir "C:\Path\To\Far Cry 3"
   ```
3. Launch `dist\FC3SeamlessCoop\Launch_FC3_Coop.bat` to install the mod (with automatic vanilla backup), view your shareable P2P/LAN IP, and launch Far Cry 3.
