#pragma once
#include "config.h"
#include "coop_net.h"
#include <windows.h>
#include <atomic>
#include <cstdint>

namespace fc3coop {

class EngineBridge {
public:
    EngineBridge() = default;
    ~EngineBridge();

    bool install(HMODULE engine_mod, const char* engine_name, const Config& cfg, CoopNet* net);
    void shutdown();

    uint32_t tick_count() const { return tick_count_.load(); }
    uint64_t local_player_id() const { return last_player_id_.load(); }

    // Invoked from naked CTimer::Update hook on the main game thread
    void on_timer_tick(void* timer_obj);

    // Invoked from Lua_DoConsoleCommand hook on the Lua / main game thread
    int on_lua_console_command(void* lua_state);

private:
    Config cfg_{};
    CoopNet* net_ = nullptr;
    bool installed_ = false;
    bool is_dx11_ = false;

    uintptr_t fn_get_local_player_id_ = 0;
    uintptr_t fn_get_entity_pos_ = 0;
    uintptr_t fn_get_entity_angles_ = 0;
    uintptr_t fn_lua_pushstring_esi_ = 0;

    std::atomic<uint32_t> tick_count_{0};
    std::atomic<uint64_t> last_player_id_{INVALID_ENTITY_ID};

    bool has_prev_pos_ = false;
    float prev_pos_[3] = {};
    double prev_game_time_ = 0.0;
    uint64_t last_net_send_ms_ = 0;
    uint64_t last_diag_log_ms_ = 0;
};

} // namespace fc3coop
