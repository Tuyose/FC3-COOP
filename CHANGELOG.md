# Changelog — Far Cry 3 Campaign Co-op

## v2.0.0 (Host-Authoritative World Sync + Downed/Revive + 2-Instance Playtesting + Stability Overhaul) — 2026-12-09
- **Critical `dlmalloc` Heap-Corruption Fix (`engine_bridge.cpp`):** Saved `L->top` as a byte offset relative to `L->stack` (`L + 0x20`) across `luaD_pcall` / `luaD_protectedparser` and guarded `L->stack_last`, completely eliminating the post-spawn `FC3.dll + 0x01775B97` crash when `SpawnEntityFromArchetype` grows the Lua stack. Added game-thread affinity + atomic re-entrancy guard on `CTimer::Update`.
- **Host-Authoritative World Synchronization (`protocol.h`, `coop_net.h/.cpp`, `engine_bridge.cpp`):**
  - **Vehicles:** Full 6-DOF `(pos + pitch/roll/yaw)` sync at 30 Hz (active driven vehicle) + 10 Hz (nearby Host vehicles), multi-vehicle deduped queue, spatial fallback matching for dynamic cars, and remote player seating (`CAPI_Vehicle.VehicleUseTakeSeat` / `VehicleUseExit`).
  - **NPCs & Global Kills:** Host world scanner (`GetEntitiesStartsWith("")` + `GetEntityIdType`) broadcasts up to 16 nearby NPCs/animals at 10 Hz (`NpcSnapshot`); global `RegisterGenericCallback` on `"Die"` syncs enemy kills from both Host and Guests.
  - **Weapons, Shooting & Locomotion:** Remote companions equip an AK-74M (`SpawnWeapon`/`AddWeapon`/`DrawWeapon`), fire live shots via verified 1-arg `CAPI_Pawn.ShotWeapon` + `CAPI_Weapon.StartShooting`/`StopShooting`, and sync stance/sprint/speed PMS.
  - **Doors & Outpost Alarms (`PacketType::WorldEntityState`, Reliable):** Host monitors nearby doors (`> 4°` angle delta) and global alarm events (`Alarm_*`), syncing them reliably to Guests.
- **Cooperative Downed / Revive / Team-Wipe System (`coop_net.h/.cpp`, `engine_bridge.cpp`):**
  - Intercepts lethal damage via `CCounterEvent` while at least one teammate is alive (crouch crawl, weapons disabled, 45 s bleedout).
  - Teammates hold `E` or `F6` within `3.5 m` for `2.5 s` to revive at 60 HP.
  - If all connected players are downed (Team Wipe) or bleedout expires, Host triggers normal Far Cry 3 death & checkpoint respawn for everyone.
- **1-PC 2-Instance Playtesting (`main.cpp`, `Launch_2_Instances.bat`, `tools/launch_two_instances.py`):**
  - Opt-in `FC3_COOP_MULTI_INSTANCE=1` mutex isolation (`CreateMutexA/W`, `OpenMutexA/W`) + automatic side-by-side window tiling and per-instance logs.
- **Full Code Audit & Polish:**
  - Fixed SemVer pre-release upgrade comparison in `tools/fc3_updater.py` (`2.0.0 > 2.0.0-rc2`), Host `WorldProgress` relay, `Director`/`CoopNet` shutdown ordering, Host position persistence in `campaign_save.json`, `SaveStore::load_profile()` `.bak` recovery, `CrashBreadcrumb` RTT/loss persistence, GUI UDP probe `WelcomeStatus` check, thread-safe `player2_controller.py`, and `make_friend_package.py` `fc3_updater.py` bundling.
  - Verified: **20/20 native 32-bit C++ tests PASS**, **21/21 Python tests PASS**, live DX9 & DX11 boot, and live 2-instance 1-PC crash-free playtest.

## v2.0.0-rc2 (Live DX11 Verified + NpcSnapshot Runtime Sync + PMS Jump/Sprint + Standalone .exe) — 2026-12-08
- **Live DX11 (`farcry3_d3d11.exe` / `FC3_d3d11.dll`) Verified:** Booted live DX11 executable, verified all `FC3_d3d11.dll` hooks, completed Protocol v3 handshake + clean `Disconnect` (15 ms) with zero crashes.
- **Host-Authoritative AI Snapshot Runtime Wiring (`coop_net.h/.cpp`, `engine_bridge.cpp`):** Added `consume_npc_entry`, `__coop:pop_npc`, and `FC3Coop_ApplyNpc()` on Guests.
- **PMS Animation Polish (`engine_bridge.cpp`):** Added `PTF_JUMPING` -> `CAPI_Pawn.SetPMSValueBool(ent, "Jump", ...)` alongside `Sprint` and `ShotWeapon`.
- **Standalone Release Executable:** Built `dist/FC3_Campaign_Coop.exe` + `dist/SHA256SUMS.txt` bundling `v2.0.0-rc2` `dinput8.dll` (`390,144` bytes) and GUI 2.0.

## v2.0.0-rc1 (Shared Vehicle Sync + NpcSnapshot Protocol + Cutscene End + Release Packaging) — 2026-12-08
- **Shared Vehicle Sync (`protocol.h`, `coop_net.h/.cpp`, `engine_bridge.cpp`):**
  - Added `PacketType::VehicleState` (`VehicleStatePayload`), Host relay, and Lua `__coop:pub_vehicle` / `__coop:pop_vehicle` runtime hooks.
- **Host-Authoritative AI Snapshot Protocol (`protocol.h`, `coop_net.h/.cpp`):**
  - Added `PacketType::NpcSnapshot` (`NpcSnapshotPayload`, up to 16 active enemies per snapshot) with verified Host->Guest delivery.
- **Cutscene End Coordination (`engine_bridge.cpp`):**
  - Added `__coop:cutscene_end:<seq>` broadcasting reliable `CutsceneCtrl(END)` with Host's post-cutscene position.
- **Release Packaging & Full Verification:**
  - Bumped `APP_VERSION` to `2.0.0-rc1`; verified 18/18 native tests, PE exports, and full 21-test Python discovery suite.

## v2.0.0-alpha.5 (Runtime EntitySpawn Binding + PMS Sprint/ShotWeapon Sync) — 2026-12-08
- **End-to-End Runtime `EntitySpawn` Binding (`src/engine_bridge.cpp`, `src/coop_net.h/.cpp`):**
  - Wired `__coop:pop_entity_spawn` and `FC3Coop_DoEntitySpawns()` so dynamically spawned entities sent reliably by Host are instantiated on Guests via `SpawnEntityFromArchetype` and bound in `EntityIdMapper` (`__coop:bind_entity`).
- **Remote Animation & Gunfire Sync (`src/engine_bridge.cpp`):**
  - Added `__coop:peer_anim:<slot>` and `FC3Coop_SyncAnim` driving `CAPI_Pawn.SetPMSValueBool(ent, "Sprint", ...)` on sprint transitions and `CAPI_Pawn.ShotWeapon(ent)` on `PTF_FIRING` transitions (all `pcall`-guarded, `<= 6` locals).
- **Documentation:** Added `docs/TESTING.md` and `docs/KNOWN_LIMITATIONS.md`; bumped `APP_VERSION` to `2.0.0-alpha.5`.

## v2.0.0-alpha.3 (Phase 2b/5 Vehicle & Cutscene Sync + 78-Mission Matrix + GUI 2.0) — 2026-12-08
- **Vehicle & Cutscene Lifecycle Sync (`src/engine_bridge.cpp`):**
  - Added `CAPI_Pawn.GetPawnVehicle` detection in `FC3Coop_PublishLocal` (`PTF_IN_VEHICLE`).
  - Wired `StartCinematicSequenceWithMetaId` to emit `__coop:cutscene_start:<seq>`, resetting skip votes and reliably broadcasting `CutsceneCtrl(START)` from Host to Guests.
- **Complete 78-Mission Campaign Compatibility Matrix (`docs/MISSION_COMPATIBILITY.md`):**
  - Generated directly from all 78 unpacked `work/fc3_main/domino/user/fc3/fc3_mainmissions/` directories, classifying cinematics, vehicles, QTEs, checkpoints/layers, and co-op risk (`High=1, Med=19, Low=58`), all honestly marked `Unverified` pending live 2-player playthroughs.
- **Launcher GUI 2.0 (`tools/fc3_coop_gui.pyw`, `tools/fc3_updater.py`):**
  - Bumped `APP_VERSION` to `2.0.0-alpha.3`.
  - Added **Test Host (UDP)** Protocol v3 reachability & RTT probe (sends clean `Disconnect` immediately so no host slot is leaked).
  - Added live session status bar reading peer count, slot, and F10 RTT/loss telemetry from `bin/fc3_coop.log`.
- **Verification:** `dinput8.dll` (`376,832` bytes), 16/16 native tests, and 9/9 Python tests passing.

## v2.0.0-alpha.2 (Phase 2 Zero-Recompile Tick + Phase 3 Live Combat & Mission Hooks) — 2026-12-08
- **Verified Engine RE Documentation (`docs/ENGINE_REVERSE_ENGINEERING.md`):** Documented exact argument orders and live event names verified against unpacked `work/fc3_main/domino/system/` Lua boxes.
- **Zero-Recompile 30 Hz Direct Closure Tick (`src/engine_bridge.h/.cpp`):**
  - Replaced per-tick `luaD_protectedparser` string recompilation with direct `LClosure` caching (`__coop:register_tick` + `call_cached_lua_fn_seh`), eliminating 30 Hz Lua GC churn on both DX9 and DX11.
- **Phase 2 Remote Player Improvements (`src/engine_bridge.cpp`):**
  - Removed double-smoothing lag in `FC3Coop_StepPos` so `SnapshotBuffer`'s cubic Hermite interpolation drives remote positions directly with terrain ground-Z blending.
  - Configured spawned remote pawns as Blue army (`SwitchArmy(ent, 0)`), allied with Blue (`SetAlliedWithArmyMask(ent, 1)`), hostile to Red (`SetHostileWithArmyMask(ent, 2)`), and invincible to stray local hits (`CFCXCountersComponent_SetInvincible`).
- **Phase 3 Automatic Live Combat & Mission Sync (`src/engine_bridge.cpp`, `src/coop_net.h/.cpp`):**
  - Fixed `CAPI_Pawn.DamagePawn`, `HealPawn`, and `SetPawnHealth` to the verified 3-arg order `(entity, origin, value)` from `healthmodifier.lua`.
  - Registered live `CEntityGroupManager_GetInstance():RegisterScriptEvent` listeners for `"Die"` (automatic kill relay with feedback-loop deduplication) and `"CFCXWeaponShootEvent"` (broadcasts `PTF_FIRING`).
  - Hooked `CMissionManager.GetInstance().SetMBlockLayerStateById` to reliably broadcast mission layer state transitions (`__coop:mission_layer:` -> `CoopNet::broadcast_mission` -> `__coop:pop_mission` with `event_id` deduplication).
- **Testing (`tests/fc3_net_test.cpp`):** Added reliable `MissionState` queue & duplicate `event_id` rejection test; verified `dinput8.dll` (`375,808` bytes), 16/16 native tests, and 9/9 Python tests passing.

## v2.0.0-alpha.1 (Phase 0 Audit + Phase 1 Multiplayer Foundation) — 2026-12-08
- **Baseline preserved:** Tagged `v0.7.1-baseline` at commit `223dfd4` before architectural overhaul.
- **Forensic audit & 2.0 design:** Added `docs/ARCHITECTURE_AUDIT.md` and `docs/ARCHITECTURE.md` comparing Architectures A–D against verified Patch 1.06 `FC3.dll` / `FC3_d3d11.dll` and unpacked `work/fc3_main` evidence.
- **Protocol v3 & Dual-Channel Reliable Transport (`src/networking/protocol.h`, `reliable_channel.h/.cpp`, `coop_net.h/.cpp`):**
  - 24-byte wire header with `flags` (`PKT_FLAG_RELIABLE`, `PKT_FLAG_ACK_ONLY`), 16-bit sequence numbers, 32-bit selective-ACK bitfields (`ack` / `ack_bits`), and sender timestamps.
  - Jacobson/Karels SRTT + RTTVAR adaptive retransmission timeout (RTO), 64-sequence duplicate rejection window, and stale out-of-order unreliable snapshot dropping.
  - Reliable delivery for `Roster`, `MissionState` (with `event_id` deduplication), `WorldProgress`, `WorldTime`, `ActionReq`, `EntityDeath`, `CutsceneCtrl`, `CutsceneVote`, `CutsceneSkipExec`, `TetherPos`, and mid-game rejoin catch-up.
  - Clean `Disconnect` packet for immediate peer slot release without waiting 8 seconds for timeout.
  - Periodic `Ping`/`Pong` RTT, jitter, packet loss, and retransmit telemetry (`CoopNet::get_metrics()`, F10 status, `__coop:net_stats`, crash breadcrumbs).
  - Lock-free `sendto` dispatch (never performs socket I/O while holding `mtx_`).
- **Snapshot Interpolation Engine (`src/movement/snapshot_buffer.h/.cpp`):**
  - Timestamped 32-snapshot ring buffer with adaptive jitter-based interpolation delay (`45–180 ms`).
  - Cubic Hermite position interpolation, shortest-arc radian yaw interpolation (`±π` wrap-safe), teleport discontinuity snapping (> 15 m), and bounded damped extrapolation (≤ 120 ms).
  - Upgraded local transform publish rate from 20 Hz to 30 Hz and wired `__coop:peer_pos` to `SnapshotBuffer`.
- **Atomic Checksummed Save System (`src/persistence/save_store.h/.cpp`, `director.cpp`):**
  - Versioned JSON schema (`format_version: 2`) with FNV-1a integrity checksum, atomic write-to-temp (`MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH`), rolling `.bak` backup, and automatic corruption recovery on load.
  - Wired `Director::load_personal_profile()` to actually parse and restore host world progress, dead entities, world time, and mission state into `CoopNet`.
  - Added foreground-window guard (`GetForegroundWindow`) so F7/F8/F9/F10 hotkeys only fire when Far Cry 3 is focused.
- **Engine Bridge & Live Combat/AI Foundations (`src/engine_bridge.cpp`):**
  - Replaced stub `FC3Coop_DoCombat` with real `CAPI_Pawn.DamagePawn` / `SetPawnHealth` / `HealPawn` execution.
  - Added `CAPI_NPC.SetAlliedWithArmyMask` on remote player pawn acquisition so remote players are allied with Jason and recognized by enemies.
  - Updated `tools/player2_controller.py` to Protocol v3.
- **Expanded 32-bit Native Verification (`tests/fc3_net_test.cpp`):**
  - Verified 33% packet-loss retransmit convergence, duplicate & stale filtering, Hermite/yaw-wrap/extrapolation/teleport `SnapshotBuffer`, atomic `SaveStore` `.bak` corruption recovery, clean `Disconnect`, reliable rejoin catch-up, and 4-player stress burst.

## v0.7.1 — 2026-12-08
- Fixed Lua GC crash (zero per-tick closures via direct pcall, 20 Hz tick, 3s post-load settle delay).
