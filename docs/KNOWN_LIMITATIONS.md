# Far Cry 3 Campaign Co-op 2.0 — Known Limitations & Honest Status

Last updated: 2026-12-09 (`v2.0.0`)

This document tracks what is **verified**, what is **implemented and awaiting broader live campaign playtesting**, and what remains constrained by Far Cry 3's single-player Dunia 2 engine.

---

## 1. Verified (Automated + Live 1-PC & 2-Instance)
- Loader-lock-safe 32-bit `dinput8.dll` proxy with exact 6 exports on Patch 1.06 (`FC3.dll` DX9 & `FC3_d3d11.dll` DX11).
- 4 GB Large Address Aware (LAA) patcher and SHA-256 verified backup/restore.
- Zero-recompile direct closure invocation (`call_cached_lua_fn_seh`, `direct_tick=1`) with `L->stack`-relative top restoration (fixes `dlmalloc` heap corruption on Lua stack realloc) and game-thread affinity + re-entrancy guard.
- Live 2-instance simultaneous 1-PC playtesting (`Launch_2_Instances.bat` + `FC3_COOP_MULTI_INSTANCE=1`) verified crash-free with zero Lua errors.
- Protocol v3 dual-channel selective-ACK transport (`ReliableChannel`), monotonic linear `SnapshotBuffer`, atomic FNV-1a `SaveStore` with `.bak` recovery, clean `Disconnect`, `WorldEntityState` (doors & alarms), and Downed/Revive/TeamWipe (**20/20 native tests PASS**, **21/21 Python tests PASS**).

---

## 2. Implemented, Pending Full 78-Mission Campaign Playthrough Verification
- **Host-authoritative world sync (vehicles, NPCs, doors, alarms, weapons/gunfire):** Implemented using verified `GetEntitiesStartsWith("")`, `GetEntityIdType`, `CAPI_Vehicle.VehicleUseTakeSeat`, `CAPI_Pawn.ShotWeapon`, `CAPI_Weapon.StartShooting`, and spatial fallback matching for dynamically spawned entities.
- **Cooperative Downed / Revive / Team-Wipe:** Implemented via `CCounterEvent` interception + hold `E`/`F6` proximity revive + Host-authoritative team-wipe normal respawn; verified in native tests, pending full live combat stress testing.
- **Mission layer sync (`SetMBlockLayerStateById`):** Hooked cleanly on Host and verified in `fc3_net_test` with `event_id` deduplication; all 78 missions in `docs/MISSION_COMPATIBILITY.md` remain `Unverified` until played cooperatively end-to-end.
- **World progress (`CRadioTowerFinishedEvent`, `CCollectibleCollectedEvent`) & Cutscene skip consensus (`F8`):** Wired end-to-end; pending full 2-PC playthrough verification.

---

## 3. Engine Constraints (Single-Player `fc3_main`)
1. **Remote Character Locomotion Graph:** Remote player bodies are synced via 60 Hz `SnapshotBuffer` transforms, stance (`SetPawnStance`), locomotion type (`SetLocomotionType`), PMS `Speed`, weapon equipping (`AK74M`), gunfire (`ShotWeapon`/`StartShooting`), and vehicle seating (`VehicleUseTakeSeat`), though Dunia 2's full player upper/lower-body blend tree is not natively replicated in `fc3_main`.
2. **Single-Player Streaming Bubble (~110 m):** `fc3_main` streams sectors around each local player. Guests straying beyond `TetherRadiusMeters` (default `110 m`) can press `F9` (or auto-tether on respawn) to rejoin the Host.
3. **64-bit Entity ID Precision in Lua 5.1 (32-bit float):** Dunia 2 Lua uses 32-bit floats for `lua_Number`; vehicles, NPCs, and doors mitigate this via spatial fallback matching on Guests.
4. **QTE & Forced-Player Scripted Sequences:** Solo story QTEs and forced takedowns assume a single local Jason (`GetLocalPlayerId`); high-risk missions are flagged in `docs/MISSION_COMPATIBILITY.md`.
