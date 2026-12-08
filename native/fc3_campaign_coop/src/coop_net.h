#pragma once
#include "config.h"
#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace fc3coop {

constexpr uint32_t COOP_MAGIC = 0x46433343u; // "FC3C"
constexpr uint16_t COOP_PROTO_VER = 2;
constexpr uint32_t COOP_BUILD_ID = 0x20261208u;
constexpr size_t MAX_COOP_PLAYERS = 4;
constexpr uint64_t PEER_TIMEOUT_MS = 8000;
constexpr uint64_t DYNAMIC_NET_ID_PREFIX = 0xFC3C000000000000ULL;
constexpr uint64_t INVALID_ENTITY_ID = ~0ULL;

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
};

#pragma pack(push, 1)
struct PacketHeader {
    uint32_t magic;
    uint16_t version;
    uint8_t type;
    uint8_t sender_slot;
    uint32_t seq;
    uint16_t payload_len;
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
    uint8_t archetype_id; // 0=Jason, 1=Grant, 2=Olivier/Sam, 3=Riley/Willis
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
    uint32_t mission_hash;
    uint32_t stage_hash;
    uint8_t state; // 1 = START, 2 = OBJECTIVE, 3 = COMPLETE, 4 = FAIL
};

struct WorldProgressPayload {
    uint8_t kind; // 1 = Outpost, 2 = RadioTower, 3 = Relic/Collectible
    uint32_t item_hash;
    uint8_t value;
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
    uint8_t kind;            // 1 = Damage, 2 = Kill, 3 = Heal, 4 = Interact
    uint8_t instigator_slot;
    uint64_t target_net_id;
    float value;
};

struct EntityDeathPayload {
    uint64_t target_net_id;
    uint8_t killer_slot;
};

struct WorldTimePayload {
    uint8_t hour;
    uint8_t minute;
    uint8_t second;
};
#pragma pack(pop)

struct PeerInfo {
    uint8_t slot = 0;
    bool active = false;
    uint8_t archetype_id = 0;
    uint32_t addr_ipv4 = 0;
    uint16_t port = 0;
    uint32_t nonce = 0;
    uint64_t last_seen_ms = 0;
    char name[32] = {};
};

struct RemotePlayerState {
    bool active = false;
    uint64_t last_update_ms = 0;
    PlayerTransformPayload transform{};
    char name[32] = {};
};

// Shared 64-bit entity identifier mapper across all 4 PCs:
// - Pre-placed campaign/world entities keep their deterministic baked 64-bit EntityId unchanged.
// - Dynamically spawned entities get a network ID (0xFC3C000000000000 | slot<<40 | seq) mapped to local EntityIds.
class EntityIdMapper {
public:
    static bool is_dynamic_net_id(uint64_t id) {
        return (id & 0xFFFF000000000000ULL) == DYNAMIC_NET_ID_PREFIX;
    }

    uint64_t alloc_dynamic_net_id(uint8_t owner_slot) {
        const uint64_t seq = next_seq_.fetch_add(1) & 0x000000FFFFFFFFFFULL;
        return DYNAMIC_NET_ID_PREFIX | (static_cast<uint64_t>(owner_slot & 0xFFu) << 40) | seq;
    }

    void bind(uint64_t net_id, uint64_t local_id) {
        std::lock_guard<std::mutex> lock(mtx_);
        net_to_local_[net_id] = local_id;
        local_to_net_[local_id] = net_id;
    }

    void unbind_net(uint64_t net_id) {
        std::lock_guard<std::mutex> lock(mtx_);
        auto it = net_to_local_.find(net_id);
        if (it != net_to_local_.end()) {
            local_to_net_.erase(it->second);
            net_to_local_.erase(it);
        }
    }

    uint64_t to_local(uint64_t net_id) const {
        if (!is_dynamic_net_id(net_id)) return net_id;
        std::lock_guard<std::mutex> lock(mtx_);
        auto it = net_to_local_.find(net_id);
        return (it != net_to_local_.end()) ? it->second : INVALID_ENTITY_ID;
    }

    uint64_t to_net(uint64_t local_id) const {
        std::lock_guard<std::mutex> lock(mtx_);
        auto it = local_to_net_.find(local_id);
        return (it != local_to_net_.end()) ? it->second : local_id;
    }

private:
    mutable std::mutex mtx_;
    std::atomic<uint64_t> next_seq_{1};
    std::unordered_map<uint64_t, uint64_t> net_to_local_;
    std::unordered_map<uint64_t, uint64_t> local_to_net_;
};

class CoopNet {
public:
    CoopNet() = default;
    ~CoopNet();

    bool start(const Config& cfg, uint16_t client_bind_port = 0);
    void stop();

    bool is_running() const { return running_.load(); }
    bool is_host() const { return cfg_.is_host; }
    bool is_connected() const { return cfg_.is_host || welcome_ok_.load(); }
    WelcomeStatus last_welcome_status() const { return static_cast<WelcomeStatus>(welcome_status_.load()); }
    uint8_t local_slot() const { return local_slot_.load(); }
    uint16_t bound_port() const { return bound_port_; }
    size_t connected_peer_count() const;

    // Publish local transform (Host broadcasts to all guests; Guest sends to Host which relays to other guests)
    void publish_local_transform(PlayerTransformPayload tf);
    bool get_player_state(uint8_t slot, RemotePlayerState& out) const;

    void broadcast_tether(const TetherPayload& pos);
    void broadcast_cutscene(const CutscenePayload& cs);
    void broadcast_mission(const MissionStatePayload& ms);
    void broadcast_world_progress(const WorldProgressPayload& wp);

    // Stage 2: All-players consensus cutscene skip (keybind-only, never auto-skips)
    void cast_cutscene_skip_vote(uint32_t cutscene_seq_id = 0);
    void reset_cutscene_votes();
    bool consume_cutscene_skip_exec(uint8_t* out_voters = nullptr, uint8_t* out_required = nullptr);
    void get_cutscene_vote_status(uint8_t& out_voted, uint8_t& out_required) const;

    // Stage 4: Host-authoritative combat, entity death, and shared world time sync
    void send_action_req(uint8_t kind, uint64_t target_net_id, float value);
    void broadcast_entity_death(uint64_t target_net_id, uint8_t killer_slot);
    bool consume_combat_event(ActionReqPayload& out);
    void publish_world_time(uint8_t hour, uint8_t minute, uint8_t second);
    bool consume_world_time(WorldTimePayload& out);

    // Test helper: send an arbitrary raw packet header+payload (e.g. to test version mismatch handling)
    void send_custom_version_hello(uint16_t fake_proto_ver);

    EntityIdMapper& entity_ids() { return entity_ids_; }
    const EntityIdMapper& entity_ids() const { return entity_ids_; }

    using PacketCallback = std::function<void(const PacketHeader&, const uint8_t*, size_t)>;
    void set_callback(PacketCallback cb);

private:
    void pump_loop();
    void check_timeouts(uint64_t now);
    void update_loopback_sim(uint64_t now);
    void fill_roster_locked(RosterSlotWire out[MAX_COOP_PLAYERS]) const;
    void broadcast_roster_locked();
    void handle_packet(uint32_t from_ip, uint16_t from_port, const uint8_t* buf, size_t len);
    void send_raw_ex(uint32_t ip, uint16_t port, uint16_t proto_ver, uint8_t sender_slot, PacketType type, const void* payload, size_t len);
    void send_raw(uint32_t ip, uint16_t port, PacketType type, const void* payload, size_t len);
    void send_to_all(PacketType type, const void* payload, size_t len);
    void relay_from_slot(uint8_t origin_slot, PacketType type, const void* payload, size_t len);
    void send_rejoin_catchup_locked(uint32_t ip, uint16_t port);
    uint8_t connected_real_mask_locked() const;
    bool evaluate_cutscene_consensus_locked(uint32_t seq_id, CutsceneSkipExecPayload& out_exec);

    Config cfg_{};
    uintptr_t sock_ = ~static_cast<uintptr_t>(0);
    uint16_t bound_port_ = 0;
    uint32_t host_addr_ipv4_ = 0;
    uint32_t client_nonce_ = 0;

    std::atomic<bool> running_{false};
    std::atomic<bool> welcome_ok_{false};
    std::atomic<uint8_t> welcome_status_{0};
    std::atomic<uint8_t> local_slot_{0};
    std::atomic<uint32_t> seq_{1};
    std::thread thread_;

    mutable std::mutex mtx_;
    PeerInfo peers_[MAX_COOP_PLAYERS]{};
    RemotePlayerState player_states_[MAX_COOP_PLAYERS]{};
    EntityIdMapper entity_ids_;
    PacketCallback callback_;

    uint8_t cutscene_vote_mask_ = 0;
    uint32_t cutscene_vote_seq_id_ = 0;
    bool cutscene_skip_pending_ = false;
    uint8_t cutscene_skip_voters_ = 0;
    uint8_t cutscene_skip_required_ = 0;

    std::vector<ActionReqPayload> pending_combat_;
    WorldTimePayload pending_world_time_{};
    bool has_pending_world_time_ = false;

    // Host-authoritative session state replayed to mid-game joiners / rejoiners
    WorldTimePayload host_world_time_{};
    bool has_host_world_time_ = false;
    MissionStatePayload host_mission_state_{};
    bool has_host_mission_state_ = false;
    std::vector<WorldProgressPayload> host_world_progress_;
    std::vector<uint64_t> host_dead_entities_;
};

} // namespace fc3coop
