#include "reliable_channel.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace fc3coop {

void ReliableChannel::reset() {
    next_rel_seq_ = 1;
    next_unrel_seq_ = 1;
    has_remote_rel_ = false;
    remote_rel_ack_ = 0;
    remote_rel_mask_ = 0;
    for (size_t i = 0; i < MAX_COOP_PLAYERS; ++i) {
        has_remote_unrel_[i] = false;
        remote_unrel_latest_[i] = 0;
    }
    ack_dirty_ = false;
    last_rel_recv_ms_ = 0;
    in_flight_.clear();
    has_rtt_ = false;
    srtt_ms_ = 60.0f;
    rttvar_ms_ = 20.0f;
    tx_packets_ = 0;
    rx_packets_ = 0;
    retransmits_ = 0;
    duplicates_dropped_ = 0;
    stale_dropped_ = 0;
    rel_acked_ = 0;
    rel_lost_ = 0;
}

uint16_t ReliableChannel::enqueue_reliable(PacketType type, const void* payload, size_t len, uint64_t now_ms) {
    const uint16_t seq = next_rel_seq_++;
    if (next_rel_seq_ == 0) next_rel_seq_ = 1;

    while (in_flight_.size() >= kMaxInFlight) {
        in_flight_.pop_front();
        ++rel_lost_;
    }

    PendingReliablePacket pkt{};
    pkt.seq = seq;
    pkt.type = type;
    pkt.first_sent_ms = now_ms;
    pkt.last_sent_ms = now_ms;
    pkt.send_count = 1;
    if (payload && len > 0) {
        pkt.payload.resize(len);
        std::memcpy(pkt.payload.data(), payload, len);
    }
    in_flight_.push_back(std::move(pkt));
    ++tx_packets_;
    return seq;
}

uint16_t ReliableChannel::next_unreliable_seq() {
    const uint16_t seq = next_unrel_seq_++;
    if (next_unrel_seq_ == 0) next_unrel_seq_ = 1;
    ++tx_packets_;
    return seq;
}

void ReliableChannel::write_ack_fields(PacketHeader& hdr) const {
    hdr.ack = has_remote_rel_ ? remote_rel_ack_ : 0;
    hdr.ack_bits = has_remote_rel_ ? static_cast<uint32_t>(remote_rel_mask_ & 0xFFFFFFFFULL) : 0;
}

void ReliableChannel::record_rtt_sample(float sample_ms) {
    if (sample_ms < 0.0f || sample_ms > 5000.0f) return;
    if (!has_rtt_) {
        has_rtt_ = true;
        srtt_ms_ = sample_ms;
        rttvar_ms_ = sample_ms * 0.5f;
    } else {
        const float err = std::fabs(srtt_ms_ - sample_ms);
        rttvar_ms_ = 0.75f * rttvar_ms_ + 0.25f * err;
        srtt_ms_ = 0.875f * srtt_ms_ + 0.125f * sample_ms;
    }
}

void ReliableChannel::ack_reliable_seq(uint16_t seq, uint64_t now_ms) {
    for (auto it = in_flight_.begin(); it != in_flight_.end(); ++it) {
        if (it->seq == seq) {
            if (it->send_count == 1 && now_ms >= it->first_sent_ms) {
                record_rtt_sample(static_cast<float>(now_ms - it->first_sent_ms));
            }
            in_flight_.erase(it);
            ++rel_acked_;
            return;
        }
    }
}

bool ReliableChannel::mark_reliable_received(uint16_t seq) {
    if (!has_remote_rel_) {
        has_remote_rel_ = true;
        remote_rel_ack_ = seq;
        remote_rel_mask_ = 0;
        return true;
    }

    const int16_t diff = seq_diff(seq, remote_rel_ack_);
    if (diff == 0) {
        return false; // Duplicate of latest
    }
    if (diff > 0) {
        const uint32_t shift = static_cast<uint32_t>(diff);
        if (shift >= 64) {
            remote_rel_mask_ = 0;
        } else {
            remote_rel_mask_ = (remote_rel_mask_ << shift) | (1ULL << (shift - 1));
        }
        remote_rel_ack_ = seq;
        return true;
    }

    // Older than remote_rel_ack_
    const uint32_t age = static_cast<uint32_t>(-diff);
    if (age > 64) {
        return false; // Too old / outside dedup window
    }
    const uint64_t bit = 1ULL << (age - 1);
    if (remote_rel_mask_ & bit) {
        return false; // Already received (duplicate)
    }
    remote_rel_mask_ |= bit;
    return true;
}

bool ReliableChannel::on_packet_received(const PacketHeader& hdr, uint64_t now_ms) {
    ++rx_packets_;

    // Process piggybacked ACKs from remote peer
    if (hdr.ack != 0) {
        ack_reliable_seq(hdr.ack, now_ms);
        for (uint32_t i = 0; i < 32; ++i) {
            if (hdr.ack_bits & (1u << i)) {
                const uint16_t prev_seq = static_cast<uint16_t>(hdr.ack - 1u - i);
                if (prev_seq != 0) {
                    ack_reliable_seq(prev_seq, now_ms);
                }
            }
        }
    }

    if (hdr.flags & PKT_FLAG_ACK_ONLY) {
        return false;
    }

    if (hdr.flags & PKT_FLAG_RELIABLE) {
        ack_dirty_ = true;
        last_rel_recv_ms_ = now_ms;
        if (!mark_reliable_received(hdr.seq)) {
            ++duplicates_dropped_;
            return false;
        }
        return true;
    }

    // Unreliable sequenced packet: accept only if strictly newer per sender_slot (or first seen)
    if (hdr.type == static_cast<uint8_t>(PacketType::PlayerTransform)) {
        const size_t idx = (hdr.sender_slot < MAX_COOP_PLAYERS) ? hdr.sender_slot : 0;
        if (has_remote_unrel_[idx] && !seq_more_recent(hdr.seq, remote_unrel_latest_[idx])) {
            ++stale_dropped_;
            return false;
        }
        has_remote_unrel_[idx] = true;
        remote_unrel_latest_[idx] = hdr.seq;
    }
    return true;
}

uint64_t ReliableChannel::current_rto_ms() const {
    const float rto = srtt_ms_ + 4.0f * std::max(rttvar_ms_, 10.0f);
    const uint64_t rto_u64 = static_cast<uint64_t>(rto);
    return std::clamp(rto_u64, kMinRtoMs, kMaxRtoMs);
}

void ReliableChannel::collect_retransmits(uint64_t now_ms, std::vector<PendingReliablePacket>& out) {
    out.clear();
    const uint64_t base_rto = current_rto_ms();

    for (auto it = in_flight_.begin(); it != in_flight_.end(); ) {
        const uint32_t backoff_shift = std::min<uint32_t>(it->send_count - 1, 3);
        const uint64_t rto = std::min<uint64_t>(base_rto << backoff_shift, kMaxRtoMs);
        if (now_ms >= it->last_sent_ms && (now_ms - it->last_sent_ms) >= rto) {
            if (it->send_count >= kMaxRetransmits) {
                it = in_flight_.erase(it);
                ++rel_lost_;
                continue;
            }
            it->last_sent_ms = now_ms;
            ++it->send_count;
            ++retransmits_;
            ++tx_packets_;
            out.push_back(*it);
        }
        ++it;
    }
}

bool ReliableChannel::needs_ack_flush(uint64_t now_ms) const {
    return ack_dirty_ && (now_ms >= last_rel_recv_ms_) && ((now_ms - last_rel_recv_ms_) >= 15);
}

NetworkMetrics ReliableChannel::metrics() const {
    NetworkMetrics m{};
    m.rtt_ms = has_rtt_ ? srtt_ms_ : 0.0f;
    m.jitter_ms = has_rtt_ ? rttvar_ms_ : 0.0f;
    const uint32_t total_rel = rel_acked_ + retransmits_ + rel_lost_;
    m.packet_loss_pct = (total_rel > 0)
        ? (100.0f * static_cast<float>(retransmits_ + rel_lost_) / static_cast<float>(total_rel))
        : 0.0f;
    m.tx_packets = tx_packets_;
    m.rx_packets = rx_packets_;
    m.retransmits = retransmits_;
    m.duplicates_dropped = duplicates_dropped_;
    m.stale_dropped = stale_dropped_;
    m.reliable_in_flight = static_cast<uint32_t>(in_flight_.size());
    return m;
}

} // namespace fc3coop
