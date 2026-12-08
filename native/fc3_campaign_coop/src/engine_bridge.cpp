#include "engine_bridge.h"
#include "crash_handler.h"
#include "pattern.h"

#include <MinHook.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace fc3coop {

namespace {

// Verified Dunia 2 Lua 5.1 8-byte TValue (32-bit float lua_Number)
struct LuaTValue {
    union {
        void* gc;
        float n;
        int b;
    } v;
    int tt;
};
static_assert(sizeof(LuaTValue) == 8, "Dunia 2 Lua 5.1 TValue must be 8 bytes");

constexpr int LUA_TBOOLEAN_TAG = 1;
constexpr int LUA_TNUMBER_TAG = 3;
constexpr int LUA_TSTRING_TAG = 4;

struct Vec3 {
    float x;
    float y;
    float z;
};

using PFN_NativeGetLocalPlayerId = uint64_t*(__cdecl*)(uint64_t* out_id);
using PFN_NativeGetEntityPos = Vec3*(__cdecl*)(Vec3* out_pos, uint32_t id_low, uint32_t id_high);
using PFN_LuaCFunction = int(__cdecl*)(void* L);

EngineBridge* g_bridge = nullptr;
void* g_orig_ctimer_update = nullptr;
PFN_LuaCFunction g_orig_do_console_cmd = nullptr;
void* g_target_ctimer_update = nullptr;
void* g_target_do_console_cmd = nullptr;

// Verified Patch 1.06 RVA table for FC3.dll (DX9) and FC3_d3d11.dll (DX11)
struct EngineRvaSet {
    uintptr_t ctimer_update;
    uintptr_t lua_do_console;
    uintptr_t get_local_player_id;
    uintptr_t get_entity_pos;
    uintptr_t get_entity_angles;
    uintptr_t lua_pushstring_esi;
};

constexpr EngineRvaSet kDx9Rvas = {
    0x01627A00u, // CTimer::Update
    0x00657820u, // Lua_DoConsoleCommand
    0x00C79CB0u, // Native_GetLocalPlayerId
    0x00657B80u, // Native_GetEntityPos
    0x017C1680u, // Native_GetEntityAngles
    0x016168A0u, // lua_pushstring (L in ESI)
};

constexpr EngineRvaSet kDx11Rvas = {
    0x01638970u, // CTimer::Update
    0x0065EA10u, // Lua_DoConsoleCommand
    0x00C80190u, // Native_GetLocalPlayerId
    0x0065ED70u, // Native_GetEntityPos
    0x017D22C0u, // Native_GetEntityAngles
    0x01627800u, // lua_pushstring (L in ESI)
};

constexpr uint8_t kPrologueCTimerUpdate[9]      = {0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF8, 0xFF, 0x46, 0x08};
constexpr uint8_t kPrologueLuaDoConsole[11]     = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08, 0x56, 0x57, 0x8B, 0x7D, 0x08};
constexpr uint8_t kPrologueGetLocalPlayerId[5]  = {0x55, 0x8B, 0xEC, 0x51, 0xA1};
constexpr uint8_t kPrologueGetEntityPos[12]     = {0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF8, 0x83, 0xEC, 0x08, 0x8B, 0x45, 0x10};
constexpr uint8_t kPrologueGetEntityAngles[12]  = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x10, 0x8B, 0x08, 0x8B, 0x40, 0x04, 0x53};
constexpr uint8_t kPrologueLuaPushStringEsi[12] = {0x55, 0x8B, 0xEC, 0x51, 0x8B, 0x45, 0x08, 0x53, 0x57, 0x85, 0xC0, 0x75};

bool verify_prologue(const ModuleRange& mod, uintptr_t rva, const uint8_t* expected, size_t len, const char* label) {
    if (rva + len > mod.size) {
        log_msg("[EngineBridge] ERROR: %s RVA 0x%08X outside module size 0x%08X",
                label, static_cast<unsigned>(rva), static_cast<unsigned>(mod.size));
        return false;
    }
    const auto* actual = reinterpret_cast<const uint8_t*>(mod.base + rva);
    if (std::memcmp(actual, expected, len) != 0) {
        log_msg("[EngineBridge] ERROR: %s prologue mismatch at RVA 0x%08X (got %02X %02X %02X %02X, expected %02X %02X %02X %02X)",
                label, static_cast<unsigned>(rva),
                actual[0], actual[1], actual[2], actual[3],
                expected[0], expected[1], expected[2], expected[3]);
        return false;
    }
    return true;
}

void __cdecl dispatch_timer_tick(void* timer_obj) {
    if (g_bridge) {
        g_bridge->on_timer_tick(timer_obj);
    }
}

// Safe naked x86 detour for CTimer::Update (which takes `CTimer* this` in ESI under MSVC LTCG)
__declspec(naked) void detour_ctimer_update() {
    __asm {
        push esi
        call dword ptr [g_orig_ctimer_update]
        pop esi
        pushad
        push esi
        call dispatch_timer_tick
        add esp, 4
        popad
        ret
    }
}

int __cdecl detour_do_console_command(void* L) {
    if (g_bridge) {
        int handled = g_bridge->on_lua_console_command(L);
        if (handled >= 0) {
            return handled;
        }
    }
    return g_orig_do_console_cmd ? g_orig_do_console_cmd(L) : 0;
}

void call_native_get_entity_angles(uintptr_t fn_addr, const uint64_t* id_ptr, Vec3* out_angles) {
    __asm {
        push edi
        mov eax, id_ptr
        mov edi, out_angles
        call fn_addr
        pop edi
    }
}

void call_lua_pushstring_esi(uintptr_t fn_addr, void* L, const char* cstr_arg) {
    __asm {
        push esi
        mov esi, L
        push cstr_arg
        call fn_addr
        add esp, 4
        pop esi
    }
}

void lua_push_float(void* L, float value) {
    auto** top_slot = reinterpret_cast<LuaTValue**>(reinterpret_cast<uint8_t*>(L) + 0x08);
    LuaTValue* top = *top_slot;
    top->v.n = value;
    top->tt = LUA_TNUMBER_TAG;
    *top_slot = top + 1;
}

void lua_push_bool(void* L, bool value) {
    auto** top_slot = reinterpret_cast<LuaTValue**>(reinterpret_cast<uint8_t*>(L) + 0x08);
    LuaTValue* top = *top_slot;
    top->v.b = value ? 1 : 0;
    top->tt = LUA_TBOOLEAN_TAG;
    *top_slot = top + 1;
}

const char* lua_read_arg1_cstr(void* L) {
    if (!L) return nullptr;
    auto* top = *reinterpret_cast<LuaTValue* const*>(reinterpret_cast<const uint8_t*>(L) + 0x08);
    auto* base = *reinterpret_cast<LuaTValue* const*>(reinterpret_cast<const uint8_t*>(L) + 0x0C);
    if (!base || !top || base >= top) return nullptr;
    if (base[0].tt != LUA_TSTRING_TAG || !base[0].v.gc) return nullptr;
    // Verified in FC3.dll 0x103398C8: sizeof(TString) == 0x10 on 32-bit x86
    return reinterpret_cast<const char*>(base[0].v.gc) + 0x10;
}

bool is_finite_f(float v) {
    return std::isfinite(v) && v > -1.0e7f && v < 1.0e7f;
}

// Plain POD helper guarded with SEH + singleton null checks so early engine boot,
// Bink intro playback, main menu, and world teardown can never fault.
bool query_local_player_seh(
    void* const* pp_player_mgr,
    void* const* pp_entity_mgr,
    uintptr_t fn_get_player,
    uintptr_t fn_get_pos,
    uintptr_t fn_get_angles,
    uint64_t* out_id,
    Vec3* out_pos,
    Vec3* out_angles) {
    *out_id = INVALID_ENTITY_ID;
    __try {
        if (!pp_player_mgr || !*pp_player_mgr || !pp_entity_mgr || !*pp_entity_mgr) {
            return false;
        }
        auto get_player = reinterpret_cast<PFN_NativeGetLocalPlayerId>(fn_get_player);
        if (!get_player) return false;

        uint64_t pid = INVALID_ENTITY_ID;
        get_player(&pid);
        *out_id = pid;
        if (pid == INVALID_ENTITY_ID || pid == 0) {
            return false;
        }

        auto get_pos = reinterpret_cast<PFN_NativeGetEntityPos>(fn_get_pos);
        if (get_pos) {
            get_pos(out_pos,
                    static_cast<uint32_t>(pid & 0xFFFFFFFFULL),
                    static_cast<uint32_t>(pid >> 32));
        }
        if (fn_get_angles) {
            call_native_get_entity_angles(fn_get_angles, &pid, out_angles);
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *out_id = INVALID_ENTITY_ID;
        return false;
    }
}

} // namespace

EngineBridge::~EngineBridge() {
    shutdown();
}

bool EngineBridge::install(HMODULE engine_mod, const char* engine_name, const Config& cfg, CoopNet* net, Director* director) {
    if (installed_) return true;
    cfg_ = cfg;
    net_ = net;
    director_ = director;
    is_dx11_ = (std::strcmp(engine_name, "FC3_d3d11.dll") == 0);

    const ModuleRange range = get_module_range(engine_mod);
    if (!range.base) {
        log_msg("[EngineBridge] Failed to read PE image range for %s", engine_name);
        return false;
    }

    const EngineRvaSet& rvas = is_dx11_ ? kDx11Rvas : kDx9Rvas;

    if (!verify_prologue(range, rvas.ctimer_update, kPrologueCTimerUpdate, sizeof(kPrologueCTimerUpdate), "CTimer::Update") ||
        !verify_prologue(range, rvas.lua_do_console, kPrologueLuaDoConsole, sizeof(kPrologueLuaDoConsole), "Lua_DoConsoleCommand") ||
        !verify_prologue(range, rvas.get_local_player_id, kPrologueGetLocalPlayerId, sizeof(kPrologueGetLocalPlayerId), "Native_GetLocalPlayerId") ||
        !verify_prologue(range, rvas.get_entity_pos, kPrologueGetEntityPos, sizeof(kPrologueGetEntityPos), "Native_GetEntityPos") ||
        !verify_prologue(range, rvas.get_entity_angles, kPrologueGetEntityAngles, sizeof(kPrologueGetEntityAngles), "Native_GetEntityAngles") ||
        !verify_prologue(range, rvas.lua_pushstring_esi, kPrologueLuaPushStringEsi, sizeof(kPrologueLuaPushStringEsi), "lua_pushstring_esi")) {
        log_msg("[EngineBridge] Aborting hook installation due to unverified engine binary bytes.");
        return false;
    }

    fn_get_local_player_id_ = range.base + rvas.get_local_player_id;
    fn_get_entity_pos_ = range.base + rvas.get_entity_pos;
    fn_get_entity_angles_ = range.base + rvas.get_entity_angles;
    fn_lua_pushstring_esi_ = range.base + rvas.lua_pushstring_esi;

    // Extract relocated global singleton addresses directly from the verified instructions:
    // Native_GetLocalPlayerId + 4: A1 <imm32> (mov eax, ds:[g_pPlayerServiceMgr])
    // Native_GetEntityPos + 15:    8B 15 <imm32> (mov edx, ds:[g_pEntityManager])
    pp_player_mgr_ = *reinterpret_cast<void* const* const*>(fn_get_local_player_id_ + 5);
    pp_entity_mgr_ = *reinterpret_cast<void* const* const*>(fn_get_entity_pos_ + 17);

    g_bridge = this;
    g_target_ctimer_update = reinterpret_cast<void*>(range.base + rvas.ctimer_update);
    g_target_do_console_cmd = reinterpret_cast<void*>(range.base + rvas.lua_do_console);

    MH_STATUS st1 = MH_CreateHook(g_target_ctimer_update,
                                  reinterpret_cast<void*>(&detour_ctimer_update),
                                  &g_orig_ctimer_update);
    if (st1 != MH_OK) {
        log_msg("[EngineBridge] MH_CreateHook(CTimer::Update) failed: %d", static_cast<int>(st1));
        return false;
    }

    MH_STATUS st2 = MH_CreateHook(g_target_do_console_cmd,
                                  reinterpret_cast<void*>(&detour_do_console_command),
                                  reinterpret_cast<void**>(&g_orig_do_console_cmd));
    if (st2 != MH_OK) {
        log_msg("[EngineBridge] MH_CreateHook(Lua_DoConsoleCommand) failed: %d", static_cast<int>(st2));
        MH_RemoveHook(g_target_ctimer_update);
        return false;
    }

    if (MH_EnableHook(g_target_ctimer_update) != MH_OK ||
        MH_EnableHook(g_target_do_console_cmd) != MH_OK) {
        log_msg("[EngineBridge] MH_EnableHook failed.");
        return false;
    }

    installed_ = true;
    log_msg("[EngineBridge] Installed verified game-thread tick & zero-I/O Lua bridge on %s (base=0x%08X)",
            engine_name, static_cast<unsigned>(range.base));
    return true;
}

void EngineBridge::shutdown() {
    if (!installed_) return;
    if (g_target_ctimer_update) {
        MH_DisableHook(g_target_ctimer_update);
        MH_RemoveHook(g_target_ctimer_update);
        g_target_ctimer_update = nullptr;
    }
    if (g_target_do_console_cmd) {
        MH_DisableHook(g_target_do_console_cmd);
        MH_RemoveHook(g_target_do_console_cmd);
        g_target_do_console_cmd = nullptr;
    }
    g_bridge = nullptr;
    installed_ = false;
    log_msg("[EngineBridge] Hooks removed cleanly.");
}

void EngineBridge::on_timer_tick(void* timer_obj) {
    if (!timer_obj) return;
    const uint32_t ticks = tick_count_.fetch_add(1) + 1;

    // Verified CTimer offsets from FC3.dll 0x10657650..0x106576F8:
    // +0x0C: uint32_t frame_id, +0x38: double game_time, +0x48: double frame_dt, +0x58/+0x59: paused flags
    const auto* tbytes = reinterpret_cast<const uint8_t*>(timer_obj);
    const uint32_t frame_id = *reinterpret_cast<const uint32_t*>(tbytes + 0x0C);
    const double game_time = *reinterpret_cast<const double*>(tbytes + 0x38);
    const bool is_paused = (tbytes[0x58] != 0) || (tbytes[0x59] != 0);

    uint64_t player_id = INVALID_ENTITY_ID;
    Vec3 pos{};
    Vec3 angles{};
    Vec3 vel{};
    bool player_loaded = false;

    const bool queried = query_local_player_seh(
        pp_player_mgr_,
        pp_entity_mgr_,
        fn_get_local_player_id_,
        fn_get_entity_pos_,
        fn_get_entity_angles_,
        &player_id,
        &pos,
        &angles);
    last_player_id_.store(player_id);

    if (queried) {
        if (is_finite_f(pos.x) && is_finite_f(pos.y) && is_finite_f(pos.z) &&
            (std::fabs(pos.x) > 0.001f || std::fabs(pos.y) > 0.001f || std::fabs(pos.z) > 0.001f)) {
            player_loaded = true;
            const double dt = game_time - prev_game_time_;
            if (has_prev_pos_ && dt > 0.0005 && dt < 1.0) {
                const float dx = pos.x - prev_pos_[0];
                const float dy = pos.y - prev_pos_[1];
                const float dz = pos.z - prev_pos_[2];
                // Ignore sudden teleports/fast-travel (>25 m in a single tick)
                if ((dx * dx + dy * dy + dz * dz) < 625.0f) {
                    const float inv_dt = static_cast<float>(1.0 / dt);
                    vel.x = dx * inv_dt;
                    vel.y = dy * inv_dt;
                    vel.z = dz * inv_dt;
                }
            }
            prev_pos_[0] = pos.x;
            prev_pos_[1] = pos.y;
            prev_pos_[2] = pos.z;
            prev_game_time_ = game_time;
            has_prev_pos_ = true;
        }
    } else {
        has_prev_pos_ = false;
    }

    // Update lock-free breadcrumb for crash diagnostics
    CrashBreadcrumb bc{};
    bc.engine_frame = frame_id;
    bc.game_time = static_cast<float>(game_time);
    bc.local_player_id = player_id;
    bc.player_pos[0] = pos.x;
    bc.player_pos[1] = pos.y;
    bc.player_pos[2] = pos.z;
    bc.local_slot = net_ ? net_->local_slot() : 0;
    bc.peer_count = net_ ? static_cast<uint8_t>(net_->connected_peer_count()) : 0;
    update_crash_breadcrumb(bc);

    const uint64_t now_ms = GetTickCount64();

    // Transmit local player transform at 20 Hz (50 ms) over UDP without touching disk
    if (net_ && player_loaded && !is_paused && (now_ms - last_net_send_ms_) >= 50) {
        last_net_send_ms_ = now_ms;
        PlayerTransformPayload tf{};
        tf.slot = net_->local_slot();
        tf.flags = PTF_LOADED;
        tf.stance = 0;
        tf.archetype_id = tf.slot;
        tf.engine_frame = frame_id;
        tf.pos[0] = pos.x;
        tf.pos[1] = pos.y;
        tf.pos[2] = pos.z;
        tf.angles[0] = angles.x;
        tf.angles[1] = angles.y;
        tf.angles[2] = angles.z;
        tf.vel[0] = vel.x;
        tf.vel[1] = vel.y;
        tf.vel[2] = vel.z;
        tf.health = 100.0f;
        net_->publish_local_transform(tf);
    }

    // Periodic heartbeat log every 10 s (first tick logged immediately)
    if (ticks == 1 || (now_ms - last_diag_log_ms_) >= 10000) {
        last_diag_log_ms_ = now_ms;
        log_msg("[Tick] #%u frame=%u time=%.1fs loaded=%d player=%llu pos=(%.1f, %.1f, %.1f) yaw=%.1f slot=%u peers=%u",
                ticks, frame_id, game_time, player_loaded ? 1 : 0,
                static_cast<unsigned long long>(player_id),
                pos.x, pos.y, pos.z, angles.z,
                bc.local_slot, bc.peer_count);
    }
}

int EngineBridge::on_lua_console_command(void* L) {
    const char* cmd = lua_read_arg1_cstr(L);
    if (!cmd || std::strncmp(cmd, "__coop:", 7) != 0) {
        return -1; // Not ours -> forward to vanilla DoConsoleCommand
    }

    const char* sub = cmd + 7;

    if (std::strcmp(sub, "ping") == 0) {
        lua_push_float(L, static_cast<float>(COOP_PROTO_VER));
        return 1;
    }

    if (std::strcmp(sub, "pop_tether") == 0) {
        TetherPayload tp{};
        if (director_ && director_->consume_tether_request(tp)) {
            lua_push_bool(L, true);
            lua_push_float(L, tp.x);
            lua_push_float(L, tp.y);
            lua_push_float(L, tp.z);
            lua_push_float(L, tp.yaw);
            return 5;
        }
        lua_push_bool(L, false);
        return 1;
    }

    if (std::strncmp(sub, "log:", 4) == 0) {
        log_msg("[Lua] %s", sub + 4);
        lua_push_bool(L, true);
        return 1;
    }

    if (std::strcmp(sub, "info") == 0) {
        // Returns: connected(bool), local_slot(number), peer_count(number), tether_radius(number)
        const bool conn = net_ ? net_->is_connected() : false;
        const float slot = net_ ? static_cast<float>(net_->local_slot()) : 0.0f;
        const float peers = net_ ? static_cast<float>(net_->connected_peer_count()) : 0.0f;
        lua_push_bool(L, conn);
        lua_push_float(L, slot);
        lua_push_float(L, peers);
        lua_push_float(L, cfg_.tether_radius_m);
        return 4;
    }

    if (std::strncmp(sub, "peer:", 5) == 0) {
        // __coop:peer:<0..3>
        // Returns: active(bool), x, y, z, rx, ry, rz, vx, vy, vz, flags, archetype_id (12 values < LUA_MINSTACK=20)
        const int slot = std::atoi(sub + 5);
        RemotePlayerState st{};
        const uint64_t now = GetTickCount64();
        const bool local_self = net_ && (static_cast<int>(net_->local_slot()) == slot);
        const bool ok = net_ && !local_self && slot >= 0 && slot < static_cast<int>(MAX_COOP_PLAYERS) &&
                        net_->get_player_state(static_cast<uint8_t>(slot), st) &&
                        (st.transform.flags & PTF_LOADED) != 0 &&
                        (now - st.last_update_ms) <= PEER_TIMEOUT_MS;
        if (!ok) {
            lua_push_bool(L, false);
            return 1;
        }
        lua_push_bool(L, true);
        lua_push_float(L, st.transform.pos[0]);
        lua_push_float(L, st.transform.pos[1]);
        lua_push_float(L, st.transform.pos[2]);
        lua_push_float(L, st.transform.angles[0]);
        lua_push_float(L, st.transform.angles[1]);
        lua_push_float(L, st.transform.angles[2]);
        lua_push_float(L, st.transform.vel[0]);
        lua_push_float(L, st.transform.vel[1]);
        lua_push_float(L, st.transform.vel[2]);
        lua_push_float(L, static_cast<float>(st.transform.flags));
        lua_push_float(L, static_cast<float>(st.transform.archetype_id));
        return 12;
    }

    if (std::strncmp(sub, "bind_entity:", 12) == 0 && net_) {
        // __coop:bind_entity:<net_id>:<local_id>
        unsigned long long net_id = 0, local_id = 0;
        if (std::sscanf(sub + 12, "%llu:%llu", &net_id, &local_id) == 2) {
            net_->entity_ids().bind(net_id, local_id);
            lua_push_bool(L, true);
            return 1;
        }
        lua_push_bool(L, false);
        return 1;
    }

    if (std::strncmp(sub, "resolve_entity:", 15) == 0 && net_ && fn_lua_pushstring_esi_) {
        unsigned long long net_id = std::strtoull(sub + 15, nullptr, 10);
        uint64_t local_id = net_->entity_ids().to_local(net_id);
        char out[32] = {};
        std::snprintf(out, sizeof(out), "%llu", static_cast<unsigned long long>(local_id));
        call_lua_pushstring_esi(fn_lua_pushstring_esi_, L, out);
        return 1;
    }

    lua_push_bool(L, false);
    return 1;
}

} // namespace fc3coop
