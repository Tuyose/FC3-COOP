# FC3 Campaign Co-op 2.0 — System Architecture

## 1. Design Principles
1. **Shared Campaign Simulation, Not Two Disconnected Games:** Host (`slot 0`) is authoritative for world state, enemy AI, combat resolution, mission progression, world time, and cooperative persistence. Guests participate directly and send timestamped actions/inputs to the host.
2. **2-Player-First Quality:** Every gameplay system is engineered and verified for a seamless 2-player campaign experience first (protocol supports slots `0..3` for later 3–4 player expansion).
3. **Strict Thread Boundaries:**
   - **Network Thread (`CoopNet`):** Owns the non-blocking Winsock2 UDP socket, selective-ACK reliability state machine, RTT/jitter/loss estimation, and incoming packet queues. **Never calls Dunia 2 engine functions.**
   - **Game Thread (`EngineBridge` via `CTimer::Update`):** Reads local player state, advances snapshot interpolation buffers, applies combat/mission/world/cutscene events, and invokes verified Dunia 2 C++/Lua APIs.
   - **Session Thread (`Director`):** Foreground-gated hotkeys, periodic atomic saves, session lifecycle management.
4. **Zero Vanilla Archive Corruption:** Native `dinput8.dll` proxy operates purely in-memory on verified Patch 1.06 `FC3.dll` (DX9) and `FC3_d3d11.dll` (DX11) prologues.

---

## 2. Authority Model

| Gameplay System | Authority | Guest Behavior | Transport Channel |
|---|---|---|---|
| Local player movement | Client-predicted (owning player) | Remote players reconstructed via `SnapshotBuffer` interpolation + native locomotion | Unreliable Sequenced (30 Hz) |
| Combat damage & kills | **Host** | Sends `CombatAction` request; host validates, applies via `DamagePawn`, broadcasts `EntityDeath` | **Reliable Ordered** |
| Enemy AI & aggro | **Host** | Remote player pawns registered as allied army (`SetAlliedWithArmyMask`); host AI targets both players | Unreliable + Reliable Events |
| Mission & Domino events | **Host** | Host broadcasts deduplicated `MissionEvent` / `DominoEvent`; guests apply & acknowledge | **Reliable Ordered** |
| World progress (Outposts/Towers) | **Host** | Host records & broadcasts `WorldProgress`; replayed reliably on reconnect | **Reliable Ordered** |
| Cutscenes & consensus skip | **Host** (coordinated) | Both players track `CSequenceManager`; skip executes only when consensus policy is met | **Reliable Ordered** |
| World time | **Host** | Host publishes `WorldTime`; guest syncs when drift > 2 minutes | **Reliable** |
| Campaign persistence | **Host** (`SaveStore`) | Atomic versioned JSON + FNV-1a checksum + `.bak` fallback | Local + Rejoin Catch-up |

---

## 3. Native Module Layout (`native/fc3_campaign_coop/src/`)

```text
native/fc3_campaign_coop/
├── src/
│   ├── main.cpp                    # Loader-lock-safe dinput8.dll proxy & lifecycle
│   ├── core/
│   │   ├── config.h / config.cpp   # INI + env config, thread-safe timestamped logger
│   ├── diagnostics/
│   │   ├── crash_handler.h / .cpp  # Heap-free crash report, minidump, expanded breadcrumbs
│   ├── networking/
│   │   ├── protocol.h              # Protocol v3 wire header, flags, payloads, constants
│   │   ├── reliable_channel.h/.cpp # Selective-ACK reliable channel, RTT/jitter/loss, dedup
│   │   ├── coop_net.h / .cpp       # Dual-channel UDP transport, handshake, relay, catch-up
│   ├── movement/
│   │   ├── snapshot_buffer.h/.cpp  # Timestamped snapshot ring buffer & adaptive interpolation
│   ├── persistence/
│   │   ├── save_store.h / .cpp     # Atomic, versioned, checksummed save + .bak recovery
│   ├── session/
│   │   ├── director.h / .cpp       # Session orchestration, foreground-gated hotkeys
│   └── engine/
│       ├── pattern.h               # PE module range helper
│       ├── engine_bridge.h / .cpp  # Verified DX9/DX11 hooks, Lua VM bridge, gameplay sync
└── tests/
    └── fc3_net_test.cpp            # 32-bit native unit + integration + loss/jitter tests
```

---

## 4. Protocol v3 Wire Header (`24 bytes`, packed)

```cpp
struct PacketHeader {
    uint32_t magic;        // 0x46433343 ("FC3C")
    uint16_t version;      // 3 (COOP_PROTO_VER)
    uint8_t  type;         // PacketType
    uint8_t  flags;        // PKT_FLAG_RELIABLE (0x01), PKT_FLAG_ACK_ONLY (0x02)
    uint8_t  sender_slot;  // 0 = Host, 1..3 = Guest, 0xFF = Unassigned
    uint8_t  reserved;     // 0
    uint16_t payload_len;  // <= 1200 bytes
    uint16_t seq;          // Monotonic sequence number (per channel)
    uint16_t ack;          // Latest reliable seq received from peer
    uint32_t ack_bits;     // Bitmask of 32 prior reliable seqs received (bit i = ack - 1 - i)
    uint32_t timestamp_ms; // Sender monotonic ms clock for RTT & snapshot interpolation
};
```

- **Unreliable Sequenced (`flags == 0`):** `PlayerSnapshot` (30 Hz), `Heartbeat`. Out-of-order stale snapshots are dropped using wrap-safe sequence comparison.
- **Reliable (`flags & PKT_FLAG_RELIABLE`):** `Roster`, `CombatAction`, `EntityDeath`, `EntitySpawn`, `MissionEvent`, `DominoEvent`, `WorldProgress`, `WorldTime`, `CutsceneCtrl`, `CutsceneVote`, `CutsceneSkipExec`, `TetherPos`, `Disconnect`. Stored in per-peer retransmission buffer until acknowledged via `ack`/`ack_bits`, retransmitted with RTT-adapted RTO (`clamp(srtt + 4*rttvar, 80ms, 1500ms)`), and deduplicated on receipt via a 64-sequence sliding receive window.
