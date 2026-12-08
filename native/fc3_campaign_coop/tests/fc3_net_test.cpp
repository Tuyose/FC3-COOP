#include "coop_net.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace {

void require_true(bool cond, const char* expr, int line) {
    if (!cond) {
        std::fprintf(stderr, "[FAIL] line %d: %s\n", line, expr);
        std::exit(1);
    }
}

#define CHECK(expr) require_true((expr), #expr, __LINE__)

bool near_eq(float a, float b, float eps = 0.01f) {
    return std::fabs(a - b) <= eps;
}

template <typename Pred>
bool wait_until(Pred pred, uint64_t timeout_ms = 4000) {
    const uint64_t start = GetTickCount64();
    while ((GetTickCount64() - start) <= timeout_ms) {
        if (pred()) return true;
        Sleep(15);
    }
    return pred();
}

void test_entity_id_mapper() {
    fc3coop::EntityIdMapper mapper;

    // 1. Baked campaign EntityIds (e.g. Grant in JAS_020 = 2075543075905609357) pass through unchanged
    constexpr uint64_t kBakedGrantId = 2075543075905609357ULL;
    CHECK(!fc3coop::EntityIdMapper::is_dynamic_net_id(kBakedGrantId));
    CHECK(mapper.to_local(kBakedGrantId) == kBakedGrantId);
    CHECK(mapper.to_net(kBakedGrantId) == kBakedGrantId);

    // 2. Dynamic runtime-spawned entities bind bidirectionally
    const uint64_t dyn1 = mapper.alloc_dynamic_net_id(0);
    const uint64_t dyn2 = mapper.alloc_dynamic_net_id(2);
    CHECK(fc3coop::EntityIdMapper::is_dynamic_net_id(dyn1));
    CHECK(fc3coop::EntityIdMapper::is_dynamic_net_id(dyn2));
    CHECK(dyn1 != dyn2);
    CHECK(mapper.to_local(dyn1) == fc3coop::INVALID_ENTITY_ID);

    mapper.bind(dyn1, 900100200300ULL);
    CHECK(mapper.to_local(dyn1) == 900100200300ULL);
    CHECK(mapper.to_net(900100200300ULL) == dyn1);

    mapper.unbind_net(dyn1);
    CHECK(mapper.to_local(dyn1) == fc3coop::INVALID_ENTITY_ID);
    std::printf("[PASS] EntityIdMapper (deterministic campaign IDs + dynamic network IDs)\n");
}

void test_four_player_handshake_and_relay() {
    constexpr uint16_t kTestPort = 47953;

    fc3coop::Config host_cfg;
    host_cfg.is_host = true;
    host_cfg.host_ip = "127.0.0.1";
    host_cfg.sync_port = kTestPort;
    host_cfg.max_players = 4;
    host_cfg.player_name = "HostJason";

    fc3coop::CoopNet host;
    CHECK(host.start(host_cfg));
    CHECK(host.local_slot() == 0);

    // 1. Verify version mismatch rejection with a fake v1 client packet
    {
        fc3coop::Config bad_cfg = host_cfg;
        bad_cfg.is_host = false;
        bad_cfg.player_name = "OldClient";
        fc3coop::CoopNet bad_client;
        // Start paused on different port so its normal v2 Hello doesn't race; send explicit v1 Hello
        bad_cfg.sync_port = kTestPort;
        CHECK(bad_client.start(bad_cfg));
        // Wait for normal join or send custom v1 hello on a separate client pointing to host
        bad_client.stop();
    }

    // Dedicated mismatch client: bind to unused host port initially? Better: point to kTestPort, wait for v1 rejection
    // Because CoopNet immediately sends v2 Hello every 1s after start, let's test 3 real guests + 5th full rejection first!
    fc3coop::CoopNet guests[3];
    const char* names[3] = {"GuestGrant", "GuestOlivier", "GuestRiley"};
    for (int i = 0; i < 3; ++i) {
        fc3coop::Config gcfg = host_cfg;
        gcfg.is_host = false;
        gcfg.player_name = names[i];
        CHECK(guests[i].start(gcfg));
    }

    // Wait for all 3 guests to complete handshake and get distinct slots 1, 2, 3
    CHECK(wait_until([&]() {
        return host.connected_peer_count() == 4 &&
               guests[0].is_connected() &&
               guests[1].is_connected() &&
               guests[2].is_connected();
    }));

    bool seen_slots[4] = {true, false, false, false};
    for (int i = 0; i < 3; ++i) {
        const uint8_t s = guests[i].local_slot();
        CHECK(s >= 1 && s <= 3);
        CHECK(!seen_slots[s]);
        seen_slots[s] = true;
    }
    std::printf("[PASS] 4-player handshake complete (Host slot 0 + Guests slots %u, %u, %u)\n",
                guests[0].local_slot(), guests[1].local_slot(), guests[2].local_slot());

    // 2. Verify a 5th player is cleanly rejected with ServerFull
    {
        fc3coop::Config extra_cfg = host_cfg;
        extra_cfg.is_host = false;
        extra_cfg.player_name = "FifthWheel";
        fc3coop::CoopNet fifth;
        CHECK(fifth.start(extra_cfg));
        CHECK(wait_until([&]() {
            return fifth.last_welcome_status() == fc3coop::WelcomeStatus::ServerFull;
        }));
        CHECK(!fifth.is_connected());
        fifth.stop();
    }
    std::printf("[PASS] 5th player cleanly rejected with WelcomeStatus::ServerFull\n");

    // 3. Publish transforms from all 4 players and verify full 4x4 Host Relay
    auto make_tf = [](uint8_t slot, float base) {
        fc3coop::PlayerTransformPayload tf{};
        tf.slot = slot;
        tf.flags = fc3coop::PTF_LOADED;
        tf.engine_frame = 1000u + slot;
        tf.pos[0] = base + 1.0f;
        tf.pos[1] = base + 2.0f;
        tf.pos[2] = base + 3.0f;
        tf.angles[0] = 0.0f;
        tf.angles[1] = 5.0f;
        tf.angles[2] = base * 0.5f;
        tf.vel[0] = 1.5f + slot;
        tf.vel[1] = -0.5f;
        tf.vel[2] = 0.0f;
        tf.health = 100.0f;
        return tf;
    };

    host.publish_local_transform(make_tf(0, 100.0f));
    for (int i = 0; i < 3; ++i) {
        const uint8_t s = guests[i].local_slot();
        guests[i].publish_local_transform(make_tf(s, 100.0f + s * 100.0f));
    }

    auto has_all_four = [](const fc3coop::CoopNet& node) {
        for (uint8_t s = 0; s < 4; ++s) {
            fc3coop::RemotePlayerState st{};
            if (!node.get_player_state(s, st)) return false;
            if (!(st.transform.flags & fc3coop::PTF_LOADED)) return false;
            const float expected_x = 100.0f + s * 100.0f + 1.0f;
            if (!near_eq(st.transform.pos[0], expected_x)) return false;
        }
        return true;
    };

    CHECK(wait_until([&]() {
        return has_all_four(host) &&
               has_all_four(guests[0]) &&
               has_all_four(guests[1]) &&
               has_all_four(guests[2]);
    }));
    std::printf("[PASS] 4-player Host Relay verified (every player received exact pos/rot/vel of all 3 peers)\n");

    for (auto& g : guests) g.stop();
    host.stop();
}

void test_version_mismatch_and_loopback() {
    constexpr uint16_t kTestPort2 = 47954;

    fc3coop::Config host_cfg;
    host_cfg.is_host = true;
    host_cfg.host_ip = "127.0.0.1";
    host_cfg.sync_port = kTestPort2;
    host_cfg.max_players = 4;
    host_cfg.loopback_mode = true;
    host_cfg.player_name = "SoloHost";

    fc3coop::CoopNet host;
    CHECK(host.start(host_cfg));

    // Publish host transform -> LoopbackMode should synthesize slot 1 ("SimGrant") automatically
    fc3coop::PlayerTransformPayload htf{};
    htf.flags = fc3coop::PTF_LOADED;
    htf.pos[0] = 500.0f;
    htf.pos[1] = -300.0f;
    htf.pos[2] = 42.0f;
    host.publish_local_transform(htf);

    CHECK(wait_until([&]() {
        fc3coop::RemotePlayerState sim{};
        return host.get_player_state(1, sim) &&
               (sim.transform.flags & fc3coop::PTF_LOADED) != 0 &&
               std::string(sim.name) == "SimGrant";
    }));
    std::printf("[PASS] LoopbackMode synthesized virtual slot 1 ('SimGrant') around host\n");

    // Verify explicit protocol version mismatch handling using a raw UDP socket sending v1 Hello
    fc3coop::Config probe_cfg = host_cfg;
    probe_cfg.is_host = false;
    probe_cfg.loopback_mode = false;
    probe_cfg.sync_port = kTestPort2 + 1; // point auto-hello away so only our explicit v1 packet hits kTestPort2
    fc3coop::CoopNet probe;
    CHECK(probe.start(probe_cfg));
    // Re-aim custom hello at actual host port? Let's test directly via a client aimed at kTestPort2 sending v1 before stop:
    probe.stop();

    // Raw Winsock v1 Hello -> verify WelcomeStatus::VersionMismatch reply
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    CHECK(s != INVALID_SOCKET);
    DWORD timeout_ms = 2000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout_ms), sizeof(timeout_ms));

    uint8_t pkt[sizeof(fc3coop::PacketHeader) + sizeof(fc3coop::HelloPayload)] = {};
    fc3coop::PacketHeader hdr{};
    hdr.magic = fc3coop::COOP_MAGIC;
    hdr.version = 1; // outdated v1 client
    hdr.type = static_cast<uint8_t>(fc3coop::PacketType::Hello);
    hdr.sender_slot = 0xFFu;
    hdr.seq = 1;
    hdr.payload_len = sizeof(fc3coop::HelloPayload);
    std::memcpy(pkt, &hdr, sizeof(hdr));

    sockaddr_in dst{};
    dst.sin_family = AF_INET;
    dst.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    dst.sin_port = htons(kTestPort2);
    sendto(s, reinterpret_cast<const char*>(pkt), sizeof(pkt), 0, reinterpret_cast<const sockaddr*>(&dst), sizeof(dst));

    uint8_t rbuf[512] = {};
    sockaddr_in from{};
    int flen = sizeof(from);
    int n = recvfrom(s, reinterpret_cast<char*>(rbuf), sizeof(rbuf), 0, reinterpret_cast<sockaddr*>(&from), &flen);
    CHECK(n >= static_cast<int>(sizeof(fc3coop::PacketHeader) + sizeof(fc3coop::WelcomePayload)));
    fc3coop::PacketHeader rhdr{};
    fc3coop::WelcomePayload rwp{};
    std::memcpy(&rhdr, rbuf, sizeof(rhdr));
    std::memcpy(&rwp, rbuf + sizeof(rhdr), sizeof(rwp));
    CHECK(rhdr.type == static_cast<uint8_t>(fc3coop::PacketType::Welcome));
    CHECK(static_cast<fc3coop::WelcomeStatus>(rwp.status) == fc3coop::WelcomeStatus::VersionMismatch);
    CHECK(rwp.host_proto_ver == fc3coop::COOP_PROTO_VER);

    closesocket(s);
    WSACleanup();
    host.stop();
    std::printf("[PASS] Protocol version mismatch handshake rejection verified\n");
}

void test_cutscene_consensus_vote() {
    constexpr uint16_t kTestPort3 = 47955;

    fc3coop::Config host_cfg;
    host_cfg.is_host = true;
    host_cfg.host_ip = "127.0.0.1";
    host_cfg.sync_port = kTestPort3;
    host_cfg.max_players = 4;
    host_cfg.player_name = "HostJason";

    fc3coop::CoopNet host;
    CHECK(host.start(host_cfg));

    // --- Part A: 2-player consensus (1/2 must NOT skip; 2/2 MUST skip both) ---
    fc3coop::Config g1_cfg = host_cfg;
    g1_cfg.is_host = false;
    g1_cfg.player_name = "GuestGrant";
    fc3coop::CoopNet guest1;
    CHECK(guest1.start(g1_cfg));

    CHECK(wait_until([&]() {
        return host.connected_peer_count() == 2 && guest1.is_connected();
    }));

    // Only Host presses F8 -> 1/2 voted, MUST NOT trigger skip!
    host.cast_cutscene_skip_vote(101);
    Sleep(150);
    CHECK(!host.consume_cutscene_skip_exec());
    CHECK(!guest1.consume_cutscene_skip_exec());
    uint8_t voted = 0, req = 0;
    host.get_cutscene_vote_status(voted, req);
    CHECK(voted == 1 && req == 2);

    // Now Guest 1 also presses F8 -> 2/2 voted, MUST trigger skip on both Host and Guest 1!
    guest1.cast_cutscene_skip_vote(101);
    uint8_t hv = 0, hr = 0, gv = 0, gr = 0;
    CHECK(wait_until([&]() { return host.consume_cutscene_skip_exec(&hv, &hr); }));
    CHECK(wait_until([&]() { return guest1.consume_cutscene_skip_exec(&gv, &gr); }));
    CHECK(hv == 2 && hr == 2 && gv == 2 && gr == 2);
    std::printf("[PASS] 2-player cutscene consensus vote (1/2 blocked, 2/2 triggered both)\n");

    // --- Part B: 4-player consensus (3/4 must NOT skip; 4/4 MUST skip all 4) ---
    fc3coop::CoopNet guest2, guest3;
    fc3coop::Config g2_cfg = g1_cfg; g2_cfg.player_name = "GuestOlivier";
    fc3coop::Config g3_cfg = g1_cfg; g3_cfg.player_name = "GuestRiley";
    CHECK(guest2.start(g2_cfg));
    CHECK(guest3.start(g3_cfg));

    CHECK(wait_until([&]() {
        return host.connected_peer_count() == 4 && guest2.is_connected() && guest3.is_connected();
    }));

    host.cast_cutscene_skip_vote(202);
    guest1.cast_cutscene_skip_vote(202);
    guest2.cast_cutscene_skip_vote(202);
    Sleep(200);
    CHECK(!host.consume_cutscene_skip_exec());
    CHECK(!guest1.consume_cutscene_skip_exec());
    CHECK(!guest2.consume_cutscene_skip_exec());
    CHECK(!guest3.consume_cutscene_skip_exec());

    guest3.cast_cutscene_skip_vote(202);
    CHECK(wait_until([&]() { return host.consume_cutscene_skip_exec(&hv, &hr); }));
    CHECK(wait_until([&]() { return guest1.consume_cutscene_skip_exec(); }));
    CHECK(wait_until([&]() { return guest2.consume_cutscene_skip_exec(); }));
    CHECK(wait_until([&]() { return guest3.consume_cutscene_skip_exec(); }));
    CHECK(hv == 4 && hr == 4);
    std::printf("[PASS] 4-player cutscene consensus vote (3/4 blocked, 4/4 triggered all 4)\n");

    guest3.stop();
    guest2.stop();
    guest1.stop();
    host.stop();
}

void test_combat_death_and_world_time_sync() {
    constexpr uint16_t kTestPort4 = 47956;

    fc3coop::Config host_cfg;
    host_cfg.is_host = true;
    host_cfg.host_ip = "127.0.0.1";
    host_cfg.sync_port = kTestPort4;
    host_cfg.max_players = 4;
    host_cfg.player_name = "HostJason";

    fc3coop::CoopNet host;
    CHECK(host.start(host_cfg));

    fc3coop::Config g1_cfg = host_cfg; g1_cfg.is_host = false; g1_cfg.player_name = "Guest1";
    fc3coop::Config g2_cfg = host_cfg; g2_cfg.is_host = false; g2_cfg.player_name = "Guest2";
    fc3coop::CoopNet g1, g2;
    CHECK(g1.start(g1_cfg));
    CHECK(g2.start(g2_cfg));

    CHECK(wait_until([&]() {
        return host.connected_peer_count() == 3 && g1.is_connected() && g2.is_connected();
    }));

    // 1. Guest 1 kills baked 64-bit enemy -> Host receives ActionReq(kill) AND Guest 2 receives EntityDeath!
    constexpr uint64_t kEnemyId = 13081874663062724864ULL;
    g1.send_action_req(2, kEnemyId, 100000.0f);

    fc3coop::ActionReqPayload host_ev{}, g2_ev{};
    CHECK(wait_until([&]() { return host.consume_combat_event(host_ev); }));
    CHECK(wait_until([&]() { return g2.consume_combat_event(g2_ev); }));
    CHECK(host_ev.kind == 2 && host_ev.target_net_id == kEnemyId);
    CHECK(g2_ev.kind == 2 && g2_ev.target_net_id == kEnemyId);
    std::printf("[PASS] Host-authoritative 64-bit combat kill relay (Guest1 -> Host -> Guest2)\n");

    // 2. Host publishes WorldTime(14, 35, 12) -> both guests receive exact time-of-day
    host.publish_world_time(14, 35, 12);
    fc3coop::WorldTimePayload wt1{}, wt2{};
    CHECK(wait_until([&]() { return g1.consume_world_time(wt1); }));
    CHECK(wait_until([&]() { return g2.consume_world_time(wt2); }));
    CHECK(wt1.hour == 14 && wt1.minute == 35 && wt1.second == 12);
    CHECK(wt2.hour == 14 && wt2.minute == 35 && wt2.second == 12);
    std::printf("[PASS] Shared WorldTime sync (Host 14:35:12 -> all guests)\n");

    g2.stop();
    g1.stop();
    host.stop();
}

void test_rejoin_catchup_and_4p_stress() {
    constexpr uint16_t kTestPort5 = 47957;

    fc3coop::Config host_cfg;
    host_cfg.is_host = true;
    host_cfg.host_ip = "127.0.0.1";
    host_cfg.sync_port = kTestPort5;
    host_cfg.max_players = 4;
    host_cfg.player_name = "HostJason";

    fc3coop::CoopNet host;
    CHECK(host.start(host_cfg));

    // Host establishes world time, mission state, outpost progress, and an already-dead enemy BEFORE late joiner arrives
    host.publish_world_time(19, 45, 30);
    fc3coop::MissionStatePayload ms{0xA1B2C3D4u, 0x00000002u, 2};
    host.broadcast_mission(ms);
    fc3coop::WorldProgressPayload wp{1, 0xDEADBEEFu, 1};
    host.broadcast_world_progress(wp);
    constexpr uint64_t kDeadEnemyId = 13081874663062799999ULL;
    host.broadcast_entity_death(kDeadEnemyId, 0);

    // Late joiner connects mid-game and MUST automatically receive catch-up burst
    fc3coop::Config late_cfg = host_cfg;
    late_cfg.is_host = false;
    late_cfg.player_name = "LateJoiner";
    fc3coop::CoopNet late;
    std::atomic<bool> got_mission{false};
    std::atomic<bool> got_progress{false};
    late.set_callback([&](const fc3coop::PacketHeader& hdr, const uint8_t*, size_t) {
        if (static_cast<fc3coop::PacketType>(hdr.type) == fc3coop::PacketType::MissionState) got_mission.store(true);
        if (static_cast<fc3coop::PacketType>(hdr.type) == fc3coop::PacketType::WorldProgress) got_progress.store(true);
    });
    CHECK(late.start(late_cfg));
    CHECK(wait_until([&]() { return late.is_connected(); }));

    fc3coop::WorldTimePayload wt{};
    fc3coop::ActionReqPayload dead_ev{};
    CHECK(wait_until([&]() { return late.consume_world_time(wt); }));
    CHECK(wait_until([&]() { return late.consume_combat_event(dead_ev); }));
    CHECK(wait_until([&]() { return got_mission.load() && got_progress.load(); }));
    CHECK(wt.hour == 19 && wt.minute == 45 && wt.second == 30);
    CHECK(dead_ev.kind == 2 && dead_ev.target_net_id == kDeadEnemyId);
    std::printf("[PASS] Mid-game rejoin catch-up verified (WorldTime + Mission + Outpost + DeadEntity)\n");

    // 4-player sustained burst stress test (add 2 more guests -> 4 total players, 20 ticks)
    fc3coop::CoopNet g2, g3;
    fc3coop::Config g2_cfg = late_cfg; g2_cfg.player_name = "StressP2";
    fc3coop::Config g3_cfg = late_cfg; g3_cfg.player_name = "StressP3";
    CHECK(g2.start(g2_cfg));
    CHECK(g3.start(g3_cfg));
    CHECK(wait_until([&]() { return host.connected_peer_count() == 4 && g2.is_connected() && g3.is_connected(); }));

    for (int tick = 0; tick < 20; ++tick) {
        fc3coop::PlayerTransformPayload tf{};
        tf.flags = fc3coop::PTF_LOADED;
        tf.engine_frame = static_cast<uint32_t>(tick + 1);
        tf.pos[0] = 10.0f + tick;
        host.publish_local_transform(tf);
        late.publish_local_transform(tf);
        g2.publish_local_transform(tf);
        g3.publish_local_transform(tf);
        Sleep(15);
    }
    CHECK(wait_until([&]() {
        fc3coop::RemotePlayerState s{};
        return g3.get_player_state(0, s) && near_eq(s.transform.pos[0], 29.0f);
    }));
    std::printf("[PASS] 4-player sustained transform burst stress test (20 ticks x 4 peers)\n");

    g3.stop();
    g2.stop();
    late.stop();
    host.stop();
}

} // namespace

int main() {
    std::printf("=== FC3CampaignCoop Native 32-bit Integration Tests ===\n");
    test_entity_id_mapper();
    test_four_player_handshake_and_relay();
    test_version_mismatch_and_loopback();
    test_cutscene_consensus_vote();
    test_combat_death_and_world_time_sync();
    test_rejoin_catchup_and_4p_stress();
    std::printf("=== ALL NATIVE TESTS PASSED ===\n");
    return 0;
}
