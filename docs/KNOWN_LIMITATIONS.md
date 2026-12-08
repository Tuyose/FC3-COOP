# Far Cry 3 Campaign Co-op 2.0 — Known Limitations & Honest Status

Last updated: 2026-12-08 (`v2.0.0-alpha.3`)

This document tracks what is **verified**, what is **implemented but unverified in live 2-PC play**, and what remains constrained by Far Cry 3's single-player Dunia 2 engine.

---

## 1. Verified (Automated + Live 1-PC)
- Loader-lock-safe 32-bit `dinput8.dll` proxy with exact 6 exports on Patch 1.06 (`FC3.dll` DX9 & `FC3_d3d11.dll` DX11).
- 4 GB Large Address Aware (LAA) patcher and SHA-256 verified backup/restore (resolved the 2 GB OOM crashes).
- Zero-recompile direct closure invocation (`call_cached_lua_fn_seh`, `direct_tick=1`) running cleanly inside live `farcry3.exe`.
- Protocol v3 dual-channel selective-ACK transport (`ReliableChannel`), monotonic `SnapshotBuffer`, atomic FNV-1a `SaveStore` with `.bak` recovery, and clean `Disconnect`.
- Live registration of `CMissionManager.SetMBlockLayerStateById` metatable hook and `CEntityGroupManager` `"Die"` / `"CFCXWeaponShootEvent"` listeners inside `farcry3.exe`.

---

## 2. Implemented, Pending Live 2-PC Verification
- **Enemy kill relay (`Die` -> `ActionReq` -> `DamagePawn` -> `EntityDeath`):** Verified end-to-end in native loopback tests and verified argument order `(entity, origin, value)` in `healthmodifier.lua`, but not yet verified between two live human players in combat.
- **Mission layer sync (`SetMBlockLayerStateById`):** Hooked cleanly on Host and verified in `fc3_net_test` with `event_id` deduplication; all 78 missions in `docs/MISSION_COMPATIBILITY.md` remain `Unverified` until played cooperatively end-to-end.
- **World progress (`CRadioTowerFinishedEvent`, `CCollectibleCollectedEvent`) & post-respawn auto-tether:** Wired using verified Domino event names; pending live 2-PC playthrough verification.
- **Cutscene start/skip coordination (`StartCinematicSequenceWithMetaId` + F8 consensus):** Consensus vote logic verified in native tests; full in-engine cutscene transition parity across both PCs pending live verification.

---

## 3. Current Technical Limitations & Next Engineering Targets
1. **Remote Character Animation Graph (Sliding Feet):**
   - Remote player bodies are currently driven by 60+ Hz monotonic `SnapshotBuffer` interpolation + `SetEntityPositionVec3` + `SetEntityAngle` + `SetPawnStance`. While smooth and crash-free, legs do not yet play native walk/run/sprint locomotion cycles.
   - **Next target:** Safely drive Dunia 2's native locomotion/PMS animation parameters (`Sprint`, `Crouch`, `Jump`, `ReloadState`) or AI waypoint locomotion without triggering the `FC3.dll + 0x016BB3E6` component crash observed when mutating companion army masks.
2. **Enemy AI Dual-Simulation:**
   - Enemies currently run local AI on both machines rather than full host-authoritative AI state mirroring. Mutating `SwitchArmy` / `SetAlliedWithArmyMask` on freshly spawned companions caused a crash (`FC3.dll + 0x016BB3E6`) and was removed pending deeper RE of the AI army component lifecycle.
3. **Single-Player Streaming Bubble (~110 m):**
   - `fc3_main` streams world sectors around each machine's local player. Guests straying beyond `TetherRadiusMeters` (default `110 m`) can press `F9` (or auto-tether on respawn) to rejoin the Host.
4. **Vehicle Seat & Shared Driving:**
   - Local `PTF_IN_VEHICLE` state is detected via `CAPI_Pawn.GetPawnVehicle`, but shared two-player vehicle seating (`VehicleUseTakeSeat`) and vehicle transform authority are not yet implemented.
5. **QTE & Forced-Player Scripted Sequences:**
   - Solo story QTEs and forced takedowns assume a single local Jason (`GetLocalPlayerId`); high-risk missions are flagged in `docs/MISSION_COMPATIBILITY.md`.
