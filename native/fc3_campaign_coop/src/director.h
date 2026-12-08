#pragma once
#include "config.h"
#include "coop_net.h"
#include <atomic>
#include <mutex>
#include <thread>
#include <unordered_set>

namespace fc3coop {

struct PlayerProfile {
    int money = 0;
    int syringes = 0;
    uint32_t last_mission_hash = 0;
};

class Director {
public:
    Director() = default;
    ~Director();

    void start(const Config& cfg, CoopNet* net);
    void stop();

    void on_packet(const PacketHeader& hdr, const uint8_t* payload, size_t len);
    bool is_in_cutscene() const { return in_cutscene_.load(); }
    void request_tether();
    bool consume_tether_request(TetherPayload& out);

    void save_personal_profile() const;
    void load_personal_profile();

private:
    void hotkey_loop();

    Config cfg_{};
    CoopNet* net_ = nullptr;
    std::atomic<bool> running_{false};
    std::atomic<bool> in_cutscene_{false};
    std::thread thread_;

    mutable std::mutex mtx_;
    TetherPayload last_host_pos_{};
    bool has_host_pos_ = false;
    bool tether_requested_ = false;
    PlayerProfile profile_{};
    std::unordered_set<uint32_t> completed_items_;
};

} // namespace fc3coop
