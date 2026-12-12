#pragma once
#include "config.h"
#include "coop_net.h"
#include "director.h"
#include <windows.h>
#include <atomic>
#include <cstdint>

namespace fc3coop {

class EngineBridge {
public:
    EngineBridge() = default;
    ~EngineBridge();

    bool install(HMODULE engine_mod, const char* engine_name, const Config& cfg, CoopNet* net, Director* director = nullptr);
    void shutdown();

    uint32_t tick_count() const { return tick_count_.load(); }
    uint64_t local_player_id() const { return last_player_id_.load(); }

    // Invoked from naked CTimer::Update hook on the main game thread
    void on_timer_tick(void* timer_obj);

    // Invoked from Lua_DoConsoleCommand hook on the Lua / main game thread
    int on_lua_console_command(void* lua_state);

    // Patch 1.05 has no verified Lua-manager global; its cdecl
    // lua_pushstring path provides a safe live Lua-state observation point.
    void capture_lua_state(void* lua_state);

private:
    Config cfg_{};
    CoopNet* net_ = nullptr;
    Director* director_ = nullptr;
    bool installed_ = false;
    bool is_dx11_ = false;
    bool is_fc3_105_ = false;

    uintptr_t fn_get_local_player_id_ = 0;
    uintptr_t fn_get_entity_pos_ = 0;
    uintptr_t fn_get_entity_angles_ = 0;
    uintptr_t fn_lua_pushstring_esi_ = 0;
    uintptr_t fn_lua_pushstring_cdecl_ = 0;
    uintptr_t fn_lua_protectedparser_ = 0;
    uintptr_t fn_lua_getS_ = 0;
    uintptr_t fn_lua_pcall_ = 0;
    uintptr_t fn_lua_f_call_ = 0;
    void* const* pp_player_mgr_ = nullptr;
    void* const* pp_entity_mgr_ = nullptr;
    void* const* pp_lua_mgr_ = nullptr;
    void* observed_lua_state_ = nullptr;
    void* last_lua_state_ = nullptr;
    void* cached_tick_gc_ = nullptr;
    int cached_tick_tt_ = 0;
    uint64_t last_lua_tick_ms_ = 0;
    uint32_t lua_error_count_ = 0;

    std::atomic<uint32_t> tick_count_{0};
    std::atomic<uint64_t> last_player_id_{INVALID_ENTITY_ID};
    std::atomic<bool> in_lua_tick_{false};
    std::atomic<DWORD> game_thread_id_{0};

    bool has_prev_pos_ = false;
    float prev_pos_[3] = {};
    double prev_game_time_ = 0.0;
    uint8_t local_stance_ = 0;
    uint8_t local_extra_flags_ = 0;
    uint64_t last_net_send_ms_ = 0;
    uint64_t last_diag_log_ms_ = 0;
    float last_rtt_ms_ = 0.0f;
    float last_loss_pct_ = 0.0f;

    NpcSnapshotPayload npc_batch_{};
    bool last_popped_npc_alive_ = true;
    VehicleStatePayload last_popped_veh_{};
    WorldEntityStatePayload last_popped_we_{};
};

} // namespace fc3coop
