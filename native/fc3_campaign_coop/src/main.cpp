#include "config.h"
#include "coop_net.h"
#include "crash_handler.h"
#include "director.h"
#include "engine_bridge.h"

#include <MinHook.h>
#include <windows.h>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace {

HMODULE g_self = nullptr;
volatile LONG g_fwd_state = 0; // 0 = uninit, 1 = loading, 2 = ready
HMODULE g_real_dinput8 = nullptr;
std::atomic<bool> g_shutdown{false};
HANDLE g_init_thread = nullptr;

fc3coop::Config g_cfg;
fc3coop::CoopNet g_net;
fc3coop::Director g_director;
fc3coop::EngineBridge g_bridge;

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

// Multi-instance testing hooks (opt-in via FC3_COOP_MULTI_INSTANCE=1)
using PFN_CreateMutexA = HANDLE(WINAPI*)(LPSECURITY_ATTRIBUTES, BOOL, LPCSTR);
using PFN_OpenMutexA = HANDLE(WINAPI*)(DWORD, BOOL, LPCSTR);
using PFN_CreateMutexW = HANDLE(WINAPI*)(LPSECURITY_ATTRIBUTES, BOOL, LPCWSTR);
using PFN_OpenMutexW = HANDLE(WINAPI*)(DWORD, BOOL, LPCWSTR);

PFN_CreateMutexA g_orig_CreateMutexA = nullptr;
PFN_OpenMutexA g_orig_OpenMutexA = nullptr;
PFN_CreateMutexW g_orig_CreateMutexW = nullptr;
PFN_OpenMutexW g_orig_OpenMutexW = nullptr;

bool is_fc3_instance_mutex_a(LPCSTR name) {
    if (!name) return false;
    return (std::strstr(name, "FarCry3") != nullptr) || (std::strstr(name, "UbisoftMontreal_FarCry") != nullptr);
}

bool is_fc3_instance_mutex_w(LPCWSTR name) {
    if (!name) return false;
    return (std::wcsstr(name, L"FarCry3") != nullptr) || (std::wcsstr(name, L"UbisoftMontreal_FarCry") != nullptr);
}

HANDLE WINAPI detour_CreateMutexA(LPSECURITY_ATTRIBUTES sa, BOOL init_owner, LPCSTR name) {
    if (is_fc3_instance_mutex_a(name)) {
        char unique_name[256] = {};
        std::snprintf(unique_name, sizeof(unique_name), "%s_pid%lu", name, GetCurrentProcessId());
        return g_orig_CreateMutexA(sa, init_owner, unique_name);
    }
    return g_orig_CreateMutexA(sa, init_owner, name);
}

HANDLE WINAPI detour_OpenMutexA(DWORD access, BOOL inherit, LPCSTR name) {
    if (is_fc3_instance_mutex_a(name)) {
        SetLastError(ERROR_FILE_NOT_FOUND);
        return nullptr;
    }
    return g_orig_OpenMutexA(access, inherit, name);
}

HANDLE WINAPI detour_CreateMutexW(LPSECURITY_ATTRIBUTES sa, BOOL init_owner, LPCWSTR name) {
    if (is_fc3_instance_mutex_w(name)) {
        wchar_t unique_name[256] = {};
        _snwprintf(unique_name, 255, L"%s_pid%lu", name, GetCurrentProcessId());
        return g_orig_CreateMutexW(sa, init_owner, unique_name);
    }
    return g_orig_CreateMutexW(sa, init_owner, name);
}

HANDLE WINAPI detour_OpenMutexW(DWORD access, BOOL inherit, LPCWSTR name) {
    if (is_fc3_instance_mutex_w(name)) {
        SetLastError(ERROR_FILE_NOT_FOUND);
        return nullptr;
    }
    return g_orig_OpenMutexW(access, inherit, name);
}

void install_multi_instance_hooks() {
    const char* env = std::getenv("FC3_COOP_MULTI_INSTANCE");
    if (!env || std::atoi(env) == 0) return;

    HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    if (!k32) return;
    if (auto p = GetProcAddress(k32, "CreateMutexA")) {
        if (MH_CreateHook(reinterpret_cast<void*>(p), reinterpret_cast<void*>(&detour_CreateMutexA),
                          reinterpret_cast<void**>(&g_orig_CreateMutexA)) == MH_OK) {
            MH_EnableHook(reinterpret_cast<void*>(p));
        }
    }
    if (auto p = GetProcAddress(k32, "OpenMutexA")) {
        if (MH_CreateHook(reinterpret_cast<void*>(p), reinterpret_cast<void*>(&detour_OpenMutexA),
                          reinterpret_cast<void**>(&g_orig_OpenMutexA)) == MH_OK) {
            MH_EnableHook(reinterpret_cast<void*>(p));
        }
    }
    if (auto p = GetProcAddress(k32, "CreateMutexW")) {
        if (MH_CreateHook(reinterpret_cast<void*>(p), reinterpret_cast<void*>(&detour_CreateMutexW),
                          reinterpret_cast<void**>(&g_orig_CreateMutexW)) == MH_OK) {
            MH_EnableHook(reinterpret_cast<void*>(p));
        }
    }
    if (auto p = GetProcAddress(k32, "OpenMutexW")) {
        if (MH_CreateHook(reinterpret_cast<void*>(p), reinterpret_cast<void*>(&detour_OpenMutexW),
                          reinterpret_cast<void**>(&g_orig_OpenMutexW)) == MH_OK) {
            MH_EnableHook(reinterpret_cast<void*>(p));
        }
    }
    fc3coop::log_msg("[Init] Multi-instance mutex bypass active (FC3_COOP_MULTI_INSTANCE=1, pid=%lu).", GetCurrentProcessId());
}

FARPROC resolve_dinput_export(const char* name, WORD ordinal) {
    FARPROC p = GetProcAddress(g_real_dinput8, name);
    if (!p) {
        p = GetProcAddress(g_real_dinput8, reinterpret_cast<LPCSTR>(static_cast<ULONG_PTR>(ordinal)));
    }
    return p;
}

// Loader-lock-safe lazy load of the genuine System32\SysWOW64 dinput8.dll.
// Never called from DllMain.
bool ensure_real_dinput8() {
    if (g_fwd_state == 2) return g_pDirectInput8Create != nullptr;

    if (InterlockedCompareExchange(&g_fwd_state, 1, 0) != 0) {
        while (g_fwd_state != 2) {
            Sleep(1);
        }
        return g_pDirectInput8Create != nullptr;
    }

    wchar_t sys_dir[MAX_PATH] = {};
    if (GetSystemDirectoryW(sys_dir, MAX_PATH) != 0) {
        std::wstring path = std::wstring(sys_dir) + L"\\dinput8.dll";
        g_real_dinput8 = LoadLibraryExW(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (g_real_dinput8) {
            g_pDirectInput8Create = reinterpret_cast<PFN_DirectInput8Create>(resolve_dinput_export("DirectInput8Create", 1));
            g_pDllCanUnloadNow = reinterpret_cast<PFN_DllCanUnloadNow>(resolve_dinput_export("DllCanUnloadNow", 2));
            g_pDllGetClassObject = reinterpret_cast<PFN_DllGetClassObject>(resolve_dinput_export("DllGetClassObject", 3));
            g_pDllRegisterServer = reinterpret_cast<PFN_DllRegisterServer>(resolve_dinput_export("DllRegisterServer", 4));
            g_pDllUnregisterServer = reinterpret_cast<PFN_DllUnregisterServer>(resolve_dinput_export("DllUnregisterServer", 5));
            g_pGetdfDIJoystick = reinterpret_cast<PFN_GetdfDIJoystick>(resolve_dinput_export("GetdfDIJoystick", 6));
        }
    }

    InterlockedExchange(&g_fwd_state, 2);
    return g_pDirectInput8Create != nullptr;
}

std::wstring get_self_dir() {
    wchar_t buf[MAX_PATH] = {};
    GetModuleFileNameW(g_self, buf, MAX_PATH);
    std::wstring s(buf);
    auto pos = s.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? L"." : s.substr(0, pos);
}

DWORD WINAPI init_worker(LPVOID) {
    const std::wstring dir = get_self_dir();
    g_cfg = fc3coop::load_config(dir);
    fc3coop::log_init(dir, g_cfg.debug_log);
    fc3coop::log_msg("=== FC3CampaignCoop (dinput8.dll proxy, proto v%u) starting ===", fc3coop::COOP_PROTO_VER);

    // Always install crash handler (Phase 0 stability & module/VA diagnostics)
    fc3coop::install_crash_handler(dir);

    if (!g_cfg.enabled) {
        fc3coop::log_msg("[Init] CampaignCoop.Enabled=0; crash handler active, co-op hooks passive.");
        return 0;
    }

    if (MH_Initialize() != MH_OK) {
        fc3coop::log_msg("[Init] ERROR: MH_Initialize() failed.");
        return 1;
    }
    fc3coop::log_msg("[Init] MinHook initialized.");
    install_multi_instance_hooks();

    // Wait up to 30 s for FC3.dll (DX9) or FC3_d3d11.dll (DX11) to load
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

    if (!engine_mod || g_shutdown.load()) {
        fc3coop::log_msg("[Init] Engine DLL not detected before shutdown.");
        return 0;
    }

    // Start 4-player host-authoritative UDP transport + Director + verified Game-Thread/Lua Bridge
    if (g_net.start(g_cfg)) {
        g_director.start(g_cfg, &g_net);
    }
    g_bridge.install(engine_mod, engine_name, g_cfg, &g_net, &g_director);

    fc3coop::log_msg("[Init] Ready (engine=%s, role=%s, port=%u, max_players=%u, loopback=%d).",
                     engine_name,
                     g_cfg.is_host ? "HOST" : "GUEST",
                     g_cfg.sync_port,
                     g_cfg.max_players,
                     g_cfg.loopback_mode ? 1 : 0);
    return 0;
}

} // namespace

extern "C" {

HRESULT WINAPI Proxy_DirectInput8Create(HINSTANCE hinst, DWORD dwVersion, const void* riidltf, void** ppvOut, void* punkOuter) {
    if (!ensure_real_dinput8() || !g_pDirectInput8Create) return E_FAIL;
    return g_pDirectInput8Create(hinst, dwVersion, riidltf, ppvOut, punkOuter);
}

HRESULT WINAPI Proxy_DllCanUnloadNow() {
    if (!ensure_real_dinput8() || !g_pDllCanUnloadNow) return S_FALSE;
    return g_pDllCanUnloadNow();
}

HRESULT WINAPI Proxy_DllGetClassObject(const void* rclsid, const void* riid, void** ppv) {
    if (!ensure_real_dinput8() || !g_pDllGetClassObject) return E_FAIL;
    return g_pDllGetClassObject(rclsid, riid, ppv);
}

HRESULT WINAPI Proxy_DllRegisterServer() {
    if (!ensure_real_dinput8() || !g_pDllRegisterServer) return E_FAIL;
    return g_pDllRegisterServer();
}

HRESULT WINAPI Proxy_DllUnregisterServer() {
    if (!ensure_real_dinput8() || !g_pDllUnregisterServer) return E_FAIL;
    return g_pDllUnregisterServer();
}

const void* WINAPI Proxy_GetdfDIJoystick() {
    if (!ensure_real_dinput8() || !g_pGetdfDIJoystick) return nullptr;
    return g_pGetdfDIJoystick();
}

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID reserved) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_self = hinst;
        DisableThreadLibraryCalls(hinst);
        g_init_thread = CreateThread(nullptr, 0, init_worker, nullptr, 0, nullptr);
    } else if (reason == DLL_PROCESS_DETACH) {
        g_shutdown.store(true);
        // When reserved != nullptr, the process is terminating under the loader lock:
        // do not block waiting on threads or call FreeLibrary.
        if (reserved == nullptr) {
            if (g_init_thread) {
                WaitForSingleObject(g_init_thread, 2000);
                CloseHandle(g_init_thread);
                g_init_thread = nullptr;
            }
            g_bridge.shutdown();
            g_net.stop();
            g_director.stop();
            MH_Uninitialize();
            if (g_real_dinput8) {
                FreeLibrary(g_real_dinput8);
                g_real_dinput8 = nullptr;
            }
        }
        fc3coop::log_close();
    }
    return TRUE;
}

} // extern "C"
