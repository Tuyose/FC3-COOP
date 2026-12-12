# FC3 1.05 Compatibility Port Plan

## Goal

Run the campaign co-op native bridge against the user's Far Cry 3 1.05 candidate build:

```text
C:\Far Cry 3 Remastered
```

The current project is verified against Patch 1.06 only. The 1.05 port must never reuse
the 1.06 RVA table without validating every function against the target binaries.

## Safety invariant

Do not install `dinput8.dll` into the game directory until the target build has a complete
DX9/DX11 engine profile and the runtime signature guard passes. Unknown builds must fail
closed instead of attempting hooks and continuing.

## Phases

### Phase 0 — Fingerprint the target build

- Record SHA-256, size, PE header, section layout, timestamp, and entry point for:
  - `bin/farcry3.exe`
  - `bin/farcry3_d3d11.exe`
  - `bin/FC3.dll`
  - `bin/FC3_d3d11.dll`
  - `data_win32/patch.fat`
  - `data_win32/patch.dat`
- Store the audit as a reproducible JSON artifact.
- Treat the installed files as a **1.05 candidate** until the binary identity is confirmed.

### Phase 1 — Derive the 1.05 engine profile

- Locate the DX9/DX11 equivalents of the 1.06 bridge targets:
  `CTimer::Update`, console dispatch, player/entity accessors, Lua helpers, and Lua manager.
- Record each target's RVA, prologue/signature, calling convention, and module size/hash.
- Use multiple anchors and uniqueness checks; do not accept a generic prologue with many hits.

### Phase 2 — Add versioned native profiles

- Keep the verified 1.06 profile unchanged.
- Add a separate `FC3_105` profile selected only by an exact fingerprint.
- Make initialization reject an unknown or partially matching profile.

### Phase 3 — Update installer and automated verification

- Add the 1.05 `patch.fat`/module fingerprints.
- Make the installer report the detected profile before writing anything.
- Add offline signature tests against the 1.05 audit artifact.

### Phase 4 — Build and smoke test

- Build the x86 DLL in CI.
- Launch DX9 first; verify startup, hook guard, Lua bridge, UDP handshake, and clean restore.
- Validate DX11 only after DX9 is stable.

### Phase 5 — Golden mission

- Use `den_020` first: low risk, no vehicle, no QTE, no cinematic.
- Test on one PC with two instances, then on two PCs over LAN/Tailscale.
- Repeat the mission three times with no F9 teleport and no manual intervention.

## First-step command

```powershell
python tools\audit_fc3_build.py "C:\Far Cry 3 Remastered" --output build\fc3_105_audit.json
```

The audit is read-only with respect to the game directory.

## Current audit evidence

The first audit of `C:\Far Cry 3 Remastered` produced these core module identities:

The existing installation auditor also reports `1.05 (Steam legacy multiplayer depot
220241)` from the `2018-05-02` PE build marker. We still keep the native profile tied to
the exact hashes below, because the folder name and timestamp alone are not sufficient
to authorize hooks.

| Module | Size | SHA-256 | 1.05 evidence |
|---|---:|---|---|
| `bin/FC3.dll` | 29,987,344 | `32fbb31887ff9743032971d1ffc48bd2d0d68b69dd5998a1fa4cdc3a411ecc6c` | DX9 module present |
| `bin/FC3_d3d11.dll` | 30,057,832 | `84630f7e92081dd097a1898387b3931fbd031c4528b908d7c86e90058c7afeb2` | PE timestamp `2018-05-02` |
| `data_win32/patch.fat` | 341,232 | `665de3810248f19200c8202aa71dacad19d6f7960d54d16eb7fddaab3542db95` | not the known 1.06 archive |

Both engine DLLs expose the same discovery anchors, with renderer-specific RVAs:

| Anchor | DX9 RVA | DX11 RVA | Status |
|---|---:|---:|---|
| `TickDuniaEngine` | `0x00003367` | `0x000032BD` | ABI still to be verified |
| `PrintToConsole` | `0x00003417` | `0x0000336D` | ABI still to be verified |
| `FCS_Server_ExecuteConsole` | `0x00B26D2D` | `0x00B1D178` | ABI still to be verified |
| `FCE_Engine_IsConsoleOpen` | `0x00DEC3B7` | `0x00DC7066` | read-only probe candidate |

These exports are recorded as anchors by `tools/audit_fc3_build.py`; they are not yet
enabled as hooks. The next native step is to verify the Lua state and player/entity
accessor ABI against this exact module pair, then add a complete profile guarded by
the hashes above.

## Phase 1 discovery result

`tools/discover_fc3_105_profile.py` finds one executable registration pair for the
`GetLocalPlayerId` binding in each renderer:

| Renderer | Registration RVA | Callback RVA | Interpretation |
|---|---:|---:|---|
| DX9 | `0x007D0AEF` | `0x007D0136` | binding callback candidate |
| DX11 | `0x007C5C98` | `0x007C52DF` | binding callback candidate |

This is useful evidence, but it is **not** the 1.06 `Native_GetLocalPlayerId` ABI used
by `engine_bridge.cpp`. The callback is registered through the command/binding layer and
must not be installed as a replacement for the out-parameter native accessor. The
discovery tool therefore emits candidates and leaves the native profile disabled until
the callback contract and Lua state path are verified together.

The same conservative scan also finds these renderer-specific binding callback
candidates:

| Binding | DX9 callback RVA | DX11 callback RVA | Native-profile status |
|---|---:|---:|---|
| `DoConsoleCommand` | `0x01364BAE` | `0x01359EEC` | hook candidate; Lua ABI pending |
| `GetEntityPosition` | `0x0134E269` | `0x013435AE` | script binding, not native accessor |
| `GetEntityAngles` | `0x01350602` | `0x01345947` | script binding, not native accessor |

The addresses are generated from the executable-code relationship between each binding
name and its registration callback. They are not copied into `engine_bridge.cpp` yet;
the next check is to verify the callback stack contract and locate a safe Lua execution
entry point for the exact 1.05 build.

The binding callbacks also statically confirm the 1.05 Lua value layout used by the
bridge (`L + 0x08` top pointer, 8-byte values, numeric tag `3`). The renderer-specific
public helper candidates are:

| Helper | DX9 RVA | DX11 RVA | Evidence |
|---|---:|---:|---|
| `lua_pushnumber` | `0x00272A34` | `0x00273397` | writes `L->top` value/tag and advances by 8 bytes |
| `lua_pushstring` | `0x00272AB2` | `0x00273415` | computes string length and allocates a Lua string value |

These helpers are ABI-compatible candidates for the future 1.05 profile. The protected
parser and protected-call path are still missing; until those are identified, the
embedded co-op bootstrap cannot be safely executed.

## Runtime trace checkpoint

On the 1.05 DX9 runtime, with the campaign save loaded into a story world, Frida
confirmed live calls to the helper candidates above:

| Helper | Runtime address (DX9 base `0x6D6F0000`) | Calls observed | ABI evidence |
|---|---:|---:|---|
| `lua_pushnumber` | `0x6D962A34` (`RVA 0x00272A34`) | 43 in 13 s | `L` at `[ebp+0x08]`, number at `[ebp+0x0C]` |
| `lua_pushstring` | `0x6D962AB2` (`RVA 0x00272AB2`) | 71 in 13 s | `L` at `[ebp+0x08]`, string at `[ebp+0x0C]` |
| `getS` | `0x6D9665FD` (`RVA 0x002765FD`) | candidate hooked; no calls in sample | unique matching prologue |

The live `lua_pushstring` prologue is a normal x86 cdecl function. The existing
1.06 helper wrapper that places `L` in `ESI` must therefore remain 1.06-only; a
1.05 profile needs a separate cdecl wrapper and its own parser/call-path guard.
The generic prologue scan was rejected because it produced ordinary C++ false
positives. Offline disassembly of the exact 1.05 DX9 Lua load path now verifies
the following call graph:

| Function | DX9 RVA | Evidence |
|---|---:|---|
| `lua_load` | `0x00273148` | initializes the `ZIO` and calls the protected parser |
| `getS` | `0x002765FD` | unique reader callback; consumes `LuaLoadS { s, size }` |
| `luaD_protectedparser` | `0x0028A256` | called by `lua_load`; wraps parser execution in `luaD_pcall` |
| `luaD_pcall` | `0x0028A1C8` | called from the protected parser with a `CallS` payload |
| `f_call` | `0x00289D03` | pushed by the protected parser as its protected-call callback |
| `lua_call_f` | `0x00273041` | standard closure-execution callback used after `lua_load` |

The offline audit also verifies the direct edges `lua_load -> luaD_protectedparser`,
`luaD_protectedparser -> luaD_pcall`, `luaD_protectedparser -> f_call`, and
`luaL_loadbuffer -> getS` against the installed DX9 SHA-256. This establishes the
1.05 parser ABI needed by the bridge, but it does not yet prove the `CTimer::Update`
or player/entity accessor ABIs. At that checkpoint the 1.05 native profile
remained disabled until those independent paths were verified.

After restarting the game, a read-only live trace confirmed the same path in the
actual 1.05 process: `luaD_protectedparser` 1 call, `luaD_pcall` 3 calls,
the parser's `f_call` 1 call, and `getS` 2 calls during the short startup sample.
The trace also exposed the distinct `lua_call_f` callback used by the game's own
successful closure calls; using the parser callback for the post-load call path
would return `-1` even though parsing succeeded.

## CTimer candidate

Offline disassembly identifies `0x00258A2D` as the 1.05 DX9 `CTimer::Update`
candidate. It increments the timer frame counter at `[this+0x08]`, refreshes
the clock/delta fields, and advances the accumulated time fields. The live
field layout used by the bridge is `[this+0x08]` frame counter,
`[this+0x30]` game time, and `[this+0x48]` frame delta. Its verified
prologue is `55 8B EC 83 EC 0C 56 8B F1 FF 46 08`. The function uses the normal
1.05 x86 `thiscall` shape (`this` in `ECX`), so the 1.06 `ESI` detour cannot be
reused. The loaded story-world trace then confirmed the candidate live for 7
seconds: it ran 724 times, always with the same `ECX` object (`0x100D0600`),
the frame counter at `[this+0x08]` advanced from `185100` to `185823`, and the
delta field at `[this+0x48]` changed during the sample. This verifies both the
1.05 function identity and its `thiscall` register contract.

The native profile is now statically complete for the installed DX9 1.05
candidate. The injected bridge smoke test below is the runtime gate for enabling
the profile.

## Player/entity accessor checkpoint

Offline disassembly of the same DX9 image identifies the 1.05 cdecl wrappers
below. All three use the entity-id pair order `(out, id_low, id_high)`; the
angle wrapper also returns a `Vec3`:

| Accessor | DX9 RVA | ABI evidence |
|---|---:|---|
| `GetLocalPlayerId` | `0x013230E8` | writes two dwords to the out pointer; begins with the relocated player-manager global load |
| `GetEntityPosition` | `0x0134CF51` | forwards the id pair to the position component and fills three floats |
| `GetEntityAngles` | `0x0134CEE9` | forwards the id pair to the angle component and fills three floats |

The three wrappers were then called once in the loaded 1.05 story process
without installing hooks. They returned the non-sentinel id pair
`low=0x00009100`, `high=0xA8A665C7` (combined display form
`0xA8A665C700009100`), position `(-103.1148, 2264.8376, 154.7369)`, and
angles `(0, 0, -1.16937)`. This confirms the 1.05 cdecl accessor contract
against a live story-world entity.

## Injected bridge smoke test

The rebuilt `dinput8.dll` was installed into the exact 1.05 DX9 directory and
the story save was loaded without a crash. The bridge logged `Bootstrapped v2.0`
with `direct_tick=1`, installed the mission-sync listener, activated the world
scanner, and continued reporting live player ids and changing positions. The
previous repeated `LuaExec rc=-1` errors disappeared after switching the post-load
closure call from the parser callback at `0x00289D03` to `lua_call_f` at
`0x00273041`.

