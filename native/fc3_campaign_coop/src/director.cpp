#include "director.h"

#include <windows.h>
#include <cstdio>
#include <cstring>

namespace fc3coop {

Director::~Director() {
    stop();
}

void Director::start(const Config& cfg, CoopNet* net) {
    if (running_.load()) return;
    cfg_ = cfg;
    net_ = net;
    load_personal_profile();

    if (net_) {
        net_->set_callback([this](const PacketHeader& hdr, const uint8_t* payload, size_t len) {
            on_packet(hdr, payload, len);
        });
    }

    running_.store(true);
    thread_ = std::thread(&Director::hotkey_loop, this);
    log_msg("[Director] Started (F7=QuickSave, %s=Consensus Cutscene Skip, F9=Teleport-to-Host, F10=Status).",
            cfg_.cutscene_skip_key.c_str());
}

void Director::stop() {
    if (!running_.exchange(false)) return;
    if (thread_.joinable()) {
        thread_.join();
    }
    save_personal_profile();
    log_msg("[Director] Stopped.");
}

void Director::on_packet(const PacketHeader& hdr, const uint8_t* payload, size_t len) {
    const auto type = static_cast<PacketType>(hdr.type);
    switch (type) {
    case PacketType::PlayerTransform:
        if (len >= sizeof(PlayerTransformPayload)) {
            PlayerTransformPayload tf{};
            std::memcpy(&tf, payload, sizeof(tf));
            if (tf.slot == 0 && (tf.flags & PTF_LOADED)) {
                std::lock_guard<std::mutex> lock(mtx_);
                last_host_pos_.x = tf.pos[0];
                last_host_pos_.y = tf.pos[1];
                last_host_pos_.z = tf.pos[2];
                last_host_pos_.yaw = tf.angles[2];
                has_host_pos_ = true;
            }
        }
        break;
    case PacketType::TetherPos:
        if (len >= sizeof(TetherPayload)) {
            std::lock_guard<std::mutex> lock(mtx_);
            std::memcpy(&last_host_pos_, payload, sizeof(TetherPayload));
            has_host_pos_ = true;
        }
        break;
    case PacketType::CutsceneCtrl:
        if (len >= sizeof(CutscenePayload)) {
            CutscenePayload cs{};
            std::memcpy(&cs, payload, sizeof(cs));
            if (cs.action == 1) {
                in_cutscene_.store(true);
                log_msg("[Director] Host entered cutscene/QTE 0x%08X -> Client spectator/freeze engaged.", cs.sequence_hash);
            } else {
                in_cutscene_.store(false);
                std::lock_guard<std::mutex> lock(mtx_);
                last_host_pos_ = cs.post_spawn;
                has_host_pos_ = true;
                log_msg("[Director] Host exited cutscene/QTE 0x%08X -> Client control restored.", cs.sequence_hash);
            }
        }
        break;
    case PacketType::MissionState:
        if (len >= sizeof(MissionStatePayload)) {
            MissionStatePayload ms{};
            std::memcpy(&ms, payload, sizeof(ms));
            {
                std::lock_guard<std::mutex> lock(mtx_);
                profile_.last_mission_hash = ms.mission_hash;
            }
            log_msg("[Director] Mission 0x%08X stage 0x%08X state=%u synced.", ms.mission_hash, ms.stage_hash, ms.state);
        }
        break;
    case PacketType::WorldProgress:
        if (len >= sizeof(WorldProgressPayload)) {
            WorldProgressPayload wp{};
            std::memcpy(&wp, payload, sizeof(wp));
            {
                std::lock_guard<std::mutex> lock(mtx_);
                completed_items_.insert(wp.item_hash);
            }
            log_msg("[Director] Shared world progress kind=%u hash=0x%08X val=%u", wp.kind, wp.item_hash, wp.value);
        }
        break;
    default:
        break;
    }
}

bool Director::consume_tether_request(TetherPayload& out) {
    std::lock_guard<std::mutex> lock(mtx_);
    if (!tether_requested_ || !has_host_pos_) return false;
    tether_requested_ = false;
    out = last_host_pos_;
    return true;
}

void Director::save_personal_profile() const {
    std::lock_guard<std::mutex> lock(mtx_);
    // Sanitize player name for filename and escape for JSON
    std::wstring safe_name;
    std::string json_name;
    for (char c : cfg_.player_name) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-') {
            safe_name.push_back(static_cast<wchar_t>(c));
        }
        if (c == '"' || c == '\\') {
            json_name.push_back('\\');
            json_name.push_back(c);
        } else if (static_cast<unsigned char>(c) >= 0x20) {
            json_name.push_back(c);
        }
    }
    if (safe_name.empty()) safe_name = L"Player";
    if (json_name.empty()) json_name = "Player";

    std::wstring profile_path = get_appdata_dir() + L"\\profile_" + safe_name + L".json";
    if (FILE* fp = _wfopen(profile_path.c_str(), L"w")) {
        fprintf(fp,
                "{\n"
                "  \"player_name\": \"%s\",\n"
                "  \"money\": %d,\n"
                "  \"syringes\": %d,\n"
                "  \"last_mission_hash\": %u,\n"
                "  \"shared_items_count\": %zu\n"
                "}\n",
                json_name.c_str(),
                profile_.money,
                profile_.syringes,
                profile_.last_mission_hash,
                completed_items_.size());
        fclose(fp);
    }

    // Host also writes shared campaign_save.json so all 1-4 players resume where they left off
    if (cfg_.is_host) {
        std::wstring save_path = get_appdata_dir() + L"\\campaign_save.json";
        if (FILE* sp = _wfopen(save_path.c_str(), L"w")) {
            fprintf(sp,
                    "{\n"
                    "  \"format_version\": 1,\n"
                    "  \"host_name\": \"%s\",\n"
                    "  \"last_mission_hash\": %u,\n"
                    "  \"has_host_pos\": %s,\n"
                    "  \"host_pos\": [%.3f, %.3f, %.3f, %.3f],\n"
                    "  \"completed_items\": [",
                    json_name.c_str(),
                    profile_.last_mission_hash,
                    has_host_pos_ ? "true" : "false",
                    last_host_pos_.x, last_host_pos_.y, last_host_pos_.z, last_host_pos_.yaw);
            bool first = true;
            for (uint32_t item : completed_items_) {
                fprintf(sp, "%s%u", first ? "" : ", ", item);
                first = false;
            }
            fprintf(sp, "]\n}\n");
            fclose(sp);
        }
    }
}

void Director::load_personal_profile() {
    std::wstring save_path = get_appdata_dir() + L"\\campaign_save.json";
    if (FILE* sp = _wfopen(save_path.c_str(), L"r")) {
        fclose(sp);
        log_msg("[Director] Found existing shared campaign_save.json (ready for resume).");
    }
}

void Director::hotkey_loop() {
    bool f7_prev = false;
    bool skip_prev = false;
    bool f9_prev = false;
    bool f10_prev = false;
    uint64_t last_autosave_ms = GetTickCount64();

    while (running_.load()) {
        const uint64_t now = GetTickCount64();
        if ((now - last_autosave_ms) >= 30000) {
            last_autosave_ms = now;
            save_personal_profile();
        }

        const bool f7_now = (GetAsyncKeyState(VK_F7) & 0x8000) != 0;
        const bool skip_now = cfg_.cutscene_skip_vk != 0 &&
                              ((GetAsyncKeyState(static_cast<int>(cfg_.cutscene_skip_vk)) & 0x8000) != 0);
        const bool f9_now = (GetAsyncKeyState(VK_F9) & 0x8000) != 0;
        const bool f10_now = (GetAsyncKeyState(VK_F10) & 0x8000) != 0;

        if (f7_now && !f7_prev) {
            save_personal_profile();
            log_msg("[Director] F7 Quick-Saved campaign_save.json & personal profile.");
        }

        if (skip_now && !skip_prev && net_) {
            net_->cast_cutscene_skip_vote(0);
        }

        if (f9_now && !f9_prev) {
            std::lock_guard<std::mutex> lock(mtx_);
            if (!cfg_.is_host && has_host_pos_) {
                tether_requested_ = true;
                log_msg("[Director] F9 Teleport-to-Host queued -> (%.2f, %.2f, %.2f)",
                        last_host_pos_.x, last_host_pos_.y, last_host_pos_.z);
            } else if (cfg_.is_host) {
                log_msg("[Director] F9 pressed on Host (guests press F9 to teleport to Host).");
            } else {
                log_msg("[Director] F9 Teleport-to-Host requested (no host position received yet).");
            }
        }

        if (f10_now && !f10_prev) {
            uint8_t voted = 0, req = 0;
            if (net_) net_->get_cutscene_vote_status(voted, req);
            log_msg("[Director] F10 Status: role=%s slot=%u peers=%zu in_cutscene=%d skip_votes=%u/%u",
                    cfg_.is_host ? "HOST" : "CLIENT",
                    net_ ? net_->local_slot() : 0,
                    net_ ? net_->connected_peer_count() : 0,
                    in_cutscene_.load() ? 1 : 0,
                    voted, req);
        }

        f7_prev = f7_now;
        skip_prev = skip_now;
        f9_prev = f9_now;
        f10_prev = f10_now;
        Sleep(50);
    }
}

} // namespace fc3coop
