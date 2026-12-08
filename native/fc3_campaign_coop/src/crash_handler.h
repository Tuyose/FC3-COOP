#pragma once
#include <cstdint>
#include <string>

namespace fc3coop {

struct CrashBreadcrumb {
    uint32_t engine_frame = 0;
    float game_time = 0.0f;
    uint64_t local_player_id = ~0ULL;
    float player_pos[3] = {};
    uint8_t local_slot = 0;
    uint8_t peer_count = 0;
    uint8_t is_host = 0;
    uint8_t is_connected = 0;
    float rtt_ms = 0.0f;
    float packet_loss_pct = 0.0f;
    uint32_t lua_error_count = 0;
};

void install_crash_handler(const std::wstring& dll_dir);
void update_crash_breadcrumb(const CrashBreadcrumb& bc);
void log_process_memory_status(const char* tag);

} // namespace fc3coop
