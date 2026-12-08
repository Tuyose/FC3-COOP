#include "config.h"
#include "coop_net.h"
#include "director.h"
#include "pattern.h"

#include <MinHook.h>
#include <windows.h>
#include <atomic>
#include <cstring>
#include <string>
#include <thread>

namespace {

HMODULE g_self = nullptr;
HMODULE g_real_dinput8 = nullptr;
std::atomic<bool> g_shutdown{false};
std::thread g_init_thread;

fc3coop::Config g_cfg;
fc3coop::CoopNet g_net;
fc3coop::Director g_director;

using PFN_DirectInput8Create = HRESULT(WINAPI*)(HINSTANCE, DWORD, const void*, void**, void*);
using PFN_DllCanUnloadNow = HRESULT(WINAPI*)();
using PFN_DllGetClassObject = HRESULT(WINAPI*)(const void*, const void*, void**);
using PFN_DllRegisterServer = HRESULT(WINAPI*)();
using PFN_DllUnregisterServer = HRESULT(WINAPI*)();
using PFN_GetdfDIJoystick = const void*(WINAPI*)();

PFN_DirectInput8Create g_pDirectInput8Create = nullptr;
PFN_DllCanUnloadNow g_pDllCanUnloadNow = nullptr;
PFN_DllGetClassObject g_pDllGetClassObject = nullptr;
PFN_DllRegisterServer g_pDllRegisterServer = nullptr;
PFN_DllUnregisterServer g_pDllUnregisterServer = nullptr;
PFN_GetdfDIJoystick g_pGetdfDIJoystick = nullptr;

bool load_real_dinput8() {
    if (g_real_dinput8) return true;
    wchar_t sys_dir[MAX_PATH] = {};
    if (GetSystemDirectoryW(sys_dir, MAX_PATH) == 0) return false;
    std::wstring path = std::wstring(sys_dir) + L"\\dinput8.dll";
    g_real_dinput8 = LoadLibraryW(path.c_str());
    if (!g_real_dinput8) return false;

    g_pDirectInput8Create = reinterpret_cast<PFN_DirectInput8Create>(GetProcAddress(g_real_dinput8, "DirectInput8Create"));
    g_pDllCanUnloadNow = reinterpret_cast<PFN_DllCanUnloadNow>(GetProcAddress(g_real_dinput8, "DllCanUnloadNow"));
    g_pDllGetClassObject = reinterpret_cast<PFN_DllGetClassObject>(GetProcAddress(g_real_dinput8, "DllGetClassObject"));
    g_pDllRegisterServer = reinterpret_cast<PFN_DllRegisterServer>(GetProcAddress(g_real_dinput8, "DllRegisterServer"));
    g_pDllUnregisterServer = reinterpret_cast<PFN_DllUnregisterServer>(GetProcAddress(g_real_dinput8, "DllUnregisterServer"));
    g_pGetdfDIJoystick = reinterpret_cast<PFN_GetdfDIJoystick>(GetProcAddress(g_real_dinput8, "GetdfDIJoystick"));
    return g_pDirectInput8Create != nullptr;
}

std::wstring get_self_dir() {
    wchar_t buf[MAX_PATH] = {};
    GetModuleFileNameW(g_self, buf, MAX_PATH);
    std::wstring s(buf);
    auto pos = s.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? L"." : s.substr(0, pos);
}

void patch_insufficient_players_check(HMODULE engine_mod, const char* mod_name) {
    auto range = fc3coop::get_module_range(engine_mod);
    if (!range.base) return;

    // Verified Patch 1.06 RVAs for END_OF_GAME_INSUFFICIENT_PLAYERS (loc-id table 167676..167678)
    const bool is_dx11 = (std::strcmp(mod_name, "FC3_d3d11.dll") == 0);
    const uintptr_t expected_target_rva = is_dx11 ? 0x00FF7F90u : 0x00FF2750u;
    const uintptr_t call_rvas[3] = {
        is_dx11 ? 0x00FE33F8u : 0x00FDDBC8u,
        is_dx11 ? 0x00FF831Cu : 0x00FF2ADCu,
        is_dx11 ? 0x00FF9424u : 0x00FF3BE4u,
    };

    const uint8_t nops[5] = {0x90, 0x90, 0x90, 0x90, 0x90};
    int patched = 0;

    for (uintptr_t rva : call_rvas) {
        if (rva + 5 > range.size) continue;
        auto* site = reinterpret_cast<uint8_t*>(range.base + rva);
        if (site[0] != 0xE8) {
            fc3coop::log_msg("[Init] Skipping RVA 0x%08X (opcode 0x%02X != 0xE8)", static_cast<unsigned>(rva), site[0]);
            continue;
        }
        int32_t rel = 0;
        std::memcpy(&rel, site + 1, sizeof(rel));
        const uintptr_t actual_target_rva = static_cast<uintptr_t>(rva + 5 + rel);
        if (actual_target_rva != expected_target_rva) {
            fc3coop::log_msg("[Init] Skipping RVA 0x%08X (target 0x%08X != expected 0x%08X)",
                             static_cast<unsigned>(rva),
                             static_cast<unsigned>(actual_target_rva),
                             static_cast<unsigned>(expected_target_rva));
            continue;
        }
        if (fc3coop::patch_bytes_safe(site, nops, sizeof(nops))) {
            ++patched;
        }
    }

    fc3coop::log_msg("[Init] Bypassed END_OF_GAME_INSUFFICIENT_PLAYERS at %d/3 call sites (solo-start active).", patched);
}

void patch_coop_loadout_cvars(HMODULE engine_mod, const char* mod_name) {
    if (!g_cfg.skip_coop_loadout) {
        fc3coop::log_msg("[Init] SkipCoopLoadout=0; leaving Co-op loadout CVars untouched.");
        return;
    }

    auto range = fc3coop::get_module_range(engine_mod);
    if (!range.base) return;

    const bool is_dx11 = (std::strcmp(mod_name, "FC3_d3d11.dll") == 0);
    struct CVarTarget {
        const char* name;
        uintptr_t obj_rva;
        int32_t value;
    };
    const CVarTarget targets[3] = {
        {"multi_DefaultLoadoutClassIndex", is_dx11 ? 0x02857504u : 0x02834034u, 1},
        {"multi_SkipIntroMovie", is_dx11 ? 0x02857520u : 0x02834050u, 1},
        {"loadout_skip_initial_countdown", is_dx11 ? 0x0285BD5Cu : 0x0283888Cu, 1},
    };

    // Wait briefly for FC3.dll / FC3_d3d11.dll C++ static initializers to populate CVar name pointers
    const uintptr_t first_name_rva = targets[0].obj_rva + 0x04u;
    if (first_name_rva + sizeof(uintptr_t) <= range.size) {
        for (int i = 0; i < 30 && !g_shutdown.load(); ++i) {
            const char* p = *reinterpret_cast<const char* const*>(range.base + first_name_rva);
            if (p != nullptr) break;
            Sleep(50);
        }
    }

    int patched = 0;
    for (const auto& t : targets) {
        if (t.obj_rva + 0x18u > range.size) {
            fc3coop::log_msg("[Init] WARNING: CVar %s RVA 0x%08X out of module range.", t.name, static_cast<unsigned>(t.obj_rva));
            continue;
        }
        const char* actual_name = *reinterpret_cast<const char* const*>(range.base + t.obj_rva + 0x04u);
        const uintptr_t name_addr = reinterpret_cast<uintptr_t>(actual_name);
        if (!actual_name || name_addr < range.base || name_addr >= range.base + range.size || std::strcmp(actual_name, t.name) != 0) {
            fc3coop::log_msg("[Init] WARNING: Skipping CVar %s at RVA 0x%08X (name pointer mismatch).", t.name, static_cast<unsigned>(t.obj_rva));
            continue;
        }
        auto* val_ptr = reinterpret_cast<uint8_t*>(range.base + t.obj_rva + 0x14u);
        if (fc3coop::patch_bytes_safe(val_ptr, &t.value, sizeof(t.value))) {
            fc3coop::log_msg("[Init] Set engine CVar %s = %d (RVA 0x%08X)", t.name, t.value, static_cast<unsigned>(t.obj_rva));
            ++patched;
        }
    }
    fc3coop::log_msg("[Init] Patched %d/3 Co-op loadout/intro CVars.", patched);
}

void patch_world_bounds_10km(HMODULE engine_mod, const char* mod_name) {
    auto range = fc3coop::get_module_range(engine_mod);
    if (!range.base || !g_cfg.redirect_to_fc3_main) return;

    // Scan for the unique 3km co-op network bounds float pair (-1536.0f, 1536.0f)
    // Verified on Patch 1.06: FC3.dll @ 0x207b8e8, FC3_d3d11.dll @ 0x209ee28
    const float old_bounds[2] = {-1536.0f, 1536.0f};
    const float new_bounds[2] = {-5120.0f, 5120.0f};

    auto* start = reinterpret_cast<uint8_t*>(range.base);
    auto* end = start + (range.size - sizeof(old_bounds));
    int patched = 0;
    for (uint8_t* p = start; p <= end; p += 4) {
        if (std::memcmp(p, old_bounds, sizeof(old_bounds)) == 0) {
            const uintptr_t rva = reinterpret_cast<uintptr_t>(p) - range.base;
            if (fc3coop::patch_bytes_safe(p, new_bounds, sizeof(new_bounds))) {
                fc3coop::log_msg("[Init] Expanded co-op network world bounds at RVA 0x%08X: +-1536 -> +-5120",
                                 static_cast<unsigned>(rva));
                ++patched;
            }
        }
    }
    if (patched == 0) {
        fc3coop::log_msg("[Init] Note: (-1536.0f, 1536.0f) bounds pair not found in %s.", mod_name);
    }
}

void patch_coop_startup_world(HMODULE engine_mod, const char* mod_name) {
    auto range = fc3coop::get_module_range(engine_mod);
    if (!range.base) {
        fc3coop::log_msg("[Init] Failed to read PE header for %s", mod_name);
        return;
    }

    fc3coop::log_msg("[Init] Engine %s loaded at 0x%08X (size 0x%08X)",
                     mod_name,
                     static_cast<unsigned>(range.base),
                     static_cast<unsigned>(range.size));

    if (!g_cfg.redirect_to_fc3_main) {
        fc3coop::log_msg("[Init] RedirectToFc3Main=0; leaving mpdlc1_aegir untouched.");
        return;
    }

    // Scan live module memory for "mpdlc1_aegir" -> "fc3_main" (single clean Rook Islands entry)
    const char* targets[] = {"mpdlc1_aegir"};
    for (const char* target : targets) {
        uint8_t* hit = fc3coop::find_ascii_in_module(range, target);
        if (!hit) {
            fc3coop::log_msg("[Init] Note: '%s' not found in %s.", target, mod_name);
            continue;
        }
        const size_t tlen = std::strlen(target);
        char replacement[16] = {};
        std::memcpy(replacement, "fc3_main", 8);
        const uintptr_t rva = reinterpret_cast<uintptr_t>(hit) - range.base;
        if (fc3coop::patch_bytes_safe(hit, replacement, tlen)) {
            fc3coop::log_msg("[Init] Patched co-op world string in-memory at RVA 0x%08X: '%s' -> 'fc3_main'",
                             static_cast<unsigned>(rva), target);
        } else {
            fc3coop::log_msg("[Init] ERROR: VirtualProtect failed when patching '%s' at RVA 0x%08X",
                             target, static_cast<unsigned>(rva));
        }
    }
}

void init_worker() {
    const std::wstring dir = get_self_dir();
    g_cfg = fc3coop::load_config(dir);
    fc3coop::log_init(g_cfg.debug_log);
    fc3coop::log_msg("=== FC3CampaignCoop (dinput8.dll proxy) starting ===");

    if (!g_cfg.enabled) {
        fc3coop::log_msg("[Init] CampaignCoop.Enabled=0; staying passive.");
        return;
    }

    if (MH_Initialize() != MH_OK) {
        fc3coop::log_msg("[Init] WARNING: MH_Initialize() failed.");
    } else {
        fc3coop::log_msg("[Init] MinHook initialized.");
    }

    // Wait for FC3.dll (DX9) or FC3_d3d11.dll (DX11) to load
    HMODULE engine_mod = nullptr;
    const char* engine_name = nullptr;
    for (int i = 0; i < 300 && !g_shutdown.load(); ++i) {
        if ((engine_mod = GetModuleHandleW(L"FC3_d3d11.dll")) != nullptr) {
            engine_name = "FC3_d3d11.dll";
            break;
        }
        if ((engine_mod = GetModuleHandleW(L"FC3.dll")) != nullptr) {
            engine_name = "FC3.dll";
            break;
        }
        Sleep(100);
    }

    if (!engine_mod) {
        fc3coop::log_msg("[Init] Timed out waiting for FC3.dll / FC3_d3d11.dll.");
        return;
    }

    patch_coop_startup_world(engine_mod, engine_name);
    patch_world_bounds_10km(engine_mod, engine_name);
    patch_insufficient_players_check(engine_mod, engine_name);
    patch_coop_loadout_cvars(engine_mod, engine_name);

    // Start sidecar UDP sync channel & Host-is-Jason Director
    if (g_net.start(g_cfg)) {
        g_director.start(g_cfg, &g_net);
    }

    fc3coop::log_msg("[Init] FC3CampaignCoop ready (max_players=%u, loopback=%d).",
                     g_cfg.max_players,
                     g_cfg.loopback_mode ? 1 : 0);
}

} // namespace

extern "C" {

HRESULT WINAPI Proxy_DirectInput8Create(HINSTANCE hinst, DWORD dwVersion, const void* riidltf, void** ppvOut, void* punkOuter) {
    if (!load_real_dinput8() || !g_pDirectInput8Create) return E_FAIL;
    return g_pDirectInput8Create(hinst, dwVersion, riidltf, ppvOut, punkOuter);
}

HRESULT WINAPI Proxy_DllCanUnloadNow() {
    if (!load_real_dinput8() || !g_pDllCanUnloadNow) return S_FALSE;
    return g_pDllCanUnloadNow();
}

HRESULT WINAPI Proxy_DllGetClassObject(const void* rclsid, const void* riid, void** ppv) {
    if (!load_real_dinput8() || !g_pDllGetClassObject) return E_FAIL;
    return g_pDllGetClassObject(rclsid, riid, ppv);
}

HRESULT WINAPI Proxy_DllRegisterServer() {
    if (!load_real_dinput8() || !g_pDllRegisterServer) return E_FAIL;
    return g_pDllRegisterServer();
}

HRESULT WINAPI Proxy_DllUnregisterServer() {
    if (!load_real_dinput8() || !g_pDllUnregisterServer) return E_FAIL;
    return g_pDllUnregisterServer();
}

const void* WINAPI Proxy_GetdfDIJoystick() {
    if (!load_real_dinput8() || !g_pGetdfDIJoystick) return nullptr;
    return g_pGetdfDIJoystick();
}

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_self = hinst;
        DisableThreadLibraryCalls(hinst);
        load_real_dinput8();
        g_init_thread = std::thread(init_worker);
    } else if (reason == DLL_PROCESS_DETACH) {
        g_shutdown.store(true);
        if (g_init_thread.joinable()) {
            g_init_thread.join();
        }
        g_director.stop();
        g_net.stop();
        MH_Uninitialize();
        fc3coop::log_close();
        if (g_real_dinput8) {
            FreeLibrary(g_real_dinput8);
            g_real_dinput8 = nullptr;
        }
    }
    return TRUE;
}

} // extern "C"
