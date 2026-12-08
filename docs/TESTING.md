# Far Cry 3 Campaign Co-op 2.0 — Testing & Verification Guide

## 1. Automated Verification Suite

Run all native 32-bit C++ tests, PE export checks, DX9/DX11 signature checks, and Python tooling tests:

```powershell
$cmake = "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
& $cmake -S native\fc3_campaign_coop -B build\native_x86 -G "Visual Studio 17 2022" -A Win32
& $cmake --build build\native_x86 --config Release

# 1. Native 32-bit unit + integration suite (16 checks)
.\build\native_x86\bin\Release\fc3_net_test.exe

# 2. PE32 x86 + exact 6 dinput8.dll export verification
python tests\verify_native_dll.py build\native_x86\bin\Release\dinput8.dll

# 3. Full Python test suite (DX9/DX11 prologues, GUI, updater, installer/restore, LAA)
python -m unittest discover -s tests -p "test_*.py" -v
```

### Automated Coverage
- **ReliableChannel:** 33% packet-loss retransmit convergence, 64-seq duplicate rejection, per-slot out-of-order unreliable filtering, Jacobson/Karels SRTT/RTO.
- **SnapshotBuffer:** Monotonic render timeline, overshoot-free linear interpolation, `±π` yaw wrap-around, teleport snap (`> 15 m`), bounded damped extrapolation.
- **SaveStore:** Atomic write-to-temp, FNV-1a checksum verification, automatic `.bak` corruption recovery.
- **CoopNet v3:** 2–4 player handshake, `ServerFull` rejection, Protocol v2→v3 version mismatch rejection, clean `Disconnect`, reliable `MissionState` deduplication, reliable `EntityDeath` / `EntitySpawn` / `WorldProgress` / `WorldTime` / `CutsceneSkipExec` rejoin catch-up, ACK drain, and 4-player burst stress test.
- **Engine Signatures:** Verified Patch 1.06 byte prologues for both `FC3.dll` (DX9) and `FC3_d3d11.dll` (DX11).

---

## 2. Live 1-PC Smoke Test (`Player 2 Controller`)
1. Close Far Cry 3, open `Launch_FC3_Coop.bat`, click **Install / Update**, select **Host**, and click **Launch Far Cry 3**.
2. Load into the open-world island and wait 3 seconds.
3. Open `Launch_Player2_Controller.bat` (Protocol v3, non-blocking 30 Hz, auto-reconnect).
4. Verify:
   - `Player 2 Controller` shows `Connected to Host! (Player 2 = Slot 1)`.
   - Olivier spawns beside Jason and moves smoothly with W/A/S/D without teleporting or glitching.
   - Pressing `F10` in-game writes live `rtt`, `jitter`, `loss`, `peers=2` to `bin\fc3_coop.log`.
   - Closing `Player 2 Controller` sends clean `Disconnect` and removes the remote body promptly.

---

## 3. Manual 2-PC Cooperative Campaign Test Plan
Before marking any mission `Verified` in `docs/MISSION_COMPATIBILITY.md`, two live players must confirm:
1. **Connectivity:** Guest clicks **Test Host (UDP)** in GUI 2.0 and observes `REACHABLE! (RTT=... ms, Protocol v3 OK)`.
2. **Movement & Stance:** Both players walk, sprint, crouch, jump, and turn; no routine teleporting or rubber-banding.
3. **Combat:** Guest kills a pirate; pirate dies on Host and all other peers without double-kill errors.
4. **World Progress:** Host activates a Radio Tower or picks up a Relic; Guest sees objective/entity update.
5. **Missions & Cutscenes:** Both players enter a story mission, trigger objectives, test F8 consensus cutscene skip (1/2 blocked, 2/2 executes), complete the mission, and advance to the next mission without divergence.
6. **Death & Reconnect:** Guest dies and respawns (verifies auto-tether back to Host); Guest disconnects and reconnects mid-session without corrupting `campaign_save.json` or vanilla `.save` files.
