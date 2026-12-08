#pragma once
#include <cstdint>
#include <string>

namespace fc3coop {

struct Config {
    bool enabled = true;
    bool is_host = true;
    bool loopback_mode = false;
    bool debug_log = true;
    bool legacy_fcxcoop_patches = false; // Off by default: we run the real solo campaign
    uint16_t sync_port = 47353;          // Matches existing firewall port
    uint8_t max_players = 4;
    float tether_radius_m = 110.0f;      // Solo streaming bubble safety threshold
    uint16_t cutscene_skip_vk = 0x77;    // Default VK_F8 (all-players consensus skip)
    std::string cutscene_skip_key = "F8";
    std::string host_ip = "127.0.0.1";
    std::string player_name = "Player";
};

Config load_config(const std::wstring& dll_dir);
void log_init(const std::wstring& dll_dir, bool enabled);
void log_msg(const char* fmt, ...);
void log_close();
std::wstring get_appdata_dir();
std::wstring get_log_path();

} // namespace fc3coop
