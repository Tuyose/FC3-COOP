#pragma once
#include <cstdint>
#include <cstddef>

namespace fc3coop {

constexpr uint32_t COOP_MAGIC = 0x46433343u; // "FC3C"
constexpr uint16_t COOP_PROTO_VER = 3;       // FC3 Campaign Co-op 2.0 (dual-channel selective-ACK)
constexpr uint32_t COOP_BUILD_ID = 0x20261209u;
constexpr size_t MAX_COOP_PLAYERS = 4;       // 2-player primary target; wire-ready up to 4
constexpr uint64_t PEER_TIMEOUT_MS = 8000;
constexpr size_t MAX_PACKET_PAYLOAD = 1200;
constexpr uint64_t DYNAMIC_NET_ID_PREFIX = 0xFC3C000000000000ULL;
constexpr uint64_t INVALID_ENTITY_ID = ~0ULL;

enum PacketFlags : uint8_t {
    PKT_FLAG_NONE     = 0,
    PKT_FLAG_RELIABLE = 1u << 0, // Requires selective-ACK and retransmission until acknowledged
    PKT_FLAG_ACK_ONLY = 1u << 1, // Pure ACK heartbeat (no application payload)
};

enum class PacketType : uint8_t {
    Hello = 1,
    Welcome = 2,
    Roster = 3,
    PlayerTransform = 4,
    MissionState = 5,
    DominoEvent = 6,
    CutsceneCtrl = 7,
    WorldProgress = 8,
    TetherPos = 9,
    Heartbeat = 10,
    EntitySpawn = 11,
    CutsceneVote = 12,
    CutsceneSkipExec = 13,
    ActionReq = 14,
    EntityDeath = 15,
    WorldTime = 16,
    Disconnect = 17,
    AckOnly = 18,
    Ping = 19,
    Pong = 20,
    VehicleState = 21,
    NpcSnapshot = 22,
    WorldEntityState = 23,
};

enum class WelcomeStatus : uint8_t {
    Ok = 0,
    VersionMismatch = 1,
    ServerFull = 2,
};

enum PlayerTransformFlags : uint8_t {
    PTF_LOADED     = 1u << 0,
    PTF_CROUCHED   = 1u << 1,
    PTF_SPRINTING  = 1u << 2,
    PTF_AIMING     = 1u << 3,
    PTF_FIRING     = 1u << 4,
    PTF_IN_VEHICLE = 1u << 5,
    PTF_DEAD       = 1u << 6,
    PTF_JUMPING    = 1u << 7,
};

#pragma pack(push, 1)
struct PacketHeader {
    uint32_t magic;        // COOP_MAGIC
    uint16_t version;      // COOP_PROTO_VER (3)
    uint8_t  type;         // PacketType
    uint8_t  flags;        // PacketFlags
    uint8_t  sender_slot;  // 0=Host, 1..3=Guest, 0xFF=Unassigned
    uint8_t  reserved;     // 0
    uint16_t payload_len;  // <= MAX_PACKET_PAYLOAD
    uint16_t seq;          // Sequence number (reliable seq if PKT_FLAG_RELIABLE, else unreliable seq)
    uint16_t ack;          // Most recent reliable seq received from remote peer
    uint32_t ack_bits;     // Bit i (0..31) set if (ack - 1 - i) was received
    uint32_t timestamp_ms; // Sender monotonic clock (ms)
};

struct HelloPayload {
    uint16_t client_proto_ver;
    uint32_t build_id;
    uint32_t client_nonce;
    char player_name[32];
};

struct RosterSlotWire {
    uint8_t slot;
    uint8_t active;
    uint8_t archetype_id; // 0=Jason, 1=Grant/Olivier, 2=Sam/Rebel, 3=Villager
    char name[32];
};

struct WelcomePayload {
    uint8_t status; // WelcomeStatus
    uint8_t assigned_slot;
    uint16_t host_proto_ver;
    uint32_t host_build_id;
    uint8_t max_players;
    RosterSlotWire roster[MAX_COOP_PLAYERS];
};

struct RosterPayload {
    RosterSlotWire roster[MAX_COOP_PLAYERS];
};

struct PlayerTransformPayload {
    uint8_t slot;
    uint8_t flags;
    uint8_t stance;
    uint8_t archetype_id;
    uint32_t engine_frame;
    float pos[3];
    float angles[3];
    float vel[3];
    float health;
    uint32_t weapon_hash;
};

struct TetherPayload {
    float x;
    float y;
    float z;
    float yaw;
    uint32_t zone_hash;
};

struct CutscenePayload {
    uint8_t action; // 1 = START, 2 = END, 3 = SKIP
    uint32_t sequence_hash;
    TetherPayload post_spawn;
};

struct MissionStatePayload {
    uint32_t event_id;     // Monotonic deduplication ID
    uint32_t mission_hash;
    uint32_t stage_hash;
    uint8_t state;         // 1 = START, 2 = OBJECTIVE, 3 = COMPLETE, 4 = FAIL
};

struct DominoEventPayload {
    uint32_t event_id;
    uint32_t graph_hash;
    uint32_t box_hash;
    uint8_t pin_index;
    uint8_t flags;
};

struct WorldProgressPayload {
    uint8_t kind; // 1 = Outpost, 2 = RadioTower, 3 = Relic/Collectible
    uint32_t item_hash;
    uint8_t value;
    uint64_t entity_id; // Full 64-bit Dunia entity ID (0 if hash-only)
};

struct CutsceneVotePayload {
    uint8_t slot;
    uint32_t cutscene_seq_id;
    uint8_t voted; // 1 = voted to skip, 0 = cleared
};

struct CutsceneSkipExecPayload {
    uint32_t cutscene_seq_id;
    uint8_t voters;
    uint8_t required;
};

struct ActionReqPayload {
    uint8_t kind;            // 1=Damage, 2=Kill, 3=Heal, 4=Interact, 5=Downed(val=1/0), 6=Revive(target=slot), 7=TeamWipe
    uint8_t instigator_slot;
    uint64_t target_net_id;
    float value;
};

struct EntityDeathPayload {
    uint64_t target_net_id;
    uint8_t killer_slot;
};

struct EntitySpawnPayload {
    uint64_t net_id;
    uint8_t owner_slot;
    uint8_t kind; // 1 = NPC, 2 = Vehicle, 3 = Weapon/Pickup, 4 = Generic
    float pos[3];
    float yaw;
    char archetype[64];
};

struct WorldTimePayload {
    uint8_t hour;
    uint8_t minute;
    uint8_t second;
};

struct DisconnectPayload {
    uint8_t slot;
    uint8_t reason; // 0 = Normal, 1 = Kicked, 2 = Shutdown
};

struct PingPongPayload {
    uint32_t sent_ms;
    uint32_t seq;
};

struct VehicleStatePayload {
    uint64_t vehicle_net_id;
    uint8_t driver_slot;     // 0..3 or 0xFF if empty
    uint8_t seat_mask;       // Bit i set if slot i is inside this vehicle
    float pos[3];
    float angles[3];
    float vel[3];
    float speed;
};

struct NpcEntryWire {
    uint64_t net_id;
    float pos[3];
    float yaw;
    uint8_t flags;           // bit0=alive, bit1=alerted, bit2=in_combat
    uint8_t health_pct;      // 0..100
};

constexpr size_t MAX_NPC_SNAPSHOT_ENTRIES = 16;

struct NpcSnapshotPayload {
    uint8_t count;           // <= MAX_NPC_SNAPSHOT_ENTRIES
    NpcEntryWire entries[MAX_NPC_SNAPSHOT_ENTRIES];
};

enum WorldEntityKind : uint8_t {
    WEK_DOOR = 1,            // Interactive/pushable door (angles[3] + state)
    WEK_ALARM = 2,           // Outpost alarm (state 0=Idle,1=Active,2=Disabled,3=Destroyed)
    WEK_INTERACTABLE = 3,    // Switch / compound object / usable prop
};

struct WorldEntityStatePayload {
    uint64_t entity_id;      // 64-bit Dunia entity ID (or dynamic net_id)
    uint8_t kind;            // WorldEntityKind
    uint8_t state;           // Door: 1=Push,2=Pull,3=Closed; Alarm: 0..3; Interact: state
    float pos[3];            // World position for spatial fallback matching
    float angles[3];         // Pitch, roll, yaw (degrees)
};
#pragma pack(pop)

static_assert(sizeof(PacketHeader) == 24, "Protocol v3 PacketHeader must be exactly 24 bytes");

inline bool seq_more_recent(uint16_t s1, uint16_t s2) {
    return static_cast<int16_t>(s1 - s2) > 0;
}

inline int16_t seq_diff(uint16_t s1, uint16_t s2) {
    return static_cast<int16_t>(s1 - s2);
}

struct NetworkMetrics {
    float rtt_ms = 0.0f;
    float jitter_ms = 0.0f;
    float packet_loss_pct = 0.0f;
    uint32_t tx_packets = 0;
    uint32_t rx_packets = 0;
    uint32_t retransmits = 0;
    uint32_t duplicates_dropped = 0;
    uint32_t stale_dropped = 0;
    uint32_t reliable_in_flight = 0;
};

} // namespace fc3coop
