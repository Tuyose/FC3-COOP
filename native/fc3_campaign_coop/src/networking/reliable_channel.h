#pragma once
#include "protocol.h"
#include <cstdint>
#include <deque>
#include <vector>

namespace fc3coop {

struct PendingReliablePacket {
    uint16_t seq = 0;
    PacketType type = PacketType::Heartbeat;
    uint64_t first_sent_ms = 0;
    uint64_t last_sent_ms = 0;
    uint32_t send_count = 0;
    std::vector<uint8_t> payload;
};

// Per-peer dual-channel reliability & telemetry engine:
// - Selective-ACK reliable delivery (16-bit seq + 32-bit ack_bits window)
// - Jacobson/Karels SRTT + RTTVAR -> adaptive retransmission timeout (RTO)
// - 64-seq receive deduplication window for reliable packets
// - Monotonic staleness filter for unreliable sequenced packets
class ReliableChannel {
public:
    static constexpr size_t kMaxInFlight = 64;
    static constexpr uint32_t kMaxRetransmits = 12;
    static constexpr uint64_t kMinRtoMs = 80;
    static constexpr uint64_t kMaxRtoMs = 1500;

    void reset();

    // Allocate next reliable sequence and record packet for retransmission until ACKed.
    uint16_t enqueue_reliable(PacketType type, const void* payload, size_t len, uint64_t now_ms);

    // Allocate next unreliable sequence number.
    uint16_t next_unreliable_seq();

    // Populate ack and ack_bits fields on an outgoing packet header.
    void write_ack_fields(PacketHeader& hdr) const;

    // Process an incoming packet header:
    // - Updates ACK state, RTT/jitter, and loss metrics from hdr.ack / hdr.ack_bits.
    // - Returns true if this packet should be delivered to application logic,
    //   or false if it is a duplicate reliable packet or stale out-of-order unreliable packet.
    bool on_packet_received(const PacketHeader& hdr, uint64_t now_ms);

    // Collect reliable packets whose RTO has expired and need retransmission.
    // Updates their last_sent_ms and send_count. Drops packets exceeding kMaxRetransmits.
    void collect_retransmits(uint64_t now_ms, std::vector<PendingReliablePacket>& out);

    // Returns true if we received a reliable packet and haven't piggybacked an ACK yet.
    bool needs_ack_flush(uint64_t now_ms) const;
    void mark_ack_sent() { ack_dirty_ = false; }

    uint64_t current_rto_ms() const;
    NetworkMetrics metrics() const;
    size_t in_flight_count() const { return in_flight_.size(); }

    void record_rtt_sample(float sample_ms);

private:
    void ack_reliable_seq(uint16_t seq, uint64_t now_ms);
    bool mark_reliable_received(uint16_t seq);

    uint16_t next_rel_seq_ = 1;
    uint16_t next_unrel_seq_ = 1;

    bool has_remote_rel_ = false;
    uint16_t remote_rel_ack_ = 0;
    uint64_t remote_rel_mask_ = 0; // Bit i (0..63) => (remote_rel_ack_ - 1 - i) received

    bool has_remote_unrel_[MAX_COOP_PLAYERS] = {};
    uint16_t remote_unrel_latest_[MAX_COOP_PLAYERS] = {};

    bool ack_dirty_ = false;
    uint64_t last_rel_recv_ms_ = 0;

    std::deque<PendingReliablePacket> in_flight_;

    // RTT / jitter (Jacobson/Karels)
    bool has_rtt_ = false;
    float srtt_ms_ = 60.0f;
    float rttvar_ms_ = 20.0f;

    // Telemetry counters
    uint32_t tx_packets_ = 0;
    uint32_t rx_packets_ = 0;
    uint32_t retransmits_ = 0;
    uint32_t duplicates_dropped_ = 0;
    uint32_t stale_dropped_ = 0;
    uint32_t rel_acked_ = 0;
    uint32_t rel_lost_ = 0;
};

} // namespace fc3coop
