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

