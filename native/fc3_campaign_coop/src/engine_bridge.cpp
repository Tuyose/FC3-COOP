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
constexpr int LUA_TFUNCTION_TAG = 6;

struct Vec3 {
    float x;
    float y;
    float z;
};

using PFN_NativeGetLocalPlayerId = uint64_t*(__cdecl*)(uint64_t* out_id);
using PFN_NativeGetEntityPos = Vec3*(__cdecl*)(Vec3* out_pos, uint32_t id_low, uint32_t id_high);
using PFN_LuaCFunction = int(__cdecl*)(void* L);
using PFN_LuaPushStringCdecl = void(__cdecl*)(void* L, const char* cstr);
using PFN_LuaProtectedParserCdecl = int(__cdecl*)(void* L, void* zio, const char* chunk_name);
using PFN_LuaDPcallCdecl = int(__cdecl*)(void* L, void* f, void* ud, ptrdiff_t old_top, ptrdiff_t errfunc);

EngineBridge* g_bridge = nullptr;
void* g_orig_ctimer_update = nullptr;
PFN_LuaCFunction g_orig_do_console_cmd = nullptr;
PFN_LuaPushStringCdecl g_orig_lua_pushstring_cdecl = nullptr;
void* g_target_ctimer_update = nullptr;
void* g_target_do_console_cmd = nullptr;
void* g_target_lua_pushstring_cdecl = nullptr;

// Verified Patch 1.06 RVA table for FC3.dll (DX9) and FC3_d3d11.dll (DX11)
struct EngineRvaSet {
    uintptr_t ctimer_update;
    uintptr_t lua_do_console;
    uintptr_t get_local_player_id;
    uintptr_t get_entity_pos;
    uintptr_t get_entity_angles;
    uintptr_t lua_pushstring_esi;
    uintptr_t lua_mgr_global;
    uintptr_t lua_protectedparser;
    uintptr_t lua_getS;
    uintptr_t lua_pcall;
    uintptr_t lua_f_call;
    uintptr_t lua_pushstring_cdecl;
};

constexpr EngineRvaSet kDx9Rvas = {
    0x01627A00u, // CTimer::Update
    0x00657820u, // Lua_DoConsoleCommand
    0x00C79CB0u, // Native_GetLocalPlayerId
    0x00657B80u, // Native_GetEntityPos
    0x017C1680u, // Native_GetEntityAngles
    0x016168A0u, // lua_pushstring (L in ESI)
    0x02804B50u, // g_pLuaMgr
    0x01605260u, // luaD_protectedparser
    0x01612030u, // getS
    0x01604D90u, // luaD_pcall
    0x01616030u, // f_call
    0u,          // lua_pushstring cdecl (1.05 only)
};

constexpr EngineRvaSet kDx11Rvas = {
    0x01638970u, // CTimer::Update
    0x0065EA10u, // Lua_DoConsoleCommand
    0x00C80190u, // Native_GetLocalPlayerId
    0x0065ED70u, // Native_GetEntityPos
    0x017D22C0u, // Native_GetEntityAngles
    0x01627800u, // lua_pushstring (L in ESI)
    0x02829C48u, // g_pLuaMgr
    0x016161A0u, // luaD_protectedparser
    0x01622F90u, // getS
    0x01615CD0u, // luaD_pcall
    0x01626F90u, // f_call
    0u,          // lua_pushstring cdecl (1.05 only)
};

// Verified against the installed FC3 1.05 DX9 candidate (FC3.dll image size
// 0x023BC000, file SHA-256 is recorded by tools/audit_fc3_105_lua_abi.py).
constexpr EngineRvaSet kFc3_105Dx9Rvas = {
    0x00258A2Du, // CTimer::Update (this in ECX)
    0x01364BAEu, // DoConsoleCommand Lua binding (cdecl Lua state)
    0x013230E8u, // GetLocalPlayerId
    0x0134CF51u, // GetEntityPosition (out, id_low, id_high)
    0x0134CEE9u, // GetEntityAngles (out, id_low, id_high)
    0u,          // lua_pushstring with L in ESI (1.06 only)
    0u,          // g_pLuaMgr (1.06 only; 1.05 captures L from pushstring)
    0x0028A256u, // luaD_protectedparser
    0x002765FDu, // getS
    0x0028A1C8u, // luaD_pcall
    0x00273041u, // Lua closure call callback (f_call)
    0x00272AB2u, // lua_pushstring cdecl
};

constexpr size_t kFc3_105Dx9ImageSize = 0x023BC000u;

constexpr uint8_t kPrologueCTimerUpdate[9]        = {0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF8, 0xFF, 0x46, 0x08};
constexpr uint8_t kPrologueLuaDoConsole[11]       = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08, 0x56, 0x57, 0x8B, 0x7D, 0x08};
constexpr uint8_t kPrologueGetLocalPlayerId[5]    = {0x55, 0x8B, 0xEC, 0x51, 0xA1};
constexpr uint8_t kPrologueGetEntityPos[12]       = {0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF8, 0x83, 0xEC, 0x08, 0x8B, 0x45, 0x10};
constexpr uint8_t kPrologueGetEntityAngles[12]    = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x10, 0x8B, 0x08, 0x8B, 0x40, 0x04, 0x53};
constexpr uint8_t kPrologueLuaPushStringEsi[12]   = {0x55, 0x8B, 0xEC, 0x51, 0x8B, 0x45, 0x08, 0x53, 0x57, 0x85, 0xC0, 0x75};
constexpr uint8_t kPrologueLuaProtParser[10]      = {0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF8, 0x83, 0xEC, 0x14, 0x53};
constexpr uint8_t kPrologueLuaGetS[10]            = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x0C, 0x8B, 0x48, 0x04, 0x85};
constexpr uint8_t kPrologueLuaPcall[10]           = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x10, 0x53, 0x56, 0x57, 0x8B};
constexpr uint8_t kPrologueLuaFCall[10]           = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x0C, 0x8B, 0x48, 0x04, 0x8B};
constexpr uint8_t kPrologueFc3_105Timer[12]       = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x0C, 0x56, 0x8B, 0xF1, 0xFF, 0x46, 0x08};
constexpr uint8_t kPrologueFc3_105Console[11]     = {0x55, 0x8B, 0xEC, 0x51, 0x51, 0x83, 0x65, 0xFC, 0x00, 0x53, 0x8D};
constexpr uint8_t kPrologueFc3_105Player[5]       = {0x55, 0x8B, 0xEC, 0x51, 0xA1};
constexpr uint8_t kPrologueFc3_105Entity[14]      = {0x55, 0x8B, 0xEC, 0x51, 0x51, 0x8B, 0x45, 0x0C, 0xFF, 0x75, 0x08, 0x89, 0x45, 0xF8};
constexpr uint8_t kPrologueFc3_105PushString[8]   = {0x55, 0x8B, 0xEC, 0x83, 0x7D, 0x0C, 0x00, 0x75};
constexpr uint8_t kPrologueFc3_105Parser[10]      = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x14, 0x8B, 0x45, 0x0C, 0x83};
constexpr uint8_t kPrologueFc3_105GetS[10]        = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x0C, 0x8B, 0x48, 0x04, 0x85};
constexpr uint8_t kPrologueFc3_105Pcall[10]       = {0x55, 0x8B, 0xEC, 0x51, 0x51, 0x53, 0x56, 0x8B, 0x75, 0x08};
constexpr uint8_t kPrologueFc3_105LuaCallF[10]    = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x0C, 0xFF, 0x70, 0x04, 0xFF};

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

// Patch 1.05 uses the normal x86 thiscall contract (`this` in ECX), unlike
// the 1.06 LTCG build above (`this` in ESI).
__declspec(naked) void detour_ctimer_update_fc3_105() {
    __asm {
        push ecx
        call dword ptr [g_orig_ctimer_update]
        pop ecx
        pushad
        push ecx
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

void __cdecl detour_lua_pushstring_cdecl(void* L, const char* cstr) {
    if (g_bridge && L) {
        g_bridge->capture_lua_state(L);
    }
    if (g_orig_lua_pushstring_cdecl) {
        g_orig_lua_pushstring_cdecl(L, cstr);
    }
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

void call_lua_pushstring_cdecl(uintptr_t fn_addr, void* L, const char* cstr_arg) {
    auto fn = reinterpret_cast<PFN_LuaPushStringCdecl>(fn_addr);
    if (fn) fn(L, cstr_arg);
}

void call_lua_pushstring(bool fc3_105, uintptr_t esi_fn, uintptr_t cdecl_fn, void* L, const char* cstr_arg) {
    if (fc3_105) {
        call_lua_pushstring_cdecl(cdecl_fn, L, cstr_arg);
    } else {
        call_lua_pushstring_esi(esi_fn, L, cstr_arg);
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
    bool entity_accessors_cdecl,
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

        const uint32_t id_low = static_cast<uint32_t>(pid & 0xFFFFFFFFULL);
        const uint32_t id_high = static_cast<uint32_t>(pid >> 32);
        auto get_pos = reinterpret_cast<PFN_NativeGetEntityPos>(fn_get_pos);
        if (get_pos) {
            get_pos(out_pos, id_low, id_high);
        }
        if (fn_get_angles) {
            if (entity_accessors_cdecl) {
                auto get_angles = reinterpret_cast<PFN_NativeGetEntityPos>(fn_get_angles);
                get_angles(out_angles, id_low, id_high);
            } else {
                call_native_get_entity_angles(fn_get_angles, &pid, out_angles);
            }
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *out_id = INVALID_ENTITY_ID;
        return false;
    }
}

struct LuaLoadS {
    const char* s;
    size_t size;
};

struct LuaZIO {
    size_t n;
    const char* p;
    void* reader;
    void* data;
    void* L;
};

struct LuaCallS {
    void* func;
    int nresults;
};

// Embedded self-contained Lua runtime injected directly into the live game lua_State*
// from CTimer::Update — split across two chunks to stay well under MSVC's 16 KB literal limit,
// and every function stays <= 6 locals to respect Dunia 2 Lua 5.1's register cap!
const char* const kCoopBootstrapLua1 = R"LUA(
FC3CoopRT = FC3CoopRT or { peers = {}, ticks = 0, csHooked = false, evHooked = false, msHooked = false, fireTicks = 0, deadApplied = {}, nearVehs = {}, nearNpcs = {}, nearDoors = {}, doorYaw = {}, netMap = {}, driverVeh = {}, vehIdx = 1, scanLogged = false, downed = false, downTicks = 0, revHold = 0 };

FC3CoopRT.archetypes = {
    [0] = "FC3_NPC:Companions/BaseCompanion_FC3.SAM_015_Sam",
    [1] = "FC3_NPC:Companions/BaseCompanion_FC3.SAM_015_Sam",
    [2] = "FC3_NPC:Merc/BaseMerc_FC3.Rebel_Assaulter.Rebel_Assaulter_Allied",
    [3] = "FC3_NPC:Villagers/BaseVillager_FC3.Villager_Poor_Male",
};

function FC3Coop_Log(msg)
    DoConsoleCommand("__coop:log:" .. tostring(msg));
end;

function FC3Coop_HookCutscenes()
    if (FC3CoopRT.csHooked or GetSequenceManager == nil) then return; end;
    FC3CoopRT.csHooked = true;
    local ok, sm = pcall(GetSequenceManager);
    if (not ok or type(sm) ~= "table") then return; end;
    local o1 = sm.StartCinematicSequenceWithMetaId;
    if (type(o1) == "function") then
        sm.StartCinematicSequenceWithMetaId = function(self, meta, ent, seq)
            FC3CoopRT.csEnt = ent;
            FC3CoopRT.csSeq = seq;
            DoConsoleCommand("__coop:cutscene_start:" .. tostring(seq or 0));
            return o1(self, meta, ent, seq);
        end;
    end;
end;

function FC3Coop_HookMissions()
    if (FC3CoopRT.msHooked or CMissionManager == nil or CMissionManager.GetInstance == nil) then return; end;
    FC3CoopRT.msHooked = true;
    local ok, mm = pcall(CMissionManager.GetInstance);
    if (not ok or mm == nil) then return; end;
    local tgt = (type(mm) == "table") and mm or (getmetatable ~= nil and getmetatable(mm) or nil);
    if (type(tgt) == "table" and type(tgt.__index) == "table") then tgt = tgt.__index; end;
    if (type(tgt) ~= "table" or type(tgt.SetMBlockLayerStateById) ~= "function") then return; end;
    local orig = tgt.SetMBlockLayerStateById;
    local okSet = pcall(function()
        tgt.SetMBlockLayerStateById = function(self, blk, lyr, st)
            if (not FC3CoopRT.applyingMission and blk ~= nil and lyr ~= nil and st ~= nil) then
                DoConsoleCommand("__coop:mission_layer:" .. tostring(blk) .. ":" .. tostring(lyr) .. ":" .. tostring(st));
            end;
            return orig(self, blk, lyr, st);
        end;
    end);
    if (okSet) then
        FC3Coop_Log("Hooked CMissionManager.SetMBlockLayerStateById for cooperative mission sync");
    end;
end;

function FC3Coop_HookCombatEvents(player)
    if (FC3CoopRT.evHooked or CEntityGroupManager_GetInstance == nil) then return; end;
    local ok, egm = pcall(CEntityGroupManager_GetInstance);
    if (not ok or egm == nil) then return; end;
    FC3CoopRT.evHooked = true;
    FC3CoopRT.hpId = (GetNoCaseStringID ~= nil) and GetNoCaseStringID("health") or nil;
    FC3CoopRT.ev = {
        OnDie = function(self, ev, inst, reason, victim, emitter)
            if (victim == nil) then return; end;
            local idStr = tostring(victim);
            if (FC3CoopRT.deadApplied[idStr]) then return; end;
            FC3CoopRT.deadApplied[idStr] = true;
            DoConsoleCommand("__coop:report_kill:" .. idStr);
        end,
        OnShoot = function(self, ev, wielder, name, cls, ammo)
            FC3CoopRT.fireTicks = 6;
        end,
        OnCounter = function(self, ev, ctr, oldv, newv, inst, src, vic)
            if (FC3CoopRT.downed or newv == nil or newv > 15) then return; end;
            if (FC3CoopRT.hpId ~= nil and ctr ~= FC3CoopRT.hpId) then return; end;
            if (GetLocalPlayerId ~= nil and vic == GetLocalPlayerId()) then
                local _, _, peers = DoConsoleCommand("__coop:info");
                if (peers ~= nil and peers >= 2) then
                    FC3Coop_EnterDowned(vic);
                end;
            end;
        end,
        OnAlarm = function(self, ev, user, alarmId)
            if (alarmId == nil) then return; end;
            local st = (CAPI_Entity ~= nil and CAPI_Entity.GetAlarmState ~= nil) and CAPI_Entity.GetAlarmState(alarmId) or 1;
            DoConsoleCommand("__coop:pub_world_ent:2:" .. tostring(alarmId) .. ":" .. tostring(st) .. ":0:0:0:0:0:0");
        end,
    };
    pcall(egm.RegisterScriptEvent, egm, player, "Die", FC3CoopRT.ev, "OnDie");
    pcall(egm.RegisterScriptEvent, egm, player, "CFCXWeaponShootEvent", FC3CoopRT.ev, "OnShoot");
    pcall(egm.RegisterScriptEvent, egm, player, "CCounterEvent", FC3CoopRT.ev, "OnCounter");
    if (CScriptCallbackSystem_GetInstance ~= nil) then
        local ok2, scs = pcall(CScriptCallbackSystem_GetInstance);
        if (ok2 and scs ~= nil) then
            pcall(scs.RegisterGenericCallback, scs, FC3CoopRT.ev, "OnDie", "Die");
            pcall(scs.RegisterGenericCallback, scs, FC3CoopRT.ev, "OnAlarm", "Alarm_Activated");
            pcall(scs.RegisterGenericCallback, scs, FC3CoopRT.ev, "OnAlarm", "Alarm_Deactivated");
            pcall(scs.RegisterGenericCallback, scs, FC3CoopRT.ev, "OnAlarm", "Alarm_Disabled");
            pcall(scs.RegisterGenericCallback, scs, FC3CoopRT.ev, "OnAlarm", "Alarm_Destroyed");
            FC3CoopRT.wp = {
                OnTower = function(self, id)
                    if (id ~= nil) then DoConsoleCommand("__coop:world_progress:2:" .. tostring(id)); end;
                end,
                OnCollect = function(self, id)
                    if (id ~= nil) then DoConsoleCommand("__coop:world_progress:3:" .. tostring(id)); end;
                end,
            };
            pcall(scs.RegisterEventCallback, scs, player, FC3CoopRT.wp, "OnTower", "CRadioTowerFinishedEvent");
            pcall(scs.RegisterEventCallback, scs, player, FC3CoopRT.wp, "OnCollect", "CCollectibleCollectedEvent");
        end;
    end;
    FC3Coop_Log("Registered global combat, alarm & world-progress listeners (Die, Shoot, Alarm, Tower, Collectible)");
end;

function FC3Coop_DoCutsceneSkip()
    local want, voters, req = DoConsoleCommand("__coop:pop_cutscene_skip");
    if (not want) then return; end;
    local s = FC3CoopRT;
    if (s.csEnt ~= nil and s.csSeq ~= nil and GetSequenceManager ~= nil) then
        local ok, sm = pcall(GetSequenceManager);
        if (ok and sm ~= nil) then pcall(sm.SkipCinematicSequence, sm, s.csEnt, s.csSeq); end;
        DoConsoleCommand("__coop:cutscene_end:" .. tostring(s.csSeq or 0));
        s.csEnt, s.csSeq = nil, nil;
    end;
    if (CAPI_Cinema ~= nil and CAPI_Cinema.StopFullscreenVideo ~= nil) then
        pcall(CAPI_Cinema.StopFullscreenVideo);
    end;
    FC3Coop_Log("Consensus cutscene skip executed (" .. tostring(voters) .. "/" .. tostring(req) .. " players voted)");
end;

function FC3Coop_DoTether(player)
    local want, hx, hy, hz = DoConsoleCommand("__coop:pop_tether");
    if (not want or hx == nil or hy == nil or hz == nil) then return; end;
    local dest = { hx + 1.5, hy, hz + 0.25 };
    local ok = pcall(CAPI_Entity.TeleportEntityPos, player, dest, true);
    if (not ok) then
        pcall(CAPI_Entity.SetEntityPositionVec3, player, dest);
    end;
    FC3CoopRT.px, FC3CoopRT.py, FC3CoopRT.pz = dest[1], dest[2], dest[3];
    FC3Coop_Log("F9 teleported local player to host (" .. string.format("%.1f, %.1f, %.1f", hx, hy, hz) .. ")");
end;

function FC3Coop_ClearPeer(slot)
    local p = FC3CoopRT.peers[slot];
    if (p and p.entity ~= nil) then
        if (IsEntityValid(p.entity)) then
            pcall(CAPI_Entity.RemoveEntity, p.entity);
        end;
        FC3CoopRT.peers[slot] = nil;
        FC3Coop_Log("Removed body for disconnected slot " .. slot);
    end;
end;

function FC3Coop_DistSq(pos)
    local s = FC3CoopRT;
    local dx = pos[1] - s.px;
    local dy = pos[2] - s.py;
    local dz = pos[3] - s.pz;
    return dx * dx + dy * dy + dz * dz;
end;

function FC3Coop_SpawnPeer(slot, p, pos, rot)
    local s = FC3CoopRT;
    local wait = p.attempts < 10 and 20 or 100;
    if (p.lastAttempt ~= nil and s.ticks - p.lastAttempt < wait) then return; end;
    local arch = s.archetypes[slot] or s.archetypes[3];
    if (p.attempts % 2 == 1) then arch = s.archetypes[3]; end;
    p.attempts = p.attempts + 1;
    p.lastAttempt = s.ticks;
    p.acquired, p.acquireTick, p.unloaded = false, nil, 0;
    p.entity = SpawnEntityFromArchetype(arch, pos[1], pos[2], pos[3], rot[1], rot[2], rot[3]);
    FC3Coop_Log("Slot " .. slot .. " spawn #" .. p.attempts .. " (" .. arch .. ") -> " .. tostring(p.entity));
end;

function FC3Coop_AcquirePeer(slot, p, ent)
    local s = FC3CoopRT;
    if (p.acquired or (p.acquireTick ~= nil and s.ticks - p.acquireTick < 20)) then return; end;
    p.acquireTick = s.ticks;
    local ok, res = pcall(CAPI_AI.AcquireControl, ent, true);
    p.acquired = ok and res == true;
    if (p.acquired) then
        FC3Coop_Log("Slot " .. slot .. " body loaded & AI control acquired");
    end;
end;

function FC3Coop_StepPos(p, ent, pos)
    local gz = CAPI_Entity.GetEntityPosition(ent, 2);
    local tz = (gz ~= nil and math.abs(pos[3] - gz) < 1.5) and gz or pos[3];
    if (p.cx == nil) then
        p.cx, p.cy, p.cz = pos[1], pos[2], tz;
        return { p.cx, p.cy, p.cz };
    end;
    local dx = pos[1] - p.cx;
    local dy = pos[2] - p.cy;
    local dz = tz - p.cz;
    local d2 = dx * dx + dy * dy + dz * dz;
    if (d2 > 25.0) then
        p.cx, p.cy, p.cz = pos[1], pos[2], tz;
    elseif (d2 > 0.0001) then
        p.cx = p.cx + dx * 0.40;
        p.cy = p.cy + dy * 0.40;
        p.cz = p.cz + dz * 0.40;
    end;
    return { p.cx, p.cy, p.cz };
end;

function FC3Coop_StepYaw(p, ent, yaw)
    if (yaw == nil or CAPI_Entity.SetEntityAngle == nil) then return; end;
    if (p.yaw == nil) then
        p.yaw = yaw;
    else
        local diff = yaw - p.yaw;
        while (diff > 3.1415926) do diff = diff - 6.2831853; end;
        while (diff < -3.1415926) do diff = diff + 6.2831853; end;
        p.yaw = p.yaw + diff * 0.35;
    end;
    pcall(CAPI_Entity.SetEntityAngle, ent, 2, p.yaw);
end;

function FC3Coop_SyncStance(p, ent, stance)
    if (stance == nil or stance == p.stance) then return; end;
    p.stance = stance;
    if (CAPI_Pawn ~= nil and CAPI_Pawn.SetPawnStance ~= nil) then
        pcall(CAPI_Pawn.SetPawnStance, ent, stance);
    end;
end;

)LUA";

const char* const kCoopBootstrapLua2 = R"LUA(
function FC3Coop_EquipPeer(p, ent)
    if (p.armed or CAPI_Pawn == nil) then return; end;
    p.armed = true;
    local wep = (CAPI_Pawn.GetEquippedWeaponEntityID ~= nil) and CAPI_Pawn.GetEquippedWeaponEntityID(ent) or nil;
    if (wep == nil or wep == GetInvalidEntityId()) then
        if (CAPI_Pawn.SpawnWeapon ~= nil) then
            local ok, nw = pcall(CAPI_Pawn.SpawnWeapon, ent, "weapons:FC3/AK74M");
            if (ok and nw ~= nil and nw ~= GetInvalidEntityId()) then
                pcall(CAPI_Pawn.AddWeapon, ent, nw);
                wep = nw;
            end;
        end;
    end;
    if (CAPI_Pawn.DrawWeapon ~= nil) then
        pcall(CAPI_Pawn.DrawWeapon, ent, "", "assault", "", true);
    end;
    p.wep = wep;
end;

function FC3Coop_SyncSeat(slot, p, ent, inVeh)
    local veh = FC3CoopRT.driverVeh[slot];
    if (inVeh and veh ~= nil and IsEntityValid(veh) and CAPI_Vehicle ~= nil) then
        if (p.seatVeh ~= veh) then
            p.seatVeh = veh;
            pcall(CAPI_Vehicle.VehicleUseTakeSeat, veh, ent, -1, true, false, true, true, true);
        end;
        return true;
    elseif (p.seatVeh ~= nil and CAPI_Vehicle ~= nil) then
        if (IsEntityValid(p.seatVeh)) then
            pcall(CAPI_Vehicle.VehicleUseExit, p.seatVeh, ent);
        end;
        p.seatVeh = nil;
    end;
    return false;
end;

function FC3Coop_SyncAnim(slot, p, ent)
    if (CAPI_Pawn == nil) then return false; end;
    FC3Coop_EquipPeer(p, ent);
    local fl, spd = DoConsoleCommand("__coop:peer_anim:" .. slot);
    if (fl == nil) then return false; end;
    local inVeh = (math.floor(fl / 32) % 2) == 1;
    if (FC3Coop_SyncSeat(slot, p, ent, inVeh)) then return true; end;
    local firing = (math.floor(fl / 16) % 2) == 1;
    local sprint = (math.floor(fl / 4) % 2) == 1;
    if (SetLocomotionType ~= nil and p.lastSprint ~= sprint) then
        p.lastSprint = sprint;
        pcall(SetLocomotionType, ent, sprint and 2 or 0);
    end;
    if (CAPI_Pawn.SetPMSValueFloat ~= nil and spd ~= nil) then
        pcall(CAPI_Pawn.SetPMSValueFloat, ent, "Speed", spd);
    end;
    if (firing) then
        if (FC3CoopRT.ticks % 3 == 0 and CAPI_Pawn.ShotWeapon ~= nil) then
            pcall(CAPI_Pawn.ShotWeapon, ent);
        end;
        if (not p.shooting and CAPI_Weapon ~= nil and p.wep ~= nil and IsEntityValid(p.wep)) then
            p.shooting = true;
            pcall(CAPI_Weapon.ForceFullAmmoInClip, p.wep);
            pcall(CAPI_Weapon.StartShooting, p.wep);
        end;
    elseif (p.shooting) then
        p.shooting = false;
        if (CAPI_Weapon ~= nil and p.wep ~= nil and IsEntityValid(p.wep)) then
            pcall(CAPI_Weapon.StopShooting, p.wep);
        end;
    end;
    return false;
end;

function FC3Coop_SyncPeer(slot, p, pos, yaw, stance)
    local ent = p.entity;
    local valid = ent ~= nil and IsEntityValid(ent);
    if (valid and CAPI_Entity.IsEntityLoaded(ent)) then
        p.unloaded = 0;
        FC3Coop_AcquirePeer(slot, p, ent);
        local seated = FC3Coop_SyncAnim(slot, p, ent);
        if (not seated) then
            CAPI_Entity.SetEntityPositionVec3(ent, FC3Coop_StepPos(p, ent, pos));
            FC3Coop_StepYaw(p, ent, yaw);
            FC3Coop_SyncStance(p, ent, stance);
        end;
    elseif (ent ~= nil) then
        p.unloaded = p.unloaded + 1;
        if (p.unloaded >= 150) then
            if (valid) then pcall(CAPI_Entity.RemoveEntity, ent); end;
            p.entity, p.unloaded, p.cx, p.yaw, p.armed, p.seatVeh = nil, 0, nil, nil, false, nil;
            FC3Coop_Log("Slot " .. slot .. " body unloaded for 5s; respawning");
        end;
    end;
end;

function FC3Coop_HandleActive(slot, pos, yaw, stance)
    local s = FC3CoopRT;
    local p = s.peers[slot];
    if (p == nil) then
        p = { attempts = 0, lastAttempt = nil, acquired = false, acquireTick = nil, unloaded = 0 };
        s.peers[slot] = p;
    end;
    if (FC3Coop_DistSq(pos) > s.maxDistSq) then return; end;
    if (p.entity == nil or not IsEntityValid(p.entity)) then
        FC3Coop_SpawnPeer(slot, p, pos, { 0, 0, yaw or 0 });
    end;
    FC3Coop_SyncPeer(slot, p, pos, yaw, stance);
end;

function FC3Coop_UpdateSlot(slot)
    local active, x, y, z, yaw, stance = DoConsoleCommand("__coop:peer_pos:" .. slot);
    if (not active) then
        FC3Coop_ClearPeer(slot);
        return;
    end;
    FC3Coop_HandleActive(slot, { x, y, z }, yaw, stance);
end;

function FC3Coop_PublishLocal(player)
    if (FC3CoopRT.ticks % 6 ~= 0 or CAPI_Pawn == nil) then return; end;
    local st = 0;
    local fl = 0;
    if (CAPI_Pawn.GetPawnStance ~= nil) then
        local ok, v = pcall(CAPI_Pawn.GetPawnStance, player);
        if (ok and type(v) == "number") then st = v; end;
    end;
    if (CAPI_Pawn.GetPawnVehicle ~= nil) then
        local ok, veh = pcall(CAPI_Pawn.GetPawnVehicle, player);
        if (ok and veh ~= nil and veh ~= GetInvalidEntityId()) then fl = fl + 32; end;
    end;
    if (CAPI_Pawn.IsPawnDead ~= nil) then
        local ok, d = pcall(CAPI_Pawn.IsPawnDead, player);
        if (ok and d == true) then
            fl = fl + 64;
            FC3CoopRT.wasDead = true;
        elseif (ok and d == false and FC3CoopRT.wasDead) then
            FC3CoopRT.wasDead = false;
            DoConsoleCommand("__coop:request_tether");
        end;
    end;
    if (FC3CoopRT.fireTicks > 0) then
        FC3CoopRT.fireTicks = FC3CoopRT.fireTicks - 1;
        fl = fl + 16;
    end;
    DoConsoleCommand("__coop:local_state:" .. tostring(st) .. ":" .. tostring(fl));
end;

function FC3Coop_SyncTime()
    if (FC3CoopRT.ticks % 300 ~= 20 or GetTimeOfDay == nil or SetTimeOfDay == nil) then return; end;
    local ok, t = pcall(GetTimeOfDay);
    if (not ok or type(t) ~= "table") then return; end;
    local cmin = math.floor(t[1] or 0) * 60 + math.floor(t[2] or 0);
    local want, h, m = DoConsoleCommand("__coop:sync_time:" .. math.floor(t[1] or 0) .. ":" .. math.floor(t[2] or 0) .. ":" .. math.floor(t[3] or 0));
    if (want and h ~= nil and m ~= nil) then
        if (math.abs((h * 60 + m) - cmin) > 2 and math.abs((h * 60 + m) - cmin) < 1438) then
            pcall(SetTimeOfDay, h, m, 0);
        end;
    end;
end;

function FC3Coop_DoCombat(player)
    local has, kind, idStr, val = DoConsoleCommand("__coop:pop_combat");
    if (not has or idStr == nil or CAPI_Pawn == nil) then return; end;
    local ent = tonumber(idStr);
    if (ent == nil or not IsEntityValid(ent)) then return; end;
    FC3CoopRT.deadApplied[idStr] = true;
    -- Verified 3-arg order from healthmodifier.lua: (entity, origin, value)
    if (kind == 2) then
        if (CAPI_Pawn.DamagePawn ~= nil) then
            pcall(CAPI_Pawn.DamagePawn, ent, player, 100000);
        elseif (CAPI_Pawn.SetPawnHealth ~= nil) then
            pcall(CAPI_Pawn.SetPawnHealth, ent, player, 0);
        end;
    elseif (kind == 1 and val ~= nil and val > 0 and CAPI_Pawn.DamagePawn ~= nil) then
        pcall(CAPI_Pawn.DamagePawn, ent, player, val);
    elseif (kind == 3 and val ~= nil and val > 0 and CAPI_Pawn.HealPawn ~= nil) then
        pcall(CAPI_Pawn.HealPawn, ent, player, val);
    end;
    FC3Coop_Log("Applied combat sync kind=" .. tostring(kind) .. " target=" .. tostring(idStr) .. " val=" .. tostring(val));
end;

function FC3Coop_DoMissions()
    local has, blk, lyr, st = DoConsoleCommand("__coop:pop_mission");
    if (not has or CMissionManager == nil or CMissionManager.GetInstance == nil) then return; end;
    local ok, mm = pcall(CMissionManager.GetInstance);
    if (not ok or mm == nil or mm.SetMBlockLayerStateById == nil) then return; end;
    FC3CoopRT.applyingMission = true;
    pcall(mm.SetMBlockLayerStateById, mm, blk, lyr, st);
    FC3CoopRT.applyingMission = false;
    FC3Coop_Log("Applied mission layer sync blk=" .. tostring(blk) .. " lyr=" .. tostring(lyr) .. " st=" .. tostring(st));
end;

function FC3Coop_DoWorldProgress()
    local has, kind, idStr = DoConsoleCommand("__coop:pop_world_progress");
    if (not has or idStr == nil) then return; end;
    local ent = tonumber(idStr);
    if (ent == nil or ent == 0) then return; end;
    if (kind == 2 and HideRadioTowerObjectiveMarker ~= nil) then
        pcall(HideRadioTowerObjectiveMarker, ent, true);
    elseif (kind == 3 and IsEntityValid(ent) and CAPI_Entity.IsEntityLoaded(ent)) then
        pcall(CAPI_Entity.RemoveEntity, ent);
    end;
    FC3Coop_Log("Applied WorldProgress kind=" .. tostring(kind) .. " ent=" .. tostring(idStr));
end;
)LUA";

const char* const kCoopBootstrapLua3 = R"LUA(
function FC3Coop_IsPeerBody(e)
    for _, p in pairs(FC3CoopRT.peers) do
        if (p.entity == e) then return true; end;
    end;
    return false;
end;

function FC3Coop_ClassifyEnt(player, e)
    local s = FC3CoopRT;
    if (e == player or FC3Coop_IsPeerBody(e) or not IsEntityValid(e) or not CAPI_Entity.IsEntityLoaded(e)) then return; end;
    local d = (GetDistance3D ~= nil) and GetDistance3D(player, e) or 0;
    if (d < 0 or d > 65.0) then return; end;
    local t = CAPI_Entity.GetEntityIdType(e);
    if (t == 2 and #s.nearVehs < 8) then
        s.nearVehs[#s.nearVehs + 1] = e;
    elseif ((t == 3 or t == 4) and #s.nearNpcs < 16) then
        s.nearNpcs[#s.nearNpcs + 1] = e;
    elseif (t == 0 and #s.nearDoors < 16 and CAPI_Entity.GetName ~= nil) then
        if (string.find(string.lower(tostring(CAPI_Entity.GetName(e) or "")), "door", 1, true) ~= nil) then
            s.nearDoors[#s.nearDoors + 1] = e;
        end;
    end;
end;

function FC3Coop_ScanWorld(player)
    local s = FC3CoopRT;
    if (s.ticks % 120 ~= 10 or GetEntitiesStartsWith == nil or CAPI_Entity.GetEntityIdType == nil) then return; end;
    local ok, all = pcall(GetEntitiesStartsWith, "");
    if (not ok or type(all) ~= "table") then return; end;
    s.nearVehs, s.nearNpcs, s.nearDoors = {}, {}, {};
    for i = 1, #all do
        FC3Coop_ClassifyEnt(player, all[i]);
    end;
    if (not s.scanLogged) then
        s.scanLogged = true;
        FC3Coop_Log("World scanner active: " .. #s.nearVehs .. " vehicles, " .. #s.nearNpcs .. " NPCs, " .. #s.nearDoors .. " doors within 65m");
    end;
end;

function FC3Coop_EntDist2(e, x, y, z)
    local dx = (CAPI_Entity.GetEntityPosition(e, 0) or 0) - x;
    local dy = (CAPI_Entity.GetEntityPosition(e, 1) or 0) - y;
    local dz = (CAPI_Entity.GetEntityPosition(e, 2) or 0) - z;
    return dx * dx + dy * dy + dz * dz;
end;

function FC3Coop_ResolveEnt(idNum, list, x, y, z, maxD2)
    if (idNum ~= nil and IsEntityValid(idNum) and CAPI_Entity.IsEntityLoaded(idNum)) then return idNum; end;
    local mapped = (idNum ~= nil) and FC3CoopRT.netMap[idNum] or nil;
    if (mapped ~= nil and IsEntityValid(mapped) and CAPI_Entity.IsEntityLoaded(mapped)) then return mapped; end;
    local best, bestD2 = nil, maxD2;
    for i = 1, #list do
        local e = list[i];
        if (IsEntityValid(e) and CAPI_Entity.IsEntityLoaded(e)) then
            local d2 = FC3Coop_EntDist2(e, x, y, z);
            if (d2 < bestD2) then best, bestD2 = e, d2; end;
        end;
    end;
    if (best ~= nil and idNum ~= nil) then FC3CoopRT.netMap[idNum] = best; end;
    return best;
end;

function FC3Coop_PubVehOne(veh, drvSlot)
    local vx = CAPI_Entity.GetEntityPosition(veh, 0);
    if (vx == nil) then return; end;
    local msg = "__coop:pub_vehicle:" .. tostring(veh) .. ":" .. vx .. ":" .. (CAPI_Entity.GetEntityPosition(veh, 1) or 0) .. ":" .. (CAPI_Entity.GetEntityPosition(veh, 2) or 0);
    msg = msg .. ":" .. (CAPI_Entity.GetEntityAngle(veh, 0) or 0) .. ":" .. (CAPI_Entity.GetEntityAngle(veh, 1) or 0) .. ":" .. (CAPI_Entity.GetEntityAngle(veh, 2) or 0) .. ":" .. drvSlot;
    DoConsoleCommand(msg);
end;

function FC3Coop_SyncVehicle(player)
    local s = FC3CoopRT;
    if (s.ticks % 2 ~= 0) then return; end;
    local myVeh = nil;
    if (CAPI_Pawn ~= nil and CAPI_Pawn.GetPawnVehicle ~= nil) then
        local ok, veh = pcall(CAPI_Pawn.GetPawnVehicle, player);
        if (ok and veh ~= nil and veh ~= GetInvalidEntityId() and IsEntityValid(veh)) then
            myVeh = veh;
            FC3Coop_PubVehOne(veh, s.localSlot or 0);
        end;
    end;
    if (s.isHost and s.ticks % 6 == 0 and #s.nearVehs > 0) then
        local idx = ((s.vehIdx - 1) % #s.nearVehs) + 1;
        s.vehIdx = idx + 1;
        local nv = s.nearVehs[idx];
        if (nv ~= nil and nv ~= myVeh and IsEntityValid(nv) and CAPI_Entity.IsEntityLoaded(nv)) then
            FC3Coop_PubVehOne(nv, 255);
        end;
    end;
end;

function FC3Coop_PubNpcOne(e)
    if (not IsEntityValid(e) or not CAPI_Entity.IsEntityLoaded(e)) then return; end;
    local nx = CAPI_Entity.GetEntityPosition(e, 0);
    if (nx == nil) then return; end;
    local alive = (CAPI_Pawn ~= nil and CAPI_Pawn.IsPawnDead ~= nil and CAPI_Pawn.IsPawnDead(e)) and 0 or 1;
    DoConsoleCommand("__coop:pub_npc:" .. tostring(e) .. ":" .. nx .. ":" .. (CAPI_Entity.GetEntityPosition(e, 1) or 0) .. ":" .. (CAPI_Entity.GetEntityPosition(e, 2) or 0) .. ":" .. (CAPI_Entity.GetEntityAngle(e, 2) or 0) .. ":" .. alive);
end;

function FC3Coop_PubNpcs()
    local s = FC3CoopRT;
    if (not s.isHost or s.ticks % 6 ~= 2 or #s.nearNpcs == 0) then return; end;
    for i = 1, #s.nearNpcs do
        FC3Coop_PubNpcOne(s.nearNpcs[i]);
    end;
    DoConsoleCommand("__coop:flush_npcs");
end;

function FC3Coop_PubDoorOne(d)
    if (not IsEntityValid(d) or not CAPI_Entity.IsEntityLoaded(d)) then return; end;
    local yaw = CAPI_Entity.GetEntityAngle(d, 2) or 0;
    local prev = FC3CoopRT.doorYaw[d];
    if (prev == nil) then
        FC3CoopRT.doorYaw[d] = yaw;
    elseif (math.abs(yaw - prev) > 4.0) then
        FC3CoopRT.doorYaw[d] = yaw;
        local msg = "__coop:pub_world_ent:1:" .. tostring(d) .. ":1:" .. (CAPI_Entity.GetEntityPosition(d, 0) or 0) .. ":" .. (CAPI_Entity.GetEntityPosition(d, 1) or 0) .. ":" .. (CAPI_Entity.GetEntityPosition(d, 2) or 0);
        DoConsoleCommand(msg .. ":" .. (CAPI_Entity.GetEntityAngle(d, 0) or 0) .. ":" .. (CAPI_Entity.GetEntityAngle(d, 1) or 0) .. ":" .. yaw);
    end;
end;

function FC3Coop_PubDoors()
    local s = FC3CoopRT;
    if (not s.isHost or s.ticks % 6 ~= 4 or #s.nearDoors == 0) then return; end;
    for i = 1, #s.nearDoors do
        FC3Coop_PubDoorOne(s.nearDoors[i]);
    end;
end;

function FC3Coop_ApplyNpcMove(ent, player, pos, nyaw)
    if (not DoConsoleCommand("__coop:pop_npc_alive")) then
        if (CAPI_Pawn ~= nil and CAPI_Pawn.IsPawnDead ~= nil and not CAPI_Pawn.IsPawnDead(ent)) then
            pcall(CAPI_Pawn.DamagePawn, ent, player, 100000);
        end;
        return;
    end;
    local dx = pos[1] - (CAPI_Entity.GetEntityPosition(ent, 0) or pos[1]);
    local dy = pos[2] - (CAPI_Entity.GetEntityPosition(ent, 1) or pos[2]);
    if (dx * dx + dy * dy > 0.12) then
        pcall(CAPI_Entity.SetEntityPositionVec3, ent, { pos[1] - dx * 0.55, pos[2] - dy * 0.55, pos[3] });
    end;
    if (nyaw ~= nil and CAPI_Entity.SetEntityAngle ~= nil) then
        pcall(CAPI_Entity.SetEntityAngle, ent, 2, nyaw);
    end;
end;

function FC3Coop_ApplyNpcOne(player)
    local has, idStr, nx, ny, nz, nyaw = DoConsoleCommand("__coop:pop_npc");
    if (not has or idStr == nil) then return false; end;
    local ent = FC3Coop_ResolveEnt(tonumber(idStr), FC3CoopRT.nearNpcs, nx, ny, nz, 64.0);
    if (ent ~= nil and ent ~= player) then
        FC3Coop_ApplyNpcMove(ent, player, { nx, ny, nz }, nyaw);
    end;
    return true;
end;

function FC3Coop_ApplyNpc(player)
    for i = 1, 16 do
        if (not FC3Coop_ApplyNpcOne(player)) then return; end;
    end;
end;

function FC3Coop_ApplyVehXform(ent, myVeh, pos)
    local vp, vr, vyaw, drv = DoConsoleCommand("__coop:pop_vehicle_rot");
    if (drv ~= nil and drv < 4) then FC3CoopRT.driverVeh[drv] = ent; end;
    if (ent == myVeh) then return; end;
    pcall(CAPI_Entity.SetEntityPositionVec3, ent, pos);
    if (CAPI_Entity.SetEntityAngles ~= nil) then
        pcall(CAPI_Entity.SetEntityAngles, ent, { vp or 0, vr or 0, vyaw or 0 });
    elseif (CAPI_Entity.SetEntityAngle ~= nil) then
        pcall(CAPI_Entity.SetEntityAngle, ent, 2, vyaw or 0);
    end;
end;

function FC3Coop_ApplyVehOne(myVeh)
    local has, idStr, vx, vy, vz = DoConsoleCommand("__coop:pop_vehicle");
    if (not has or idStr == nil) then return false; end;
    local ent = FC3Coop_ResolveEnt(tonumber(idStr), FC3CoopRT.nearVehs, vx, vy, vz, 256.0);
    if (ent ~= nil) then FC3Coop_ApplyVehXform(ent, myVeh, { vx, vy, vz }); end;
    return true;
end;

function FC3Coop_ApplyVehicle(player)
    local myVeh = (CAPI_Pawn ~= nil and CAPI_Pawn.GetPawnVehicle ~= nil) and CAPI_Pawn.GetPawnVehicle(player) or nil;
    for i = 1, 8 do
        if (not FC3Coop_ApplyVehOne(myVeh)) then return; end;
    end;
end;

function FC3Coop_ApplyDoor(idNum)
    local x, y, z, dp, dr, dyaw = DoConsoleCommand("__coop:pop_world_ent_xform");
    local ent = FC3Coop_ResolveEnt(idNum, FC3CoopRT.nearDoors, x or 0, y or 0, z or 0, 12.25);
    if (ent ~= nil and CAPI_Entity.SetEntityAngles ~= nil) then
        pcall(CAPI_Entity.SetEntityAngles, ent, { dp or 0, dr or 0, dyaw or 0 });
    end;
end;

function FC3Coop_ApplyWorldOne()
    local has, kind, idStr, st = DoConsoleCommand("__coop:pop_world_ent");
    if (not has or idStr == nil) then return false; end;
    local idNum = tonumber(idStr);
    if (kind == 2 and SetAlarmState ~= nil and idNum ~= nil and IsEntityValid(idNum)) then
        pcall(SetAlarmState, idNum, st);
    elseif (kind == 1) then
        FC3Coop_ApplyDoor(idNum);
    elseif (kind == 3 and CAPI_Entity.SendForceState ~= nil and idNum ~= nil and IsEntityValid(idNum)) then
        pcall(CAPI_Entity.SendForceState, idNum, st);
    end;
    return true;
end;

function FC3Coop_ApplyWorldEnt()
    for i = 1, 8 do
        if (not FC3Coop_ApplyWorldOne()) then return; end;
    end;
end;

function FC3Coop_BindSpawn(netStr, arch, x, y, z)
    local ok, ent = pcall(SpawnEntityFromArchetype, arch, x, y, z, 0, 0, 0);
    if (ok and ent ~= nil and ent ~= GetInvalidEntityId()) then
        DoConsoleCommand("__coop:bind_entity:" .. netStr .. ":" .. tostring(ent));
        FC3Coop_Log("Spawned & bound dynamic net_id=" .. netStr .. " -> " .. tostring(ent));
    end;
end;

function FC3Coop_DoEntitySpawns()
    local has, netStr, arch, x, y, z = DoConsoleCommand("__coop:pop_entity_spawn");
    if (not has or netStr == nil or arch == nil or SpawnEntityFromArchetype == nil) then return; end;
    FC3Coop_BindSpawn(netStr, arch, x, y, z);
end;

function FC3Coop_EnterDowned(player)
    local s = FC3CoopRT;
    if (s.downed) then return; end;
    s.downed, s.downTicks = true, 0;
    if (CAPI_Pawn ~= nil) then
        if (CAPI_Pawn.SetPawnHealth ~= nil) then pcall(CAPI_Pawn.SetPawnHealth, player, player, 25); end;
        if (CAPI_Pawn.SetPawnStance ~= nil) then pcall(CAPI_Pawn.SetPawnStance, player, 1); end;
        if (CAPI_Pawn.SetNoWeaponMode ~= nil) then pcall(CAPI_Pawn.SetNoWeaponMode, player, true, false); end;
    end;
    if (SendRegisteredEventToEntity ~= nil) then
        pcall(SendRegisteredEventToEntity, player, "CFCXCountersComponent_SetInvincible", {});
    end;
    if (CAPI_Player ~= nil) then
        if (CAPI_Player.SetSprinting ~= nil) then pcall(CAPI_Player.SetSprinting, player, false); end;
        if (CAPI_Player.SetMovementSensitivity ~= nil) then pcall(CAPI_Player.SetMovementSensitivity, player, 0.20); end;
    end;
    DoConsoleCommand("__coop:set_downed:1");
    FC3Coop_Log("KNOCKED DOWN! Hold E or F6 near downed teammate for 2.5s to revive (45s bleedout; both downed = normal respawn)");
end;

function FC3Coop_ExitDowned(player, lethal)
    local s = FC3CoopRT;
    s.downed, s.downTicks = false, 0;
    if (SendRegisteredEventToEntity ~= nil) then
        pcall(SendRegisteredEventToEntity, player, "CFCXCountersComponent_UnsetInvincible", {});
    end;
    if (CAPI_Player ~= nil and CAPI_Player.SetMovementSensitivity ~= nil) then
        pcall(CAPI_Player.SetMovementSensitivity, player, 1.0);
    end;
    if (CAPI_Pawn ~= nil and CAPI_Pawn.SetNoWeaponMode ~= nil) then
        pcall(CAPI_Pawn.SetNoWeaponMode, player, false, false);
    end;
    DoConsoleCommand("__coop:set_downed:0");
    if (lethal) then
        FC3Coop_Log("Team wipe / bleedout -> triggering normal Far Cry 3 death & respawn");
        if (CAPI_Pawn ~= nil and CAPI_Pawn.DamagePawn ~= nil) then
            pcall(CAPI_Pawn.DamagePawn, player, player, 100000);
        end;
    else
        if (CAPI_Pawn ~= nil) then
            if (CAPI_Pawn.SetPawnHealth ~= nil) then pcall(CAPI_Pawn.SetPawnHealth, player, player, 60); end;
            if (CAPI_Pawn.SetPawnStance ~= nil) then pcall(CAPI_Pawn.SetPawnStance, player, 0); end;
        end;
        FC3Coop_Log("REVIVED by teammate! Restored to 60 HP.");
    end;
end;

function FC3Coop_TickDowned(player)
    local s = FC3CoopRT;
    local rev, wipe, peers = DoConsoleCommand("__coop:poll_revive");
    if (not s.downed) then
        if (wipe) then FC3Coop_ExitDowned(player, true); end;
        return;
    end;
    s.downTicks = s.downTicks + 1;
    if (s.downTicks % 15 == 0 and CAPI_Pawn ~= nil and CAPI_Pawn.SetPawnStance ~= nil) then
        pcall(CAPI_Pawn.SetPawnStance, player, 1);
    end;
    if (rev) then
        FC3Coop_ExitDowned(player, false);
    elseif (wipe or s.downTicks >= 2700 or (peers ~= nil and peers < 2)) then
        FC3Coop_ExitDowned(player, true);
    end;
end;

function FC3Coop_TryReviveSlot(sl)
    local s = FC3CoopRT;
    local p = s.peers[sl];
    if (p == nil or p.entity == nil or not IsEntityValid(p.entity)) then return false; end;
    if (not DoConsoleCommand("__coop:is_downed:" .. sl)) then return false; end;
    local d2 = FC3Coop_EntDist2(p.entity, s.px or 0, s.py or 0, s.pz or 0);
    if (d2 > 12.25) then return false; end;
    if (DoConsoleCommand("__coop:revive_hold")) then
        s.revHold = (s.revHold or 0) + 1;
        if (s.revHold == 1) then FC3Coop_Log("Reviving downed teammate in slot " .. sl .. " (hold E or F6 for 2.5s)..."); end;
        if (s.revHold >= 150) then
            s.revHold = 0;
            DoConsoleCommand("__coop:do_revive:" .. sl);
            FC3Coop_Log("Successfully revived teammate in slot " .. sl .. "!");
        end;
        return true;
    end;
    return false;
end;

function FC3Coop_TryRevive()
    local s = FC3CoopRT;
    if (s.downed) then s.revHold = 0; return; end;
    for sl = 0, 3 do
        if (FC3Coop_TryReviveSlot(sl)) then return; end;
    end;
    s.revHold = 0;
end;

function FC3Coop_Tick()
    local s = FC3CoopRT;
    s.ticks = s.ticks + 1;
    if (s.isHost == nil) then s.isHost = DoConsoleCommand("__coop:is_host"); end;
    FC3Coop_HookCutscenes();
    FC3Coop_HookMissions();
    FC3Coop_DoCutsceneSkip();
    FC3Coop_DoMissions();
    FC3Coop_DoWorldProgress();
    FC3Coop_DoEntitySpawns();
    FC3Coop_ApplyWorldEnt();
    if (GetLocalPlayerId == nil or CAPI_Entity == nil) then return; end;
    local player = GetLocalPlayerId();
    if (player == nil or player == GetInvalidEntityId() or not CAPI_Entity.IsEntityLoaded(player)) then
        return;
    end;
    FC3Coop_HookCombatEvents(player);
    s.px = CAPI_Entity.GetEntityPosition(player, 0);
    s.py = CAPI_Entity.GetEntityPosition(player, 1);
    s.pz = CAPI_Entity.GetEntityPosition(player, 2);
    FC3Coop_TickDowned(player);
    FC3Coop_ScanWorld(player);
    FC3Coop_PublishLocal(player);
    FC3Coop_SyncVehicle(player);
    FC3Coop_PubNpcs();
    FC3Coop_PubDoors();
    FC3Coop_ApplyVehicle(player);
    FC3Coop_ApplyNpc(player);
    FC3Coop_SyncTime();
    FC3Coop_DoCombat(player);
    -- Wait ~3 seconds (180 ticks at 60 Hz) after world load before spawning remote bodies
    if (s.ticks < 180) then return; end;
    local _, slot, _, radius = DoConsoleCommand("__coop:info");
    s.localSlot = slot or 0;
    radius = radius or 110;
    s.maxDistSq = radius * radius;
    FC3Coop_DoTether(player);
    for sl = 0, 3 do
        FC3Coop_UpdateSlot(sl);
    end;
    FC3Coop_TryRevive();
end;

DoConsoleCommand("__coop:register_tick", FC3Coop_Tick);
FC3Coop_Log("FC3 Campaign Co-op 2.0 native Lua runtime initialized (host-authoritative world sync + direct tick)");
)LUA";

int run_lua_string_seh(
    void* L,
    uintptr_t fn_prot_parser,
    uintptr_t fn_getS,
    uintptr_t fn_pcall,
    uintptr_t fn_f_call,
    bool fc3_105,
    const char* code,
    const char* chunk_name,
    char* err_buf,
    size_t err_buf_sz) {
    if (err_buf && err_buf_sz > 0) err_buf[0] = '\0';
    __try {
        if (!L || !fn_prot_parser || !fn_getS || !fn_pcall || !fn_f_call || !code) return -1;

        auto** top_slot = reinterpret_cast<LuaTValue**>(reinterpret_cast<uint8_t*>(L) + 0x08);
        auto** stack_slot = reinterpret_cast<uint8_t**>(reinterpret_cast<uint8_t*>(L) + 0x20);
        LuaTValue* saved_top = *top_slot;
        const ptrdiff_t saved_top_off = reinterpret_cast<uint8_t*>(saved_top) - *stack_slot;

        LuaLoadS ls{};
        ls.s = code;
        ls.size = std::strlen(code);

        LuaZIO zio{};
        zio.n = 0;
        zio.p = nullptr;
        zio.reader = reinterpret_cast<void*>(fn_getS);
        zio.data = &ls;
        zio.L = L;

        int load_rc = 0;
        LuaZIO* zio_ptr = &zio;
        if (fc3_105) {
            auto parser = reinterpret_cast<PFN_LuaProtectedParserCdecl>(fn_prot_parser);
            load_rc = parser(L, zio_ptr, chunk_name);
        } else {
            __asm {
                push L
                mov eax, zio_ptr
                mov ecx, chunk_name
                call fn_prot_parser
                add esp, 4
                mov load_rc, eax
            }
        }

        if (load_rc != 0) {
            LuaTValue* restored_top = reinterpret_cast<LuaTValue*>(*stack_slot + saved_top_off);
            LuaTValue* cur_top = *top_slot;
            if (cur_top > restored_top && cur_top[-1].tt == LUA_TSTRING_TAG && cur_top[-1].v.gc && err_buf && err_buf_sz > 1) {
                std::strncpy(err_buf, reinterpret_cast<const char*>(cur_top[-1].v.gc) + 0x10, err_buf_sz - 1);
                err_buf[err_buf_sz - 1] = '\0';
            }
            *top_slot = restored_top;
            return load_rc;
        }

        LuaTValue* func_slot = (*top_slot) - 1;
        ptrdiff_t old_top = reinterpret_cast<uint8_t*>(func_slot) - *stack_slot;

        LuaCallS cs{};
        cs.func = func_slot;
        cs.nresults = 0;
        LuaCallS* cs_ptr = &cs;

        int call_rc = 0;
        if (fc3_105) {
            auto pcall = reinterpret_cast<PFN_LuaDPcallCdecl>(fn_pcall);
            call_rc = pcall(L, reinterpret_cast<void*>(fn_f_call), cs_ptr, old_top, 0);
        } else {
            __asm {
                push old_top
                push cs_ptr
                push fn_f_call
                xor edx, edx
                mov eax, L
                call fn_pcall
                add esp, 12
                mov call_rc, eax
            }
        }

        // L->stack may have been reallocated by luaD_reallocstack during fn_pcall;
        // always restore L->top relative to the CURRENT L->stack!
        LuaTValue* restored_top = reinterpret_cast<LuaTValue*>(*stack_slot + saved_top_off);
        if (call_rc != 0) {
            LuaTValue* cur_top = *top_slot;
            if (cur_top > restored_top && cur_top[-1].tt == LUA_TSTRING_TAG && cur_top[-1].v.gc && err_buf && err_buf_sz > 1) {
                std::strncpy(err_buf, reinterpret_cast<const char*>(cur_top[-1].v.gc) + 0x10, err_buf_sz - 1);
                err_buf[err_buf_sz - 1] = '\0';
            }
        }
        *top_slot = restored_top;
        return call_rc;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (err_buf && err_buf_sz > 1) {
            std::strncpy(err_buf, "SEH exception during Lua exec", err_buf_sz - 1);
            err_buf[err_buf_sz - 1] = '\0';
        }
        return -2;
    }
}

int call_cached_lua_fn_seh(
    void* L,
    uintptr_t fn_pcall,
    uintptr_t fn_f_call,
    bool fc3_105,
    void* fn_gc,
    int fn_tt,
    char* err_buf,
    size_t err_buf_sz) {
    if (err_buf && err_buf_sz > 0) err_buf[0] = '\0';
    __try {
        if (!L || !fn_pcall || !fn_f_call || !fn_gc || fn_tt != LUA_TFUNCTION_TAG) return -1;

        auto** top_slot = reinterpret_cast<LuaTValue**>(reinterpret_cast<uint8_t*>(L) + 0x08);
        auto* stack_last = *reinterpret_cast<LuaTValue* const*>(reinterpret_cast<const uint8_t*>(L) + 0x1C);
        auto** stack_slot = reinterpret_cast<uint8_t**>(reinterpret_cast<uint8_t*>(L) + 0x20);
        LuaTValue* saved_top = *top_slot;
        if (!saved_top || !*stack_slot || (stack_last && (saved_top + 2) >= stack_last)) {
            return -3; // caller falls back to run_lua_string_seh which grows stack safely
        }
        const ptrdiff_t saved_top_off = reinterpret_cast<uint8_t*>(saved_top) - *stack_slot;

        LuaTValue* func_slot = saved_top;
        func_slot->v.gc = fn_gc;
        func_slot->tt = fn_tt;
        *top_slot = func_slot + 1;

        ptrdiff_t old_top = saved_top_off;

        LuaCallS cs{};
        cs.func = func_slot;
        cs.nresults = 0;
        LuaCallS* cs_ptr = &cs;

        int call_rc = 0;
        if (fc3_105) {
            auto pcall = reinterpret_cast<PFN_LuaDPcallCdecl>(fn_pcall);
            call_rc = pcall(L, reinterpret_cast<void*>(fn_f_call), cs_ptr, old_top, 0);
        } else {
            __asm {
                push old_top
                push cs_ptr
                push fn_f_call
                xor edx, edx
                mov eax, L
                call fn_pcall
                add esp, 12
                mov call_rc, eax
            }
        }

        // L->stack may have been reallocated by luaD_reallocstack during fn_pcall;
        // always restore L->top relative to the CURRENT L->stack!
        LuaTValue* restored_top = reinterpret_cast<LuaTValue*>(*stack_slot + saved_top_off);
        if (call_rc != 0) {
            LuaTValue* cur_top = *top_slot;
            if (cur_top > restored_top && cur_top[-1].tt == LUA_TSTRING_TAG && cur_top[-1].v.gc && err_buf && err_buf_sz > 1) {
                std::strncpy(err_buf, reinterpret_cast<const char*>(cur_top[-1].v.gc) + 0x10, err_buf_sz - 1);
                err_buf[err_buf_sz - 1] = '\0';
            }
        }
        *top_slot = restored_top;
        return call_rc;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (err_buf && err_buf_sz > 1) {
            std::strncpy(err_buf, "SEH exception during direct Lua closure call", err_buf_sz - 1);
            err_buf[err_buf_sz - 1] = '\0';
        }
        return -2;
    }
}

void* read_lua_state_seh(void* const* pp_lua_mgr) {
    __try {
        if (!pp_lua_mgr || !*pp_lua_mgr) return nullptr;
        return *reinterpret_cast<void* const*>(reinterpret_cast<const uint8_t*>(*pp_lua_mgr) + 0x04);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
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

    is_fc3_105_ = !is_dx11_ && range.size == kFc3_105Dx9ImageSize;
    const EngineRvaSet& rvas = is_fc3_105_ ? kFc3_105Dx9Rvas : (is_dx11_ ? kDx11Rvas : kDx9Rvas);

    bool signatures_ok = false;
    if (is_fc3_105_) {
        signatures_ok =
            verify_prologue(range, rvas.ctimer_update, kPrologueFc3_105Timer, sizeof(kPrologueFc3_105Timer), "FC3 1.05 CTimer::Update") &&
            verify_prologue(range, rvas.lua_do_console, kPrologueFc3_105Console, sizeof(kPrologueFc3_105Console), "FC3 1.05 DoConsoleCommand") &&
            verify_prologue(range, rvas.get_local_player_id, kPrologueFc3_105Player, sizeof(kPrologueFc3_105Player), "FC3 1.05 GetLocalPlayerId") &&
            verify_prologue(range, rvas.get_entity_pos, kPrologueFc3_105Entity, sizeof(kPrologueFc3_105Entity), "FC3 1.05 GetEntityPosition") &&
            verify_prologue(range, rvas.get_entity_angles, kPrologueFc3_105Entity, sizeof(kPrologueFc3_105Entity), "FC3 1.05 GetEntityAngles") &&
            verify_prologue(range, rvas.lua_pushstring_cdecl, kPrologueFc3_105PushString, sizeof(kPrologueFc3_105PushString), "FC3 1.05 lua_pushstring") &&
            verify_prologue(range, rvas.lua_protectedparser, kPrologueFc3_105Parser, sizeof(kPrologueFc3_105Parser), "FC3 1.05 luaD_protectedparser") &&
            verify_prologue(range, rvas.lua_getS, kPrologueFc3_105GetS, sizeof(kPrologueFc3_105GetS), "FC3 1.05 lua_getS") &&
            verify_prologue(range, rvas.lua_pcall, kPrologueFc3_105Pcall, sizeof(kPrologueFc3_105Pcall), "FC3 1.05 luaD_pcall") &&
            verify_prologue(range, rvas.lua_f_call, kPrologueFc3_105LuaCallF, sizeof(kPrologueFc3_105LuaCallF), "FC3 1.05 lua_call callback");
    } else {
        signatures_ok =
            verify_prologue(range, rvas.ctimer_update, kPrologueCTimerUpdate, sizeof(kPrologueCTimerUpdate), "CTimer::Update") &&
            verify_prologue(range, rvas.lua_do_console, kPrologueLuaDoConsole, sizeof(kPrologueLuaDoConsole), "Lua_DoConsoleCommand") &&
            verify_prologue(range, rvas.get_local_player_id, kPrologueGetLocalPlayerId, sizeof(kPrologueGetLocalPlayerId), "Native_GetLocalPlayerId") &&
            verify_prologue(range, rvas.get_entity_pos, kPrologueGetEntityPos, sizeof(kPrologueGetEntityPos), "Native_GetEntityPos") &&
            verify_prologue(range, rvas.get_entity_angles, kPrologueGetEntityAngles, sizeof(kPrologueGetEntityAngles), "Native_GetEntityAngles") &&
            verify_prologue(range, rvas.lua_pushstring_esi, kPrologueLuaPushStringEsi, sizeof(kPrologueLuaPushStringEsi), "lua_pushstring_esi") &&
            verify_prologue(range, rvas.lua_protectedparser, kPrologueLuaProtParser, sizeof(kPrologueLuaProtParser), "luaD_protectedparser") &&
            verify_prologue(range, rvas.lua_getS, kPrologueLuaGetS, sizeof(kPrologueLuaGetS), "lua_getS") &&
            verify_prologue(range, rvas.lua_pcall, kPrologueLuaPcall, sizeof(kPrologueLuaPcall), "luaD_pcall") &&
            verify_prologue(range, rvas.lua_f_call, kPrologueLuaFCall, sizeof(kPrologueLuaFCall), "lua_f_call");
    }
    if (!signatures_ok) {
        log_msg("[EngineBridge] Aborting hook installation due to unverified engine binary bytes.");
        return false;
    }

    fn_get_local_player_id_ = range.base + rvas.get_local_player_id;
    fn_get_entity_pos_ = range.base + rvas.get_entity_pos;
    fn_get_entity_angles_ = range.base + rvas.get_entity_angles;
    fn_lua_pushstring_esi_ = rvas.lua_pushstring_esi ? range.base + rvas.lua_pushstring_esi : 0;
    fn_lua_pushstring_cdecl_ = rvas.lua_pushstring_cdecl ? range.base + rvas.lua_pushstring_cdecl : 0;
    fn_lua_protectedparser_ = range.base + rvas.lua_protectedparser;
    fn_lua_getS_ = range.base + rvas.lua_getS;
    fn_lua_pcall_ = range.base + rvas.lua_pcall;
    fn_lua_f_call_ = range.base + rvas.lua_f_call;

    // Extract relocated global singleton addresses directly from the verified instructions / RVAs
    pp_player_mgr_ = *reinterpret_cast<void* const* const*>(fn_get_local_player_id_ + 5);
    if (is_fc3_105_) {
        // The 1.05 entity wrappers resolve through the relocated manager global
        // at static VA 0x11E04A50 (RVA 0x01E04A50).
        pp_entity_mgr_ = reinterpret_cast<void* const*>(range.base + 0x01E04A50u);
        pp_lua_mgr_ = nullptr;
    } else {
        pp_entity_mgr_ = *reinterpret_cast<void* const* const*>(fn_get_entity_pos_ + 17);
        pp_lua_mgr_ = reinterpret_cast<void* const*>(range.base + rvas.lua_mgr_global);
    }
    observed_lua_state_ = nullptr;

    g_bridge = this;
    g_target_ctimer_update = reinterpret_cast<void*>(range.base + rvas.ctimer_update);
    g_target_do_console_cmd = reinterpret_cast<void*>(range.base + rvas.lua_do_console);

    void* timer_detour = is_fc3_105_
        ? reinterpret_cast<void*>(&detour_ctimer_update_fc3_105)
        : reinterpret_cast<void*>(&detour_ctimer_update);
    MH_STATUS st1 = MH_CreateHook(g_target_ctimer_update,
                                  timer_detour,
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

    if (is_fc3_105_) {
        g_target_lua_pushstring_cdecl = reinterpret_cast<void*>(fn_lua_pushstring_cdecl_);
        MH_STATUS st3 = MH_CreateHook(g_target_lua_pushstring_cdecl,
                                      reinterpret_cast<void*>(&detour_lua_pushstring_cdecl),
                                      reinterpret_cast<void**>(&g_orig_lua_pushstring_cdecl));
        if (st3 != MH_OK) {
            log_msg("[EngineBridge] MH_CreateHook(FC3 1.05 lua_pushstring) failed: %d", static_cast<int>(st3));
            MH_RemoveHook(g_target_do_console_cmd);
            MH_RemoveHook(g_target_ctimer_update);
            return false;
        }
    }

    if (MH_EnableHook(g_target_ctimer_update) != MH_OK ||
        MH_EnableHook(g_target_do_console_cmd) != MH_OK ||
        (is_fc3_105_ && MH_EnableHook(g_target_lua_pushstring_cdecl) != MH_OK)) {
        log_msg("[EngineBridge] MH_EnableHook failed.");
        return false;
    }

    installed_ = true;
    log_msg("[EngineBridge] Installed verified %s game-thread tick & zero-I/O Lua bridge on %s (base=0x%08X)",
            is_fc3_105_ ? "FC3 1.05" : "FC3 1.06",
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
    if (g_target_lua_pushstring_cdecl) {
        MH_DisableHook(g_target_lua_pushstring_cdecl);
        MH_RemoveHook(g_target_lua_pushstring_cdecl);
        g_target_lua_pushstring_cdecl = nullptr;
        g_orig_lua_pushstring_cdecl = nullptr;
    }
    g_bridge = nullptr;
    installed_ = false;
    log_msg("[EngineBridge] Hooks removed cleanly.");
}

void EngineBridge::capture_lua_state(void* lua_state) {
    if (is_fc3_105_ && lua_state) {
        observed_lua_state_ = lua_state;
    }
}

void EngineBridge::on_timer_tick(void* timer_obj) {
    if (!timer_obj) return;
    const DWORD cur_tid = GetCurrentThreadId();
    DWORD expected_tid = 0;
    if (!game_thread_id_.compare_exchange_strong(expected_tid, cur_tid) && expected_tid != cur_tid) {
        return; // Only run engine/Lua bridge on the primary game thread
    }
    const uint32_t ticks = tick_count_.fetch_add(1) + 1;

    // 1.05: +0x08 frame counter, +0x30 game time, +0x48 frame delta.
    // 1.06: +0x0C frame id, +0x38 game time, +0x48 frame delta,
    // +0x58/+0x59 paused flags.
    const auto* tbytes = reinterpret_cast<const uint8_t*>(timer_obj);
    const uint32_t frame_id = *reinterpret_cast<const uint32_t*>(tbytes + (is_fc3_105_ ? 0x08 : 0x0C));
    const double game_time = *reinterpret_cast<const double*>(tbytes + (is_fc3_105_ ? 0x30 : 0x38));
    const bool is_paused = is_fc3_105_ ? false : ((tbytes[0x58] != 0) || (tbytes[0x59] != 0));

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
        is_fc3_105_,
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
    bc.is_host = cfg_.is_host ? 1 : 0;
    bc.is_connected = (net_ && net_->is_connected()) ? 1 : 0;
    if (net_ && (ticks % 30 == 1)) {
        const NetworkMetrics nm = net_->get_metrics();
        last_rtt_ms_ = nm.rtt_ms;
        last_loss_pct_ = nm.packet_loss_pct;
    }
    bc.rtt_ms = last_rtt_ms_;
    bc.packet_loss_pct = last_loss_pct_;
    bc.lua_error_count = lua_error_count_;
    update_crash_breadcrumb(bc);

    const uint64_t now_ms = GetTickCount64();

    // Transmit local player transform at 30 Hz (~33 ms) over unreliable sequenced UDP channel
    if (net_ && player_loaded && !is_paused && (now_ms - last_net_send_ms_) >= 33) {
        last_net_send_ms_ = now_ms;
        const float horiz_speed_sq = vel.x * vel.x + vel.y * vel.y;
        uint8_t flags = static_cast<uint8_t>(PTF_LOADED | local_extra_flags_);
        if (horiz_speed_sq > 20.25f) { // > 4.5 m/s
            flags |= PTF_SPRINTING;
        }
        PlayerTransformPayload tf{};
        tf.slot = net_->local_slot();
        tf.flags = flags;
        tf.stance = local_stance_;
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

    // Drive smooth SnapshotBuffer remote body sync at 60 Hz (>= 16 ms), strictly non-reentrant
    if (player_loaded && !is_paused && (now_ms - last_lua_tick_ms_) >= 16) {
        if (in_lua_tick_.exchange(true)) return;
        last_lua_tick_ms_ = now_ms;
        void* L = is_fc3_105_ ? observed_lua_state_ : read_lua_state_seh(pp_lua_mgr_);
        if (L) {
            char err_buf[256] = {};
            if (L != last_lua_state_) {
                cached_tick_gc_ = nullptr;
                cached_tick_tt_ = 0;
                int rc = run_lua_string_seh(L, fn_lua_protectedparser_, fn_lua_getS_, fn_lua_pcall_, fn_lua_f_call_, is_fc3_105_,
                                            kCoopBootstrapLua1, "@fc3coop_init1", err_buf, sizeof(err_buf));
                if (rc == 0) {
                    rc = run_lua_string_seh(L, fn_lua_protectedparser_, fn_lua_getS_, fn_lua_pcall_, fn_lua_f_call_, is_fc3_105_,
                                            kCoopBootstrapLua2, "@fc3coop_init2", err_buf, sizeof(err_buf));
                }
                if (rc == 0) {
                    rc = run_lua_string_seh(L, fn_lua_protectedparser_, fn_lua_getS_, fn_lua_pcall_, fn_lua_f_call_, is_fc3_105_,
                                            kCoopBootstrapLua3, "@fc3coop_init3", err_buf, sizeof(err_buf));
                }
                if (rc == 0) {
                    last_lua_state_ = L;
                    log_msg("[LuaExec] Bootstrapped v2.0 Lua runtime on L=0x%08X (direct_tick=%d)",
                            static_cast<unsigned>(reinterpret_cast<uintptr_t>(L)),
                            (cached_tick_gc_ && cached_tick_tt_ == LUA_TFUNCTION_TAG) ? 1 : 0);
                } else if (lua_error_count_ < 10) {
                    ++lua_error_count_;
                    log_msg("[LuaExec] Bootstrap error rc=%d: %s", rc, err_buf[0] ? err_buf : "<no msg>");
                }
            } else {
                int rc = 0;
                if (cached_tick_gc_ && cached_tick_tt_ == LUA_TFUNCTION_TAG) {
                    rc = call_cached_lua_fn_seh(L, fn_lua_pcall_, fn_lua_f_call_, is_fc3_105_,
                                                cached_tick_gc_, cached_tick_tt_, err_buf, sizeof(err_buf));
                    if (rc == -3) {
                        rc = run_lua_string_seh(L, fn_lua_protectedparser_, fn_lua_getS_, fn_lua_pcall_, fn_lua_f_call_, is_fc3_105_,
                                                "if FC3Coop_Tick then FC3Coop_Tick() end", "@fc3coop_tick",
                                                err_buf, sizeof(err_buf));
                    }
                } else {
                    rc = run_lua_string_seh(L, fn_lua_protectedparser_, fn_lua_getS_, fn_lua_pcall_, fn_lua_f_call_, is_fc3_105_,
                                            "if FC3Coop_Tick then FC3Coop_Tick() end", "@fc3coop_tick",
                                            err_buf, sizeof(err_buf));
                }
                if (rc != 0 && lua_error_count_ < 10) {
                    ++lua_error_count_;
                    log_msg("[LuaExec] Tick error rc=%d: %s", rc, err_buf[0] ? err_buf : "<no msg>");
                }
            }
        }
        in_lua_tick_.store(false);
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

    if (std::strcmp(sub, "register_tick") == 0) {
        auto* top = *reinterpret_cast<LuaTValue* const*>(reinterpret_cast<const uint8_t*>(L) + 0x08);
        auto* base = *reinterpret_cast<LuaTValue* const*>(reinterpret_cast<const uint8_t*>(L) + 0x0C);
        if (base && top && (base + 1) < top && base[1].tt == LUA_TFUNCTION_TAG && base[1].v.gc) {
            cached_tick_gc_ = base[1].v.gc;
            cached_tick_tt_ = base[1].tt;
            lua_push_bool(L, true);
            return 1;
        }
        lua_push_bool(L, false);
        return 1;
    }

    if (std::strncmp(sub, "mission_layer:", 14) == 0 && net_) {
        unsigned long blk = 0, lyr = 0;
        int st = 0;
        if (net_->is_host() && std::sscanf(sub + 14, "%lu:%lu:%d", &blk, &lyr, &st) == 3) {
            MissionStatePayload ms{};
            ms.event_id = 0; // auto-assigned monotonically by CoopNet
            ms.mission_hash = static_cast<uint32_t>(blk);
            ms.stage_hash = static_cast<uint32_t>(lyr);
            ms.state = static_cast<uint8_t>(st & 0xFF);
            net_->broadcast_mission(ms);
            lua_push_bool(L, true);
            return 1;
        }
        lua_push_bool(L, false);
        return 1;
    }

    if (std::strcmp(sub, "pop_mission") == 0 && net_) {
        MissionStatePayload ms{};
        if (!net_->is_host() && net_->consume_mission_event(ms)) {
            lua_push_bool(L, true);
            lua_push_float(L, static_cast<float>(ms.mission_hash));
            lua_push_float(L, static_cast<float>(ms.stage_hash));
            lua_push_float(L, static_cast<float>(ms.state));
            return 4;
        }
        lua_push_bool(L, false);
        return 1;
    }

    if (std::strncmp(sub, "world_progress:", 15) == 0 && net_) {
        int kind = 0;
        unsigned long long item_id = 0;
        if (std::sscanf(sub + 15, "%d:%llu", &kind, &item_id) == 2) {
            WorldProgressPayload wp{};
            wp.kind = static_cast<uint8_t>(kind & 0xFF);
            wp.item_hash = static_cast<uint32_t>((item_id ^ (item_id >> 32)) & 0xFFFFFFFFULL);
            wp.value = 1;
            wp.entity_id = static_cast<uint64_t>(item_id);
            net_->broadcast_world_progress(wp);
            log_msg("[EngineBridge] Broadcast reliable WorldProgress kind=%u ent=%llu", wp.kind, item_id);
            lua_push_bool(L, true);
            return 1;
        }
        lua_push_bool(L, false);
        return 1;
    }

    if (std::strcmp(sub, "pop_world_progress") == 0 && net_ && (fn_lua_pushstring_esi_ || fn_lua_pushstring_cdecl_)) {
        WorldProgressPayload wp{};
        if (net_->consume_world_progress(wp)) {
            char id_str[32] = {};
            std::snprintf(id_str, sizeof(id_str), "%llu", static_cast<unsigned long long>(wp.entity_id));
            lua_push_bool(L, true);
            lua_push_float(L, static_cast<float>(wp.kind));
            call_lua_pushstring(is_fc3_105_, fn_lua_pushstring_esi_, fn_lua_pushstring_cdecl_, L, id_str);
            return 3;
        }
        lua_push_bool(L, false);
        return 1;
    }

    if (std::strcmp(sub, "request_tether") == 0) {
        if (director_) director_->request_tether();
        lua_push_bool(L, true);
        return 1;
    }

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

    if (std::strncmp(sub, "cutscene_start:", 15) == 0 && net_) {
        const uint32_t seq_hash = static_cast<uint32_t>(std::strtoul(sub + 15, nullptr, 10));
        net_->reset_cutscene_votes();
        if (net_->is_host()) {
            CutscenePayload cs{};
            cs.action = 1; // START
            cs.sequence_hash = seq_hash;
            net_->broadcast_cutscene(cs);
            log_msg("[EngineBridge] Host started cutscene seq=%u -> broadcast reliable CutsceneCtrl(START).", seq_hash);
        }
        lua_push_bool(L, true);
        return 1;
    }

    if (std::strncmp(sub, "cutscene_end:", 13) == 0 && net_) {
        const uint32_t seq_hash = static_cast<uint32_t>(std::strtoul(sub + 13, nullptr, 10));
        if (net_->is_host()) {
            CutscenePayload cs{};
            cs.action = 2; // END
            cs.sequence_hash = seq_hash;
            RemotePlayerState host_st{};
            if (net_->get_player_state(0, host_st)) {
                cs.post_spawn.x = host_st.transform.pos[0];
                cs.post_spawn.y = host_st.transform.pos[1];
                cs.post_spawn.z = host_st.transform.pos[2];
                cs.post_spawn.yaw = host_st.transform.angles[2];
            }
            net_->broadcast_cutscene(cs);
            log_msg("[EngineBridge] Host ended cutscene seq=%u -> broadcast reliable CutsceneCtrl(END).", seq_hash);
        }
        lua_push_bool(L, true);
        return 1;
    }

    if (std::strcmp(sub, "is_host") == 0) {
        lua_push_bool(L, net_ ? net_->is_host() : cfg_.is_host);
        return 1;
    }

    if (std::strncmp(sub, "set_downed:", 11) == 0 && net_) {
        net_->set_local_downed(std::atoi(sub + 11) != 0);
        lua_push_bool(L, true);
        return 1;
    }

    if (std::strcmp(sub, "poll_revive") == 0 && net_) {
        lua_push_bool(L, net_->consume_revive_received());
        lua_push_bool(L, net_->consume_team_wipe());
        lua_push_float(L, static_cast<float>(net_->connected_peer_count()));
        return 3;
    }

    if (std::strcmp(sub, "revive_hold") == 0) {
        bool fg = false;
        HWND hwnd = GetForegroundWindow();
        if (hwnd) {
            DWORD fg_pid = 0;
            GetWindowThreadProcessId(hwnd, &fg_pid);
            fg = (fg_pid == GetCurrentProcessId());
        }
        const bool held = fg && (((GetAsyncKeyState('E') & 0x8000) != 0) || ((GetAsyncKeyState(VK_F6) & 0x8000) != 0));
        lua_push_bool(L, held);
        return 1;
    }

    if (std::strncmp(sub, "is_downed:", 10) == 0 && net_) {
        const int sl = std::atoi(sub + 10);
        lua_push_bool(L, sl >= 0 && sl < static_cast<int>(MAX_COOP_PLAYERS) && net_->is_slot_downed(static_cast<uint8_t>(sl)));
        return 1;
    }

    if (std::strncmp(sub, "do_revive:", 10) == 0 && net_) {
        const int sl = std::atoi(sub + 10);
        if (sl >= 0 && sl < static_cast<int>(MAX_COOP_PLAYERS)) {
            net_->send_revive(static_cast<uint8_t>(sl));
        }
        lua_push_bool(L, true);
        return 1;
    }

    if (std::strncmp(sub, "pub_vehicle:", 12) == 0 && net_) {
        unsigned long long vid = 0;
        float vx = 0, vy = 0, vz = 0, vp = 0, vr = 0, vyaw = 0;
        int drv = 255;
        int parsed = std::sscanf(sub + 12, "%llu:%f:%f:%f:%f:%f:%f:%d", &vid, &vx, &vy, &vz, &vp, &vr, &vyaw, &drv);
        if (parsed == 8 || std::sscanf(sub + 12, "%llu:%f:%f:%f:%f", &vid, &vx, &vy, &vz, &vyaw) == 5) {
            VehicleStatePayload vs{};
            vs.vehicle_net_id = net_->entity_ids().to_net(static_cast<uint64_t>(vid));
            vs.driver_slot = (parsed == 8) ? static_cast<uint8_t>(drv & 0xFF) : net_->local_slot();
            vs.seat_mask = (vs.driver_slot < MAX_COOP_PLAYERS) ? static_cast<uint8_t>(1u << (vs.driver_slot & 3u)) : 0;
            vs.pos[0] = vx; vs.pos[1] = vy; vs.pos[2] = vz;
            vs.angles[0] = vp; vs.angles[1] = vr; vs.angles[2] = vyaw;
            net_->publish_vehicle_state(vs);
            lua_push_bool(L, true);
            return 1;
        }
        lua_push_bool(L, false);
        return 1;
    }

    if (std::strncmp(sub, "pub_npc:", 8) == 0 && net_) {
        if (net_->is_host()) {
            unsigned long long nid = 0;
            float nx = 0, ny = 0, nz = 0, nyaw = 0;
            int alive = 1;
            if (std::sscanf(sub + 8, "%llu:%f:%f:%f:%f:%d", &nid, &nx, &ny, &nz, &nyaw, &alive) == 6) {
                if (npc_batch_.count >= MAX_NPC_SNAPSHOT_ENTRIES) {
                    net_->publish_npc_snapshot(npc_batch_);
                    npc_batch_.count = 0;
                }
                auto& e = npc_batch_.entries[npc_batch_.count++];
                e.net_id = net_->entity_ids().to_net(static_cast<uint64_t>(nid));
                e.pos[0] = nx; e.pos[1] = ny; e.pos[2] = nz;
                e.yaw = nyaw;
                e.flags = alive ? 1u : 0u;
                e.health_pct = alive ? 100u : 0u;
                lua_push_bool(L, true);
                return 1;
            }
        }
        lua_push_bool(L, false);
        return 1;
    }

    if (std::strcmp(sub, "flush_npcs") == 0 && net_) {
        if (net_->is_host() && npc_batch_.count > 0) {
            net_->publish_npc_snapshot(npc_batch_);
            npc_batch_.count = 0;
        }
        lua_push_bool(L, true);
        return 1;
    }

    if (std::strncmp(sub, "pub_world_ent:", 14) == 0 && net_) {
        int kind = 0, st = 0;
        unsigned long long eid = 0;
        float x = 0, y = 0, z = 0, p = 0, r = 0, yaw = 0;
        if (std::sscanf(sub + 14, "%d:%llu:%d:%f:%f:%f:%f:%f:%f", &kind, &eid, &st, &x, &y, &z, &p, &r, &yaw) == 9) {
            WorldEntityStatePayload we{};
            we.entity_id = net_->entity_ids().to_net(static_cast<uint64_t>(eid));
            we.kind = static_cast<uint8_t>(kind & 0xFF);
            we.state = static_cast<uint8_t>(st & 0xFF);
            we.pos[0] = x; we.pos[1] = y; we.pos[2] = z;
            we.angles[0] = p; we.angles[1] = r; we.angles[2] = yaw;
            net_->broadcast_world_entity_state(we);
            lua_push_bool(L, true);
            return 1;
        }
        lua_push_bool(L, false);
        return 1;
    }

    if (std::strcmp(sub, "pop_world_ent") == 0 && net_ && (fn_lua_pushstring_esi_ || fn_lua_pushstring_cdecl_)) {
        WorldEntityStatePayload we{};
        if (net_->consume_world_entity_state(we)) {
            last_popped_we_ = we;
            char id_str[32] = {};
            std::snprintf(id_str, sizeof(id_str), "%llu", static_cast<unsigned long long>(net_->entity_ids().to_local(we.entity_id)));
            lua_push_bool(L, true);
            lua_push_float(L, static_cast<float>(we.kind));
            call_lua_pushstring(is_fc3_105_, fn_lua_pushstring_esi_, fn_lua_pushstring_cdecl_, L, id_str);
            lua_push_float(L, static_cast<float>(we.state));
            return 4;
        }
        lua_push_bool(L, false);
        return 1;
    }

    if (std::strcmp(sub, "pop_world_ent_xform") == 0) {
        lua_push_float(L, last_popped_we_.pos[0]);
        lua_push_float(L, last_popped_we_.pos[1]);
        lua_push_float(L, last_popped_we_.pos[2]);
        lua_push_float(L, last_popped_we_.angles[0]);
        lua_push_float(L, last_popped_we_.angles[1]);
        lua_push_float(L, last_popped_we_.angles[2]);
        return 6;
    }

    if (std::strcmp(sub, "pop_npc") == 0 && net_ && (fn_lua_pushstring_esi_ || fn_lua_pushstring_cdecl_)) {
        NpcEntryWire entry{};
        if (!net_->is_host() && net_->consume_npc_entry(entry)) {
            last_popped_npc_alive_ = (entry.flags & 1u) != 0;
            const uint64_t local_id = net_->entity_ids().to_local(entry.net_id);
            char id_str[32] = {};
            std::snprintf(id_str, sizeof(id_str), "%llu", static_cast<unsigned long long>(local_id));
            lua_push_bool(L, true);
            call_lua_pushstring(is_fc3_105_, fn_lua_pushstring_esi_, fn_lua_pushstring_cdecl_, L, id_str);
            lua_push_float(L, entry.pos[0]);
            lua_push_float(L, entry.pos[1]);
            lua_push_float(L, entry.pos[2]);
            lua_push_float(L, entry.yaw);
            return 6;
        }
        lua_push_bool(L, false);
        return 1;
    }

    if (std::strcmp(sub, "pop_npc_alive") == 0) {
        lua_push_bool(L, last_popped_npc_alive_);
        return 1;
    }

    if (std::strcmp(sub, "pop_vehicle") == 0 && net_ && (fn_lua_pushstring_esi_ || fn_lua_pushstring_cdecl_)) {
        VehicleStatePayload vs{};
        while (net_->consume_vehicle_state(vs)) {
            if (vs.driver_slot == net_->local_slot()) continue;
            last_popped_veh_ = vs;
            const uint64_t local_id = net_->entity_ids().to_local(vs.vehicle_net_id);
            char id_str[32] = {};
            std::snprintf(id_str, sizeof(id_str), "%llu", static_cast<unsigned long long>(local_id));
            lua_push_bool(L, true);
            call_lua_pushstring(is_fc3_105_, fn_lua_pushstring_esi_, fn_lua_pushstring_cdecl_, L, id_str);
            lua_push_float(L, vs.pos[0]);
            lua_push_float(L, vs.pos[1]);
            lua_push_float(L, vs.pos[2]);
            return 5;
        }
        lua_push_bool(L, false);
        return 1;
    }

    if (std::strcmp(sub, "pop_vehicle_rot") == 0) {
        lua_push_float(L, last_popped_veh_.angles[0]);
        lua_push_float(L, last_popped_veh_.angles[1]);
        lua_push_float(L, last_popped_veh_.angles[2]);
        lua_push_float(L, static_cast<float>(last_popped_veh_.driver_slot));
        return 4;
    }

    if (std::strcmp(sub, "pop_cutscene_skip") == 0) {
        uint8_t voters = 0, required = 0;
        if (net_ && net_->consume_cutscene_skip_exec(&voters, &required)) {
            lua_push_bool(L, true);
            lua_push_float(L, static_cast<float>(voters));
            lua_push_float(L, static_cast<float>(required));
            return 3;
        }
        lua_push_bool(L, false);
        return 1;
    }

    if (std::strcmp(sub, "cutscene_state") == 0) {
        uint8_t voted = 0, required = 0;
        if (net_) net_->get_cutscene_vote_status(voted, required);
        lua_push_float(L, static_cast<float>(voted));
        lua_push_float(L, static_cast<float>(required));
        return 2;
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

    if (std::strncmp(sub, "sync_time:", 10) == 0 && net_) {
        int h = 0, m = 0, s = 0;
        if (std::sscanf(sub + 10, "%d:%d:%d", &h, &m, &s) == 3) {
            if (net_->is_host()) {
                net_->publish_world_time(
                    static_cast<uint8_t>(h & 0xFF),
                    static_cast<uint8_t>(m & 0xFF),
                    static_cast<uint8_t>(s & 0xFF));
                lua_push_bool(L, false);
                return 1;
            }
            WorldTimePayload wt{};
            if (net_->consume_world_time(wt)) {
                lua_push_bool(L, true);
                lua_push_float(L, static_cast<float>(wt.hour));
                lua_push_float(L, static_cast<float>(wt.minute));
                lua_push_float(L, static_cast<float>(wt.second));
                return 4;
            }
        }
        lua_push_bool(L, false);
        return 1;
    }

    if (std::strncmp(sub, "report_kill:", 12) == 0 && net_) {
        const unsigned long long local_id = std::strtoull(sub + 12, nullptr, 10);
        const uint64_t net_id = net_->entity_ids().to_net(local_id);
        net_->send_action_req(2, net_id, 100000.0f);
        lua_push_bool(L, true);
        return 1;
    }

    if (std::strcmp(sub, "pop_combat") == 0 && net_ && (fn_lua_pushstring_esi_ || fn_lua_pushstring_cdecl_)) {
        ActionReqPayload ev{};
        if (net_->consume_combat_event(ev)) {
            const uint64_t local_id = net_->entity_ids().to_local(ev.target_net_id);
            char id_str[32] = {};
            std::snprintf(id_str, sizeof(id_str), "%llu", static_cast<unsigned long long>(local_id));
            lua_push_bool(L, true);
            lua_push_float(L, static_cast<float>(ev.kind));
            call_lua_pushstring(is_fc3_105_, fn_lua_pushstring_esi_, fn_lua_pushstring_cdecl_, L, id_str);
            lua_push_float(L, ev.value);
            return 4;
        }
        lua_push_bool(L, false);
        return 1;
    }

    if (std::strncmp(sub, "local_state:", 12) == 0) {
        int st = 0, fl = 0;
        if (std::sscanf(sub + 12, "%d:%d", &st, &fl) == 2) {
            local_stance_ = static_cast<uint8_t>(st & 0xFF);
            local_extra_flags_ = static_cast<uint8_t>(fl & 0xFE);
        }
        lua_push_bool(L, true);
        return 1;
    }

    if (std::strcmp(sub, "net_stats") == 0) {
        NetworkMetrics nm = net_ ? net_->get_metrics() : NetworkMetrics{};
        lua_push_float(L, nm.rtt_ms);
        lua_push_float(L, nm.jitter_ms);
        lua_push_float(L, nm.packet_loss_pct);
        lua_push_float(L, static_cast<float>(nm.retransmits));
        return 4;
    }

    if (std::strcmp(sub, "pop_entity_spawn") == 0 && net_ && (fn_lua_pushstring_esi_ || fn_lua_pushstring_cdecl_)) {
        EntitySpawnPayload sp{};
        if (!net_->is_host() && net_->consume_entity_spawn(sp)) {
            char id_str[32] = {};
            std::snprintf(id_str, sizeof(id_str), "%llu", static_cast<unsigned long long>(sp.net_id));
            sp.archetype[sizeof(sp.archetype) - 1] = '\0';
            lua_push_bool(L, true);
            call_lua_pushstring(is_fc3_105_, fn_lua_pushstring_esi_, fn_lua_pushstring_cdecl_, L, id_str);
            call_lua_pushstring(is_fc3_105_, fn_lua_pushstring_esi_, fn_lua_pushstring_cdecl_, L, sp.archetype);
            lua_push_float(L, sp.pos[0]);
            lua_push_float(L, sp.pos[1]);
            lua_push_float(L, sp.pos[2]);
            lua_push_float(L, sp.yaw);
            return 7;
        }
        lua_push_bool(L, false);
        return 1;
    }

    if (std::strncmp(sub, "peer_anim:", 10) == 0) {
        const int slot = std::atoi(sub + 10);
        const uint64_t now = GetTickCount64();
        const bool local_self = net_ && (static_cast<int>(net_->local_slot()) == slot);
        InterpolatedPlayerState interp{};
        const bool ok = net_ && !local_self && slot >= 0 && slot < static_cast<int>(MAX_COOP_PLAYERS) &&
                        net_->sample_interpolated_player(static_cast<uint8_t>(slot), now, interp) &&
                        interp.valid;
        if (!ok) {
            return 0;
        }
        lua_push_float(L, static_cast<float>(interp.flags));
        lua_push_float(L, interp.horiz_speed);
        return 2;
    }

    if (std::strncmp(sub, "peer_pos:", 9) == 0) {
        // Lightweight 6-value SnapshotBuffer-interpolated query (keeps Dunia 2 Lua 5.1 register count <= 7)
        const int slot = std::atoi(sub + 9);
        const uint64_t now = GetTickCount64();
        const bool local_self = net_ && (static_cast<int>(net_->local_slot()) == slot);
        InterpolatedPlayerState interp{};
        const bool ok = net_ && !local_self && slot >= 0 && slot < static_cast<int>(MAX_COOP_PLAYERS) &&
                        net_->sample_interpolated_player(static_cast<uint8_t>(slot), now, interp) &&
                        interp.valid && (interp.flags & PTF_LOADED) != 0;
        if (!ok) {
            lua_push_bool(L, false);
            return 1;
        }
        lua_push_bool(L, true);
        lua_push_float(L, interp.pos[0]);
        lua_push_float(L, interp.pos[1]);
        lua_push_float(L, interp.pos[2]);
        lua_push_float(L, interp.angles[2]); // shortest-arc interpolated yaw in radians
        lua_push_float(L, static_cast<float>(interp.stance));
        return 6;
    }

    if (std::strncmp(sub, "peer:", 5) == 0) {
        // __coop:peer:<0..3>
        // Returns: active(bool), x, y, z, rx, ry, rz, vx, vy, vz, flags, archetype_id, stance (13 values < LUA_MINSTACK=20)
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
        lua_push_float(L, static_cast<float>(st.transform.stance));
        return 13;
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

    if (std::strncmp(sub, "resolve_entity:", 15) == 0 && net_ && (fn_lua_pushstring_esi_ || fn_lua_pushstring_cdecl_)) {
        unsigned long long net_id = std::strtoull(sub + 15, nullptr, 10);
        uint64_t local_id = net_->entity_ids().to_local(net_id);
        char out[32] = {};
        std::snprintf(out, sizeof(out), "%llu", static_cast<unsigned long long>(local_id));
        call_lua_pushstring(is_fc3_105_, fn_lua_pushstring_esi_, fn_lua_pushstring_cdecl_, L, out);
        return 1;
    }

    lua_push_bool(L, false);
    return 1;
}

} // namespace fc3coop
