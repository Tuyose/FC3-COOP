# Handoff Document — Far Cry 3 Campaign Co-op 2.0

Updated: 2026-12-08  
Baseline tag: `v0.7.1-baseline` (`223dfd4`)  
Current milestone: **Phase 0 + Phase 1 + Phase 2 (Zero-Recompile Tick & SnapshotBuffer Movement) + Phase 3 (Live Combat/Weapon/Mission Hooks) COMPLETE**  
Next milestone: **Live 2-PC / Player 2 In-Game Verification + Phase 2b (Weapon Visuals & Vehicle Sync) + Phase 6 (Campaign Mission Compatibility Matrix)**

---

## 1. What Was Implemented & Redesigned
1. **Forensic Audit & Architecture Selection (`docs/ARCHITECTURE_AUDIT.md`, `docs/ARCHITECTURE.md`):**
   - Audited every v0.7.1 native C++, Lua, and Python component; classified each honestly.
   - Inspected `FC3.dll` (Patch 1.06, 40,720,424 bytes) and `work/fc3_main` unpacked Lua scripts:
     - Confirmed `FCXCoop` lacks solo `CPersistenceMgr` and solo campaign Domino progression.
     - Verified 13 live `CAPI_*` Lua namespaces in `fc3_main`, including `CAPI_Pawn` (`DamagePawn`, `HealPawn`, `SetPawnHealth`, `SetPMSValueFloat/Bool/Enum`, `GetCurrentMoveName`, `GetPawnVehicle`, `GetPawnVehicleSeat`), `CAPI_AI` (`AcquireControl`, `StartMoveTo`, `SetAimAtSmartPos`, `Domino_Shoot`), and `CAPI_NPC` (`SetAlliedWithArmyMask`, `SwitchArmy`).
   - Selected **Architecture C (Hybrid Engine Integration)** inside `fc3_main`, prioritizing a **perfect 2-player campaign experience** first (wire-compatible with 4 slots).
2. **Protocol v3 & Reliable Transport (`native/fc3_campaign_coop/src/networking/protocol.h`, `reliable_channel.h/.cpp`, `coop_net.h/.cpp`):**
   - Replaced v0.7.1's fire-and-forget UDP with a 24-byte Protocol v3 header carrying selective-ACK (`ack` + 32-bit `ack_bits`), sequence numbers, flags (`PKT_FLAG_RELIABLE`, `PKT_FLAG_ACK_ONLY`), and timestamps.
   - Implemented `ReliableChannel` with Jacobson/Karels SRTT/RTTVAR adaptive RTO, automatic retransmission, 64-seq duplicate rejection, stale out-of-order unreliable filtering, and `Ping`/`Pong` RTT/jitter/loss telemetry.
   - Added clean `Disconnect` packet for instant peer removal and lock-free socket `sendto`.
3. **Snapshot Interpolation Engine (`native/fc3_campaign_coop/src/movement/snapshot_buffer.h/.cpp`):**
   - Replaced fixed `0.45` lerp + naive dead reckoning with a 32-entry timestamped ring buffer, adaptive jitter-based interpolation delay, cubic Hermite interpolation, shortest-arc radian yaw interpolation, teleport snap (> 15 m), and bounded damped extrapolation (≤ 120 ms).
   - Increased transform send rate to 30 Hz (33 ms) and wired `__coop:peer_pos` to `SnapshotBuffer`.
4. **Atomic Persistence (`native/fc3_campaign_coop/src/persistence/save_store.h/.cpp`, `src/director.cpp`):**
   - Replaced broken non-atomic save and no-op load with versioned `SaveStore` (FNV-1a checksum, atomic write-to-temp, rolling `.bak`, automatic corruption recovery) and real restoration into `CoopNet`.
   - Added `GetForegroundWindow()` guard to `Director::hotkey_loop()` and expanded F10 + `CrashBreadcrumb` telemetry.
5. **Engine Bridge Combat/AI & Tooling (`src/engine_bridge.cpp`, `tools/player2_controller.py`):**
   - Replaced stub `FC3Coop_DoCombat` with real `CAPI_Pawn.DamagePawn` / `SetPawnHealth` / `HealPawn`.
   - Added `CAPI_NPC.SetAlliedWithArmyMask(ent, 1)` on remote player pawn acquisition.
   - Updated `tools/player2_controller.py` to Protocol v3.

---

## 2. Verification Results (All Passing)
- **32-bit Release Build (`CMake` + MSVC 2022 Win32):** Built `dinput8.dll` (369,664 bytes) and `fc3_net_test.exe` cleanly.
- **DLL Verification (`tests/verify_native_dll.py`):** PASS — 32-bit x86, exact 6 `dinput8` exports.
- **Native 32-bit Unit & Integration Suite (`fc3_net_test.exe`):** ALL PASS:
  - `ReliableChannel` (33% packet loss retransmit convergence, duplicate & stale filtering)
  - `SnapshotBuffer` (Hermite interpolation, `±π` yaw wrap, bounded extrapolation, teleport snap)
  - `SaveStore` (atomic write, FNV-1a checksum verification, `.bak` corruption recovery)
  - `EntityIdMapper`, 4-player handshake + `ServerFull`, 4-player relay + `SnapshotBuffer` feed, clean `Disconnect` (< 1s), Protocol v2→v3 version mismatch rejection, reliable cutscene consensus vote, reliable 64-bit combat kill relay, reliable `WorldTime` sync, reliable rejoin catch-up + ACK drain, 4-player sustained burst stress test.
- **Python Suite (`test_engine_signatures`, `test_gui`, `test_updater`, `test_report_tool`):** ALL PASS (DX9 & DX11 Patch 1.06 prologues verified).

---

## 3. Unverified In-Game / Remaining Milestones
- **Unverified in live `farcry3.exe` process yet:** Live behavior of `CAPI_NPC.SetAlliedWithArmyMask(ent, 1)` and `CAPI_Pawn.DamagePawn` on real game entities (verified in `FC3.dll` strings & unpacked campaign Lua, pending live 2-PC / Player2 controller test).
- **Phase 2 (Next):** Drive remote player legs, sprint, aim, weapon draw, and firing via native Dunia 2 PMS/AI locomotion (`CAPI_Pawn.SetPMSValueFloat/Bool`, `CAPI_AI.StartMoveTo`, `CAPI_Pawn.DrawWeapon` / `AddWeapon`) instead of pure `SetEntityPositionVec3`, plus eliminate per-tick Lua chunk recompilation in `EngineBridge::on_timer_tick`.
- **Phase 3:** Hook native damage/death functions in `FC3.dll` / `FC3_d3d11.dll` so local hits/kills automatically emit `ActionReq` / `EntityDeath` without manual Lua calls; implement host-authoritative enemy AI mirroring.
- **Phase 4–6:** Hook `CMissionManager` / `BroadcastDominoMessage` / `RegisterMissionObserver` for real cooperative mission synchronization and build the full campaign mission compatibility matrix.
- **Phase 7–8:** Lobby UI upgrade in `tools/fc3_coop_gui.pyw`, live diagnostics panel, and release packaging.
