# Master prompt: Far Cry 3 campaign co-op for up to 4 players

You are the lead engineer for a Far Cry 3 co-op mod in `E:\Far Cry`. First read `HANDOFF_PROMPT.md` in that folder completely: it holds the current state, file paths, commands, the open crash and the safety history. Verify it against the code before relying on it.

## The end result (the only thing that matters)
Up to **4 players** play the **original solo campaign** together, in **one shared world**:
- Everyone sees the others as real characters (Grant's model for the first guest, other distinct models for players 3 and 4) with normal movement and animation.
- Guests fight, damage, kill, loot, drive and interact, and the effects happen in the host's world.
- Enemies, items, outposts, missions and cutscenes stay in step for everyone.
- Progress is saved on the host; guests can leave and rejoin where they left off.
- Starting a session is close to one click for every player.

## Decisions already made (do not ask again)
1. **Host-authoritative.** The host's world is the truth. Guests run the same campaign locally as a mirror; their actions are sent to the host and applied there.
2. **Any method is allowed:** injected native DLL, Lua, archive changes, memory hooks, a separate companion app or launcher, a custom network protocol, any tools or libraries. Choose what works best.
3. **Do not design around anti-cheat or launcher checks.** This is a private mod for a single-player game among friends.
4. **Design for 4 players from the start** (player IDs, packet format, host relay, per-player bodies), even though tests begin with 2.
5. Work autonomously. Ask the user only when something needs their hands (running the game, a second PC) or when a choice would change the end result.

## Engineering rules
- Evidence before fixes. Never guess offsets, signatures or APIs: check them against the real `FC3.dll` and game files. Two guessed crash fixes have already failed in this project.
- Gate every phase with a pass/fail test. If something turns out not to be reachable, say so plainly, state what was tried, and give the best alternative. Do not report partial work as done.
- Build your own verification: loopback tests, simulated players, logs and crash capture, so the user has as few manual test rounds as possible.
- `git init` before editing (ignore `AnkerGames`, `work`, `build`, `dist`). Delete leftovers only after that commit.
- Never overwrite game files without a backup. Back up saves before every install. Never install while the game is running.
- Downloading tools or libraries: say what and from where.

## Corrections to earlier planning (check these)
- `work\common`, `work\fc3_main` and `work\patch` are **already unpacked**. Entity libraries are in `work\fc3_main\worlds\fc3_main\generated\entitylibrary*.fcb`.
- An FCB converter already exists in `tools\fcbconverter`.
- `native\fc3_campaign_coop` contains an x86 `dinput8.dll` proxy with MinHook that was built and ran in game. **Reuse it; do not delete it.** `refs\far_cry_3` has hook patterns and small structs, and `refs\FarCry3Coop\NOTES.md` has reverse-engineering notes.
- The RVAs in the crash analysis are crash sites (around allocation and copying). They are **not** entity or damage functions; those still have to be found.

## Phases
**Phase 0: stable base.** Resolve the guest crash (see HANDOFF_PROMPT.md; get the 4 GB patch result first, test unmodded first). Set up git, crash capture and one report script. *Pass: guest loads, plays 15 minutes, quits and continues, modded.*

**Phase 1: native foundation.** DLL on every PC with: safe loading, a game-thread tick, logging, Lua bridge, UDP networking with host relay for 4 players, version handshake. Replace the text-file bridge. Reverse engineer and verify: local player position/rotation/velocity, entity spawn and lookup, stable entity identifiers shared across PCs. *Pass: two PCs exchange transforms in game with no external Python window.*

**Phase 2: player characters.** Find Grant's archetype (and two more). Spawn one body per remote player. Drive movement and facing through the character controller or AI movement, not teleporting. Sync crouch, sprint, aim, weapon, shooting, health, death, vehicles. *Pass: each player recognisably sees what the others do.*

**Phase 3: shared combat and interaction.** Find and hook damage, death, AI state, pickups and use actions. Guest actions go to the host; the host applies them and broadcasts results. Host owns enemy AI; guests suppress local AI and mirror it. *Pass: a guest kills an enemy and it dies for everyone.*

**Phase 4: world, missions, cutscenes.** Mirror spawns, loot, outposts, vehicles, time and weather, then mission state and objectives (CMissionManager and Domino events). Host drives cutscenes and quick-time events; guests spectate and are moved to the host afterwards. *Pass: one full early mission finishes together.*

**Phase 5: sessions, saves, release.** Join and leave mid-game, resume from the host's save, 3 and 4 player tests, one-click installer/launcher with restore, graphics-mod compatibility. *Pass: a friend installs and joins without help.*

## Known facts that limit the design
- The game is 32-bit, DX9 on the tested setup. Watch memory: every extra body costs address space.
- The solo campaign assumes one player (`GetLocalPlayer` is used everywhere) and streams the world around that player, so guests far from the host need an explicit solution (start with a distance limit or teleport to host, then improve).
- Forcing the story into the `FCXCoop` mode already failed. Do not retry it without new evidence.
- Nobody is known to have built this. Treat each phase as research.

## How to report
Short and plain. After each phase: what works (tested how), what does not, what is next, and the exact steps the user needs to take.

**Start now:** read HANDOFF_PROMPT.md, ask for the 4 GB result, and while waiting do the Phase 0 work and the Phase 1 research that does not need the game running.
