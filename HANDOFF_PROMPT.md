# Handoff Document — Far Cry 3 Campaign Co-op 2.0 (`v2.0.0-rc1`)

Updated: 2026-12-08  
Baseline tag: `v0.7.1-baseline` (`223dfd4`)  
Release candidate: **`v2.0.0-rc1`**

---

## 1. Complete Engineering Summary (FC3 Campaign Co-op 2.0)
1. **Architecture & Audit ([ARCHITECTURE_AUDIT.md](docs/ARCHITECTURE_AUDIT.md), [ARCHITECTURE.md](docs/ARCHITECTURE.md), [ENGINE_REVERSE_ENGINEERING.md](docs/ENGINE_REVERSE_ENGINEERING.md)):**
   - Audited all v0.7.1 systems; verified `FCXCoop` lacks solo `CPersistenceMgr`/Domino progression; selected **Architecture C (Hybrid Engine Integration)** inside `fc3_main` (2-player-first focus, wire-compatible up to 4 slots).
   - Documented verified DX9/DX11 Patch 1.06 RVAs and exact `work/fc3_main/domino/system/` Lua APIs (`DamagePawn`/`HealPawn`/`SetPawnHealth` 3-arg order, `"Die"`, `"CFCXWeaponShootEvent"`, `"CCounterEvent"`, `"CRadioTowerFinishedEvent"`, `"CCollectibleCollectedEvent"`, `CMissionManager.SetMBlockLayerStateById`, `CAPI_Pawn.GetPawnVehicle`, `ShotWeapon`, PMS `Sprint`).
2. **Protocol v3 & Reliable Transport (`src/networking/protocol.h`, `reliable_channel.h/.cpp`, `coop_net.h/.cpp`):**
   - 24-byte header with selective-ACK (`ack` + 32-bit `ack_bits`), per-slot unreliable staleness filtering, Jacobson/Karels SRTT/RTTVAR adaptive RTO, 64-seq duplicate rejection, `Ping`/`Pong` RTT/jitter/loss telemetry, clean `Disconnect`, and lock-free `sendto`.
   - Reliable delivery & rejoin catch-up for `Roster`, `MissionState` (with `event_id` dedup), `WorldProgress` (64-bit `entity_id`), `WorldTime`, `ActionReq`, `EntityDeath`, `EntitySpawn`, `CutsceneCtrl(START/END)`, `CutsceneVote/SkipExec`, and `TetherPos`.
   - Unreliable sequenced delivery for 30 Hz `PlayerTransform`, `VehicleState`, and `NpcSnapshot` (up to 16 enemies).
3. **Movement & Engine Integration (`src/movement/snapshot_buffer.h/.cpp`, `src/engine_bridge.h/.cpp`):**
   - Monotonic `SnapshotBuffer` (adaptive jitter buffer, overshoot-free linear interpolation, `±π` yaw wrap, teleport snap > 15 m, bounded damped extrapolation).
   - Zero-recompile direct Lua closure invocation (`call_cached_lua_fn_seh`, `direct_tick=1`) running at 60+ Hz (`>= 10 ms`), split cleanly across two bootstrap chunks (`kCoopBootstrapLua1` + `kCoopBootstrapLua2`).
   - Live combat (`Die`/`Shoot`/`DamagePawn`), world progress (`RadioTower`/`Collectible` apply), mission layer sync (`CMissionManager` metatable hook), dynamic `EntitySpawn` binding, shared `VehicleState` sync, `Sprint`/`ShotWeapon` sync, and post-respawn auto-tether.
4. **Atomic Persistence, Crash Diagnostics & GUI 2.0 (`src/persistence/save_store.h/.cpp`, `src/director.cpp`, `src/crash_handler.cpp`, `tools/fc3_coop_gui.pyw`, `tools/player2_controller.py`):**
   - Versioned JSON (`format_version: 2`) with FNV-1a checksum, atomic write-to-temp, rolling `.bak` corruption recovery, foreground-gated hotkeys, expanded crash breadcrumbs, GUI 2.0 **Test Host (UDP)** probe + live session telemetry, and non-blocking 30 Hz auto-reconnecting `player2_controller.py`.
5. **Campaign Matrix & Test Plan ([MISSION_COMPATIBILITY.md](docs/MISSION_COMPATIBILITY.md), [TESTING.md](docs/TESTING.md), [KNOWN_LIMITATIONS.md](docs/KNOWN_LIMITATIONS.md)):**
   - Complete 78-mission campaign matrix extracted from `work/fc3_main/domino/user/fc3/fc3_mainmissions/` (`High=1, Med=19, Low=58`), all honestly marked `Unverified` until live 2-player playthroughs.

---

## 2. Verification Status
- **Native 32-bit C++ Suite (`fc3_net_test.exe`):** 18/18 PASS.
- **PE32 Export Check (`verify_native_dll.py`):** PASS (exact 6 `dinput8` exports).
- **Full Python Test Suite (`unittest discover -s tests`):** 21/21 PASS (DX9 & DX11 Patch 1.06 prologues, GUI, updater, installer/restore, LAA, friend package).
- **Standalone Release Executable (`dist/FC3_Campaign_Coop.exe` + `SHA256SUMS.txt`):** Built via `tools/build_exe.py`.

---

## 3. Remaining Live Playthrough Work
See `docs/KNOWN_LIMITATIONS.md` and `docs/TESTING.md` for the live 2-PC verification protocol across DX9, DX11, and the 78 campaign missions.
