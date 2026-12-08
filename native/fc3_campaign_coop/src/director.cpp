#include "director.h"
#include "persistence/save_store.h"

#include <windows.h>
#include <cstdio>
#include <cstring>

namespace fc3coop {

namespace {

bool is_game_window_foreground() {
    HWND fg = GetForegroundWindow();
    if (!fg) return false;
    DWORD fg_pid = 0;
    GetWindowThreadProcessId(fg, &fg_pid);
    return fg_pid == GetCurrentProcessId();
}

std::wstring sanitize_filename(const std::string& name) {
    std::wstring out;
    for (char c : name) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '_' || c == '-') {
            out.push_back(static_cast<wchar_t>(c));
        }
    }
    return out.empty() ? L"Player" : out;
}

} // namespace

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
    log_msg("[Director] Started v2.0 (F7=Atomic QuickSave, %s=Consensus Cutscene Skip, F9=Teleport-to-Host, F10=Net/Session Status).",
            cfg_.cutscene_skip_key.c_str());
}

void Director::stop() {
    if (!running_.exchange(false)) return;
    if (net_) {
        net_->set_callback(nullptr);
    }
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
                log_msg("[Director] Host entered cutscene/QTE 0x%08X -> Client coordinated state engaged.", cs.sequence_hash);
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
            log_msg("[Director] Reliable Mission event#%u: mission=0x%08X stage=0x%08X state=%u",
                    ms.event_id, ms.mission_hash, ms.stage_hash, ms.state);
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
            log_msg("[Director] Reliable WorldProgress kind=%u hash=0x%08X val=%u", wp.kind, wp.item_hash, wp.value);
        }
        break;
    default:
        break;
    }
}

void Director::request_tether() {
    std::lock_guard<std::mutex> lock(mtx_);
    if (!cfg_.is_host && has_host_pos_) {
        tether_requested_ = true;
        log_msg("[Director] Auto-tether to Host queued after respawn -> (%.2f, %.2f, %.2f)",
                last_host_pos_.x, last_host_pos_.y, last_host_pos_.z);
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
    PersonalProfileData prof{};
    CampaignSaveData camp{};
    bool save_camp = false;

    {
        std::lock_guard<std::mutex> lock(mtx_);
        prof.player_name = cfg_.player_name;
        prof.money = profile_.money;
        prof.syringes = profile_.syringes;
        prof.last_mission_hash = profile_.last_mission_hash;
        prof.shared_items_count = static_cast<uint32_t>(completed_items_.size());

        if (cfg_.is_host) {
            save_camp = true;
            camp.host_name = cfg_.player_name;
            camp.last_mission_hash = profile_.last_mission_hash;
            camp.has_host_pos = has_host_pos_;
            camp.host_pos[0] = last_host_pos_.x;
            camp.host_pos[1] = last_host_pos_.y;
            camp.host_pos[2] = last_host_pos_.z;
            camp.host_pos[3] = last_host_pos_.yaw;
            for (uint32_t item : completed_items_) {
                camp.completed_items.push_back(item);
            }
        }
    }

    if (save_camp && net_) {
        RemotePlayerState host_st{};
        if (net_->get_player_state(0, host_st) && (host_st.transform.flags & PTF_LOADED)) {
            camp.has_host_pos = true;
            camp.host_pos[0] = host_st.transform.pos[0];
            camp.host_pos[1] = host_st.transform.pos[1];
            camp.host_pos[2] = host_st.transform.pos[2];
            camp.host_pos[3] = host_st.transform.angles[2];
        }
        std::vector<uint32_t> net_items;
        std::vector<uint64_t> net_dead;
        WorldTimePayload wt{};
        bool has_wt = false;
        MissionStatePayload ms{};
        bool has_ms = false;
        net_->export_host_state(net_items, net_dead, wt, has_wt, ms, has_ms);
        for (uint32_t it : net_items) {
            bool found = false;
            for (uint32_t ex : camp.completed_items) {
                if (ex == it) { found = true; break; }
            }
            if (!found) camp.completed_items.push_back(it);
        }
        camp.dead_entities = std::move(net_dead);
        camp.has_world_time = has_wt;
        camp.world_hour = wt.hour;
        camp.world_minute = wt.minute;
        camp.world_second = wt.second;
        if (has_ms) {
            camp.last_mission_hash = ms.mission_hash;
            camp.last_stage_hash = ms.stage_hash;
            camp.last_mission_state = ms.state;
        }
    }

    const std::wstring app_dir = get_appdata_dir();
    const std::wstring prof_path = app_dir + L"\\profile_" + sanitize_filename(cfg_.player_name) + L".json";
    SaveStore::save_profile(prof_path, prof);

    if (save_camp) {
        const std::wstring save_path = app_dir + L"\\campaign_save.json";
        SaveStore::save_campaign(save_path, camp);
    }
}

void Director::load_personal_profile() {
    const std::wstring app_dir = get_appdata_dir();
    const std::wstring prof_path = app_dir + L"\\profile_" + sanitize_filename(cfg_.player_name) + L".json";
    PersonalProfileData prof{};
    if (SaveStore::load_profile(prof_path, prof)) {
        std::lock_guard<std::mutex> lock(mtx_);
        profile_.money = prof.money;
        profile_.syringes = prof.syringes;
        profile_.last_mission_hash = prof.last_mission_hash;
        log_msg("[Director] Loaded personal profile '%s' (mission=0x%08X, money=%d, syringes=%d).",
                prof.player_name.c_str(), prof.last_mission_hash, prof.money, prof.syringes);
    }

    const std::wstring save_path = app_dir + L"\\campaign_save.json";
    CampaignSaveData camp{};
    bool used_backup = false;
    if (SaveStore::load_campaign(save_path, camp, &used_backup)) {
        {
            std::lock_guard<std::mutex> lock(mtx_);
            profile_.last_mission_hash = camp.last_mission_hash;
            if (camp.has_host_pos) {
                last_host_pos_.x = camp.host_pos[0];
                last_host_pos_.y = camp.host_pos[1];
                last_host_pos_.z = camp.host_pos[2];
                last_host_pos_.yaw = camp.host_pos[3];
                has_host_pos_ = true;
            }
            for (uint32_t item : camp.completed_items) {
                completed_items_.insert(item);
            }
        }
        if (cfg_.is_host && net_) {
            WorldTimePayload wt{camp.world_hour, camp.world_minute, camp.world_second};
            MissionStatePayload ms{0, camp.last_mission_hash, camp.last_stage_hash, camp.last_mission_state};
            net_->import_host_state(
                camp.completed_items,
                camp.dead_entities,
                camp.has_world_time ? &wt : nullptr,
                (camp.last_mission_hash != 0) ? &ms : nullptr);
        }
        log_msg("[Director] Restored shared campaign_save.json%s (v%u, mission=0x%08X, items=%zu, dead=%zu).",
                used_backup ? " [FROM .bak RECOVERY]" : "",
                camp.format_version,
                camp.last_mission_hash,
                camp.completed_items.size(),
                camp.dead_entities.size());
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

        // Only process hotkeys when Far Cry 3 is the foreground window
        if (!is_game_window_foreground()) {
            f7_prev = skip_prev = f9_prev = f10_prev = false;
            Sleep(50);
            continue;
        }

        const bool f7_now = (GetAsyncKeyState(VK_F7) & 0x8000) != 0;
        const bool skip_now = cfg_.cutscene_skip_vk != 0 &&
                              ((GetAsyncKeyState(static_cast<int>(cfg_.cutscene_skip_vk)) & 0x8000) != 0);
        const bool f9_now = (GetAsyncKeyState(VK_F9) & 0x8000) != 0;
        const bool f10_now = (GetAsyncKeyState(VK_F10) & 0x8000) != 0;

        if (f7_now && !f7_prev) {
            save_personal_profile();
            log_msg("[Director] F7 Atomic Quick-Saved campaign_save.json & personal profile.");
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
            NetworkMetrics nm{};
            if (net_) {
                net_->get_cutscene_vote_status(voted, req);
                nm = net_->get_metrics();
            }
            log_msg("[Director] F10 Status: role=%s slot=%u peers=%zu rtt=%.1fms jitter=%.1fms loss=%.1f%% retx=%u inflight=%u cutscene=%d votes=%u/%u",
                    cfg_.is_host ? "HOST" : "CLIENT",
                    net_ ? net_->local_slot() : 0,
                    net_ ? net_->connected_peer_count() : 0,
                    nm.rtt_ms,
                    nm.jitter_ms,
                    nm.packet_loss_pct,
                    nm.retransmits,
                    nm.reliable_in_flight,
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
