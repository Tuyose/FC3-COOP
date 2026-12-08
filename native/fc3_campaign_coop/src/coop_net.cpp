#include "coop_net.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <cstring>

namespace fc3coop {

CoopNet::~CoopNet() {
    stop();
}

bool CoopNet::start(const Config& cfg) {
    if (running_.load()) return true;
    cfg_ = cfg;

    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        log_msg("[CoopNet] WSAStartup failed: %d", WSAGetLastError());
        return false;
    }

    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) {
        log_msg("[CoopNet] socket() failed: %d", WSAGetLastError());
        return false;
    }

    BOOL reuse = TRUE;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));

    u_long nonblock = 1;
    ioctlsocket(s, FIONBIO, &nonblock);

    sockaddr_in bind_addr{};
    bind_addr.sin_family = AF_INET;
    bind_addr.sin_addr.s_addr = INADDR_ANY;
    // Host binds fixed sync_port; Client binds ephemeral port so two instances can run on 1 PC.
    bind_addr.sin_port = cfg_.is_host ? htons(cfg_.sync_port) : htons(0);

    if (bind(s, reinterpret_cast<sockaddr*>(&bind_addr), sizeof(bind_addr)) == SOCKET_ERROR) {
        log_msg("[CoopNet] bind() failed on port %u: %d", cfg_.sync_port, WSAGetLastError());
        closesocket(s);
        return false;
    }

    sock_ = static_cast<uintptr_t>(s);
    local_slot_.store(cfg_.is_host ? 0 : 1);

    if (cfg_.is_host) {
        std::lock_guard<std::mutex> lock(mtx_);
        peers_[0].slot = 0;
        peers_[0].active = true;
        std::strncpy(peers_[0].name, cfg_.player_name.c_str(), sizeof(peers_[0].name) - 1);
    }

    running_.store(true);
    thread_ = std::thread(&CoopNet::pump_loop, this);
    log_msg("[CoopNet] Started (%s, port=%u, host_ip=%s, max_players=%u)",
            cfg_.is_host ? "HOST" : "CLIENT",
            cfg_.sync_port,
            cfg_.host_ip.c_str(),
            cfg_.max_players);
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
    for (const auto& p : peers_) {
        if (p.active) ++count;
    }
    return count;
}

void CoopNet::set_callback(PacketCallback cb) {
    std::lock_guard<std::mutex> lock(mtx_);
    callback_ = std::move(cb);
}

void CoopNet::send_raw(uint32_t ip, uint16_t port, PacketType type, const void* payload, size_t len) {
    if (!running_.load() || len > 1024) return;
    uint8_t buf[sizeof(PacketHeader) + 1024];
    PacketHeader hdr{};
    hdr.magic = COOP_MAGIC;
    hdr.version = COOP_PROTO_VER;
    hdr.type = static_cast<uint8_t>(type);
    hdr.sender_slot = local_slot_.load();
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

void CoopNet::send_to_all(PacketType type, const void* payload, size_t len) {
    if (cfg_.is_host) {
        std::vector<std::pair<uint32_t, uint16_t>> targets;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            for (size_t i = 1; i < MAX_COOP_PLAYERS; ++i) {
                if (peers_[i].active) {
                    targets.emplace_back(peers_[i].addr_ipv4, peers_[i].port);
                }
            }
        }
        for (const auto& t : targets) {
            send_raw(t.first, t.second, type, payload, len);
        }
    } else {
        in_addr addr{};
        if (inet_pton(AF_INET, cfg_.host_ip.c_str(), &addr) == 1) {
            send_raw(addr.s_addr, cfg_.sync_port, type, payload, len);
        }
    }
}

void CoopNet::broadcast_tether(const TetherPayload& pos) {
    send_to_all(PacketType::TetherPos, &pos, sizeof(pos));
}

void CoopNet::broadcast_cutscene(const CutscenePayload& cs) {
    send_to_all(PacketType::CutsceneCtrl, &cs, sizeof(cs));
}

void CoopNet::broadcast_mission(const MissionStatePayload& ms) {
    send_to_all(PacketType::MissionState, &ms, sizeof(ms));
}

void CoopNet::broadcast_world_progress(const WorldProgressPayload& wp) {
    send_to_all(PacketType::WorldProgress, &wp, sizeof(wp));
}

void CoopNet::handle_packet(uint32_t from_ip, uint16_t from_port, const uint8_t* buf, size_t len) {
    if (len < sizeof(PacketHeader)) return;
    PacketHeader hdr{};
    std::memcpy(&hdr, buf, sizeof(hdr));
    if (hdr.magic != COOP_MAGIC || hdr.version != COOP_PROTO_VER) return;
    if (sizeof(hdr) + hdr.payload_len > len) return;

    const uint8_t* payload = buf + sizeof(hdr);
    const uint64_t now = GetTickCount64();

    if (cfg_.is_host && static_cast<PacketType>(hdr.type) == PacketType::Hello) {
        std::lock_guard<std::mutex> lock(mtx_);
        int assigned = -1;
        for (size_t i = 1; i < cfg_.max_players && i < MAX_COOP_PLAYERS; ++i) {
            if (peers_[i].active && peers_[i].addr_ipv4 == from_ip && peers_[i].port == from_port) {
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
        if (assigned > 0) {
            peers_[assigned].slot = static_cast<uint8_t>(assigned);
            peers_[assigned].active = true;
            peers_[assigned].addr_ipv4 = from_ip;
            peers_[assigned].port = from_port;
            peers_[assigned].last_seen_ms = now;
            if (hdr.payload_len > 0) {
                size_t copy_len = hdr.payload_len < 31 ? hdr.payload_len : 31;
                std::memcpy(peers_[assigned].name, payload, copy_len);
                peers_[assigned].name[copy_len] = '\0';
            }
            log_msg("[CoopNet] Peer joined slot %d (%s)", assigned, peers_[assigned].name);
            uint8_t slot_ack = static_cast<uint8_t>(assigned);
            send_raw(from_ip, from_port, PacketType::Roster, &slot_ack, sizeof(slot_ack));
        }
        return;
    }

    if (!cfg_.is_host && static_cast<PacketType>(hdr.type) == PacketType::Roster && hdr.payload_len >= 1) {
        local_slot_.store(payload[0]);
        log_msg("[CoopNet] Assigned client slot %u by host", payload[0]);
        return;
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

void CoopNet::pump_loop() {
    uint8_t buf[1500];
    uint64_t last_hello_ms = 0;

    while (running_.load()) {
        const uint64_t now = GetTickCount64();
        if (!cfg_.is_host && (now - last_hello_ms) >= 2000) {
            last_hello_ms = now;
            send_to_all(PacketType::Hello, cfg_.player_name.c_str(), cfg_.player_name.size());
        }

        sockaddr_in from{};
        int from_len = sizeof(from);
        int n = recvfrom(static_cast<SOCKET>(sock_),
                         reinterpret_cast<char*>(buf),
                         sizeof(buf),
                         0,
                         reinterpret_cast<sockaddr*>(&from),
                         &from_len);
        if (n > 0) {
            handle_packet(from.sin_addr.s_addr, ntohs(from.sin_port), buf, static_cast<size_t>(n));
        } else {
            Sleep(10);
        }
    }
}

} // namespace fc3coop
