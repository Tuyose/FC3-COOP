# Far Cry 3 Campaign Co-op — Forensic Architecture Audit (`v0.7.1` -> `2.0`)

Date: 2026-12-08  
Baseline commit: `223dfd4` (tagged `v0.7.1-baseline`)  
Target binary: Far Cry 3 Patch 1.06 (`FC3.dll` DX9 32-bit `40,720,424` bytes; `FC3_d3d11.dll` DX11 32-bit `40,869,416` bytes)

---

## 1. Executive Summary

`v0.7.1` proved that a loader-lock-safe 32-bit `dinput8.dll` proxy can hook `CTimer::Update` and `Lua_DoConsoleCommand` on both DX9 and DX11, execute Lua directly inside Dunia 2's live Lua 5.1 VM without modifying vanilla `.fat`/`.dat` archives, and exchange UDP packets between up to 4 instances.

However, a full line-by-line forensic inspection of the native C++ codebase, embedded Lua runtime, Python tooling, and `FC3.dll` reveals that **`v0.7.1` is a remote-NPC coordinate mirror, not a shared cooperative campaign simulation**:

- **Transport has zero reliability:** Mission state, entity deaths, combat actions, world progress, and cutscene skip commands are sent over raw fire-and-forget UDP with no ACKs, no retransmission, no deduplication, and no RTT/jitter telemetry.
- **Movement bypasses Dunia 2 locomotion:** Remote players are driven by calling `CAPI_Entity.SetEntityPositionVec3` with a fixed `0.45` exponential smoothing factor every 50 ms, causing foot sliding, missing animation blends, and no velocity/jitter-buffered interpolation.
- **Combat sync is a stub:** `FC3Coop_DoCombat` in `engine_bridge.cpp` only logs received combat events; it never applies damage or kills, and no hook detects local weapon fire, damage, or enemy deaths.
- **Mission & world progression sync is scaffolding:** Packet structs (`MissionState`, `DominoEvent`, `WorldProgress`) exist in `coop_net.h` and pass loopback unit tests, but zero runtime code in `engine_bridge.cpp` or Lua emits or applies them.
- **Save persistence is broken/incomplete:** `Director::load_personal_profile()` opens `campaign_save.json` and immediately closes it without parsing a single field; writes are non-atomic (`_wfopen(..., L"w")`) with no checksum or backup rotation.
- **Monolithic `engine_bridge.cpp` (1,050 lines):** Combines PE verification, MinHook detours, Lua VM stack manipulation, 250 lines of embedded Lua, IPC command dispatch, and dead-reckoning math in one file, and recompiles a Lua chunk 20 times per second on `CTimer::Update`.

---

## 2. Feature-by-Feature Classification (`v0.7.1`)

| Component / Feature | Files | Classification | Forensic Findings |
|---|---|---|---|
| `dinput8.dll` proxy & lazy System32 forwarding | `src/main.cpp`, `dinput8.def` | **Production-ready** | Loader-lock-safe lazy `LoadLibraryExW`, exact 6 exports verified by `verify_native_dll.py`, clean `DllMain` detach guard (`reserved == nullptr`). |
| Crash handler & 4 GB LAA diagnostics | `src/crash_handler.h/.cpp` | **Production-ready** | Heap-free `WriteFile` crash log, EBP stack walk, module/RVA resolution, `MiniDumpWriteDump`, lock-free `CrashBreadcrumb`. Needs expanded session/network telemetry fields. |
| DX9 & DX11 engine RVA & prologue verification | `src/engine_bridge.cpp`, `tests/test_engine_signatures.py` | **Production-ready** | All 10+ RVAs and exact byte prologues verified against real Patch 1.06 `FC3.dll` and `FC3_d3d11.dll`. |
| `CTimer::Update` naked hook & `Lua_DoConsoleCommand` hook | `src/engine_bridge.cpp` | **Functional** | Stable on game thread; however, `on_timer_tick` calls `run_lua_string_seh` with a string literal 20x/sec (re-parsing every tick), and `lua_push_float`/`lua_push_bool` lack stack-bound checks. |
| UDP transport (`CoopNet`, Protocol v2) | `src/coop_net.h/.cpp` | **Obsolete** | Fire-and-forget UDP for all packets; no reliability channel, no ACKs/retransmit, no duplicate rejection, no RTT/jitter/loss metrics, no clean `Disconnect` packet (8s timeout), `send_raw` invoked under `mtx_`. Must be replaced by Protocol v3 with selective-ACK reliability. |
| `EntityIdMapper` | `src/coop_net.h` | **Functional** | Clean 64-bit pass-through for baked campaign EntityIds and `0xFC3C...` prefix for dynamic IDs, but never populated by any entity-spawn hook at runtime. |
| Remote player spawning & movement | `src/engine_bridge.cpp` (embedded Lua) | **Obsolete** | Spawns companion/NPC archetypes and teleports them with `SetEntityPositionVec3` + `0.45` lerp + `SetEntityAngle`. No snapshot ring buffer, no jitter compensation, no native locomotion (`StartMoveTo` / `SetPMSValue*`), no weapon/aim/fire animation sync. |
| Combat & damage sync (`ActionReq`, `EntityDeath`) | `src/coop_net.cpp`, `src/engine_bridge.cpp` | **Scaffolding** | Network relay works in `fc3_net_test`, but `FC3Coop_DoCombat` only calls `FC3Coop_Log(...)`! No local hit/damage/kill detection hook exists. |
| Enemy AI synchronization | *(none)* | **Broken / Missing** | Enemies run completely independent single-player AI on host and guest. Remote player pawns are not registered as allied combatants. |
| Mission & Domino synchronization | `src/coop_net.h`, `src/director.cpp` | **Scaffolding** | `MissionState` and `DominoEvent` enum/structs exist, `Director::on_packet` logs `MissionState`, but nothing captures or drives `CMissionManager` or `BroadcastDominoMessage`. |
| World progress (Outposts, Towers, Relics) | `src/coop_net.h`, `src/director.cpp` | **Scaffolding** | Stored in `host_world_progress_` and `completed_items_` if manually injected, but never hooked to game events or applied to the world. |
| Cutscene consensus skip (`F8`) | `src/coop_net.cpp`, `src/engine_bridge.cpp` | **Functional** | Consensus vote math works for 2–4 players and hooks `GetSequenceManager().StartCinematicSequenceWithMetaId`. Needs reliable delivery and full cutscene entry/exit synchronization. |
| WorldTime synchronization | `src/coop_net.cpp`, `src/engine_bridge.cpp` | **Functional** | Host publishes `GetTimeOfDay()` every 5s; guest applies `SetTimeOfDay()` if drift > 2 min. Sent unreliably. |
| F9 Tether-to-Host | `src/director.cpp`, `src/engine_bridge.cpp` | **Functional** | Works via `CAPI_Entity.TeleportEntityPos`, but `GetAsyncKeyState` fires even when FC3 is unfocused. |
| Cooperative save system (`campaign_save.json`) | `src/director.cpp` | **Broken** | Non-atomic writes, no checksum/backup, `load_personal_profile()` never reads the file, `money`/`syringes` always 0, never restores state. |
| Installer, 4 GB LAA patcher, SHA-256 backup/restore, GUI, Auto-updater | `tools/fc3_setup.py`, `tools/fc3_coop_gui.pyw`, `tools/fc3_updater.py` | **Functional** | Clean backup/restore and SHA-256 updater; needs lobby/diagnostics upgrades in Phase 7. |
| Legacy text-file bridge (`tools/bridge.py`) | `tools/bridge.py` | **Obsolete** | Superseded by native `dinput8.dll` UDP; kept only for legacy unit tests. |

---

## 3. Reverse-Engineering Findings (`FC3.dll` Patch 1.06 & Original Co-op)

### 3.1 Original Far Cry 3 Co-op (`FCXCoop` / `storm::echo`)
Evidence from `FC3.dll` (40,720,424 bytes) and `refs/FarCry3Coop/PLAN.md` + `NOTES.md`:
- `FC3.dll` contains the full `FCXCoop` game mode (26 binary references), `storm::echo` LAN/loopback matchmaking (`BroadcastLanDiscovery2`, `DiscoverSession`, `LanMatchmakingDiscoveryOnLoopbackEnable`), and PRUDP over Winsock2 (`WSASocketA` / `WSASendTo` / `WSARecvFrom`).
- **Critical constraint:** `CFCXCoopGameMode` is a separate mode from the solo campaign (`fc3_main`). It does **not** instantiate `CPersistenceMgr`, solo `fc3_main` Domino story progression, solo saves, outposts, radio towers, or solo mission managers. Previous attempts (`bgFC3` + `OpenWorldCoop`) confirmed that loading `fc3_main` inside `FCXCoop` yields free-roam without story missions or persistence.

### 3.2 Native Engine APIs Verified Live in `fc3_main`
Direct inspection of `FC3.dll` `.rdata` and unpacked `work/fc3_main` / `work/common` Lua scripts confirms 13 live `CAPI_*` Lua binder namespaces with rich gameplay control:
- **`CAPI_Pawn` (69 verified methods):** `DamagePawn`, `HealPawn`, `SetPawnHealth`, `IsPawnDead`, `GetPawnStance`, `SetPawnStance`, `GetCurrentMoveName`, `SetPMSValueFloat`, `SetPMSValueBool`, `SetPMSValueEnum`, `PlayAnimation`, `GetEquippedWeaponEntityID`, `GetWeaponIdInSlot`, `DrawWeapon`, `Holster`, `AddWeapon`, `SpawnWeapon`, `GetPawnVehicle`, `GetPawnVehicleSeat`, `GetPawnVehicleType`.
- **`CAPI_AI` & Domino AI controls:** `AcquireControl`, `StartMoveTo`, `StopMoveTo`, `StartLookAt`, `StopLookAt`, `SetAimAtSmartPos`, `StopAimAt`, `SetStance`, `StartSwitchWeapon`, `StartPlayAnim`, `StopPlayAnim`, `Domino_Shoot`, `NPC_SetDamage`, `ForceTarget`.
- **`CAPI_NPC` (8 methods):** `SetAlliedWithArmyMask`, `SetHostileWithArmyMask`, `SwitchArmy`, `WriteBlackBoardFloat`.
- **`CAPI_Entity` (54 methods):** `TeleportEntity`, `SetEntityPositionVec3`, `SetEntityAngles`, `GetBonePos`, `GetBoneRot`, `PlaySimpleAnimation`, `SendDetonateEvent`, `SetVisibility`, `RemoveEntity`.
- **`CAPI_Vehicle` (15 methods):** `VehicleUseTakeSeat`, `VehicleUseExit`, `ForceLeaveVehicle`, `SetVehicleSpeed`.
- **`CAPI_Player` (60 methods):** `GetPlayerLookAngles`, `GetPlayerMoney`, `GetPlayerMedPackCount`, `IsInQTE`, `SetSprinting`, `ForceSetPlayerInVehicle`.
- **Mission & Persistence globals:** `RegisterMissionObserver`, `UnregisterMissionObserver`, `BroadcastDominoMessage`, `BroadcastDominoMessageDelayed`, `MissionSetSessionGlobal`, `MissionGetSessionGlobal`, `SaveOpenWorld`, `ReloadLastCheckpoint`, `SetObjectiveMarker`.

---

## 4. Architectural Options Comparison

| Criterion | Arch A: Native `FCXCoop` Adaptation | Arch B: v0.7.1 Lua NPC Mirror | Arch C: Hybrid Engine Integration *(Selected)* | Arch D: Deep Multi-Player `fc3_main` Engine Rewrite |
|---|---|---|---|---|
| **Campaign & Mission Compatibility** | Low (`CPersistenceMgr` & solo Domino absent) | Low (scaffolding only) | **High** (runs inside real `fc3_main` with native mission/Domino hooks) | Very High (theoretical) |
| **Movement & Animation Quality** | Native | Poor (50ms teleport + lerp) | **High** (timestamped snapshot interpolation + native `CAPI_Pawn`/`SetPMSValue*`/`CAPI_AI` locomotion) | Native |
| **Combat & AI Synchronization** | Native | Stub | **High** (host-authoritative `DamagePawn`/`SetPawnHealth`, allied army registration, native combat hooks) | Native |
| **Cutscenes & Saves** | Broken for solo saves | Incomplete | **High** (vanilla `.save` preserved + atomic checksummed co-op state + `CSequenceManager` sync) | Complex |
| **DX9 & DX11 Compatibility** | High RE burden | Verified | **Verified** (shared RVA/prologue table for both `FC3.dll` & `FC3_d3d11.dll`) | Extreme RE burden |
| **Technical Feasibility** | Blocked by missing solo campaign services | Dead end for quality | **Proven & Achievable** | Infeasible without source code |

### Verdict: **Architecture C — Hybrid Engine Integration (FC3 Campaign Co-op 2.0)**
Run inside `fc3_main` to preserve 100% of the solo campaign, saves, and DX9/DX11 stability, while replacing v0.7.1's unreliable UDP and teleport-puppet layer with:
1. A modular C++20 native architecture (`core/`, `networking/`, `movement/`, `persistence/`, `session/`, `engine/`, `diagnostics/`).
2. **Protocol v3** with a dual-channel transport (unreliable sequenced snapshots + selective-ACK reliable ordered event channel + RTT/jitter/loss telemetry).
3. **2-player-first engineering focus** (perfect 2-player campaign experience first; protocol remains 4-slot compatible).
4. **Snapshot interpolation + native Pawn Movement System (`SetPMSValue*` / `CAPI_AI` / `CAPI_Pawn`)** for smooth movement, animation, weapons, and vehicles.
5. **Real host-authoritative combat (`DamagePawn`), allied army AI awareness (`SetAlliedWithArmyMask`), mission/Domino synchronization, and atomic checksummed persistence.**
