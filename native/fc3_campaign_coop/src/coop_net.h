#pragma once
#include "config.h"
#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace fc3coop {

constexpr uint32_t COOP_MAGIC = 0x46433343u; // "FC3C"
constexpr uint16_t COOP_PROTO_VER = 1;
constexpr size_t MAX_COOP_PLAYERS = 4;

enum class PacketType : uint8_t {
    Hello = 1,
    Roster = 2,
    MissionState = 3,
    DominoEvent = 4,
    CutsceneCtrl = 5,
    WorldProgress = 6,
    TetherPos = 7,
    Heartbeat = 8,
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
#pragma pack(pop)

struct PeerInfo {
    uint8_t slot = 0;
    bool active = false;
    uint32_t addr_ipv4 = 0;
    uint16_t port = 0;
    uint64_t last_seen_ms = 0;
    char name[32] = {};
};

class CoopNet {
public:
    CoopNet() = default;
    ~CoopNet();

    bool start(const Config& cfg);
    void stop();

    bool is_host() const { return cfg_.is_host; }
    uint8_t local_slot() const { return local_slot_.load(); }
    size_t connected_peer_count() const;

    void broadcast_tether(const TetherPayload& pos);
    void broadcast_cutscene(const CutscenePayload& cs);
    void broadcast_mission(const MissionStatePayload& ms);
    void broadcast_world_progress(const WorldProgressPayload& wp);

    using PacketCallback = std::function<void(const PacketHeader&, const uint8_t*, size_t)>;
    void set_callback(PacketCallback cb);

private:
    void pump_loop();
    void handle_packet(uint32_t from_ip, uint16_t from_port, const uint8_t* buf, size_t len);
    void send_raw(uint32_t ip, uint16_t port, PacketType type, const void* payload, size_t len);
    void send_to_all(PacketType type, const void* payload, size_t len);

    Config cfg_{};
    uintptr_t sock_ = ~static_cast<uintptr_t>(0);
    std::atomic<bool> running_{false};
    std::atomic<uint8_t> local_slot_{0};
    std::atomic<uint32_t> seq_{1};
    std::thread thread_;

    mutable std::mutex mtx_;
    PeerInfo peers_[MAX_COOP_PLAYERS]{};
    PacketCallback callback_;
};

} // namespace fc3coop
