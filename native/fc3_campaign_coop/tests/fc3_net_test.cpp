#include "coop_net.h"
#include "networking/reliable_channel.h"
#include "movement/snapshot_buffer.h"
#include "persistence/save_store.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_set>
#include <vector>

namespace {

void require_true(bool cond, const char* expr, int line) {
    if (!cond) {
        std::fprintf(stderr, "[FAIL] line %d: %s\n", line, expr);
        std::exit(1);
    }
}

#define CHECK(expr) require_true((expr), #expr, __LINE__)

bool near_eq(float a, float b, float eps = 0.05f) {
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

void test_reliable_channel_loss_and_dedup() {
    fc3coop::ReliableChannel sender;
    fc3coop::ReliableChannel receiver;

    std::unordered_set<uint16_t> delivered;
    uint64_t now = 1000;

    // Enqueue 12 reliable messages; simulate dropping every 3rd initial packet (33% loss)
    for (int i = 0; i < 12; ++i) {
        uint32_t payload = static_cast<uint32_t>(i + 1);
        uint16_t seq = sender.enqueue_reliable(fc3coop::PacketType::MissionState, &payload, sizeof(payload), now);

        if (i % 3 != 0) {
            fc3coop::PacketHeader hdr{};
            hdr.magic = fc3coop::COOP_MAGIC;
            hdr.version = fc3coop::COOP_PROTO_VER;
            hdr.type = static_cast<uint8_t>(fc3coop::PacketType::MissionState);
            hdr.flags = fc3coop::PKT_FLAG_RELIABLE;
            hdr.seq = seq;
            sender.write_ack_fields(hdr);

            CHECK(receiver.on_packet_received(hdr, now + 20));
            delivered.insert(seq);
            // Sending exact same packet again MUST be rejected as duplicate!
            CHECK(!receiver.on_packet_received(hdr, now + 25));
        }
        now += 10;
    }

    CHECK(delivered.size() == 8); // 4 were dropped
    CHECK(receiver.metrics().duplicates_dropped == 8);

    // Receiver sends ACK back to sender -> sender should ACK those 8 and keep 4 in flight
    fc3coop::PacketHeader ack_hdr{};
    ack_hdr.flags = fc3coop::PKT_FLAG_ACK_ONLY;
    receiver.write_ack_fields(ack_hdr);
    CHECK(!sender.on_packet_received(ack_hdr, now + 40));
    CHECK(sender.in_flight_count() == 4);

    // Advance clock past RTO -> collect retransmits for the 4 dropped packets and deliver them
    now += sender.current_rto_ms() + 50;
    std::vector<fc3coop::PendingReliablePacket> retx;
    sender.collect_retransmits(now, retx);
    CHECK(retx.size() == 4);

    for (const auto& p : retx) {
        fc3coop::PacketHeader hdr{};
        hdr.magic = fc3coop::COOP_MAGIC;
        hdr.version = fc3coop::COOP_PROTO_VER;
        hdr.type = static_cast<uint8_t>(p.type);
        hdr.flags = fc3coop::PKT_FLAG_RELIABLE;
        hdr.seq = p.seq;
        CHECK(receiver.on_packet_received(hdr, now + 15));
        delivered.insert(p.seq);
    }
    CHECK(delivered.size() == 12);

    // Final ACK clears all in-flight packets on sender
    receiver.write_ack_fields(ack_hdr);
    sender.on_packet_received(ack_hdr, now + 35);
    CHECK(sender.in_flight_count() == 0);

    // Test unreliable sequenced staleness rejection
    fc3coop::PacketHeader u1{};
    u1.type = static_cast<uint8_t>(fc3coop::PacketType::PlayerTransform);
    u1.flags = fc3coop::PKT_FLAG_NONE;
    u1.seq = 10;
    CHECK(receiver.on_packet_received(u1, now + 50));
    u1.seq = 8; // Out-of-order stale snapshot -> MUST drop
    CHECK(!receiver.on_packet_received(u1, now + 55));
    CHECK(receiver.metrics().stale_dropped == 1);

    std::printf("[PASS] ReliableChannel (33%% loss retransmit convergence, duplicate & stale filtering)\n");
}

void test_snapshot_buffer_interpolation() {
    fc3coop::SnapshotBuffer buf;

    // Push 4 snapshots at 50 ms intervals moving along +X at 4 m/s and rotating across +pi/-pi wrap
    auto make_tf = [](float x, float vx, float yaw) {
        fc3coop::PlayerTransformPayload tf{};
        tf.flags = fc3coop::PTF_LOADED;
        tf.pos[0] = x;
        tf.vel[0] = vx;
        tf.angles[2] = yaw;
        tf.health = 100.0f;
        return tf;
    };

    buf.push(make_tf(0.0f, 4.0f,  3.00f), 1000, 1000);
    buf.push(make_tf(0.2f, 4.0f,  3.10f), 1050, 1050);
    buf.push(make_tf(0.4f, 4.0f, -3.08f), 1100, 1100); // Crosses +pi -> -pi
    buf.push(make_tf(0.6f, 4.0f, -2.98f), 1150, 1150);

    const uint64_t delay = static_cast<uint64_t>(buf.interp_delay_ms());
    fc3coop::InterpolatedPlayerState st{};
    // Sample midpoint between 1050 and 1100 -> render_time = 1075 + delay
    CHECK(buf.sample(1075 + delay, st));
    CHECK(st.valid && !st.extrapolating && !st.teleported);
    CHECK(near_eq(st.pos[0], 0.30f, 0.03f));
    // Shortest-arc angle between +3.10 and -3.08 should be near +-pi (|yaw| > 3.0), NOT near 0!
    CHECK(std::fabs(st.angles[2]) > 3.0f);

    // Bounded extrapolation ahead of latest snapshot
    CHECK(buf.sample(1250 + delay, st));
    CHECK(st.valid && st.extrapolating);
    CHECK(st.pos[0] > 0.6f && st.pos[0] < 1.2f);

    // Teleport discontinuity (> 15 m) snaps cleanly instead of interpolating through terrain
    buf.push(make_tf(100.0f, 0.0f, 0.0f), 1300, 1300);
    CHECK(buf.sample(1280 + delay, st));
    CHECK(st.valid && st.teleported && near_eq(st.pos[0], 100.0f, 0.01f));

    std::printf("[PASS] SnapshotBuffer (Hermite interp, pi-wrap yaw, bounded extrap, teleport snap)\n");
}

void test_atomic_save_store_and_corruption_recovery() {
    wchar_t tmp_dir[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, tmp_dir);
    const std::wstring save_path = std::wstring(tmp_dir) + L"fc3_coop_test_campaign.json";
    const std::wstring bak_path = save_path + L".bak";
    DeleteFileW(save_path.c_str());
    DeleteFileW(bak_path.c_str());

    fc3coop::CampaignSaveData d1{};
    d1.host_name = "HostJason";
    d1.last_mission_hash = 0x12345678u;
    d1.last_stage_hash = 0x00000005u;
    d1.last_mission_state = 2;
    d1.has_host_pos = true;
    d1.host_pos[0] = 101.5f;
    d1.host_pos[1] = -202.25f;
    d1.host_pos[2] = 45.0f;
    d1.host_pos[3] = 1.57f;
    d1.has_world_time = true;
    d1.world_hour = 16;
    d1.world_minute = 20;
    d1.world_second = 10;
    d1.completed_items = {0xAAA1u, 0xBBB2u};
    d1.dead_entities = {13081874663062724864ULL, 13081874663062799999ULL};

    CHECK(fc3coop::SaveStore::save_campaign(save_path, d1));

    // Second save rotates d1 into .bak
    fc3coop::CampaignSaveData d2 = d1;
    d2.last_mission_hash = 0x87654321u;
    CHECK(fc3coop::SaveStore::save_campaign(save_path, d2));

    fc3coop::CampaignSaveData loaded{};
    bool used_bak = false;
    CHECK(fc3coop::SaveStore::load_campaign(save_path, loaded, &used_bak));
    CHECK(!used_bak);
    CHECK(loaded.last_mission_hash == 0x87654321u);
    CHECK(loaded.completed_items.size() == 2);
    CHECK(loaded.dead_entities.size() == 2);
    CHECK(loaded.world_hour == 16 && loaded.world_minute == 20);

    // Corrupt primary save file -> SaveStore MUST detect checksum mismatch and recover from .bak!
    {
        FILE* fp = _wfopen(save_path.c_str(), L"wb");
        CHECK(fp != nullptr);
        const char* bad = "{\n  \"format_version\": 2,\n  \"host_name\": \"TAMPERED\",\n  \"checksum_fnv1a\": 12345\n}\n";
        std::fwrite(bad, 1, std::strlen(bad), fp);
        std::fclose(fp);
    }

    fc3coop::CampaignSaveData recovered{};
    CHECK(fc3coop::SaveStore::load_campaign(save_path, recovered, &used_bak));
    CHECK(used_bak);
    CHECK(recovered.last_mission_hash == 0x12345678u);
    CHECK(recovered.host_name == "HostJason");

    DeleteFileW(save_path.c_str());
    DeleteFileW(bak_path.c_str());
    std::printf("[PASS] SaveStore (atomic write, FNV-1a checksum verification, .bak corruption recovery)\n");
}

void test_entity_id_mapper() {
    fc3coop::EntityIdMapper mapper;

    constexpr uint64_t kBakedGrantId = 2075543075905609357ULL;
    CHECK(!fc3coop::EntityIdMapper::is_dynamic_net_id(kBakedGrantId));
    CHECK(mapper.to_local(kBakedGrantId) == kBakedGrantId);
    CHECK(mapper.to_net(kBakedGrantId) == kBakedGrantId);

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

void test_four_player_handshake_relay_and_clean_disconnect() {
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

    fc3coop::CoopNet guests[3];
    const char* names[3] = {"GuestGrant", "GuestOlivier", "GuestRiley"};
    for (int i = 0; i < 3; ++i) {
        fc3coop::Config gcfg = host_cfg;
        gcfg.is_host = false;
        gcfg.player_name = names[i];
        CHECK(guests[i].start(gcfg));
    }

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

    // 5th player rejected with ServerFull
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

    auto make_tf = [](uint8_t slot, float base) {
        fc3coop::PlayerTransformPayload tf{};
        tf.slot = slot;
        tf.flags = fc3coop::PTF_LOADED;
        tf.engine_frame = 1000u + slot;
        tf.pos[0] = base + 1.0f;
        tf.pos[1] = base + 2.0f;
        tf.pos[2] = base + 3.0f;
        tf.angles[2] = base * 0.01f;
        tf.vel[0] = 1.5f + slot;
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

    // Verify SnapshotBuffer interpolation is populated on host for guest slot
    fc3coop::InterpolatedPlayerState interp{};
    CHECK(host.sample_interpolated_player(guests[0].local_slot(), GetTickCount64(), interp));
    CHECK(interp.valid);
    std::printf("[PASS] 4-player Host Relay + SnapshotBuffer feed verified\n");

    // Clean Disconnect: stopping guests[2] must immediately drop host.connected_peer_count() to 3 (< 1s, no 8s wait!)
    guests[2].stop();
    CHECK(wait_until([&]() { return host.connected_peer_count() == 3; }, 1000));
    std::printf("[PASS] Clean Disconnect packet immediately freed peer slot on Host\n");

    guests[1].stop();
    guests[0].stop();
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

    // Outdated v2 Hello -> MUST receive WelcomeStatus::VersionMismatch
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    CHECK(s != INVALID_SOCKET);
    DWORD timeout_ms = 2000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout_ms), sizeof(timeout_ms));

    uint8_t pkt[sizeof(fc3coop::PacketHeader) + sizeof(fc3coop::HelloPayload)] = {};
    fc3coop::PacketHeader hdr{};
    hdr.magic = fc3coop::COOP_MAGIC;
    hdr.version = 2; // outdated v2 client
    hdr.type = static_cast<uint8_t>(fc3coop::PacketType::Hello);
    hdr.sender_slot = 0xFFu;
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
    std::printf("[PASS] Protocol v2 -> v3 version mismatch handshake rejection verified\n");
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

    fc3coop::Config g1_cfg = host_cfg;
    g1_cfg.is_host = false;
    g1_cfg.player_name = "GuestGrant";
    fc3coop::CoopNet guest1;
    CHECK(guest1.start(g1_cfg));

    CHECK(wait_until([&]() {
        return host.connected_peer_count() == 2 && guest1.is_connected();
    }));

    host.cast_cutscene_skip_vote(101);
    Sleep(150);
    CHECK(!host.consume_cutscene_skip_exec());
    CHECK(!guest1.consume_cutscene_skip_exec());
    uint8_t voted = 0, req = 0;
    host.get_cutscene_vote_status(voted, req);
    CHECK(voted == 1 && req == 2);

    guest1.cast_cutscene_skip_vote(101);
    uint8_t hv = 0, hr = 0, gv = 0, gr = 0;
    CHECK(wait_until([&]() { return host.consume_cutscene_skip_exec(&hv, &hr); }));
    CHECK(wait_until([&]() { return guest1.consume_cutscene_skip_exec(&gv, &gr); }));
    CHECK(hv == 2 && hr == 2 && gv == 2 && gr == 2);
    std::printf("[PASS] Reliable 2-player cutscene consensus vote (1/2 blocked, 2/2 triggered both)\n");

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

    constexpr uint64_t kEnemyId = 13081874663062724864ULL;
    g1.send_action_req(2, kEnemyId, 100000.0f);

    fc3coop::ActionReqPayload host_ev{}, g2_ev{};
    CHECK(wait_until([&]() { return host.consume_combat_event(host_ev); }));
    CHECK(wait_until([&]() { return g2.consume_combat_event(g2_ev); }));
    CHECK(host_ev.kind == 2 && host_ev.target_net_id == kEnemyId);
    CHECK(g2_ev.kind == 2 && g2_ev.target_net_id == kEnemyId);
    std::printf("[PASS] Reliable 64-bit combat kill relay (Guest1 -> Host -> Guest2)\n");

    host.publish_world_time(14, 35, 12);
    fc3coop::WorldTimePayload wt1{}, wt2{};
    CHECK(wait_until([&]() { return g1.consume_world_time(wt1); }));
    CHECK(wait_until([&]() { return g2.consume_world_time(wt2); }));
    CHECK(wt1.hour == 14 && wt1.minute == 35 && wt1.second == 12);
    CHECK(wt2.hour == 14 && wt2.minute == 35 && wt2.second == 12);
    std::printf("[PASS] Reliable WorldTime sync (Host 14:35:12 -> all guests)\n");

    // 3. Shared VehicleState relay (Guest1 -> Host -> Guest2)
    fc3coop::VehicleStatePayload vs{};
    vs.vehicle_net_id = 13081874663062711111ULL;
    vs.driver_slot = g1.local_slot();
    vs.seat_mask = static_cast<uint8_t>(1u << g1.local_slot());
    vs.pos[0] = 250.5f; vs.pos[1] = -120.25f; vs.pos[2] = 18.0f;
    vs.angles[2] = 1.25f;
    g1.publish_vehicle_state(vs);
    fc3coop::VehicleStatePayload h_vs{}, g2_vs{};
    CHECK(wait_until([&]() { return host.consume_vehicle_state(h_vs); }));
    CHECK(wait_until([&]() { return g2.consume_vehicle_state(g2_vs); }));
    CHECK(h_vs.vehicle_net_id == vs.vehicle_net_id && near_eq(h_vs.pos[0], 250.5f));
    CHECK(g2_vs.vehicle_net_id == vs.vehicle_net_id && near_eq(g2_vs.angles[2], 1.25f));
    std::printf("[PASS] Shared VehicleState relay (Guest1 -> Host -> Guest2)\n");

    // 4. Host-authoritative NpcSnapshot broadcast (Host -> Guests)
    fc3coop::NpcSnapshotPayload ns{};
    ns.count = 2;
    ns.entries[0] = {kEnemyId, {10.0f, 20.0f, 30.0f}, 0.5f, 0x05, 80};
    ns.entries[1] = {kEnemyId + 1, {15.0f, 25.0f, 30.0f}, -1.0f, 0x03, 100};
    host.publish_npc_snapshot(ns);
    fc3coop::NpcSnapshotPayload rx_ns{};
    CHECK(wait_until([&]() { return g1.consume_npc_snapshot(rx_ns); }));
    CHECK(rx_ns.count == 2 && rx_ns.entries[0].net_id == kEnemyId && rx_ns.entries[0].health_pct == 80);
    std::printf("[PASS] Host-authoritative NpcSnapshot broadcast (Host -> Guests)\n");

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

    host.publish_world_time(19, 45, 30);
    fc3coop::MissionStatePayload ms{1u, 0xA1B2C3D4u, 0x00000002u, 2};
    host.broadcast_mission(ms);
    fc3coop::WorldProgressPayload wp{1, 0xDEADBEEFu, 1};
    host.broadcast_world_progress(wp);
    constexpr uint64_t kDeadEnemyId = 13081874663062799999ULL;
    host.broadcast_entity_death(kDeadEnemyId, 0);

    fc3coop::EntitySpawnPayload dyn_sp{};
    dyn_sp.net_id = host.entity_ids().alloc_dynamic_net_id(0);
    dyn_sp.owner_slot = 0;
    dyn_sp.kind = 3;
    dyn_sp.pos[0] = 10.0f; dyn_sp.pos[1] = 20.0f; dyn_sp.pos[2] = 30.0f;
    std::strncpy(dyn_sp.archetype, "weapons:FC3/AK47", sizeof(dyn_sp.archetype) - 1);
    host.broadcast_entity_spawn(dyn_sp);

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
    fc3coop::MissionStatePayload rx_ms{};
    fc3coop::EntitySpawnPayload rx_sp{};
    CHECK(wait_until([&]() { return late.consume_world_time(wt); }));
    CHECK(wait_until([&]() { return late.consume_combat_event(dead_ev); }));
    CHECK(wait_until([&]() { return late.consume_mission_event(rx_ms); }));
    CHECK(wait_until([&]() { return late.consume_entity_spawn(rx_sp); }));
    CHECK(wait_until([&]() { return got_mission.load() && got_progress.load(); }));
    CHECK(wt.hour == 19 && wt.minute == 45 && wt.second == 30);
    CHECK(dead_ev.kind == 2 && dead_ev.target_net_id == kDeadEnemyId);
    CHECK(rx_ms.mission_hash == 0xA1B2C3D4u && rx_ms.stage_hash == 0x00000002u && rx_ms.state == 2);
    CHECK(rx_sp.net_id == dyn_sp.net_id && std::string(rx_sp.archetype) == "weapons:FC3/AK47");
    // Re-broadcasting exact same event_id MUST be deduplicated and NOT queued again on late joiner
    host.broadcast_mission(ms);
    Sleep(100);
    CHECK(!late.consume_mission_event(rx_ms));
    std::printf("[PASS] Reliable mid-game rejoin catch-up & MissionState deduplication verified\n");

    // Verify all reliable packets drain to 0 in-flight via ACKs
    CHECK(wait_until([&]() { return host.get_metrics().reliable_in_flight == 0; }, 2000));
    std::printf("[PASS] Selective-ACK cleared all reliable in-flight packets on Host\n");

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

void test_world_entity_and_revive_system() {
    constexpr uint16_t kTestPort6 = 47958;

    fc3coop::Config host_cfg;
    host_cfg.is_host = true;
    host_cfg.host_ip = "127.0.0.1";
    host_cfg.sync_port = kTestPort6;
    host_cfg.max_players = 4;
    host_cfg.player_name = "HostP1";

    fc3coop::CoopNet host;
    CHECK(host.start(host_cfg));

    fc3coop::Config g1_cfg = host_cfg;
    g1_cfg.is_host = false;
    g1_cfg.player_name = "GuestP2";
    fc3coop::CoopNet g1;
    CHECK(g1.start(g1_cfg));

    CHECK(wait_until([&]() {
        return host.connected_peer_count() == 2 && g1.is_connected();
    }));

    // 1. Reliable WorldEntityState (Door + Outpost Alarm) Host -> Guest
    fc3coop::WorldEntityStatePayload door{};
    door.entity_id = 0x1122334455667788ULL;
    door.kind = fc3coop::WEK_DOOR;
    door.state = 1;
    door.pos[0] = 10.0f; door.pos[1] = 20.0f; door.pos[2] = 30.0f;
    door.angles[2] = 85.0f;
    host.broadcast_world_entity_state(door);

    fc3coop::WorldEntityStatePayload rx_we{};
    CHECK(wait_until([&]() { return g1.consume_world_entity_state(rx_we); }));
    CHECK(rx_we.entity_id == door.entity_id && rx_we.kind == fc3coop::WEK_DOOR && near_eq(rx_we.angles[2], 85.0f));
    std::printf("[PASS] Reliable WorldEntityState (doors & alarms) Host -> Guest sync verified\n");

    // 2. Downed -> Revive -> Team-Wipe (Both Downed)
    g1.set_local_downed(true);
    CHECK(wait_until([&]() { return host.is_slot_downed(g1.local_slot()); }));
    CHECK(!host.consume_team_wipe());
    CHECK(!g1.consume_team_wipe());

    // Host revives Guest
    host.send_revive(g1.local_slot());
    CHECK(wait_until([&]() { return g1.consume_revive_received(); }));
    CHECK(!host.is_slot_downed(g1.local_slot()));

    // Now BOTH Host and Guest get downed -> Host must trigger TeamWipe on both!
    g1.set_local_downed(true);
    CHECK(wait_until([&]() { return host.is_slot_downed(g1.local_slot()); }));
    host.set_local_downed(true);
    CHECK(host.consume_team_wipe());
    CHECK(wait_until([&]() { return g1.consume_team_wipe(); }));
    std::printf("[PASS] Cooperative Downed -> Revive -> Both-Downed TeamWipe respawn verified\n");

    g1.stop();
    host.stop();
}

} // namespace

int main() {
    std::printf("=== FC3CampaignCoop 2.0 Native 32-bit Unit & Integration Tests ===\n");
    test_reliable_channel_loss_and_dedup();
    test_snapshot_buffer_interpolation();
    test_atomic_save_store_and_corruption_recovery();
    test_entity_id_mapper();
    test_four_player_handshake_relay_and_clean_disconnect();
    test_version_mismatch_and_loopback();
    test_cutscene_consensus_vote();
    test_combat_death_and_world_time_sync();
    test_rejoin_catchup_and_4p_stress();
    test_world_entity_and_revive_system();
    std::printf("=== ALL NATIVE TESTS PASSED ===\n");
    return 0;
}
