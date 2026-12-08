# Handoff: Far Cry 3 co-op mod (continue from here)

You are taking over an existing project in `E:\Far Cry`. Read this whole file, then verify the facts against the code before changing anything. State as of 2026-12-08.

## Goal
Co-op for up to 4 players through the original Far Cry 3 solo campaign, seamless, peer to peer, with saves that resume where players left off. Graphics mods should stay possible later. We are far from this goal: today it is **two players seeing a stand-in villager at each other's position**.

## Approach (decided by the user, do not revert)
Run the **real solo campaign** on each PC and add the other player into it.

The earlier approach (forcing the story into the `FCXCoop` game mode with bgFC3 and OpenWorldCoop) was abandoned: `FCXCoop` lacks solo services such as `CPersistenceMgr`, and repeated script patches never produced a playable mission. `build.ps1`, `tools/domino_patcher.py`, `tools/patch_*.py`, `native/`, `launcher` co-op features and `dist/FC3SeamlessCoop` are leftovers from it. Do not build on them.

## Environment
- Game: `E:\Far Cry\AnkerGames\Games\Far Cry 3-671\Far Cry 3` (patch 1.06, `farcry3.exe` is DX9, 32-bit). The friend's `FC3.dll` and `FC3_d3d11.dll` are byte-identical to the host's.
- Original `data_win32\patch.fat` SHA-256 begins `39DC4178`, `patch.dat` begins `B76A3AE5`.
- Originals are backed up by the installer in `<game>\_fc3_coop_backup`.
- Saves: `<game>\bin\ApiLocalStorage\AnkerGames\46\*.save`. Copies are in `build\save_backup_*`.
- Players connect over Radmin VPN. Ask the user for the current IP addresses.
- Python is installed. Unpack/pack tools: `tools\dunia2` (Gibbed). MSVC x86 build tools are installed.
- Not a git repository. Consider `git init` (ignore `AnkerGames`, `work`, `build`, `dist`) before editing.

## What exists and works
| File | Purpose |
|---|---|
| `tools/puppet_proof.py` | Injects Lua into `domino/user/fc3/fc3_master/fc3_master.fc3_master.lua`, builds `dist/PuppetProofSkip` from `build/skipfix_src` |
| `tools/bridge.py` | `circle` (local test) and `peer <ip>` (UDP 47353): moves positions between game text files and the other PC |
| `tools/fc3_setup.py`, `tools/make_friend_package.py` | Build `dist/FC3_Friend.zip` (Setup/Restore/Play .bat files) |
| `launcher/fc3_coop_launcher.py --game-dir <dir> --mod-dir dist/PuppetProofSkip --install` / `--restore` | Install and restore on the host, with SHA-256 backup |
| `tests/test_puppet_proof.py`, `test_bridge.py`, `test_friend_package.py` | `python -m unittest tests.test_puppet_proof tests.test_bridge tests.test_friend_package` (package setup test needs the game closed) |

How it works: the Lua runs a 0.1 s delay timer in the story master script. It writes the local player position to `bin\fc3_player_pos.txt`. When `bin\fc3_puppet_pos.txt` exists, it spawns `FC3_NPC:Villagers/BaseVillager_FC3.Villager_Poor_Male`, takes AI control and teleports it there (only within 100 m). The bridge writes that file only after the user presses Enter in its window. Log: `bin\fc3_puppet.log`.

Confirmed in game on the host: villager spawns, follows, walks the circle test; positions crossed between the two PCs briefly.

## Skip Cutscenes mod
The user wants it kept. In its original form it makes New Game start at Chapter 2 and the world has no NPCs. The host build uses the mod's files **except** its `fc3_master` (original used instead) and `worlds/fc3_main/generated/spawnpointslibrary.fcb` (removed). With those corrections NPCs are present. `FC3_Friend.zip` (192 MB) now bundles the mod and applies the same corrections automatically. It contains third-party and game content: keep it private.

## Current problem: the friend's game crashes
- Error box: "memory could not be read/written", mostly null pointers, address differs between launches.
- Windows records these: `Get-WinEvent -FilterHashtable @{LogName='System'; Id=26} -MaxEvents 15 | Format-List TimeCreated, Message`
- With `FC3.dll` loaded at `0x6BB10000` or `0x6A9D0000`, addresses map to RVAs `0x14F5767` (null result right after the engine allocator call at preferred VA `0x119582D0`), `0x15BBCAF` (virtual call on a null object) and `0x176BD84` (copy into a null destination). Some crashes are at addresses outside `FC3.dll` that have not been identified (`0x72181ED7`, `0x72181F34`).
- The friend has an AMD GPU with large 32-bit driver DLLs. Neither game exe is Large Address Aware.
- The mod log from crashed runs shows no body was ever spawned, so spawning is ruled out. The timer, file writes and the repacked archive are **not** ruled out.
- After `Restore.bat` the game still crashed until the save folder was renamed and New Game chosen. From timestamps, crashes at 11:53 and 11:54 PM on 12/7 may have been unmodded; confirm with the user.

Hypothesis (unproven): 32-bit address space exhaustion. `dist/FC3_4GB.txt` sets the Large Address Aware flag on both exes (keeps `.before4gb` originals). **It was sent; no result yet. Ask for it first.**

Next steps in order:
1. Get the 4 GB result, tested **unmodded** first (New Game, play, quit, Continue).
2. If stable unmodded, test the mod. If only the mod crashes, isolate with controls: (a) repack only, no Lua change; (b) Lua change without the timer.
3. If unmodded still crashes, it is the friend's PC or game copy: graphics settings, page file, AMD driver. `dist/FC3_CrashWatch.txt` (PowerShell x86) records the module list for mapping addresses.

## Untested
- `Setup.bat`/`Restore.bat` with the bundled skip mod (blocked while the host game was running).
- The press-Enter gate in a real two-PC session.
- Whether saves made with the mod break loading (the injected delay timer may be stored in saves).
- Chapter 1 completion with the skip scripts.

## Missing for the real goal
Animation, rotation, weapons, damage, vehicles, shared enemies, mission and cutscene sync, shared progress, more than one friend. Each is separate research; some may not be possible. Say so plainly.

## How to work with this user
- The user is frustrated by many blind test rounds. Find evidence before fixing; do not stack guessed fixes. Two guessed crash fixes already failed.
- Give short, numbered steps. The friend is remote: prefer one script that collects everything. Send scripts as files, because chat apps strip underscores from pasted code.
- Never overwrite game files without a backup. Back up saves before installing. Do not install while the game is running.
- Say what you did not test.
