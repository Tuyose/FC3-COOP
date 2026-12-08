#pragma once
#include <cstdint>
#include <string>

namespace fc3coop {

struct Config {
    bool enabled = true;
    bool redirect_to_fc3_main = true;
    bool skip_coop_loadout = true;
    bool is_host = true;
    bool loopback_mode = false;
    bool debug_log = true;
    uint16_t sync_port = 9010;
    uint8_t max_players = 4;
    std::string host_ip = "127.0.0.1";
    std::string player_name = "Player";
};

Config load_config(const std::wstring& dll_dir);
void log_init(bool enabled);
void log_msg(const char* fmt, ...);
void log_close();
std::wstring get_appdata_dir();

} // namespace fc3coop
