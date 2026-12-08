#pragma once
#include "../networking/protocol.h"
#include <cstdint>
#include <deque>

namespace fc3coop {

struct PlayerSnapshot {
    uint64_t recv_local_ms = 0;
    uint32_t sender_ts_ms = 0;
    PlayerTransformPayload tf{};
};

struct InterpolatedPlayerState {
    bool valid = false;
    bool extrapolating = false;
    bool teleported = false;
    float pos[3] = {};
    float vel[3] = {};
    float angles[3] = {}; // pitch, roll, yaw (radians)
    float horiz_speed = 0.0f;
    uint8_t stance = 0;
    uint8_t flags = 0;
    uint8_t archetype_id = 0;
    float health = 100.0f;
    uint32_t weapon_hash = 0;
};

// Timestamped snapshot ring buffer with monotonic interpolation timeline,
// smooth adaptive jitter buffer, shortest-arc radian angle interpolation,
// teleport discontinuity detection, and bounded damped extrapolation.
class SnapshotBuffer {
public:
    static constexpr size_t kMaxSnapshots = 32;
    static constexpr float kMinInterpDelayMs = 55.0f;
    static constexpr float kMaxInterpDelayMs = 180.0f;
    static constexpr float kMaxExtrapMs = 100.0f;
    static constexpr float kTeleportDistSq = 225.0f; // 15 m single-step snap threshold

    void clear();
    void push(const PlayerTransformPayload& tf, uint32_t sender_ts_ms, uint64_t recv_local_ms);

    // Sample smoothly interpolated (or boundedly extrapolated) state at `render_local_ms`.
    // Guaranteed monotonic target timeline (never jumps backward when jitter changes).
    bool sample(uint64_t render_local_ms, InterpolatedPlayerState& out) const;

    float interp_delay_ms() const { return interp_delay_ms_; }
    float arrival_jitter_ms() const { return jitter_ms_; }
    size_t size() const { return snaps_.size(); }

private:
    static float lerp_angle_rad(float a, float b, float t);

    std::deque<PlayerSnapshot> snaps_;
    bool has_last_recv_ = false;
    uint64_t last_recv_ms_ = 0;
    float avg_interval_ms_ = 33.3f;
    float jitter_ms_ = 5.0f;
    float interp_delay_ms_ = 75.0f;
    mutable uint64_t last_target_ms_ = 0;
};

} // namespace fc3coop
