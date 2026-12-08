#pragma once
#include "config.h"
#include "networking/protocol.h"
#include "networking/reliable_channel.h"
#include "movement/snapshot_buffer.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace fc3coop {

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

// Shared 64-bit entity identifier mapper across all peers:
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

    // Unreliable sequenced local transform (30 Hz adaptive)
    void publish_local_transform(PlayerTransformPayload tf);
    bool get_player_state(uint8_t slot, RemotePlayerState& out) const;
    bool sample_interpolated_player(uint8_t slot, uint64_t now_ms, InterpolatedPlayerState& out) const;

    // Unreliable sequenced shared vehicle & host-authoritative enemy AI snapshots
    void publish_vehicle_state(const VehicleStatePayload& vs);
    bool consume_vehicle_state(VehicleStatePayload& out);
    void publish_npc_snapshot(const NpcSnapshotPayload& ns);
    bool consume_npc_snapshot(NpcSnapshotPayload& out);
    bool consume_npc_entry(NpcEntryWire& out);

    // Reliable gameplay & session broadcasts
    void broadcast_tether(const TetherPayload& pos);
    void broadcast_cutscene(const CutscenePayload& cs);
    void broadcast_mission(const MissionStatePayload& ms);
    bool consume_mission_event(MissionStatePayload& out);
    void broadcast_world_progress(const WorldProgressPayload& wp);
    bool consume_world_progress(WorldProgressPayload& out);
    void broadcast_world_entity_state(const WorldEntityStatePayload& we);
    bool consume_world_entity_state(WorldEntityStatePayload& out);

    // All-players consensus cutscene skip (keybind-only, reliable)
    void cast_cutscene_skip_vote(uint32_t cutscene_seq_id = 0);
    void reset_cutscene_votes();
    bool consume_cutscene_skip_exec(uint8_t* out_voters = nullptr, uint8_t* out_required = nullptr);
    void get_cutscene_vote_status(uint8_t& out_voted, uint8_t& out_required) const;

    // Downed / Revive / Team-Wipe (Host-authoritative, reliable)
    void set_local_downed(bool downed);
    void send_revive(uint8_t target_slot);
    bool is_slot_downed(uint8_t slot) const;
    bool consume_revive_received();
    bool consume_team_wipe();
    void send_action_req(uint8_t kind, uint64_t target_net_id, float value);
    void broadcast_entity_death(uint64_t target_net_id, uint8_t killer_slot);
    void broadcast_entity_spawn(const EntitySpawnPayload& sp);
    bool consume_entity_spawn(EntitySpawnPayload& out);
    bool consume_combat_event(ActionReqPayload& out);
    void publish_world_time(uint8_t hour, uint8_t minute, uint8_t second);
    bool consume_world_time(WorldTimePayload& out);

    // Network telemetry (aggregate for host, host-link for guest)
    NetworkMetrics get_metrics() const;
    NetworkMetrics get_peer_metrics(uint8_t slot) const;

    // Snapshot of host authoritative state for persistence
    void export_host_state(std::vector<uint32_t>& out_items,
                           std::vector<uint64_t>& out_dead,
                           WorldTimePayload& out_time,
                           bool& out_has_time,
                           MissionStatePayload& out_mission,
                           bool& out_has_mission) const;
    void import_host_state(const std::vector<uint32_t>& items,
                           const std::vector<uint64_t>& dead,
                           const WorldTimePayload* time,
                           const MissionStatePayload* mission);

    EntityIdMapper& entity_ids() { return entity_ids_; }
    const EntityIdMapper& entity_ids() const { return entity_ids_; }

    using PacketCallback = std::function<void(const PacketHeader&, const uint8_t*, size_t)>;
    void set_callback(PacketCallback cb);

private:
    struct OutgoingDatagram {
        uint32_t ip = 0;
        uint16_t port = 0;
        std::vector<uint8_t> bytes;
    };

    void pump_loop();
    void check_timeouts(uint64_t now);
    void update_loopback_sim(uint64_t now);
    void flush_retransmits_and_acks(uint64_t now);
    void fill_roster_locked(RosterSlotWire out[MAX_COOP_PLAYERS]) const;
    void queue_roster_broadcast_locked(uint64_t now, std::vector<OutgoingDatagram>& out);
    void queue_rejoin_catchup_locked(uint8_t slot, uint64_t now, std::vector<OutgoingDatagram>& out);

    OutgoingDatagram build_datagram_locked(
        uint32_t ip,
        uint16_t port,
        ReliableChannel* ch,
        uint16_t proto_ver,
        uint8_t sender_slot,
        PacketType type,
        uint8_t flags,
        uint16_t explicit_seq,
        const void* payload,
        size_t len,
        uint64_t now);

    void send_datagram(const OutgoingDatagram& dg);
    void send_datagrams(const std::vector<OutgoingDatagram>& list);
    void send_unreliable_to_all(PacketType type, const void* payload, size_t len);
    void send_reliable_to_all(PacketType type, const void* payload, size_t len);

    void handle_packet(uint32_t from_ip, uint16_t from_port, const uint8_t* buf, size_t len);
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
    std::atomic<uint32_t> ping_seq_{1};
    std::thread thread_;

    mutable std::mutex mtx_;
    PeerInfo peers_[MAX_COOP_PLAYERS]{};
    RemotePlayerState player_states_[MAX_COOP_PLAYERS]{};
    ReliableChannel peer_channels_[MAX_COOP_PLAYERS]{}; // Host uses [1..3]; Guest uses [0] for host link
    SnapshotBuffer snapshots_[MAX_COOP_PLAYERS]{};
    EntityIdMapper entity_ids_;
    PacketCallback callback_;

    uint8_t cutscene_vote_mask_ = 0;
    uint32_t cutscene_vote_seq_id_ = 0;
    bool cutscene_skip_pending_ = false;
    uint8_t cutscene_skip_voters_ = 0;
    uint8_t cutscene_skip_required_ = 0;

    uint8_t downed_mask_ = 0;
    bool pending_revive_received_ = false;
    bool pending_team_wipe_ = false;

    std::vector<ActionReqPayload> pending_combat_;
    std::vector<EntitySpawnPayload> pending_spawns_;
    std::vector<MissionStatePayload> pending_missions_;
    std::vector<WorldProgressPayload> pending_world_progress_;
    std::vector<WorldEntityStatePayload> pending_world_entities_;
    WorldTimePayload pending_world_time_{};
    bool has_pending_world_time_ = false;
    std::vector<VehicleStatePayload> pending_vehicles_;
    NpcSnapshotPayload pending_npc_snapshot_{};
    bool has_pending_npc_snapshot_ = false;
    std::vector<NpcEntryWire> pending_npc_entries_;

    // Host-authoritative session state replayed reliably to mid-game joiners / rejoiners
    std::atomic<uint32_t> next_mission_event_id_{1};
    WorldTimePayload host_world_time_{};
    bool has_host_world_time_ = false;
    MissionStatePayload host_mission_state_{};
    bool has_host_mission_state_ = false;
    std::vector<WorldProgressPayload> host_world_progress_;
    std::vector<uint64_t> host_dead_entities_;
    std::vector<EntitySpawnPayload> host_dynamic_spawns_;
    std::unordered_set<uint32_t> seen_mission_events_;
};

} // namespace fc3coop
