# Handoff & Master Plan: Far Cry 3 Campaign Co-op (Up to 4 Players)

You are the lead engineer for the Far Cry 3 campaign co-op mod in `E:\Far Cry`. Read this file completely and verify facts against the code and `FC3.dll` before changing anything. State updated 2026-12-08.

## The End Result (the only thing that matters)
Up to **4 players** play the **original Far Cry 3 solo campaign** together, in **one shared world**:
- Everyone sees the others as real characters (Grant's model for the first guest, distinct models for players 3 and 4) with normal movement and animation.
- Guests fight, damage, kill, loot, drive and interact, and the effects happen in the host's world.
- Enemies, items, outposts, missions and cutscenes stay in step for everyone.
- Progress is saved on the host; guests can leave and rejoin where they left off.
- Starting a session is close to one click for every player.
- Graphics mods remain compatible.

## Decisions Already Made (do not ask again)
1. **Host-authoritative.** The host's world is the truth. Guests run the same solo campaign locally as a mirror; their actions are sent to the host and applied there.
2. **Any method is allowed:** injected native DLL (`dinput8.dll` proxy), Lua, archive changes, memory hooks (MinHook), companion app/launcher, custom UDP protocol, any tools or libraries. Choose what works best.
3. **Do not design around anti-cheat or launcher checks.** Private mod for a single-player game among friends.
4. **Design for 4 players from the start** (slots `0..3`, packet format, host relay, per-player bodies), even though live two-PC tests start with 2.
5. **Work autonomously.** Ask the user only when something requires their hands (running the game, testing with a second PC) or when a choice changes the end result.

Forcing the story into the `FCXCoop` game mode (with bgFC3 and OpenWorldCoop) already failed because `FCXCoop` lacks solo campaign services (`CPersistenceMgr`, solo Domino progression). Do not retry `FCXCoop` without new evidence. Its leftover scripts (`build.ps1`, `tools/domino_patcher.py`, `tools/patch_*.py`, `mod_src/`, `dist/FC3SeamlessCoop/`) were archived in git baseline commit `9e74a81` and removed in `a37b8ee`.

## Verified Environment & Repository Assets
- **Game install:** `E:\Far Cry\AnkerGames\Games\Far Cry 3-671\Far Cry 3` (Patch 1.06; `farcry3.exe` DX9 32-bit, `farcry3_d3d11.exe` DX11 32-bit). Host and guest `FC3.dll` (`40,720,424` bytes, preferred base `0x10000000`) and `FC3_d3d11.dll` (`40,869,416` bytes) are byte-identical. Neither `.exe` has `LARGE_ADDRESS_AWARE` (`Characteristics = 0x0102`) out of the box.
- **Original archive hashes:** `data_win32\patch.fat` SHA-256 begins `39DC4178` (`8,572` bytes); `patch.dat` begins `B76A3AE5` (`202,132,751` bytes). Backed up by the installer in `<game>\_fc3_coop_backup`.
- **Saves:** `<game>\bin\ApiLocalStorage\AnkerGames\46\*.save`. Snapshots are in `build\save_backup_*`.
- **Network:** Players connect over Radmin VPN (or LAN/Tailscale/ZeroTier). Ask the user for current IPs when needed.
- **Unpacked game data (already on disk):**
  - `work\common`, `work\fc3_main`, and `work\patch` are already unpacked.
  - Entity libraries live in `work\fc3_main\worlds\fc3_main\generated\entitylibrary.fcb` and `entitylibrary_full.fcb`.
- **Tools & references (already on disk):**
  - `tools\dunia2\Gibbed.Dunia2.Unpack.exe` & `Gibbed.Dunia2.Pack.exe` (.NET 9).
  - `tools\fcbconverter\FCBConverter\FCBConverter.exe` (converts `.fcb` <-> XML).
  - MSVC 2022 x86/x64 Build Tools (`vcvars32.bat`, `cl.exe`, `dumpbin.exe`, `cmake.exe`) + Python 3 (`pefile`, `frida`, `luaparser`).
  - `native\fc3_campaign_coop`: working 32-bit x86 `dinput8.dll` proxy with MinHook (`refs\far_cry_3\ext\MinHook\libMinHook.x86.lib`). **Reuse and extend this target; do not delete it.**
  - `refs\far_cry_3`: x86 pattern scanner, MinHook examples, small weapon/player/movement structs.
  - `refs\FarCry3Coop\NOTES.md`: Patch 1.06 reverse-engineering notes and scripts.
- **Git:** Initialized at `E:\Far Cry\.git` (ignoring `AnkerGames`, `work`, `build`, `dist`, `Far Cry 3`, `vendor`, `refs`, and large prebuilt tool binaries).

## What Exists Today
| Path | Purpose |
|---|---|
| `native/fc3_campaign_coop/` | x86 `dinput8.dll` proxy + MinHook + Winsock2 UDP (`CoopNet`) + crash capture + native/Lua campaign bridge |
| `tools/puppet_proof.py` | Patches `domino/user/fc3/fc3_master/fc3_master.fc3_master.lua` and packs `dist/PuppetProofSkip` |
| `tools/bridge.py` | Legacy Phase-0 Python UDP/text-file position helper (`circle` and `peer <ip>` on UDP `47353`), to be replaced in Phase 1 by native DLL networking |
| `tools/fc3_setup.py`, `tools/make_friend_package.py` | Builds `dist/FC3_Friend.zip` (`Setup.bat`, `Restore.bat`, `Play.bat`) with SHA-256 verified backups |
| `tools/fc3_report.ps1` | Single-file diagnostic, crash collector, and optional 4 GB Large Address Aware patcher |
| `launcher/fc3_coop_launcher.py` | Host/guest mod installer, SHA-256 backup/restore manager, `fc3_coop.ini` writer, and VPN IP detector |
| `tests/` | Automated unit, PE export, engine signature, and 4-player UDP loopback tests |

### Skip Cutscenes Mod Compatibility
The user wants Skip Cutscenes kept. Out of the box it starts New Game at Chapter 2 with no NPCs. Our build uses Skip Cutscenes **except** it restores the original `fc3_master.fc3_master.lua` before patching and removes `worlds/fc3_main/generated/spawnpointslibrary.fcb`, which restores NPCs. `FC3_Friend.zip` applies these two fixes automatically. Because it bundles third-party/game files, keep it private.

## Open Issue (Phase 0 Gate): Friend's Game Crashes
- **Symptom:** Windows error popup `"memory could not be read/written"`, null-pointer faults at varying addresses across launches (`System` event log ID 26 / `Application` ID 1000).
- **Verified `FC3.dll` (1.06, preferred base `0x10000000`) disassembly of crash RVAs:**
  - `RVA 0x14F5767` (`mov eax, [edi]` -> `call [eax+4Ch]`): immediately follows `call 0x119582D0`, an engine D3D9 resource/texture factory that frees its wrapper and returns `NULL` when `Init`/`IsValid` fails to allocate backing memory.
  - `RVA 0x15BBCAF` (`mov edx, [ecx]` -> `call [edx+4Ch]`): dereferences a `NULL` resource/surface pointer at `[eax+4]` before calling `vtable+0x4C` (`LockRect`).
  - `RVA 0x176BD84` (`mov [eax], dl` inside `lzo1x_decompress`): decompresses an archive chunk into a `NULL` destination buffer (`[ebp+8]`).
  - Unmapped addresses (`0x72181ED7`, `0x72181F34`) fall outside `FC3.dll` (likely 32-bit AMD D3D9 driver DLLs).
  - *Note:* These RVAs are allocation/decompression failure crash sites, **not** entity or combat functions.
- **Root-cause evidence:** All three `FC3.dll` sites are unchecked `NULL` allocations during D3D9 managed texture creation and LZO chunk decompression inside a non-LAA 32-bit process capped at 2.0 GB virtual address space (with heavy 32-bit AMD GPU driver DLL overhead). Spawning is ruled out (crashed runs never spawned a puppet).
- **Status & Strict Test Order:**
  1. **Get the 4 GB (`LARGE_ADDRESS_AWARE`) patch result first**, tested **unmodded** (New Game, play, quit, Continue). Confirm with the user whether the 12/7 11:53–11:54 PM crashes after `Restore.bat` were unmodded.
  2. If stable unmodded, install the mod and verify 15 minutes of play + quit + Continue. If only the mod crashes, isolate with two controls: (a) repack only with untouched Lua; (b) Lua loaded without starting the timer.
  3. If unmodded still crashes after the 4 GB patch, inspect the report from `fc3_report.ps1` / native `fc3_coop_crash.log` (loaded driver modules, free VA, pagefile, graphics settings).

## Roadmap & Phase Gates

### Phase 0: Stable Base
Resolve the guest crash (get 4 GB patch result first, test unmodded first). Git initialized, in-process crash capture in `dinput8.dll`, and one unified report script (`tools/fc3_report.ps1`).
- **Pass gate:** Guest loads, plays 15 minutes, quits and continues, modded.

### Phase 1: Native Foundation
`dinput8.dll` on every PC with safe loader-lock-free loading, game-thread tick, logging, Lua/native bridge, 4-player UDP networking with host relay, and version handshake. Replace the text-file `bridge.py`. Reverse-engineer and verify against `FC3.dll`: local player position/rotation/velocity, entity spawn and lookup, and stable entity identifiers shared across PCs.
- **Pass gate:** Two PCs exchange transforms in game with no external Python window.

### Phase 2: Player Characters
Extract character archetypes from `entitylibrary*.fcb` (Grant for Guest 1, two distinct story/NPC archetypes for Guests 2 and 3). Spawn one body per remote player (`1..3`). Drive movement and facing smoothly via AI locomotion / character controller velocity rather than raw teleporting. Sync crouch, sprint, aim, weapon, shooting, health, death, vehicles.
- **Pass gate:** Each player recognisably sees what the others do.

### Phase 3: Shared Combat and Interaction
Reverse-engineer and hook damage, death, AI state, pickups, and use actions in `FC3.dll`. Guest actions go to the host; host applies them and broadcasts results. Host owns enemy AI; guests suppress local AI decisions and mirror host transforms/states.
- **Pass gate:** A guest kills an enemy and it dies for everyone.

### Phase 4: World, Missions, Cutscenes
Mirror spawns, loot, outposts, vehicles, time and weather, then mission state and objectives (`CMissionManager` and Domino box events). Host drives cutscenes and quick-time events; guests spectate/freeze safely and sync to host post-cutscene.
- **Pass gate:** One full early mission finishes together.

### Phase 5: Sessions, Saves, Release
Join and leave mid-game, resume from host's save, 3- and 4-player tests, one-click installer/launcher with verified restore and 4 GB LAA toggle, graphics-mod compatibility.
- **Pass gate:** A friend installs and joins without help.

## Known Engine Constraints
- **32-bit DX9/DX11 address space:** Watch memory budget carefully; enable `LARGE_ADDRESS_AWARE` on both `.exe`s and keep spawned archetype pools bounded.
- **Single-player streaming bubble:** Vanilla campaign logic calls `GetLocalPlayer` and streams sectors/entities around ~100–150 m of each machine's local player. Start with an explicit host tether / auto-teleport threshold when guests stray too far, then research secondary streaming anchors.
- **Save safety:** Any custom Domino delay timers or temporary puppet entities must not corrupt `.save` serialization; prefer driving ticks from native `dinput8.dll` hooks rather than persistent Domino box timers.

## Engineering & Communication Rules
- **Evidence before fixes:** Never guess offsets, signatures, or Lua APIs — verify every RVA and byte pattern against `FC3.dll` / `FC3_d3d11.dll` and unpacked archives.
- **Self-verification first:** Build unit tests, PE/signature checks, simulated 4-player loopback harnesses, and automatic crash logs so manual user test rounds are minimized.
- **Safety:** Never overwrite game files without SHA-256 backups in `_fc3_coop_backup`. Back up saves before every install. Never install while `farcry3*.exe` is running. State source/URL before downloading any external tool or library.
- **Reporting:** Short, plain, numbered steps. State what works (and how it was tested), what does not, what is next, and exact actions needed from the user. Always deliver scripts as files (chat apps strip underscores from pasted text).
