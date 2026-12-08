#include "coop_net.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <cmath>
#include <cstring>

namespace fc3coop {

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

    // Prevent Windows UDP WSAECONNRESET (10054) from ICMP Port Unreachable poisoning recvfrom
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
    sock_ = static_cast<uintptr_t>(s);
    local_slot_.store(cfg_.is_host ? 0 : 0xFFu);

    {
        std::lock_guard<std::mutex> lock(mtx_);
        std::memset(peers_, 0, sizeof(peers_));
        std::memset(player_states_, 0, sizeof(player_states_));
        cutscene_vote_mask_ = 0;
        cutscene_vote_seq_id_ = 0;
        cutscene_skip_pending_ = false;
        cutscene_skip_voters_ = 0;
        cutscene_skip_required_ = 0;
        pending_combat_.clear();
        has_pending_world_time_ = false;
        has_host_world_time_ = false;
        has_host_mission_state_ = false;
        host_world_progress_.clear();
        host_dead_entities_.clear();
        for (size_t i = 0; i < MAX_COOP_PLAYERS; ++i) {
            peers_[i].slot = static_cast<uint8_t>(i);
            peers_[i].archetype_id = static_cast<uint8_t>(i);
        }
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
    log_msg("[CoopNet] Started (%s, proto=v%u, bound_port=%u, host=%s:%u, max_players=%u, loopback=%d)",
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

void CoopNet::broadcast_roster_locked() {
    if (!cfg_.is_host) return;
    RosterPayload rp{};
    fill_roster_locked(rp.roster);
    for (size_t i = 1; i < MAX_COOP_PLAYERS; ++i) {
        if (peers_[i].active && peers_[i].addr_ipv4 != 0) {
            send_raw(peers_[i].addr_ipv4, peers_[i].port, PacketType::Roster, &rp, sizeof(rp));
        }
    }
}

void CoopNet::send_raw_ex(uint32_t ip, uint16_t port, uint16_t proto_ver, uint8_t sender_slot, PacketType type, const void* payload, size_t len) {
    if (!running_.load() || len > 1200 || ip == 0 || port == 0) return;
    uint8_t buf[sizeof(PacketHeader) + 1200];
    PacketHeader hdr{};
    hdr.magic = COOP_MAGIC;
    hdr.version = proto_ver;
    hdr.type = static_cast<uint8_t>(type);
    hdr.sender_slot = sender_slot;
    hdr.seq = seq_.fetch_add(1);
    hdr.payload_len = static_cast<uint16_t>(len);

    std::memcpy(buf, &hdr, sizeof(hdr));
    if (payload && len > 0) {
        std::memcpy(buf + sizeof(hdr), payload, len);
    }

    sockaddr_in dst{};
    dst.sin_family = AF_INET;
    dst.sin_addr.s_addr = ip;
    dst.sin_port = htons(port);

    sendto(static_cast<SOCKET>(sock_),
           reinterpret_cast<const char*>(buf),
           static_cast<int>(sizeof(hdr) + len),
           0,
           reinterpret_cast<const sockaddr*>(&dst),
           sizeof(dst));
}

void CoopNet::send_raw(uint32_t ip, uint16_t port, PacketType type, const void* payload, size_t len) {
    send_raw_ex(ip, port, COOP_PROTO_VER, local_slot_.load(), type, payload, len);
}

void CoopNet::send_to_all(PacketType type, const void* payload, size_t len) {
    if (cfg_.is_host) {
        std::vector<std::pair<uint32_t, uint16_t>> targets;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            for (size_t i = 1; i < MAX_COOP_PLAYERS; ++i) {
                if (peers_[i].active && peers_[i].addr_ipv4 != 0) {
                    targets.emplace_back(peers_[i].addr_ipv4, peers_[i].port);
                }
            }
        }
        for (const auto& t : targets) {
            send_raw(t.first, t.second, type, payload, len);
        }
    } else {
        send_raw(host_addr_ipv4_, cfg_.sync_port, type, payload, len);
    }
}

void CoopNet::relay_from_slot(uint8_t origin_slot, PacketType type, const void* payload, size_t len) {
    if (!cfg_.is_host) return;
    std::vector<std::pair<uint32_t, uint16_t>> targets;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        for (size_t i = 1; i < MAX_COOP_PLAYERS; ++i) {
            if (i != origin_slot && peers_[i].active && peers_[i].addr_ipv4 != 0) {
                targets.emplace_back(peers_[i].addr_ipv4, peers_[i].port);
            }
        }
    }
    for (const auto& t : targets) {
        send_raw_ex(t.first, t.second, COOP_PROTO_VER, origin_slot, type, payload, len);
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

    send_to_all(PacketType::PlayerTransform, &tf, sizeof(tf));
}

bool CoopNet::get_player_state(uint8_t slot, RemotePlayerState& out) const {
    if (slot >= MAX_COOP_PLAYERS) return false;
    std::lock_guard<std::mutex> lock(mtx_);
    out = player_states_[slot];
    return out.active;
}

void CoopNet::broadcast_tether(const TetherPayload& pos) {
    send_to_all(PacketType::TetherPos, &pos, sizeof(pos));
}

void CoopNet::broadcast_cutscene(const CutscenePayload& cs) {
    send_to_all(PacketType::CutsceneCtrl, &cs, sizeof(cs));
}

void CoopNet::broadcast_mission(const MissionStatePayload& ms) {
    if (cfg_.is_host) {
        std::lock_guard<std::mutex> lock(mtx_);
        host_mission_state_ = ms;
        has_host_mission_state_ = true;
    }
    send_to_all(PacketType::MissionState, &ms, sizeof(ms));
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
    send_to_all(PacketType::WorldProgress, &wp, sizeof(wp));
}

void CoopNet::send_rejoin_catchup_locked(uint32_t ip, uint16_t port) {
    if (!cfg_.is_host || ip == 0 || port == 0) return;
    if (has_host_world_time_) {
        send_raw(ip, port, PacketType::WorldTime, &host_world_time_, sizeof(host_world_time_));
    }
    if (has_host_mission_state_) {
        send_raw(ip, port, PacketType::MissionState, &host_mission_state_, sizeof(host_mission_state_));
    }
    for (const auto& wp : host_world_progress_) {
        send_raw(ip, port, PacketType::WorldProgress, &wp, sizeof(wp));
    }
    if (player_states_[0].active && (player_states_[0].transform.flags & PTF_LOADED)) {
        TetherPayload tp{};
        tp.x = player_states_[0].transform.pos[0];
        tp.y = player_states_[0].transform.pos[1];
        tp.z = player_states_[0].transform.pos[2];
        tp.yaw = player_states_[0].transform.angles[2];
        send_raw(ip, port, PacketType::TetherPos, &tp, sizeof(tp));
    }
    for (uint64_t dead_id : host_dead_entities_) {
        EntityDeathPayload dp{dead_id, 0};
        send_raw(ip, port, PacketType::EntityDeath, &dp, sizeof(dp));
    }
}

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

uint8_t CoopNet::connected_real_mask_locked() const {
    uint8_t mask = 0;
    if (cfg_.is_host) {
        mask |= 1u; // Host slot 0 is always connected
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
            cutscene_vote_mask_ |= 1u; // Host slot 0 voted
            const uint8_t req_mask = connected_real_mask_locked();
            voted = popcount_u8(static_cast<uint8_t>(cutscene_vote_mask_ & req_mask));
            required = popcount_u8(req_mask);
            consensus = evaluate_cutscene_consensus_locked(cutscene_vote_seq_id_, exec);
        }
        if (consensus) {
            log_msg("[CoopNet] Cutscene skip consensus reached (%u/%u players voted) -> broadcasting skip!",
                    exec.voters, exec.required);
            send_to_all(PacketType::CutsceneSkipExec, &exec, sizeof(exec));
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
        send_to_all(PacketType::CutsceneVote, &vp, sizeof(vp));
        log_msg("[CoopNet] Sent cutscene skip vote to Host (slot=%u).", vp.slot);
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
            send_to_all(PacketType::ActionReq, &req, sizeof(req));
        }
    } else if (welcome_ok_.load()) {
        send_to_all(PacketType::ActionReq, &req, sizeof(req));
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
    EntityDeathPayload dp{};
    dp.target_net_id = target_net_id;
    dp.killer_slot = killer_slot;
    send_to_all(PacketType::EntityDeath, &dp, sizeof(dp));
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
    send_to_all(PacketType::WorldTime, &wt, sizeof(wt));
}

bool CoopNet::consume_world_time(WorldTimePayload& out) {
    std::lock_guard<std::mutex> lock(mtx_);
    if (!has_pending_world_time_) return false;
    has_pending_world_time_ = false;
    out = pending_world_time_;
    return true;
}

void CoopNet::send_custom_version_hello(uint16_t fake_proto_ver) {
    HelloPayload hp{};
    hp.client_proto_ver = fake_proto_ver;
    hp.build_id = COOP_BUILD_ID;
    hp.client_nonce = client_nonce_;
    std::strncpy(hp.player_name, cfg_.player_name.c_str(), sizeof(hp.player_name) - 1);
    send_raw_ex(host_addr_ipv4_, cfg_.sync_port, fake_proto_ver, 0xFFu, PacketType::Hello, &hp, sizeof(hp));
}

void CoopNet::handle_packet(uint32_t from_ip, uint16_t from_port, const uint8_t* buf, size_t len) {
    if (len < sizeof(PacketHeader)) return;
    PacketHeader hdr{};
    std::memcpy(&hdr, buf, sizeof(hdr));
    if (hdr.magic != COOP_MAGIC) return;
    if (sizeof(hdr) + hdr.payload_len > len) return;

    const uint8_t* payload = buf + sizeof(hdr);
    const uint64_t now = GetTickCount64();
    const auto ptype = static_cast<PacketType>(hdr.type);

    // Explicit version handshake check before processing protocol payloads
    if (hdr.version != COOP_PROTO_VER) {
        if (cfg_.is_host && ptype == PacketType::Hello) {
            WelcomePayload wp{};
            wp.status = static_cast<uint8_t>(WelcomeStatus::VersionMismatch);
            wp.assigned_slot = 0xFFu;
            wp.host_proto_ver = COOP_PROTO_VER;
            wp.host_build_id = COOP_BUILD_ID;
            wp.max_players = cfg_.max_players;
            send_raw(from_ip, from_port, PacketType::Welcome, &wp, sizeof(wp));
            log_msg("[CoopNet] Rejected peer (version mismatch: client=v%u host=v%u)", hdr.version, COOP_PROTO_VER);
        }
        return;
    }

    if (cfg_.is_host) {
        if (ptype == PacketType::Hello && hdr.payload_len >= sizeof(HelloPayload)) {
            HelloPayload hp{};
            std::memcpy(&hp, payload, sizeof(hp));
            hp.player_name[sizeof(hp.player_name) - 1] = '\0';

            std::lock_guard<std::mutex> lock(mtx_);
            if (hp.client_proto_ver != COOP_PROTO_VER) {
                WelcomePayload wp{};
                wp.status = static_cast<uint8_t>(WelcomeStatus::VersionMismatch);
                wp.assigned_slot = 0xFFu;
                wp.host_proto_ver = COOP_PROTO_VER;
                wp.host_build_id = COOP_BUILD_ID;
                wp.max_players = cfg_.max_players;
                send_raw(from_ip, from_port, PacketType::Welcome, &wp, sizeof(wp));
                return;
            }

            int assigned = -1;
            // Reconnect matching existing endpoint or nonce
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
                    if (!peers_[i].active) {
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
                send_raw(from_ip, from_port, PacketType::Welcome, &wp, sizeof(wp));
                log_msg("[CoopNet] Rejected join from '%s': session full (%u players)", hp.player_name, cfg_.max_players);
                return;
            }

            const bool is_new = !peers_[assigned].active || peers_[assigned].addr_ipv4 != from_ip || peers_[assigned].port != from_port;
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
            send_raw(from_ip, from_port, PacketType::Welcome, &wp, sizeof(wp));

            if (is_new) {
                log_msg("[CoopNet] Player '%s' joined slot %d (archetype=%u) -> sending catch-up state",
                        peers_[assigned].name, assigned, peers_[assigned].archetype_id);
                broadcast_roster_locked();
                send_rejoin_catchup_locked(from_ip, from_port);
            }
            return;
        }

        // Authenticate sender endpoint to its assigned guest slot (1..3)
        int sender_slot = -1;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            for (size_t i = 1; i < MAX_COOP_PLAYERS; ++i) {
                if (peers_[i].active && peers_[i].addr_ipv4 == from_ip && peers_[i].port == from_port) {
                    peers_[i].last_seen_ms = now;
                    sender_slot = static_cast<int>(i);
                    break;
                }
            }
        }
        if (sender_slot < 1) return;

        if (ptype == PacketType::Heartbeat) {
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
            }
            // Host-authoritative relay: forward Guest `sender_slot`'s transform to all other active guests!
            relay_from_slot(static_cast<uint8_t>(sender_slot), PacketType::PlayerTransform, &tf, sizeof(tf));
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
                log_msg("[CoopNet] Cutscene skip consensus reached (%u/%u players voted) -> broadcasting skip!",
                        exec.voters, exec.required);
                send_to_all(PacketType::CutsceneSkipExec, &exec, sizeof(exec));
            } else {
                log_msg("[CoopNet] Slot %d voted to skip cutscene (%u/%u voted; waiting for other players).",
                        sender_slot, voted, required);
            }
        } else if (ptype == PacketType::ActionReq && hdr.payload_len >= sizeof(ActionReqPayload)) {
            ActionReqPayload req{};
            std::memcpy(&req, payload, sizeof(req));
            req.instigator_slot = static_cast<uint8_t>(sender_slot);
            {
                std::lock_guard<std::mutex> lock(mtx_);
                if (pending_combat_.size() < 64) {
                    pending_combat_.push_back(req);
                }
            }
            if (req.kind == 2) {
                // Host-authoritative kill broadcast + record for late joiners
                {
                    std::lock_guard<std::mutex> lock(mtx_);
                    if (host_dead_entities_.size() < 512) {
                        bool seen = false;
                        for (uint64_t id : host_dead_entities_) {
                            if (id == req.target_net_id) { seen = true; break; }
                        }
                        if (!seen) host_dead_entities_.push_back(req.target_net_id);
                    }
                }
                EntityDeathPayload dp{req.target_net_id, req.instigator_slot};
                relay_from_slot(static_cast<uint8_t>(sender_slot), PacketType::EntityDeath, &dp, sizeof(dp));
                log_msg("[CoopNet] Guest slot %d killed entity %llu -> relayed EntityDeath to peers.",
                        sender_slot, static_cast<unsigned long long>(req.target_net_id));
            } else {
                relay_from_slot(static_cast<uint8_t>(sender_slot), PacketType::ActionReq, &req, sizeof(req));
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
                peers_[0].last_seen_ms = now;
                player_states_[tf.slot].active = true;
                player_states_[tf.slot].last_update_ms = now;
                player_states_[tf.slot].transform = tf;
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
            log_msg("[CoopNet] Received consensus CutsceneSkipExec (%u/%u players voted).",
                    exec.voters, exec.required);
        } else if (ptype == PacketType::ActionReq && hdr.payload_len >= sizeof(ActionReqPayload)) {
            ActionReqPayload req{};
            std::memcpy(&req, payload, sizeof(req));
            std::lock_guard<std::mutex> lock(mtx_);
            if (pending_combat_.size() < 64) {
                pending_combat_.push_back(req);
            }
        } else if (ptype == PacketType::EntityDeath && hdr.payload_len >= sizeof(EntityDeathPayload)) {
            EntityDeathPayload dp{};
            std::memcpy(&dp, payload, sizeof(dp));
            ActionReqPayload synthetic{};
            synthetic.kind = 2; // Authoritative Kill
            synthetic.instigator_slot = dp.killer_slot;
            synthetic.target_net_id = dp.target_net_id;
            synthetic.value = 100000.0f;
            std::lock_guard<std::mutex> lock(mtx_);
            if (pending_combat_.size() < 64) {
                pending_combat_.push_back(synthetic);
            }
        } else if (ptype == PacketType::WorldTime && hdr.payload_len >= sizeof(WorldTimePayload)) {
            WorldTimePayload wt{};
            std::memcpy(&wt, payload, sizeof(wt));
            std::lock_guard<std::mutex> lock(mtx_);
            pending_world_time_ = wt;
            has_pending_world_time_ = true;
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

void CoopNet::check_timeouts(uint64_t now) {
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
                cutscene_vote_mask_ &= static_cast<uint8_t>(~(1u << i));
                changed = true;
            }
        }
        if (changed) {
            broadcast_roster_locked();
        }
    } else if (welcome_ok_.load()) {
        if (peers_[0].last_seen_ms != 0 && (now - peers_[0].last_seen_ms) > PEER_TIMEOUT_MS) {
            log_msg("[CoopNet] Lost connection to host; re-entering handshake...");
            welcome_ok_.store(false);
        }
    }
}

void CoopNet::update_loopback_sim(uint64_t now) {
    if (!cfg_.loopback_mode || !cfg_.is_host) return;
    std::lock_guard<std::mutex> lock(mtx_);
    // Only synthesize virtual Guest 1 ("SimGrant") if no real network player occupies slot 1
    if (peers_[1].active && peers_[1].addr_ipv4 != 0) return;
    if (!player_states_[0].active || !(player_states_[0].transform.flags & PTF_LOADED)) return;

    const auto& host_tf = player_states_[0].transform;
    const float t = static_cast<float>(now % 60000ULL) * 0.001f;
    const float omega = 0.6283185f; // 10 s per circle
    const float radius = 4.0f;
    const float angle = t * omega;

    PlayerTransformPayload sim{};
    sim.slot = 1;
    sim.flags = PTF_LOADED;
    sim.stance = 0;
    sim.archetype_id = 1; // Grant
    sim.engine_frame = host_tf.engine_frame;
    sim.pos[0] = host_tf.pos[0] + radius * std::cos(angle);
    sim.pos[1] = host_tf.pos[1] + radius * std::sin(angle);
    sim.pos[2] = host_tf.pos[2];
    sim.vel[0] = -radius * omega * std::sin(angle);
    sim.vel[1] =  radius * omega * std::cos(angle);
    sim.vel[2] = 0.0f;
    sim.angles[0] = 0.0f;
    sim.angles[1] = 0.0f;
    sim.angles[2] = (angle + 1.5707963f) * 57.2957795f;
    sim.health = 100.0f;

    peers_[1].active = true;
    peers_[1].last_seen_ms = now;
    std::strncpy(peers_[1].name, "SimGrant", sizeof(peers_[1].name) - 1);
    player_states_[1].active = true;
    player_states_[1].last_update_ms = now;
    player_states_[1].transform = sim;
    std::strncpy(player_states_[1].name, "SimGrant", sizeof(player_states_[1].name) - 1);
}

void CoopNet::pump_loop() {
    uint8_t buf[1500];
    uint64_t last_hello_ms = 0;
    uint64_t last_hb_ms = 0;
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
                send_to_all(PacketType::Hello, &hp, sizeof(hp));
            } else if (welcome_ok_.load() && (now - last_hb_ms) >= 1000) {
                last_hb_ms = now;
                uint8_t hb = 1;
                send_to_all(PacketType::Heartbeat, &hb, sizeof(hb));
            }
        } else if ((now - last_hb_ms) >= 2000) {
            // Host periodically refreshes roster so guests never time out while host is in menu
            last_hb_ms = now;
            std::lock_guard<std::mutex> lock(mtx_);
            peers_[0].last_seen_ms = now;
            broadcast_roster_locked();
        }

        if ((now - last_maint_ms) >= 50) {
            last_maint_ms = now;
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
