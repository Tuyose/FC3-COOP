#include "snapshot_buffer.h"

#include <algorithm>
#include <cmath>

namespace fc3coop {

namespace {
constexpr float kPi = 3.14159265358979323846f;
constexpr float kTwoPi = 6.28318530717958647692f;
} // namespace

void SnapshotBuffer::clear() {
    snaps_.clear();
    has_last_recv_ = false;
    last_recv_ms_ = 0;
    avg_interval_ms_ = 33.3f;
    jitter_ms_ = 5.0f;
    interp_delay_ms_ = 75.0f;
    last_target_ms_ = 0;
}

float SnapshotBuffer::lerp_angle_rad(float a, float b, float t) {
    float diff = b - a;
    while (diff > kPi) diff -= kTwoPi;
    while (diff < -kPi) diff += kTwoPi;
    return a + diff * t;
}

void SnapshotBuffer::push(const PlayerTransformPayload& tf, uint32_t sender_ts_ms, uint64_t recv_local_ms) {
    if (has_last_recv_ && recv_local_ms >= last_recv_ms_) {
        const float dt = static_cast<float>(recv_local_ms - last_recv_ms_);
        if (dt >= 5.0f && dt <= 500.0f) {
            const float dev = std::fabs(dt - avg_interval_ms_);
            avg_interval_ms_ = 0.92f * avg_interval_ms_ + 0.08f * dt;
            jitter_ms_ = 0.90f * jitter_ms_ + 0.10f * dev;
            // Very gentle slew on interp_delay_ms_ so the render clock never jerks
            const float target = std::clamp(avg_interval_ms_ * 1.6f + jitter_ms_ * 2.0f,
                                            kMinInterpDelayMs, kMaxInterpDelayMs);
            interp_delay_ms_ = 0.96f * interp_delay_ms_ + 0.04f * target;
        }
    }
    has_last_recv_ = true;
    last_recv_ms_ = recv_local_ms;

    if (!snaps_.empty() && recv_local_ms < snaps_.back().recv_local_ms) {
        return;
    }

    PlayerSnapshot snap{};
    snap.recv_local_ms = recv_local_ms;
    snap.sender_ts_ms = sender_ts_ms;
    snap.tf = tf;
    snaps_.push_back(snap);

    while (snaps_.size() > kMaxSnapshots) {
        snaps_.pop_front();
    }
}

bool SnapshotBuffer::sample(uint64_t render_local_ms, InterpolatedPlayerState& out) const {
    out = {};
    if (snaps_.empty()) return false;

    const uint64_t delay_u64 = static_cast<uint64_t>(interp_delay_ms_);
    uint64_t target_ms = (render_local_ms > delay_u64) ? (render_local_ms - delay_u64) : 0;

    // Enforce monotonic render timeline (never step backward when interp_delay_ms_ adapts)
    if (last_target_ms_ > 0 && target_ms < last_target_ms_ && (last_target_ms_ - target_ms) < 250) {
        target_ms = last_target_ms_;
    }
    last_target_ms_ = target_ms;

    // Case 1: Only one snapshot or target_ms is older than earliest snapshot
    if (snaps_.size() == 1 || target_ms <= snaps_.front().recv_local_ms) {
        const auto& s = snaps_.front();
        out.valid = true;
        out.pos[0] = s.tf.pos[0];
        out.pos[1] = s.tf.pos[1];
        out.pos[2] = s.tf.pos[2];
        out.vel[0] = s.tf.vel[0];
        out.vel[1] = s.tf.vel[1];
        out.vel[2] = s.tf.vel[2];
        out.angles[0] = s.tf.angles[0];
        out.angles[1] = s.tf.angles[1];
        out.angles[2] = s.tf.angles[2];
        out.horiz_speed = std::sqrt(out.vel[0] * out.vel[0] + out.vel[1] * out.vel[1]);
        out.stance = s.tf.stance;
        out.flags = s.tf.flags;
        out.archetype_id = s.tf.archetype_id;
        out.health = s.tf.health;
        out.weapon_hash = s.tf.weapon_hash;
        return true;
    }

    // Case 2: Target time is between two bracketing snapshots (overshoot-free linear interpolation)
    for (size_t i = 0; i + 1 < snaps_.size(); ++i) {
        const auto& a = snaps_[i];
        const auto& b = snaps_[i + 1];
        if (target_ms >= a.recv_local_ms && target_ms <= b.recv_local_ms) {
            const uint64_t span = b.recv_local_ms - a.recv_local_ms;
            const float t = (span > 0)
                ? std::clamp(static_cast<float>(target_ms - a.recv_local_ms) / static_cast<float>(span), 0.0f, 1.0f)
                : 1.0f;

            const float dx = b.tf.pos[0] - a.tf.pos[0];
            const float dy = b.tf.pos[1] - a.tf.pos[1];
            const float dz = b.tf.pos[2] - a.tf.pos[2];
            const float dist_sq = dx * dx + dy * dy + dz * dz;

            out.valid = true;
            if (dist_sq > kTeleportDistSq) {
                out.teleported = true;
                out.pos[0] = b.tf.pos[0];
                out.pos[1] = b.tf.pos[1];
                out.pos[2] = b.tf.pos[2];
                out.vel[0] = b.tf.vel[0];
                out.vel[1] = b.tf.vel[1];
                out.vel[2] = b.tf.vel[2];
            } else {
                for (int k = 0; k < 3; ++k) {
                    out.pos[k] = a.tf.pos[k] + (b.tf.pos[k] - a.tf.pos[k]) * t;
                    out.vel[k] = a.tf.vel[k] + (b.tf.vel[k] - a.tf.vel[k]) * t;
                }
            }

            out.angles[0] = lerp_angle_rad(a.tf.angles[0], b.tf.angles[0], t);
            out.angles[1] = lerp_angle_rad(a.tf.angles[1], b.tf.angles[1], t);
            out.angles[2] = lerp_angle_rad(a.tf.angles[2], b.tf.angles[2], t);
            out.horiz_speed = std::sqrt(out.vel[0] * out.vel[0] + out.vel[1] * out.vel[1]);
            out.stance = (t < 0.5f) ? a.tf.stance : b.tf.stance;
            out.flags = (t < 0.5f) ? a.tf.flags : b.tf.flags;
            out.archetype_id = b.tf.archetype_id;
            out.health = a.tf.health + (b.tf.health - a.tf.health) * t;
            out.weapon_hash = b.tf.weapon_hash;
            return true;
        }
    }

    // Case 3: Target time is ahead of latest snapshot -> bounded damped extrapolation
    const auto& last = snaps_.back();
    const float ahead_ms = std::min(static_cast<float>(target_ms - last.recv_local_ms), kMaxExtrapMs);
    const float ahead_s = ahead_ms * 0.001f;
    const float damp = 1.0f - 0.5f * (ahead_ms / kMaxExtrapMs);

    out.valid = true;
    out.extrapolating = true;
    out.pos[0] = last.tf.pos[0] + last.tf.vel[0] * ahead_s * damp;
    out.pos[1] = last.tf.pos[1] + last.tf.vel[1] * ahead_s * damp;
    out.pos[2] = last.tf.pos[2] + last.tf.vel[2] * ahead_s * damp;
    out.vel[0] = last.tf.vel[0] * damp;
    out.vel[1] = last.tf.vel[1] * damp;
    out.vel[2] = last.tf.vel[2] * damp;
    out.angles[0] = last.tf.angles[0];
    out.angles[1] = last.tf.angles[1];
    out.angles[2] = last.tf.angles[2];
    out.horiz_speed = std::sqrt(out.vel[0] * out.vel[0] + out.vel[1] * out.vel[1]);
    out.stance = last.tf.stance;
    out.flags = last.tf.flags;
    out.archetype_id = last.tf.archetype_id;
    out.health = last.tf.health;
    out.weapon_hash = last.tf.weapon_hash;
    return true;
}

} // namespace fc3coop
