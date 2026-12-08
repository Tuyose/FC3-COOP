#include "config.h"

#include <windows.h>
#include <shlobj.h>
#include <cstdarg>
#include <cstdio>
#include <mutex>

namespace fc3coop {

namespace {
std::mutex g_log_mtx;
FILE* g_log_fp = nullptr;
bool g_log_enabled = true;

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
        std::wstring dir = std::wstring(path) + L"\\FC3SeamlessCoop";
        CreateDirectoryW(dir.c_str(), nullptr);
        return dir;
    }
    return L".";
}

Config load_config(const std::wstring& dll_dir) {
    Config cfg;
    std::wstring ini = dll_dir + L"\\fc3_coop.ini";

    cfg.enabled = GetPrivateProfileIntW(L"CampaignCoop", L"Enabled", 1, ini.c_str()) != 0;
    cfg.redirect_to_fc3_main = GetPrivateProfileIntW(L"CampaignCoop", L"RedirectToFc3Main", 1, ini.c_str()) != 0;
    cfg.skip_coop_loadout = GetPrivateProfileIntW(L"CampaignCoop", L"SkipCoopLoadout", 1, ini.c_str()) != 0;
    cfg.is_host = GetPrivateProfileIntW(L"Network", L"IsHost", 1, ini.c_str()) != 0;
    cfg.loopback_mode = GetPrivateProfileIntW(L"Network", L"LoopbackMode", 0, ini.c_str()) != 0;
    cfg.debug_log = GetPrivateProfileIntW(L"General", L"DebugLog", 1, ini.c_str()) != 0;
    cfg.sync_port = static_cast<uint16_t>(GetPrivateProfileIntW(L"Network", L"SyncPort", 9010, ini.c_str()));
    cfg.max_players = static_cast<uint8_t>(GetPrivateProfileIntW(L"Network", L"MaxPlayers", 4, ini.c_str()));
    if (cfg.max_players < 2) cfg.max_players = 2;
    if (cfg.max_players > 4) cfg.max_players = 4;

    cfg.host_ip = read_ini_str(ini.c_str(), L"Network", L"HostIP", "127.0.0.1");
    cfg.player_name = read_ini_str(ini.c_str(), L"General", L"PlayerName", "Player");
    return cfg;
}

void log_init(bool enabled) {
    std::lock_guard<std::mutex> lock(g_log_mtx);
    g_log_enabled = enabled;
    if (!enabled) return;
    std::wstring log_path = get_appdata_dir() + L"\\fc3_campaign_coop.log";
    g_log_fp = _wfopen(log_path.c_str(), L"w");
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
