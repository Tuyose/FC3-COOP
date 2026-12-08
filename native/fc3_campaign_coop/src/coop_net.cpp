#include "coop_net.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <cmath>
#include <cstring>

namespace fc3coop {

namespace {
uint8_t popcount_u8(uint8_t v) {
    uint8_t c = 0;
    while (v) {
        c += (v & 1u);
        v >>= 1;
    }
    return c;
}
} // namespace

CoopNet::~CoopNet() {
    stop();
}

bool CoopNet::start(const Config& cfg, uint16_t client_bind_port) {
    if (running_.load()) return true;
    cfg_ = cfg;
    welcome_ok_.store(cfg.is_host);
    welcome_status_.store(static_cast<uint8_t>(WelcomeStatus::Ok));

    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        log_msg("[CoopNet] WSAStartup failed: %d", WSAGetLastError());
        return false;
    }

    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) {
        log_msg("[CoopNet] socket() failed: %d", WSAGetLastError());
        WSACleanup();
        return false;
    }

    constexpr DWORD SIO_UDP_CONNRESET_CODE = _WSAIOW(IOC_VENDOR, 12);
    BOOL new_behavior = FALSE;
    DWORD bytes_returned = 0;
    WSAIoctl(s, SIO_UDP_CONNRESET_CODE, &new_behavior, sizeof(new_behavior),
             nullptr, 0, &bytes_returned, nullptr, nullptr);

    u_long nonblock = 1;
    ioctlsocket(s, FIONBIO, &nonblock);

    sockaddr_in bind_addr{};
    bind_addr.sin_family = AF_INET;
    bind_addr.sin_addr.s_addr = INADDR_ANY;
    const uint16_t req_port = cfg_.is_host ? cfg_.sync_port : client_bind_port;
    bind_addr.sin_port = htons(req_port);

    if (bind(s, reinterpret_cast<sockaddr*>(&bind_addr), sizeof(bind_addr)) == SOCKET_ERROR) {
        log_msg("[CoopNet] bind() failed on UDP port %u: %d", req_port, WSAGetLastError());
        closesocket(s);
        WSACleanup();
        return false;
    }

    sockaddr_in actual{};
    int actual_len = sizeof(actual);
    if (getsockname(s, reinterpret_cast<sockaddr*>(&actual), &actual_len) == 0) {
        bound_port_ = ntohs(actual.sin_port);
    } else {
        bound_port_ = req_port;
    }

    in_addr haddr{};
    if (inet_pton(AF_INET, cfg_.host_ip.c_str(), &haddr) == 1) {
        host_addr_ipv4_ = haddr.s_addr;
    } else {
        host_addr_ipv4_ = htonl(INADDR_LOOPBACK);
    }

    client_nonce_ = static_cast<uint32_t>(GetTickCount64() ^ (reinterpret_cast<uintptr_t>(this) >> 4) ^ GetCurrentProcessId());
    if (client_nonce_ == 0) client_nonce_ = 1;
    sock_ = static_cast<uintptr_t>(s);
    local_slot_.store(cfg_.is_host ? 0 : 0xFFu);

    {
        std::lock_guard<std::mutex> lock(mtx_);
        std::memset(peers_, 0, sizeof(peers_));
        std::memset(player_states_, 0, sizeof(player_states_));
        for (size_t i = 0; i < MAX_COOP_PLAYERS; ++i) {
            peers_[i].slot = static_cast<uint8_t>(i);
            peers_[i].archetype_id = static_cast<uint8_t>(i);
            peer_channels_[i].reset();
            snapshots_[i].clear();
        }
        cutscene_vote_mask_ = 0;
        cutscene_vote_seq_id_ = 0;
        cutscene_skip_pending_ = false;
        cutscene_skip_voters_ = 0;
        cutscene_skip_required_ = 0;
        downed_mask_ = 0;
        pending_revive_received_ = false;
        pending_team_wipe_ = false;
        pending_combat_.clear();
        pending_spawns_.clear();
        pending_missions_.clear();
        pending_world_progress_.clear();
        pending_world_entities_.clear();
        has_pending_world_time_ = false;
        pending_vehicles_.clear();
        has_pending_npc_snapshot_ = false;
        pending_npc_entries_.clear();
        has_host_world_time_ = false;
        has_host_mission_state_ = false;
        host_world_progress_.clear();
        host_dead_entities_.clear();
        host_dynamic_spawns_.clear();
        seen_mission_events_.clear();

        if (cfg_.is_host) {
            peers_[0].active = true;
            peers_[0].last_seen_ms = GetTickCount64();
            std::strncpy(peers_[0].name, cfg_.player_name.c_str(), sizeof(peers_[0].name) - 1);
            player_states_[0].active = true;
            std::strncpy(player_states_[0].name, cfg_.player_name.c_str(), sizeof(player_states_[0].name) - 1);
        }
    }

    running_.store(true);
    thread_ = std::thread(&CoopNet::pump_loop, this);
    log_msg("[CoopNet] Started v2.0 (%s, proto=v%u, bound_port=%u, host=%s:%u, max_players=%u, loopback=%d)",
            cfg_.is_host ? "HOST" : "GUEST",
            COOP_PROTO_VER,
            bound_port_,
            cfg_.host_ip.c_str(),
            cfg_.sync_port,
            cfg_.max_players,
            cfg_.loopback_mode ? 1 : 0);
    return true;
}

void CoopNet::stop() {
    if (!running_.exchange(false)) return;

    // Best-effort clean Disconnect notification so peers remove our body immediately
    if (sock_ != ~static_cast<uintptr_t>(0)) {
        DisconnectPayload dp{};
        dp.slot = local_slot_.load();
        dp.reason = 0;
        std::vector<OutgoingDatagram> bye;
        const uint64_t now = GetTickCount64();
        {
            std::lock_guard<std::mutex> lock(mtx_);
            if (cfg_.is_host) {
                for (size_t i = 1; i < MAX_COOP_PLAYERS; ++i) {
                    if (peers_[i].active && peers_[i].addr_ipv4 != 0) {
                        bye.push_back(build_datagram_locked(
                            peers_[i].addr_ipv4, peers_[i].port, &peer_channels_[i],
                            COOP_PROTO_VER, 0, PacketType::Disconnect, PKT_FLAG_NONE, 0,
                            &dp, sizeof(dp), now));
                    }
                }
            } else if (welcome_ok_.load()) {
                bye.push_back(build_datagram_locked(
                    host_addr_ipv4_, cfg_.sync_port, &peer_channels_[0],
                    COOP_PROTO_VER, local_slot_.load(), PacketType::Disconnect, PKT_FLAG_NONE, 0,
                    &dp, sizeof(dp), now));
            }
        }
        send_datagrams(bye);
    }

    if (thread_.joinable()) {
        thread_.join();
    }
    if (sock_ != ~static_cast<uintptr_t>(0)) {
        closesocket(static_cast<SOCKET>(sock_));
        sock_ = ~static_cast<uintptr_t>(0);
    }
    WSACleanup();
    log_msg("[CoopNet] Stopped.");
}

size_t CoopNet::connected_peer_count() const {
    std::lock_guard<std::mutex> lock(mtx_);
    size_t count = 0;
    for (size_t i = 0; i < MAX_COOP_PLAYERS; ++i) {
        if (peers_[i].active) ++count;
    }
    return count;
}

void CoopNet::set_callback(PacketCallback cb) {
    std::lock_guard<std::mutex> lock(mtx_);
    callback_ = std::move(cb);
}

void CoopNet::fill_roster_locked(RosterSlotWire out[MAX_COOP_PLAYERS]) const {
    for (size_t i = 0; i < MAX_COOP_PLAYERS; ++i) {
        out[i].slot = static_cast<uint8_t>(i);
        out[i].active = peers_[i].active ? 1 : 0;
        out[i].archetype_id = peers_[i].archetype_id;
        std::memset(out[i].name, 0, sizeof(out[i].name));
        std::strncpy(out[i].name, peers_[i].name, sizeof(out[i].name) - 1);
    }
}

CoopNet::OutgoingDatagram CoopNet::build_datagram_locked(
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
    uint64_t now) {
    OutgoingDatagram dg{};
    if (len > MAX_PACKET_PAYLOAD || ip == 0 || port == 0) return dg;

    PacketHeader hdr{};
    hdr.magic = COOP_MAGIC;
    hdr.version = proto_ver;
    hdr.type = static_cast<uint8_t>(type);
    hdr.flags = flags;
    hdr.sender_slot = sender_slot;
    hdr.reserved = 0;
    hdr.payload_len = static_cast<uint16_t>(len);
    hdr.timestamp_ms = static_cast<uint32_t>(now & 0xFFFFFFFFULL);

    if (ch) {
        if (explicit_seq != 0) {
            hdr.seq = explicit_seq;
        } else if (flags & PKT_FLAG_RELIABLE) {
            hdr.seq = ch->enqueue_reliable(type, payload, len, now);
        } else {
            hdr.seq = ch->next_unreliable_seq();
        }
        ch->write_ack_fields(hdr);
        ch->mark_ack_sent();
    } else {
        hdr.seq = explicit_seq;
        hdr.ack = 0;
        hdr.ack_bits = 0;
    }

    dg.ip = ip;
    dg.port = port;
    dg.bytes.resize(sizeof(hdr) + len);
    std::memcpy(dg.bytes.data(), &hdr, sizeof(hdr));
    if (payload && len > 0) {
        std::memcpy(dg.bytes.data() + sizeof(hdr), payload, len);
    }
    return dg;
}

void CoopNet::send_datagram(const OutgoingDatagram& dg) {
    if (sock_ == ~static_cast<uintptr_t>(0) || dg.bytes.empty() || dg.ip == 0 || dg.port == 0) return;
    sockaddr_in dst{};
    dst.sin_family = AF_INET;
    dst.sin_addr.s_addr = dg.ip;
    dst.sin_port = htons(dg.port);

    sendto(static_cast<SOCKET>(sock_),
           reinterpret_cast<const char*>(dg.bytes.data()),
           static_cast<int>(dg.bytes.size()),
           0,
           reinterpret_cast<const sockaddr*>(&dst),
           sizeof(dst));
}

void CoopNet::send_datagrams(const std::vector<OutgoingDatagram>& list) {
    for (const auto& dg : list) {
        send_datagram(dg);
    }
}

void CoopNet::send_unreliable_to_all(PacketType type, const void* payload, size_t len) {
    if (!running_.load()) return;
    const uint64_t now = GetTickCount64();
    std::vector<OutgoingDatagram> out;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        if (cfg_.is_host) {
            for (size_t i = 1; i < MAX_COOP_PLAYERS; ++i) {
                if (peers_[i].active && peers_[i].addr_ipv4 != 0) {
                    out.push_back(build_datagram_locked(
                        peers_[i].addr_ipv4, peers_[i].port, &peer_channels_[i],
                        COOP_PROTO_VER, 0, type, PKT_FLAG_NONE, 0, payload, len, now));
                }
            }
        } else {
            out.push_back(build_datagram_locked(
                host_addr_ipv4_, cfg_.sync_port, &peer_channels_[0],
                COOP_PROTO_VER, local_slot_.load(), type, PKT_FLAG_NONE, 0, payload, len, now));
        }
    }
    send_datagrams(out);
}

void CoopNet::send_reliable_to_all(PacketType type, const void* payload, size_t len) {
    if (!running_.load()) return;
    const uint64_t now = GetTickCount64();
    std::vector<OutgoingDatagram> out;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        if (cfg_.is_host) {
            for (size_t i = 1; i < MAX_COOP_PLAYERS; ++i) {
                if (peers_[i].active && peers_[i].addr_ipv4 != 0) {
                    out.push_back(build_datagram_locked(
                        peers_[i].addr_ipv4, peers_[i].port, &peer_channels_[i],
                        COOP_PROTO_VER, 0, type, PKT_FLAG_RELIABLE, 0, payload, len, now));
                }
            }
        } else if (welcome_ok_.load()) {
            out.push_back(build_datagram_locked(
                host_addr_ipv4_, cfg_.sync_port, &peer_channels_[0],
                COOP_PROTO_VER, local_slot_.load(), type, PKT_FLAG_RELIABLE, 0, payload, len, now));
        }
    }
    send_datagrams(out);
}

void CoopNet::queue_roster_broadcast_locked(uint64_t now, std::vector<OutgoingDatagram>& out) {
    if (!cfg_.is_host) return;
    RosterPayload rp{};
    fill_roster_locked(rp.roster);
    for (size_t i = 1; i < MAX_COOP_PLAYERS; ++i) {
        if (peers_[i].active && peers_[i].addr_ipv4 != 0) {
            out.push_back(build_datagram_locked(
                peers_[i].addr_ipv4, peers_[i].port, &peer_channels_[i],
                COOP_PROTO_VER, 0, PacketType::Roster, PKT_FLAG_RELIABLE, 0, &rp, sizeof(rp), now));
        }
    }
}

void CoopNet::queue_rejoin_catchup_locked(uint8_t slot, uint64_t now, std::vector<OutgoingDatagram>& out) {
    if (!cfg_.is_host || slot < 1 || slot >= MAX_COOP_PLAYERS) return;
    const auto& peer = peers_[slot];
    if (!peer.active || peer.addr_ipv4 == 0) return;
    ReliableChannel* ch = &peer_channels_[slot];

    if (has_host_world_time_) {
        out.push_back(build_datagram_locked(
            peer.addr_ipv4, peer.port, ch, COOP_PROTO_VER, 0,
            PacketType::WorldTime, PKT_FLAG_RELIABLE, 0, &host_world_time_, sizeof(host_world_time_), now));
    }
    if (has_host_mission_state_) {
        out.push_back(build_datagram_locked(
            peer.addr_ipv4, peer.port, ch, COOP_PROTO_VER, 0,
            PacketType::MissionState, PKT_FLAG_RELIABLE, 0, &host_mission_state_, sizeof(host_mission_state_), now));
    }
    for (const auto& wp : host_world_progress_) {
        out.push_back(build_datagram_locked(
            peer.addr_ipv4, peer.port, ch, COOP_PROTO_VER, 0,
            PacketType::WorldProgress, PKT_FLAG_RELIABLE, 0, &wp, sizeof(wp), now));
    }
    if (player_states_[0].active && (player_states_[0].transform.flags & PTF_LOADED)) {
        TetherPayload tp{};
        tp.x = player_states_[0].transform.pos[0];
        tp.y = player_states_[0].transform.pos[1];
        tp.z = player_states_[0].transform.pos[2];
        tp.yaw = player_states_[0].transform.angles[2];
        out.push_back(build_datagram_locked(
            peer.addr_ipv4, peer.port, ch, COOP_PROTO_VER, 0,
            PacketType::TetherPos, PKT_FLAG_RELIABLE, 0, &tp, sizeof(tp), now));
    }
    for (uint64_t dead_id : host_dead_entities_) {
        EntityDeathPayload dp{dead_id, 0};
        out.push_back(build_datagram_locked(
            peer.addr_ipv4, peer.port, ch, COOP_PROTO_VER, 0,
            PacketType::EntityDeath, PKT_FLAG_RELIABLE, 0, &dp, sizeof(dp), now));
    }
    for (const auto& sp : host_dynamic_spawns_) {
        out.push_back(build_datagram_locked(
            peer.addr_ipv4, peer.port, ch, COOP_PROTO_VER, 0,
            PacketType::EntitySpawn, PKT_FLAG_RELIABLE, 0, &sp, sizeof(sp), now));
    }
}

void CoopNet::publish_local_transform(PlayerTransformPayload tf) {
    const uint8_t slot = local_slot_.load();
    if (!cfg_.is_host && (!welcome_ok_.load() || slot >= MAX_COOP_PLAYERS)) {
        return;
    }
    tf.slot = cfg_.is_host ? 0 : slot;
    tf.archetype_id = tf.slot;

    {
        std::lock_guard<std::mutex> lock(mtx_);
        player_states_[tf.slot].active = true;
        player_states_[tf.slot].last_update_ms = GetTickCount64();
        player_states_[tf.slot].transform = tf;
        std::strncpy(player_states_[tf.slot].name, cfg_.player_name.c_str(), sizeof(player_states_[tf.slot].name) - 1);
    }

    send_unreliable_to_all(PacketType::PlayerTransform, &tf, sizeof(tf));
}

bool CoopNet::get_player_state(uint8_t slot, RemotePlayerState& out) const {
    if (slot >= MAX_COOP_PLAYERS) return false;
    std::lock_guard<std::mutex> lock(mtx_);
    out = player_states_[slot];
    return out.active;
}

bool CoopNet::sample_interpolated_player(uint8_t slot, uint64_t now_ms, InterpolatedPlayerState& out) const {
    if (slot >= MAX_COOP_PLAYERS) return false;
    std::lock_guard<std::mutex> lock(mtx_);
    if (!player_states_[slot].active) return false;
    if ((now_ms > player_states_[slot].last_update_ms) &&
        (now_ms - player_states_[slot].last_update_ms) > PEER_TIMEOUT_MS) {
        return false;
    }
    return snapshots_[slot].sample(now_ms, out);
}

void CoopNet::publish_vehicle_state(const VehicleStatePayload& vs) {
    send_unreliable_to_all(PacketType::VehicleState, &vs, sizeof(vs));
}

bool CoopNet::consume_vehicle_state(VehicleStatePayload& out) {
    std::lock_guard<std::mutex> lock(mtx_);
    if (pending_vehicles_.empty()) return false;
    out = pending_vehicles_.front();
    pending_vehicles_.erase(pending_vehicles_.begin());
    return true;
}

void CoopNet::publish_npc_snapshot(const NpcSnapshotPayload& ns) {
    if (!cfg_.is_host) return;
    const size_t n = (ns.count > MAX_NPC_SNAPSHOT_ENTRIES) ? MAX_NPC_SNAPSHOT_ENTRIES : ns.count;
    const size_t wire_len = sizeof(uint8_t) + n * sizeof(NpcEntryWire);
    send_unreliable_to_all(PacketType::NpcSnapshot, &ns, wire_len);
}

bool CoopNet::consume_npc_snapshot(NpcSnapshotPayload& out) {
    std::lock_guard<std::mutex> lock(mtx_);
    if (!has_pending_npc_snapshot_) return false;
    has_pending_npc_snapshot_ = false;
    out = pending_npc_snapshot_;
    return true;
}

bool CoopNet::consume_npc_entry(NpcEntryWire& out) {
    std::lock_guard<std::mutex> lock(mtx_);
    if (pending_npc_entries_.empty()) return false;
    out = pending_npc_entries_.front();
    pending_npc_entries_.erase(pending_npc_entries_.begin());
    return true;
}

void CoopNet::broadcast_tether(const TetherPayload& pos) {
    send_reliable_to_all(PacketType::TetherPos, &pos, sizeof(pos));
}

void CoopNet::broadcast_cutscene(const CutscenePayload& cs) {
    send_reliable_to_all(PacketType::CutsceneCtrl, &cs, sizeof(cs));
}

void CoopNet::broadcast_mission(const MissionStatePayload& ms_in) {
    MissionStatePayload ms = ms_in;
    if (ms.event_id == 0) {
        ms.event_id = next_mission_event_id_.fetch_add(1);
    }
    if (cfg_.is_host) {
        std::lock_guard<std::mutex> lock(mtx_);
        host_mission_state_ = ms;
        has_host_mission_state_ = true;
        seen_mission_events_.insert(ms.event_id);
    }
    send_reliable_to_all(PacketType::MissionState, &ms, sizeof(ms));
}

bool CoopNet::consume_mission_event(MissionStatePayload& out) {
    std::lock_guard<std::mutex> lock(mtx_);
    if (pending_missions_.empty()) return false;
    out = pending_missions_.front();
    pending_missions_.erase(pending_missions_.begin());
    return true;
}

void CoopNet::broadcast_world_progress(const WorldProgressPayload& wp) {
    if (cfg_.is_host) {
        std::lock_guard<std::mutex> lock(mtx_);
        bool found = false;
        for (auto& existing : host_world_progress_) {
            if (existing.kind == wp.kind && existing.item_hash == wp.item_hash) {
                existing.value = wp.value;
                found = true;
                break;
            }
        }
        if (!found && host_world_progress_.size() < 256) {
            host_world_progress_.push_back(wp);
        }
    }
    send_reliable_to_all(PacketType::WorldProgress, &wp, sizeof(wp));
}

bool CoopNet::consume_world_progress(WorldProgressPayload& out) {
    std::lock_guard<std::mutex> lock(mtx_);
    if (pending_world_progress_.empty()) return false;
    out = pending_world_progress_.front();
    pending_world_progress_.erase(pending_world_progress_.begin());
    return true;
}

void CoopNet::broadcast_world_entity_state(const WorldEntityStatePayload& we) {
    send_reliable_to_all(PacketType::WorldEntityState, &we, sizeof(we));
}

bool CoopNet::consume_world_entity_state(WorldEntityStatePayload& out) {
    std::lock_guard<std::mutex> lock(mtx_);
    if (pending_world_entities_.empty()) return false;
    out = pending_world_entities_.front();
    pending_world_entities_.erase(pending_world_entities_.begin());
    return true;
}

uint8_t CoopNet::connected_real_mask_locked() const {
    uint8_t mask = 0;
    if (cfg_.is_host) {
        mask |= 1u;
        for (size_t i = 1; i < MAX_COOP_PLAYERS; ++i) {
            if (peers_[i].active && peers_[i].addr_ipv4 != 0) {
                mask |= static_cast<uint8_t>(1u << i);
            }
        }
    } else {
        for (size_t i = 0; i < MAX_COOP_PLAYERS; ++i) {
            if (peers_[i].active) {
                mask |= static_cast<uint8_t>(1u << i);
            }
        }
    }
    return mask;
}

bool CoopNet::evaluate_cutscene_consensus_locked(uint32_t seq_id, CutsceneSkipExecPayload& out_exec) {
    const uint8_t req_mask = connected_real_mask_locked();
    const uint8_t valid_votes = static_cast<uint8_t>(cutscene_vote_mask_ & req_mask);
    const uint8_t voted_n = popcount_u8(valid_votes);
    const uint8_t req_n = popcount_u8(req_mask);
    if (req_n > 0 && valid_votes == req_mask) {
        cutscene_vote_mask_ = 0;
        cutscene_skip_pending_ = true;
        cutscene_skip_voters_ = voted_n;
        cutscene_skip_required_ = req_n;
        out_exec.cutscene_seq_id = seq_id;
        out_exec.voters = voted_n;
        out_exec.required = req_n;
        return true;
    }
    return false;
}

void CoopNet::cast_cutscene_skip_vote(uint32_t cutscene_seq_id) {
    if (!running_.load()) return;
    if (cfg_.is_host) {
        bool consensus = false;
        CutsceneSkipExecPayload exec{};
        uint8_t voted = 0, required = 0;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            if (cutscene_seq_id != 0 && cutscene_seq_id != cutscene_vote_seq_id_) {
                cutscene_vote_seq_id_ = cutscene_seq_id;
                cutscene_vote_mask_ = 0;
            }
            cutscene_vote_mask_ |= 1u;
            const uint8_t req_mask = connected_real_mask_locked();
            voted = popcount_u8(static_cast<uint8_t>(cutscene_vote_mask_ & req_mask));
            required = popcount_u8(req_mask);
            consensus = evaluate_cutscene_consensus_locked(cutscene_vote_seq_id_, exec);
        }
        if (consensus) {
            log_msg("[CoopNet] Cutscene skip consensus reached (%u/%u players voted) -> broadcasting skip!",
                    exec.voters, exec.required);
            send_reliable_to_all(PacketType::CutsceneSkipExec, &exec, sizeof(exec));
        } else {
            log_msg("[CoopNet] Cutscene skip vote recorded (%u/%u voted; waiting for other players).",
                    voted, required);
        }
    } else {
        if (!welcome_ok_.load()) return;
        CutsceneVotePayload vp{};
        vp.slot = local_slot_.load();
        vp.cutscene_seq_id = cutscene_seq_id;
        vp.voted = 1;
        send_reliable_to_all(PacketType::CutsceneVote, &vp, sizeof(vp));
        log_msg("[CoopNet] Sent reliable cutscene skip vote to Host (slot=%u).", vp.slot);
    }
}

void CoopNet::reset_cutscene_votes() {
    std::lock_guard<std::mutex> lock(mtx_);
    cutscene_vote_mask_ = 0;
}

bool CoopNet::consume_cutscene_skip_exec(uint8_t* out_voters, uint8_t* out_required) {
    std::lock_guard<std::mutex> lock(mtx_);
    if (!cutscene_skip_pending_) return false;
    cutscene_skip_pending_ = false;
    if (out_voters) *out_voters = cutscene_skip_voters_;
    if (out_required) *out_required = cutscene_skip_required_;
    return true;
}

void CoopNet::get_cutscene_vote_status(uint8_t& out_voted, uint8_t& out_required) const {
    std::lock_guard<std::mutex> lock(mtx_);
    const uint8_t req_mask = connected_real_mask_locked();
    out_voted = popcount_u8(static_cast<uint8_t>(cutscene_vote_mask_ & req_mask));
    out_required = popcount_u8(req_mask);
}

void CoopNet::set_local_downed(bool downed) {
    if (!running_.load()) return;
    const uint8_t my_slot = local_slot_.load();
    if (!cfg_.is_host && (!welcome_ok_.load() || my_slot >= MAX_COOP_PLAYERS)) return;
    bool trigger_wipe = false;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        if (downed) {
            downed_mask_ |= static_cast<uint8_t>(1u << (my_slot & 3u));
        } else {
            downed_mask_ &= static_cast<uint8_t>(~(1u << (my_slot & 3u)));
        }
        if (cfg_.is_host && downed) {
            const uint8_t req = connected_real_mask_locked();
            if (req != 0 && (downed_mask_ & req) == req) {
                downed_mask_ = 0;
                pending_team_wipe_ = true;
                trigger_wipe = true;
            }
        }
    }
    ActionReqPayload req{};
    req.kind = 5;
    req.instigator_slot = my_slot;
    req.target_net_id = my_slot;
    req.value = downed ? 1.0f : 0.0f;
    send_reliable_to_all(PacketType::ActionReq, &req, sizeof(req));
    if (trigger_wipe) {
        log_msg("[CoopNet] ALL connected players downed -> Team Wipe! Broadcasting normal respawn.");
        ActionReqPayload wipe{};
        wipe.kind = 7;
        wipe.instigator_slot = 0;
        send_reliable_to_all(PacketType::ActionReq, &wipe, sizeof(wipe));
    }
}

void CoopNet::send_revive(uint8_t target_slot) {
    if (!running_.load() || target_slot >= MAX_COOP_PLAYERS) return;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        downed_mask_ &= static_cast<uint8_t>(~(1u << (target_slot & 3u)));
    }
    ActionReqPayload req{};
    req.kind = 6;
    req.instigator_slot = local_slot_.load();
    req.target_net_id = target_slot;
    req.value = 60.0f;
    send_reliable_to_all(PacketType::ActionReq, &req, sizeof(req));
    log_msg("[CoopNet] Sent reliable Revive for slot %u.", target_slot);
}

bool CoopNet::is_slot_downed(uint8_t slot) const {
    if (slot >= MAX_COOP_PLAYERS) return false;
    std::lock_guard<std::mutex> lock(mtx_);
    return (downed_mask_ & static_cast<uint8_t>(1u << slot)) != 0;
}

bool CoopNet::consume_revive_received() {
    std::lock_guard<std::mutex> lock(mtx_);
    if (!pending_revive_received_) return false;
    pending_revive_received_ = false;
    return true;
}

bool CoopNet::consume_team_wipe() {
    std::lock_guard<std::mutex> lock(mtx_);
    if (!pending_team_wipe_) return false;
    pending_team_wipe_ = false;
    return true;
}

void CoopNet::send_action_req(uint8_t kind, uint64_t target_net_id, float value) {
    if (!running_.load() || target_net_id == 0 || target_net_id == INVALID_ENTITY_ID) return;
    ActionReqPayload req{};
    req.kind = kind;
    req.instigator_slot = local_slot_.load();
    req.target_net_id = target_net_id;
    req.value = value;
    if (cfg_.is_host) {
        if (kind == 2) {
            broadcast_entity_death(target_net_id, 0);
        } else {
            send_reliable_to_all(PacketType::ActionReq, &req, sizeof(req));
        }
    } else if (welcome_ok_.load()) {
        send_reliable_to_all(PacketType::ActionReq, &req, sizeof(req));
    }
}

void CoopNet::broadcast_entity_death(uint64_t target_net_id, uint8_t killer_slot) {
    if (!running_.load() || !cfg_.is_host) return;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        if (host_dead_entities_.size() < 512) {
            bool seen = false;
            for (uint64_t id : host_dead_entities_) {
                if (id == target_net_id) { seen = true; break; }
            }
            if (!seen) host_dead_entities_.push_back(target_net_id);
        }
    }
    EntityDeathPayload dp{target_net_id, killer_slot};
    send_reliable_to_all(PacketType::EntityDeath, &dp, sizeof(dp));
}

void CoopNet::broadcast_entity_spawn(const EntitySpawnPayload& sp) {
    if (!running_.load()) return;
    if (cfg_.is_host) {
        std::lock_guard<std::mutex> lock(mtx_);
        if (host_dynamic_spawns_.size() < 128) {
            bool seen = false;
            for (const auto& ex : host_dynamic_spawns_) {
                if (ex.net_id == sp.net_id) { seen = true; break; }
            }
            if (!seen) host_dynamic_spawns_.push_back(sp);
        }
    }
    send_reliable_to_all(PacketType::EntitySpawn, &sp, sizeof(sp));
}

bool CoopNet::consume_entity_spawn(EntitySpawnPayload& out) {
    std::lock_guard<std::mutex> lock(mtx_);
    if (pending_spawns_.empty()) return false;
    out = pending_spawns_.front();
    pending_spawns_.erase(pending_spawns_.begin());
    return true;
}

bool CoopNet::consume_combat_event(ActionReqPayload& out) {
    std::lock_guard<std::mutex> lock(mtx_);
    if (pending_combat_.empty()) return false;
    out = pending_combat_.front();
    pending_combat_.erase(pending_combat_.begin());
    return true;
}

void CoopNet::publish_world_time(uint8_t hour, uint8_t minute, uint8_t second) {
    if (!running_.load() || !cfg_.is_host) return;
    WorldTimePayload wt{hour, minute, second};
    {
        std::lock_guard<std::mutex> lock(mtx_);
        host_world_time_ = wt;
        has_host_world_time_ = true;
    }
    send_reliable_to_all(PacketType::WorldTime, &wt, sizeof(wt));
}

bool CoopNet::consume_world_time(WorldTimePayload& out) {
    std::lock_guard<std::mutex> lock(mtx_);
    if (!has_pending_world_time_) return false;
    has_pending_world_time_ = false;
    out = pending_world_time_;
    return true;
}

NetworkMetrics CoopNet::get_metrics() const {
    std::lock_guard<std::mutex> lock(mtx_);
    if (!cfg_.is_host) {
        return peer_channels_[0].metrics();
    }
    NetworkMetrics agg{};
    int active_n = 0;
    for (size_t i = 1; i < MAX_COOP_PLAYERS; ++i) {
        if (peers_[i].active && peers_[i].addr_ipv4 != 0) {
            const NetworkMetrics pm = peer_channels_[i].metrics();
            agg.rtt_ms += pm.rtt_ms;
            agg.jitter_ms += pm.jitter_ms;
            agg.packet_loss_pct += pm.packet_loss_pct;
            agg.tx_packets += pm.tx_packets;
            agg.rx_packets += pm.rx_packets;
            agg.retransmits += pm.retransmits;
            agg.duplicates_dropped += pm.duplicates_dropped;
            agg.stale_dropped += pm.stale_dropped;
            agg.reliable_in_flight += pm.reliable_in_flight;
            ++active_n;
        }
    }
    if (active_n > 0) {
        agg.rtt_ms /= static_cast<float>(active_n);
        agg.jitter_ms /= static_cast<float>(active_n);
        agg.packet_loss_pct /= static_cast<float>(active_n);
    }
    return agg;
}

NetworkMetrics CoopNet::get_peer_metrics(uint8_t slot) const {
    if (slot >= MAX_COOP_PLAYERS) return {};
    std::lock_guard<std::mutex> lock(mtx_);
    return peer_channels_[slot].metrics();
}

void CoopNet::export_host_state(
    std::vector<uint32_t>& out_items,
    std::vector<uint64_t>& out_dead,
    WorldTimePayload& out_time,
    bool& out_has_time,
    MissionStatePayload& out_mission,
    bool& out_has_mission) const {
    std::lock_guard<std::mutex> lock(mtx_);
    out_items.clear();
    out_items.reserve(host_world_progress_.size());
    for (const auto& wp : host_world_progress_) {
        out_items.push_back(wp.item_hash);
    }
    out_dead = host_dead_entities_;
    out_time = host_world_time_;
    out_has_time = has_host_world_time_;
    out_mission = host_mission_state_;
    out_has_mission = has_host_mission_state_;
}

void CoopNet::import_host_state(
    const std::vector<uint32_t>& items,
    const std::vector<uint64_t>& dead,
    const WorldTimePayload* time,
    const MissionStatePayload* mission) {
    std::lock_guard<std::mutex> lock(mtx_);
    host_world_progress_.clear();
    for (uint32_t h : items) {
        if (host_world_progress_.size() < 256) {
            host_world_progress_.push_back(WorldProgressPayload{1, h, 1});
        }
    }
    host_dead_entities_ = dead;
    if (host_dead_entities_.size() > 512) host_dead_entities_.resize(512);
    if (time) {
        host_world_time_ = *time;
        has_host_world_time_ = true;
    }
    if (mission) {
        host_mission_state_ = *mission;
        has_host_mission_state_ = true;
    }
}

void CoopNet::handle_packet(uint32_t from_ip, uint16_t from_port, const uint8_t* buf, size_t len) {
    if (len < sizeof(PacketHeader)) return;
    PacketHeader hdr{};
    std::memcpy(&hdr, buf, sizeof(hdr));
    if (hdr.magic != COOP_MAGIC) return;
    if (hdr.payload_len > MAX_PACKET_PAYLOAD) return;
    if (sizeof(hdr) + hdr.payload_len > len) return;

    const uint8_t* payload = buf + sizeof(hdr);
    const uint64_t now = GetTickCount64();
    const auto ptype = static_cast<PacketType>(hdr.type);

    std::vector<OutgoingDatagram> replies;

    // Protocol version check before processing payloads
    if (hdr.version != COOP_PROTO_VER) {
        if (cfg_.is_host && ptype == PacketType::Hello) {
            WelcomePayload wp{};
            wp.status = static_cast<uint8_t>(WelcomeStatus::VersionMismatch);
            wp.assigned_slot = 0xFFu;
            wp.host_proto_ver = COOP_PROTO_VER;
            wp.host_build_id = COOP_BUILD_ID;
            wp.max_players = cfg_.max_players;
            {
                std::lock_guard<std::mutex> lock(mtx_);
                replies.push_back(build_datagram_locked(
                    from_ip, from_port, nullptr, COOP_PROTO_VER, 0,
                    PacketType::Welcome, PKT_FLAG_NONE, 0, &wp, sizeof(wp), now));
            }
            send_datagrams(replies);
            log_msg("[CoopNet] Rejected peer (version mismatch: client=v%u host=v%u)", hdr.version, COOP_PROTO_VER);
        }
        return;
    }

    if (cfg_.is_host) {
        if (ptype == PacketType::Hello && hdr.payload_len >= sizeof(HelloPayload)) {
            HelloPayload hp{};
            std::memcpy(&hp, payload, sizeof(hp));
            hp.player_name[sizeof(hp.player_name) - 1] = '\0';

            {
                std::lock_guard<std::mutex> lock(mtx_);
                if (hp.client_proto_ver != COOP_PROTO_VER) {
                    WelcomePayload wp{};
                    wp.status = static_cast<uint8_t>(WelcomeStatus::VersionMismatch);
                    wp.assigned_slot = 0xFFu;
                    wp.host_proto_ver = COOP_PROTO_VER;
                    wp.host_build_id = COOP_BUILD_ID;
                    wp.max_players = cfg_.max_players;
                    replies.push_back(build_datagram_locked(
                        from_ip, from_port, nullptr, COOP_PROTO_VER, 0,
                        PacketType::Welcome, PKT_FLAG_NONE, 0, &wp, sizeof(wp), now));
                } else {
                    int assigned = -1;
                    for (size_t i = 1; i < cfg_.max_players && i < MAX_COOP_PLAYERS; ++i) {
                        if (peers_[i].active &&
                            ((peers_[i].addr_ipv4 == from_ip && peers_[i].port == from_port) ||
                             (hp.client_nonce != 0 && peers_[i].nonce == hp.client_nonce))) {
                            assigned = static_cast<int>(i);
                            break;
                        }
                    }
                    if (assigned < 0) {
                        for (size_t i = 1; i < cfg_.max_players && i < MAX_COOP_PLAYERS; ++i) {
                            if (!peers_[i].active || peers_[i].addr_ipv4 == 0) {
                                assigned = static_cast<int>(i);
                                break;
                            }
                        }
                    }

                    WelcomePayload wp{};
                    wp.host_proto_ver = COOP_PROTO_VER;
                    wp.host_build_id = COOP_BUILD_ID;
                    wp.max_players = cfg_.max_players;

                    if (assigned < 0) {
                        wp.status = static_cast<uint8_t>(WelcomeStatus::ServerFull);
                        wp.assigned_slot = 0xFFu;
                        fill_roster_locked(wp.roster);
                        replies.push_back(build_datagram_locked(
                            from_ip, from_port, nullptr, COOP_PROTO_VER, 0,
                            PacketType::Welcome, PKT_FLAG_NONE, 0, &wp, sizeof(wp), now));
                        log_msg("[CoopNet] Rejected join from '%s': session full (%u players)",
                                hp.player_name, cfg_.max_players);
                    } else {
                        const bool is_new = !peers_[assigned].active ||
                                            peers_[assigned].addr_ipv4 != from_ip ||
                                            peers_[assigned].port != from_port;
                        if (is_new) {
                            peer_channels_[assigned].reset();
                            snapshots_[assigned].clear();
                            cutscene_vote_mask_ &= static_cast<uint8_t>(~(1u << assigned));
                            downed_mask_ &= static_cast<uint8_t>(~(1u << assigned));
                        }
                        peers_[assigned].slot = static_cast<uint8_t>(assigned);
                        peers_[assigned].active = true;
                        peers_[assigned].archetype_id = static_cast<uint8_t>(assigned);
                        peers_[assigned].addr_ipv4 = from_ip;
                        peers_[assigned].port = from_port;
                        peers_[assigned].nonce = hp.client_nonce;
                        peers_[assigned].last_seen_ms = now;
                        std::memset(peers_[assigned].name, 0, sizeof(peers_[assigned].name));
                        std::strncpy(peers_[assigned].name, hp.player_name, sizeof(peers_[assigned].name) - 1);

                        player_states_[assigned].active = true;
                        player_states_[assigned].last_update_ms = now;
                        std::strncpy(player_states_[assigned].name, peers_[assigned].name, sizeof(player_states_[assigned].name) - 1);

                        wp.status = static_cast<uint8_t>(WelcomeStatus::Ok);
                        wp.assigned_slot = static_cast<uint8_t>(assigned);
                        fill_roster_locked(wp.roster);
                        replies.push_back(build_datagram_locked(
                            from_ip, from_port, &peer_channels_[assigned], COOP_PROTO_VER, 0,
                            PacketType::Welcome, PKT_FLAG_NONE, 0, &wp, sizeof(wp), now));

                        if (is_new) {
                            log_msg("[CoopNet] Player '%s' joined slot %d -> sending reliable catch-up state",
                                    peers_[assigned].name, assigned);
                            queue_roster_broadcast_locked(now, replies);
                            queue_rejoin_catchup_locked(static_cast<uint8_t>(assigned), now, replies);
                        }
                    }
                }
            }
            send_datagrams(replies);
            return;
        }

        // Authenticate sender endpoint to its assigned guest slot (1..3)
        int sender_slot = -1;
        bool deliver = false;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            for (size_t i = 1; i < MAX_COOP_PLAYERS; ++i) {
                if (peers_[i].active && peers_[i].addr_ipv4 == from_ip && peers_[i].port == from_port) {
                    peers_[i].last_seen_ms = now;
                    sender_slot = static_cast<int>(i);
                    deliver = peer_channels_[i].on_packet_received(hdr, now);
                    break;
                }
            }
        }
        if (sender_slot < 1 || !deliver) return;

        if (ptype == PacketType::Heartbeat || ptype == PacketType::AckOnly) {
            return;
        }

        if (ptype == PacketType::Ping && hdr.payload_len >= sizeof(PingPongPayload)) {
            PingPongPayload pp{};
            std::memcpy(&pp, payload, sizeof(pp));
            {
                std::lock_guard<std::mutex> lock(mtx_);
                replies.push_back(build_datagram_locked(
                    from_ip, from_port, &peer_channels_[sender_slot], COOP_PROTO_VER, 0,
                    PacketType::Pong, PKT_FLAG_NONE, 0, &pp, sizeof(pp), now));
            }
            send_datagrams(replies);
            return;
        }

        if (ptype == PacketType::Pong && hdr.payload_len >= sizeof(PingPongPayload)) {
            PingPongPayload pp{};
            std::memcpy(&pp, payload, sizeof(pp));
            const uint32_t now32 = static_cast<uint32_t>(now & 0xFFFFFFFFULL);
            const uint32_t rtt = now32 - pp.sent_ms;
            if (rtt < 5000) {
                std::lock_guard<std::mutex> lock(mtx_);
                peer_channels_[sender_slot].record_rtt_sample(static_cast<float>(rtt));
            }
            return;
        }

        if (ptype == PacketType::Disconnect) {
            {
                std::lock_guard<std::mutex> lock(mtx_);
                log_msg("[CoopNet] Peer slot %d ('%s') disconnected cleanly.", sender_slot, peers_[sender_slot].name);
                peers_[sender_slot].active = false;
                peers_[sender_slot].addr_ipv4 = 0;
                peers_[sender_slot].port = 0;
                player_states_[sender_slot].active = false;
                peer_channels_[sender_slot].reset();
                snapshots_[sender_slot].clear();
                cutscene_vote_mask_ &= static_cast<uint8_t>(~(1u << sender_slot));
                downed_mask_ &= static_cast<uint8_t>(~(1u << sender_slot));
                queue_roster_broadcast_locked(now, replies);
            }
            send_datagrams(replies);
            return;
        }

        if (ptype == PacketType::PlayerTransform && hdr.payload_len >= sizeof(PlayerTransformPayload)) {
            PlayerTransformPayload tf{};
            std::memcpy(&tf, payload, sizeof(tf));
            tf.slot = static_cast<uint8_t>(sender_slot);
            tf.archetype_id = static_cast<uint8_t>(sender_slot);
            {
                std::lock_guard<std::mutex> lock(mtx_);
                player_states_[sender_slot].active = true;
                player_states_[sender_slot].last_update_ms = now;
                player_states_[sender_slot].transform = tf;
                snapshots_[sender_slot].push(tf, hdr.timestamp_ms, now);

                for (size_t i = 1; i < MAX_COOP_PLAYERS; ++i) {
                    if (static_cast<int>(i) != sender_slot && peers_[i].active && peers_[i].addr_ipv4 != 0) {
                        replies.push_back(build_datagram_locked(
                            peers_[i].addr_ipv4, peers_[i].port, &peer_channels_[i],
                            COOP_PROTO_VER, static_cast<uint8_t>(sender_slot),
                            PacketType::PlayerTransform, PKT_FLAG_NONE, 0, &tf, sizeof(tf), now));
                    }
                }
            }
            send_datagrams(replies);
        } else if (ptype == PacketType::CutsceneVote && hdr.payload_len >= sizeof(CutsceneVotePayload)) {
            CutsceneVotePayload vp{};
            std::memcpy(&vp, payload, sizeof(vp));
            bool consensus = false;
            CutsceneSkipExecPayload exec{};
            uint8_t voted = 0, required = 0;
            {
                std::lock_guard<std::mutex> lock(mtx_);
                if (vp.cutscene_seq_id != 0 && vp.cutscene_seq_id != cutscene_vote_seq_id_) {
                    cutscene_vote_seq_id_ = vp.cutscene_seq_id;
                    cutscene_vote_mask_ = 0;
                }
                if (vp.voted) {
                    cutscene_vote_mask_ |= static_cast<uint8_t>(1u << sender_slot);
                } else {
                    cutscene_vote_mask_ &= static_cast<uint8_t>(~(1u << sender_slot));
                }
                const uint8_t req_mask = connected_real_mask_locked();
                voted = popcount_u8(static_cast<uint8_t>(cutscene_vote_mask_ & req_mask));
                required = popcount_u8(req_mask);
                consensus = evaluate_cutscene_consensus_locked(cutscene_vote_seq_id_, exec);
            }
            if (consensus) {
                log_msg("[CoopNet] Cutscene skip consensus reached (%u/%u) -> broadcasting reliable skip!",
                        exec.voters, exec.required);
                send_reliable_to_all(PacketType::CutsceneSkipExec, &exec, sizeof(exec));
            } else {
                log_msg("[CoopNet] Slot %d voted to skip cutscene (%u/%u voted).", sender_slot, voted, required);
            }
        } else if (ptype == PacketType::VehicleState && hdr.payload_len >= sizeof(VehicleStatePayload)) {
            VehicleStatePayload vs{};
            std::memcpy(&vs, payload, sizeof(vs));
            {
                std::lock_guard<std::mutex> lock(mtx_);
                bool updated = false;
                for (auto& e : pending_vehicles_) {
                    if (e.vehicle_net_id == vs.vehicle_net_id) { e = vs; updated = true; break; }
                }
                if (!updated && pending_vehicles_.size() < 16) {
                    pending_vehicles_.push_back(vs);
                }
                for (size_t i = 1; i < MAX_COOP_PLAYERS; ++i) {
                    if (static_cast<int>(i) != sender_slot && peers_[i].active && peers_[i].addr_ipv4 != 0) {
                        replies.push_back(build_datagram_locked(
                            peers_[i].addr_ipv4, peers_[i].port, &peer_channels_[i],
                            COOP_PROTO_VER, static_cast<uint8_t>(sender_slot),
                            PacketType::VehicleState, PKT_FLAG_NONE, 0, &vs, sizeof(vs), now));
                    }
                }
            }
            send_datagrams(replies);
        } else if (ptype == PacketType::WorldProgress && hdr.payload_len >= sizeof(WorldProgressPayload)) {
            WorldProgressPayload wp{};
            std::memcpy(&wp, payload, sizeof(wp));
            {
                std::lock_guard<std::mutex> lock(mtx_);
                bool found = false;
                for (auto& ex : host_world_progress_) {
                    if (ex.kind == wp.kind && ex.item_hash == wp.item_hash) { ex.value = wp.value; found = true; break; }
                }
                if (!found && host_world_progress_.size() < 256) host_world_progress_.push_back(wp);
                if (pending_world_progress_.size() < 64) pending_world_progress_.push_back(wp);
                for (size_t i = 1; i < MAX_COOP_PLAYERS; ++i) {
                    if (static_cast<int>(i) != sender_slot && peers_[i].active && peers_[i].addr_ipv4 != 0) {
                        replies.push_back(build_datagram_locked(
                            peers_[i].addr_ipv4, peers_[i].port, &peer_channels_[i],
                            COOP_PROTO_VER, static_cast<uint8_t>(sender_slot),
                            PacketType::WorldProgress, PKT_FLAG_RELIABLE, 0, &wp, sizeof(wp), now));
                    }
                }
            }
            send_datagrams(replies);
        } else if (ptype == PacketType::WorldEntityState && hdr.payload_len >= sizeof(WorldEntityStatePayload)) {
            WorldEntityStatePayload we{};
            std::memcpy(&we, payload, sizeof(we));
            {
                std::lock_guard<std::mutex> lock(mtx_);
                if (pending_world_entities_.size() < 64) {
                    pending_world_entities_.push_back(we);
                }
                for (size_t i = 1; i < MAX_COOP_PLAYERS; ++i) {
                    if (static_cast<int>(i) != sender_slot && peers_[i].active && peers_[i].addr_ipv4 != 0) {
                        replies.push_back(build_datagram_locked(
                            peers_[i].addr_ipv4, peers_[i].port, &peer_channels_[i],
                            COOP_PROTO_VER, static_cast<uint8_t>(sender_slot),
                            PacketType::WorldEntityState, PKT_FLAG_RELIABLE, 0, &we, sizeof(we), now));
                    }
                }
            }
            send_datagrams(replies);
        } else if (ptype == PacketType::ActionReq && hdr.payload_len >= sizeof(ActionReqPayload)) {
            ActionReqPayload req{};
            std::memcpy(&req, payload, sizeof(req));
            req.instigator_slot = static_cast<uint8_t>(sender_slot);
            bool trigger_wipe = false;
            {
                std::lock_guard<std::mutex> lock(mtx_);
                if (req.kind == 5) {
                    const uint8_t bit = static_cast<uint8_t>(1u << (sender_slot & 3));
                    if (req.value > 0.5f) {
                        downed_mask_ |= bit;
                        const uint8_t req_mask = connected_real_mask_locked();
                        if (req_mask != 0 && (downed_mask_ & req_mask) == req_mask) {
                            downed_mask_ = 0;
                            pending_team_wipe_ = true;
                            trigger_wipe = true;
                        }
                    } else {
                        downed_mask_ &= static_cast<uint8_t>(~bit);
                    }
                    for (size_t i = 1; i < MAX_COOP_PLAYERS; ++i) {
                        if (static_cast<int>(i) != sender_slot && peers_[i].active && peers_[i].addr_ipv4 != 0) {
                            replies.push_back(build_datagram_locked(
                                peers_[i].addr_ipv4, peers_[i].port, &peer_channels_[i],
                                COOP_PROTO_VER, static_cast<uint8_t>(sender_slot),
                                PacketType::ActionReq, PKT_FLAG_RELIABLE, 0, &req, sizeof(req), now));
                        }
                    }
                } else if (req.kind == 6) {
                    const uint8_t tslot = static_cast<uint8_t>(req.target_net_id & 3ULL);
                    downed_mask_ &= static_cast<uint8_t>(~(1u << tslot));
                    if (tslot == 0) {
                        pending_revive_received_ = true;
                        log_msg("[CoopNet] Revived by slot %d!", sender_slot);
                    }
                    for (size_t i = 1; i < MAX_COOP_PLAYERS; ++i) {
                        if (static_cast<int>(i) != sender_slot && peers_[i].active && peers_[i].addr_ipv4 != 0) {
                            replies.push_back(build_datagram_locked(
                                peers_[i].addr_ipv4, peers_[i].port, &peer_channels_[i],
                                COOP_PROTO_VER, static_cast<uint8_t>(sender_slot),
                                PacketType::ActionReq, PKT_FLAG_RELIABLE, 0, &req, sizeof(req), now));
                        }
                    }
                } else {
                    if (pending_combat_.size() < 64) {
                        pending_combat_.push_back(req);
                    }
                    if (req.kind == 2) {
                        if (host_dead_entities_.size() < 512) {
                            bool seen = false;
                            for (uint64_t id : host_dead_entities_) {
                                if (id == req.target_net_id) { seen = true; break; }
                            }
                            if (!seen) host_dead_entities_.push_back(req.target_net_id);
                        }
                        EntityDeathPayload dp{req.target_net_id, req.instigator_slot};
                        for (size_t i = 1; i < MAX_COOP_PLAYERS; ++i) {
                            if (static_cast<int>(i) != sender_slot && peers_[i].active && peers_[i].addr_ipv4 != 0) {
                                replies.push_back(build_datagram_locked(
                                    peers_[i].addr_ipv4, peers_[i].port, &peer_channels_[i],
                                    COOP_PROTO_VER, static_cast<uint8_t>(sender_slot),
                                    PacketType::EntityDeath, PKT_FLAG_RELIABLE, 0, &dp, sizeof(dp), now));
                            }
                        }
                        log_msg("[CoopNet] Guest slot %d killed entity %llu -> relayed reliable EntityDeath.",
                                sender_slot, static_cast<unsigned long long>(req.target_net_id));
                    } else {
                        for (size_t i = 1; i < MAX_COOP_PLAYERS; ++i) {
                            if (static_cast<int>(i) != sender_slot && peers_[i].active && peers_[i].addr_ipv4 != 0) {
                                replies.push_back(build_datagram_locked(
                                    peers_[i].addr_ipv4, peers_[i].port, &peer_channels_[i],
                                    COOP_PROTO_VER, static_cast<uint8_t>(sender_slot),
                                    PacketType::ActionReq, PKT_FLAG_RELIABLE, 0, &req, sizeof(req), now));
                            }
                        }
                    }
                }
            }
            send_datagrams(replies);
            if (trigger_wipe) {
                log_msg("[CoopNet] ALL connected players downed -> Team Wipe! Broadcasting normal respawn.");
                ActionReqPayload wipe{};
                wipe.kind = 7;
                wipe.instigator_slot = 0;
                send_reliable_to_all(PacketType::ActionReq, &wipe, sizeof(wipe));
            }
        }
        hdr.sender_slot = static_cast<uint8_t>(sender_slot);
    } else {
        // Guest receiving from Host
        if (ptype == PacketType::Welcome && hdr.payload_len >= sizeof(WelcomePayload)) {
            WelcomePayload wp{};
            std::memcpy(&wp, payload, sizeof(wp));
            welcome_status_.store(wp.status);
            if (static_cast<WelcomeStatus>(wp.status) == WelcomeStatus::Ok && wp.assigned_slot < MAX_COOP_PLAYERS) {
                const bool first_join = !welcome_ok_.load() || local_slot_.load() != wp.assigned_slot;
                local_slot_.store(wp.assigned_slot);
                welcome_ok_.store(true);
                {
                    std::lock_guard<std::mutex> lock(mtx_);
                    if (first_join) {
                        peer_channels_[0].reset();
                    }
                    peer_channels_[0].on_packet_received(hdr, now);
                    for (size_t i = 0; i < MAX_COOP_PLAYERS; ++i) {
                        peers_[i].slot = wp.roster[i].slot;
                        peers_[i].active = (wp.roster[i].active != 0);
                        peers_[i].archetype_id = wp.roster[i].archetype_id;
                        peers_[i].last_seen_ms = now;
                        std::memcpy(peers_[i].name, wp.roster[i].name, sizeof(peers_[i].name));
                        peers_[i].name[sizeof(peers_[i].name) - 1] = '\0';
                        player_states_[i].active = peers_[i].active;
                        std::strncpy(player_states_[i].name, peers_[i].name, sizeof(player_states_[i].name) - 1);
                    }
                }
                if (first_join) {
                    log_msg("[CoopNet] Handshake OK: assigned slot %u by host (proto=v%u, max_players=%u)",
                            wp.assigned_slot, wp.host_proto_ver, wp.max_players);
                }
            } else {
                welcome_ok_.store(false);
                log_msg("[CoopNet] Host rejected handshake: status=%u (host_proto=v%u, local_proto=v%u)",
                        wp.status, wp.host_proto_ver, COOP_PROTO_VER);
            }
            return;
        }

        bool deliver = false;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            peers_[0].last_seen_ms = now;
            deliver = peer_channels_[0].on_packet_received(hdr, now);
        }
        if (!deliver) return;

        if (ptype == PacketType::AckOnly || ptype == PacketType::Heartbeat) {
            return;
        }

        if (ptype == PacketType::Ping && hdr.payload_len >= sizeof(PingPongPayload)) {
            PingPongPayload pp{};
            std::memcpy(&pp, payload, sizeof(pp));
            {
                std::lock_guard<std::mutex> lock(mtx_);
                replies.push_back(build_datagram_locked(
                    host_addr_ipv4_, cfg_.sync_port, &peer_channels_[0], COOP_PROTO_VER, local_slot_.load(),
                    PacketType::Pong, PKT_FLAG_NONE, 0, &pp, sizeof(pp), now));
            }
            send_datagrams(replies);
            return;
        }

        if (ptype == PacketType::Pong && hdr.payload_len >= sizeof(PingPongPayload)) {
            PingPongPayload pp{};
            std::memcpy(&pp, payload, sizeof(pp));
            const uint32_t now32 = static_cast<uint32_t>(now & 0xFFFFFFFFULL);
            const uint32_t rtt = now32 - pp.sent_ms;
            if (rtt < 5000) {
                std::lock_guard<std::mutex> lock(mtx_);
                peer_channels_[0].record_rtt_sample(static_cast<float>(rtt));
            }
            return;
        }

        if (ptype == PacketType::Disconnect) {
            log_msg("[CoopNet] Host ended session cleanly; re-entering handshake...");
            welcome_ok_.store(false);
            return;
        }

        if (ptype == PacketType::Roster && hdr.payload_len >= sizeof(RosterPayload)) {
            RosterPayload rp{};
            std::memcpy(&rp, payload, sizeof(rp));
            std::lock_guard<std::mutex> lock(mtx_);
            for (size_t i = 0; i < MAX_COOP_PLAYERS; ++i) {
                peers_[i].active = (rp.roster[i].active != 0);
                peers_[i].archetype_id = rp.roster[i].archetype_id;
                peers_[i].last_seen_ms = now;
                std::memcpy(peers_[i].name, rp.roster[i].name, sizeof(peers_[i].name));
                peers_[i].name[sizeof(peers_[i].name) - 1] = '\0';
                if (!peers_[i].active) {
                    player_states_[i].active = false;
                    snapshots_[i].clear();
                    downed_mask_ &= static_cast<uint8_t>(~(1u << i));
                } else {
                    std::strncpy(player_states_[i].name, peers_[i].name, sizeof(player_states_[i].name) - 1);
                }
            }
            return;
        }

        if (ptype == PacketType::PlayerTransform && hdr.payload_len >= sizeof(PlayerTransformPayload)) {
            PlayerTransformPayload tf{};
            std::memcpy(&tf, payload, sizeof(tf));
            if (tf.slot < MAX_COOP_PLAYERS && tf.slot != local_slot_.load()) {
                std::lock_guard<std::mutex> lock(mtx_);
                player_states_[tf.slot].active = true;
                player_states_[tf.slot].last_update_ms = now;
                player_states_[tf.slot].transform = tf;
                snapshots_[tf.slot].push(tf, hdr.timestamp_ms, now);
            }
        } else if (ptype == PacketType::CutsceneSkipExec && hdr.payload_len >= sizeof(CutsceneSkipExecPayload)) {
            CutsceneSkipExecPayload exec{};
            std::memcpy(&exec, payload, sizeof(exec));
            {
                std::lock_guard<std::mutex> lock(mtx_);
                cutscene_skip_pending_ = true;
                cutscene_skip_voters_ = exec.voters;
                cutscene_skip_required_ = exec.required;
            }
            log_msg("[CoopNet] Received reliable CutsceneSkipExec (%u/%u players voted).",
                    exec.voters, exec.required);
        } else if (ptype == PacketType::ActionReq && hdr.payload_len >= sizeof(ActionReqPayload)) {
            ActionReqPayload req{};
            std::memcpy(&req, payload, sizeof(req));
            std::lock_guard<std::mutex> lock(mtx_);
            if (req.kind == 5) {
                const uint8_t tslot = static_cast<uint8_t>(req.target_net_id & 3ULL);
                if (req.value > 0.5f) downed_mask_ |= static_cast<uint8_t>(1u << tslot);
                else downed_mask_ &= static_cast<uint8_t>(~(1u << tslot));
            } else if (req.kind == 6) {
                const uint8_t tslot = static_cast<uint8_t>(req.target_net_id & 3ULL);
                downed_mask_ &= static_cast<uint8_t>(~(1u << tslot));
                if (tslot == local_slot_.load()) {
                    pending_revive_received_ = true;
                }
            } else if (req.kind == 7) {
                downed_mask_ = 0;
                pending_team_wipe_ = true;
            } else if (pending_combat_.size() < 64) {
                pending_combat_.push_back(req);
            }
        } else if (ptype == PacketType::EntitySpawn && hdr.payload_len >= sizeof(EntitySpawnPayload)) {
            EntitySpawnPayload sp{};
            std::memcpy(&sp, payload, sizeof(sp));
            sp.archetype[sizeof(sp.archetype) - 1] = '\0';
            std::lock_guard<std::mutex> lock(mtx_);
            if (pending_spawns_.size() < 64) {
                pending_spawns_.push_back(sp);
            }
        } else if (ptype == PacketType::EntityDeath && hdr.payload_len >= sizeof(EntityDeathPayload)) {
            EntityDeathPayload dp{};
            std::memcpy(&dp, payload, sizeof(dp));
            ActionReqPayload synthetic{};
            synthetic.kind = 2;
            synthetic.instigator_slot = dp.killer_slot;
            synthetic.target_net_id = dp.target_net_id;
            synthetic.value = 100000.0f;
            std::lock_guard<std::mutex> lock(mtx_);
            if (pending_combat_.size() < 64) {
                pending_combat_.push_back(synthetic);
            }
        } else if (ptype == PacketType::VehicleState && hdr.payload_len >= sizeof(VehicleStatePayload)) {
            VehicleStatePayload vs{};
            std::memcpy(&vs, payload, sizeof(vs));
            std::lock_guard<std::mutex> lock(mtx_);
            bool updated = false;
            for (auto& e : pending_vehicles_) {
                if (e.vehicle_net_id == vs.vehicle_net_id) { e = vs; updated = true; break; }
            }
            if (!updated && pending_vehicles_.size() < 16) {
                pending_vehicles_.push_back(vs);
            }
        } else if (ptype == PacketType::WorldEntityState && hdr.payload_len >= sizeof(WorldEntityStatePayload)) {
            WorldEntityStatePayload we{};
            std::memcpy(&we, payload, sizeof(we));
            std::lock_guard<std::mutex> lock(mtx_);
            if (pending_world_entities_.size() < 64) {
                pending_world_entities_.push_back(we);
            }
        } else if (ptype == PacketType::NpcSnapshot && hdr.payload_len >= sizeof(uint8_t)) {
            NpcSnapshotPayload ns{};
            ns.count = payload[0];
            if (ns.count > MAX_NPC_SNAPSHOT_ENTRIES) ns.count = static_cast<uint8_t>(MAX_NPC_SNAPSHOT_ENTRIES);
            const size_t avail = (hdr.payload_len - sizeof(uint8_t)) / sizeof(NpcEntryWire);
            if (ns.count > avail) ns.count = static_cast<uint8_t>(avail);
            if (ns.count > 0) {
                std::memcpy(ns.entries, payload + sizeof(uint8_t), ns.count * sizeof(NpcEntryWire));
            }
            std::lock_guard<std::mutex> lock(mtx_);
            pending_npc_snapshot_ = ns;
            has_pending_npc_snapshot_ = true;
            for (uint8_t i = 0; i < ns.count && pending_npc_entries_.size() < 64; ++i) {
                pending_npc_entries_.push_back(ns.entries[i]);
            }
        } else if (ptype == PacketType::WorldTime && hdr.payload_len >= sizeof(WorldTimePayload)) {
            WorldTimePayload wt{};
            std::memcpy(&wt, payload, sizeof(wt));
            std::lock_guard<std::mutex> lock(mtx_);
            pending_world_time_ = wt;
            has_pending_world_time_ = true;
        } else if (ptype == PacketType::WorldProgress && hdr.payload_len >= sizeof(WorldProgressPayload)) {
            WorldProgressPayload wp{};
            std::memcpy(&wp, payload, sizeof(wp));
            std::lock_guard<std::mutex> lock(mtx_);
            if (pending_world_progress_.size() < 64) {
                pending_world_progress_.push_back(wp);
            }
        } else if (ptype == PacketType::MissionState && hdr.payload_len >= sizeof(MissionStatePayload)) {
            MissionStatePayload ms{};
            std::memcpy(&ms, payload, sizeof(ms));
            std::lock_guard<std::mutex> lock(mtx_);
            if (ms.event_id != 0 && !seen_mission_events_.insert(ms.event_id).second) {
                return; // Deduplicated mission event
            }
            if (pending_missions_.size() < 64) {
                pending_missions_.push_back(ms);
            }
        }
    }

    PacketCallback cb;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        cb = callback_;
    }
    if (cb) {
        cb(hdr, payload, hdr.payload_len);
    }
}

void CoopNet::flush_retransmits_and_acks(uint64_t now) {
    std::vector<OutgoingDatagram> out;
    std::vector<PendingReliablePacket> retx;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        if (cfg_.is_host) {
            for (size_t i = 1; i < MAX_COOP_PLAYERS; ++i) {
                if (!peers_[i].active || peers_[i].addr_ipv4 == 0) continue;
                peer_channels_[i].collect_retransmits(now, retx);
                for (const auto& p : retx) {
                    out.push_back(build_datagram_locked(
                        peers_[i].addr_ipv4, peers_[i].port, &peer_channels_[i],
                        COOP_PROTO_VER, 0, p.type, PKT_FLAG_RELIABLE, p.seq,
                        p.payload.empty() ? nullptr : p.payload.data(), p.payload.size(), now));
                }
                if (peer_channels_[i].needs_ack_flush(now)) {
                    out.push_back(build_datagram_locked(
                        peers_[i].addr_ipv4, peers_[i].port, &peer_channels_[i],
                        COOP_PROTO_VER, 0, PacketType::AckOnly, PKT_FLAG_ACK_ONLY, 0, nullptr, 0, now));
                }
            }
        } else if (welcome_ok_.load()) {
            peer_channels_[0].collect_retransmits(now, retx);
            for (const auto& p : retx) {
                out.push_back(build_datagram_locked(
                    host_addr_ipv4_, cfg_.sync_port, &peer_channels_[0],
                    COOP_PROTO_VER, local_slot_.load(), p.type, PKT_FLAG_RELIABLE, p.seq,
                    p.payload.empty() ? nullptr : p.payload.data(), p.payload.size(), now));
            }
            if (peer_channels_[0].needs_ack_flush(now)) {
                out.push_back(build_datagram_locked(
                    host_addr_ipv4_, cfg_.sync_port, &peer_channels_[0],
                    COOP_PROTO_VER, local_slot_.load(), PacketType::AckOnly, PKT_FLAG_ACK_ONLY, 0, nullptr, 0, now));
            }
        }
    }
    send_datagrams(out);
}

void CoopNet::check_timeouts(uint64_t now) {
    std::vector<OutgoingDatagram> out;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        if (cfg_.is_host) {
            bool changed = false;
            for (size_t i = 1; i < MAX_COOP_PLAYERS; ++i) {
                if (peers_[i].active && peers_[i].addr_ipv4 != 0 && (now - peers_[i].last_seen_ms) > PEER_TIMEOUT_MS) {
                    log_msg("[CoopNet] Peer slot %zu ('%s') timed out.", i, peers_[i].name);
                    peers_[i].active = false;
                    peers_[i].addr_ipv4 = 0;
                    peers_[i].port = 0;
                    player_states_[i].active = false;
                    peer_channels_[i].reset();
                    snapshots_[i].clear();
                    cutscene_vote_mask_ &= static_cast<uint8_t>(~(1u << i));
                    downed_mask_ &= static_cast<uint8_t>(~(1u << i));
                    changed = true;
                }
            }
            if (changed) {
                queue_roster_broadcast_locked(now, out);
            }
        } else if (welcome_ok_.load()) {
            if (peers_[0].last_seen_ms != 0 && (now - peers_[0].last_seen_ms) > PEER_TIMEOUT_MS) {
                log_msg("[CoopNet] Lost connection to host; re-entering handshake...");
                welcome_ok_.store(false);
                peer_channels_[0].reset();
                downed_mask_ = 0;
                pending_revive_received_ = false;
                pending_team_wipe_ = false;
            }
        }
    }
    send_datagrams(out);
}

void CoopNet::update_loopback_sim(uint64_t now) {
    if (!cfg_.loopback_mode || !cfg_.is_host) return;
    std::lock_guard<std::mutex> lock(mtx_);
    if (peers_[1].active && peers_[1].addr_ipv4 != 0) return;
    if (!player_states_[0].active || !(player_states_[0].transform.flags & PTF_LOADED)) return;

    const auto& host_tf = player_states_[0].transform;
    const float t = static_cast<float>(now % 60000ULL) * 0.001f;
    const float omega = 0.6283185f;
    const float radius = 4.0f;
    const float angle = t * omega;

    PlayerTransformPayload sim{};
    sim.slot = 1;
    sim.flags = PTF_LOADED;
    sim.stance = 0;
    sim.archetype_id = 1;
    sim.engine_frame = host_tf.engine_frame;
    sim.pos[0] = host_tf.pos[0] + radius * std::cos(angle);
    sim.pos[1] = host_tf.pos[1] + radius * std::sin(angle);
    sim.pos[2] = host_tf.pos[2];
    sim.vel[0] = -radius * omega * std::sin(angle);
    sim.vel[1] =  radius * omega * std::cos(angle);
    sim.vel[2] = 0.0f;
    sim.angles[0] = 0.0f;
    sim.angles[1] = 0.0f;
    sim.angles[2] = angle + 1.5707963f;
    sim.health = 100.0f;

    peers_[1].active = true;
    peers_[1].last_seen_ms = now;
    std::strncpy(peers_[1].name, "SimGrant", sizeof(peers_[1].name) - 1);
    player_states_[1].active = true;
    player_states_[1].last_update_ms = now;
    player_states_[1].transform = sim;
    std::strncpy(player_states_[1].name, "SimGrant", sizeof(player_states_[1].name) - 1);
    snapshots_[1].push(sim, static_cast<uint32_t>(now & 0xFFFFFFFFULL), now);
}

void CoopNet::pump_loop() {
    uint8_t buf[1500];
    uint64_t last_hello_ms = 0;
    uint64_t last_hb_ms = 0;
    uint64_t last_ping_ms = 0;
    uint64_t last_maint_ms = 0;

    while (running_.load()) {
        const uint64_t now = GetTickCount64();

        if (!cfg_.is_host) {
            if (!welcome_ok_.load() &&
                static_cast<WelcomeStatus>(welcome_status_.load()) != WelcomeStatus::VersionMismatch &&
                (now - last_hello_ms) >= 1000) {
                last_hello_ms = now;
                HelloPayload hp{};
                hp.client_proto_ver = COOP_PROTO_VER;
                hp.build_id = COOP_BUILD_ID;
                hp.client_nonce = client_nonce_;
                std::strncpy(hp.player_name, cfg_.player_name.c_str(), sizeof(hp.player_name) - 1);
                send_unreliable_to_all(PacketType::Hello, &hp, sizeof(hp));
            } else if (welcome_ok_.load() && (now - last_hb_ms) >= 1000) {
                last_hb_ms = now;
                uint8_t hb = 1;
                send_unreliable_to_all(PacketType::Heartbeat, &hb, sizeof(hb));
            }
            if (welcome_ok_.load() && (now - last_ping_ms) >= 1000) {
                last_ping_ms = now;
                PingPongPayload pp{static_cast<uint32_t>(now & 0xFFFFFFFFULL), ping_seq_.fetch_add(1)};
                send_unreliable_to_all(PacketType::Ping, &pp, sizeof(pp));
            }
        } else {
            if ((now - last_hb_ms) >= 2000) {
                last_hb_ms = now;
                std::vector<OutgoingDatagram> out;
                {
                    std::lock_guard<std::mutex> lock(mtx_);
                    peers_[0].last_seen_ms = now;
                    RosterPayload rp{};
                    fill_roster_locked(rp.roster);
                    for (size_t i = 1; i < MAX_COOP_PLAYERS; ++i) {
                        if (peers_[i].active && peers_[i].addr_ipv4 != 0) {
                            out.push_back(build_datagram_locked(
                                peers_[i].addr_ipv4, peers_[i].port, &peer_channels_[i],
                                COOP_PROTO_VER, 0, PacketType::Roster, PKT_FLAG_NONE, 0, &rp, sizeof(rp), now));
                        }
                    }
                }
                send_datagrams(out);
            }
            if ((now - last_ping_ms) >= 1000) {
                last_ping_ms = now;
                PingPongPayload pp{static_cast<uint32_t>(now & 0xFFFFFFFFULL), ping_seq_.fetch_add(1)};
                send_unreliable_to_all(PacketType::Ping, &pp, sizeof(pp));
            }
        }

        if ((now - last_maint_ms) >= 20) {
            last_maint_ms = now;
            flush_retransmits_and_acks(now);
            check_timeouts(now);
            update_loopback_sim(now);
        }

        bool received_any = false;
        for (int burst = 0; burst < 32; ++burst) {
            sockaddr_in from{};
            int from_len = sizeof(from);
            int n = recvfrom(static_cast<SOCKET>(sock_),
                             reinterpret_cast<char*>(buf),
                             sizeof(buf),
                             0,
                             reinterpret_cast<sockaddr*>(&from),
                             &from_len);
            if (n > 0) {
                received_any = true;
                handle_packet(from.sin_addr.s_addr, ntohs(from.sin_port), buf, static_cast<size_t>(n));
            } else {
                break;
            }
        }

        if (!received_any) {
            Sleep(5);
        }
    }
}

} // namespace fc3coop
