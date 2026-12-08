#include "config.h"

#include <windows.h>
#include <shlobj.h>
#include <share.h>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <mutex>

namespace fc3coop {

namespace {
std::mutex g_log_mtx;
FILE* g_log_fp = nullptr;
bool g_log_enabled = true;
std::wstring g_log_path;

std::string read_ini_str(const wchar_t* path, const wchar_t* sec, const wchar_t* key, const char* def) {
    wchar_t wdef[256] = {};
    MultiByteToWideChar(CP_UTF8, 0, def, -1, wdef, 256);
    wchar_t wbuf[256] = {};
    GetPrivateProfileStringW(sec, key, wdef, wbuf, 256, path);
    char out[512] = {};
    WideCharToMultiByte(CP_UTF8, 0, wbuf, -1, out, sizeof(out), nullptr, nullptr);
    return std::string(out);
}
} // namespace

std::wstring get_appdata_dir() {
    wchar_t path[MAX_PATH] = {};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, path))) {
        std::wstring dir = std::wstring(path) + L"\\FC3CampaignCoop";
        CreateDirectoryW(dir.c_str(), nullptr);
        return dir;
    }
    return L".";
}

std::wstring get_log_path() {
    std::lock_guard<std::mutex> lock(g_log_mtx);
    return g_log_path;
}

Config load_config(const std::wstring& dll_dir) {
    Config cfg;
    std::wstring ini = dll_dir + L"\\fc3_coop.ini";

    cfg.enabled = GetPrivateProfileIntW(L"CampaignCoop", L"Enabled", 1, ini.c_str()) != 0;
    cfg.legacy_fcxcoop_patches = GetPrivateProfileIntW(L"CampaignCoop", L"LegacyFcxCoopPatches", 0, ini.c_str()) != 0;
    cfg.is_host = GetPrivateProfileIntW(L"Network", L"IsHost", 1, ini.c_str()) != 0;
    cfg.loopback_mode = GetPrivateProfileIntW(L"Network", L"LoopbackMode", 0, ini.c_str()) != 0;
    cfg.debug_log = GetPrivateProfileIntW(L"General", L"DebugLog", 1, ini.c_str()) != 0;
    cfg.sync_port = static_cast<uint16_t>(GetPrivateProfileIntW(L"Network", L"SyncPort", 47353, ini.c_str()));
    cfg.max_players = static_cast<uint8_t>(GetPrivateProfileIntW(L"Network", L"MaxPlayers", 4, ini.c_str()));
    if (cfg.max_players < 2) cfg.max_players = 2;
    if (cfg.max_players > 4) cfg.max_players = 4;

    int tether = GetPrivateProfileIntW(L"CampaignCoop", L"TetherRadiusMeters", 110, ini.c_str());
    if (tether >= 30 && tether <= 2000) {
        cfg.tether_radius_m = static_cast<float>(tether);
    }

    cfg.host_ip = read_ini_str(ini.c_str(), L"Network", L"HostIP", "127.0.0.1");
    cfg.player_name = read_ini_str(ini.c_str(), L"General", L"PlayerName", "Player");
    cfg.cutscene_skip_key = read_ini_str(ini.c_str(), L"CampaignCoop", L"CutsceneSkipKey", "F8");

    // Optional environment overrides for 2-instance local testing on one PC
    if (const char* env_host = std::getenv("FC3_COOP_IS_HOST")) {
        cfg.is_host = (std::atoi(env_host) != 0);
    }
    if (const char* env_ip = std::getenv("FC3_COOP_HOST_IP")) {
        if (env_ip[0] != '\0') cfg.host_ip = env_ip;
    }
    if (const char* env_name = std::getenv("FC3_COOP_PLAYER_NAME")) {
        if (env_name[0] != '\0') cfg.player_name = env_name;
    }

    // Parse CutsceneSkipKey name (F1..F12, BACKSPACE, single A-Z/0-9) into Windows VK code
    std::string k = cfg.cutscene_skip_key;
    for (char& ch : k) {
        if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 'a' + 'A');
    }
    if (k.size() >= 2 && k[0] == 'F') {
        int fn = std::atoi(k.c_str() + 1);
        if (fn >= 1 && fn <= 12) {
            cfg.cutscene_skip_vk = static_cast<uint16_t>(VK_F1 + (fn - 1));
        }
    } else if (k == "BACKSPACE" || k == "BACK") {
        cfg.cutscene_skip_vk = VK_BACK;
    } else if (k == "INSERT" || k == "INS") {
        cfg.cutscene_skip_vk = VK_INSERT;
    } else if (k == "DELETE" || k == "DEL") {
        cfg.cutscene_skip_vk = VK_DELETE;
    } else if (k.size() == 1 && ((k[0] >= 'A' && k[0] <= 'Z') || (k[0] >= '0' && k[0] <= '9'))) {
        cfg.cutscene_skip_vk = static_cast<uint16_t>(static_cast<unsigned char>(k[0]));
    }
    return cfg;
}

void log_init(const std::wstring& dll_dir, bool enabled) {
    std::lock_guard<std::mutex> lock(g_log_mtx);
    g_log_enabled = enabled;
    if (!enabled) return;
    if (g_log_fp) {
        fclose(g_log_fp);
        g_log_fp = nullptr;
    }

    // Prefer bin\fc3_coop.log next to the DLL (or FC3_COOP_LOG_NAME for 2-instance local tests);
    // fall back to %LOCALAPPDATA%\FC3CampaignCoop\fc3_coop.log if bin is read-only.
    std::wstring log_name = L"fc3_coop.log";
    if (const char* env_log = std::getenv("FC3_COOP_LOG_NAME")) {
        if (env_log[0] != '\0') {
            wchar_t wlog[128] = {};
            MultiByteToWideChar(CP_UTF8, 0, env_log, -1, wlog, 128);
            log_name = wlog;
        }
    }
    std::wstring primary = dll_dir + L"\\" + log_name;
    g_log_fp = _wfsopen(primary.c_str(), L"w", _SH_DENYNO);
    if (g_log_fp) {
        g_log_path = primary;
        return;
    }
    std::wstring fallback = get_appdata_dir() + L"\\fc3_coop.log";
    g_log_fp = _wfsopen(fallback.c_str(), L"w", _SH_DENYNO);
    if (g_log_fp) {
        g_log_path = fallback;
    }
}

void log_msg(const char* fmt, ...) {
    std::lock_guard<std::mutex> lock(g_log_mtx);
    if (!g_log_enabled || !g_log_fp) return;
    SYSTEMTIME st{};
    GetLocalTime(&st);
    fprintf(g_log_fp, "[%02u:%02u:%02u.%03u] ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    va_list args;
    va_start(args, fmt);
    vfprintf(g_log_fp, fmt, args);
    va_end(args);
    fputc('\n', g_log_fp);
    fflush(g_log_fp);
}

void log_close() {
    std::lock_guard<std::mutex> lock(g_log_mtx);
    if (g_log_fp) {
        fclose(g_log_fp);
        g_log_fp = nullptr;
    }
}

} // namespace fc3coop
