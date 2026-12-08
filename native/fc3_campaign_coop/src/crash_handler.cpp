#include "crash_handler.h"
#include "config.h"

#include <windows.h>
#include <psapi.h>
#include <tlhelp32.h>
#include <dbghelp.h>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace fc3coop {

namespace {

wchar_t g_crash_log_path[MAX_PATH] = {};
wchar_t g_crash_dmp_path[MAX_PATH] = {};
LPTOP_LEVEL_EXCEPTION_FILTER g_prev_filter = nullptr;
volatile LONG g_handling_crash = 0;
CrashBreadcrumb g_breadcrumb{};

void write_raw_line(HANDLE h, const char* fmt, ...) {
    if (h == INVALID_HANDLE_VALUE) return;
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf) - 3, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if (n > static_cast<int>(sizeof(buf) - 3)) n = static_cast<int>(sizeof(buf) - 3);
    buf[n++] = '\r';
    buf[n++] = '\n';
    buf[n] = '\0';
    DWORD written = 0;
    WriteFile(h, buf, static_cast<DWORD>(n), &written, nullptr);
}

void write_minidump(EXCEPTION_POINTERS* ep) {
    if (g_crash_dmp_path[0] == L'\0') return;
    HMODULE dbg = LoadLibraryW(L"dbghelp.dll");
    if (!dbg) return;

    using PFN_MiniDumpWriteDump = BOOL(WINAPI*)(
        HANDLE, DWORD, HANDLE, MINIDUMP_TYPE,
        PMINIDUMP_EXCEPTION_INFORMATION,
        PMINIDUMP_USER_STREAM_INFORMATION,
        PMINIDUMP_CALLBACK_INFORMATION);

    auto fn = reinterpret_cast<PFN_MiniDumpWriteDump>(GetProcAddress(dbg, "MiniDumpWriteDump"));
    if (!fn) {
        FreeLibrary(dbg);
        return;
    }

    HANDLE hDump = CreateFileW(g_crash_dmp_path, GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                               CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hDump == INVALID_HANDLE_VALUE) {
        FreeLibrary(dbg);
        return;
    }

    MINIDUMP_EXCEPTION_INFORMATION mei{};
    mei.ThreadId = GetCurrentThreadId();
    mei.ExceptionPointers = ep;
    mei.ClientPointers = FALSE;

    const auto dump_type = static_cast<MINIDUMP_TYPE>(
        MiniDumpNormal | MiniDumpWithIndirectlyReferencedMemory | MiniDumpWithThreadInfo);
    fn(GetCurrentProcess(), GetCurrentProcessId(), hDump, dump_type, ep ? &mei : nullptr, nullptr, nullptr);
    CloseHandle(hDump);
    FreeLibrary(dbg);
}

LONG WINAPI unhandled_exception_filter(EXCEPTION_POINTERS* ep) {
    if (InterlockedCompareExchange(&g_handling_crash, 1, 0) == 0) {
        HANDLE h = CreateFileW(g_crash_log_path, GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                               CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);

        SYSTEMTIME st{};
        GetLocalTime(&st);
        write_raw_line(h, "=== FC3 Campaign Co-op Unhandled Crash Report ===");
        write_raw_line(h, "Timestamp: %04u-%02u-%02u %02u:%02u:%02u.%03u",
                       st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
        write_raw_line(h, "PID: %lu  TID: %lu", GetCurrentProcessId(), GetCurrentThreadId());

        MEMORYSTATUSEX ms{};
        ms.dwLength = sizeof(ms);
        if (GlobalMemoryStatusEx(&ms)) {
            write_raw_line(h, "Virtual Memory: Total=%llu MB (LAA_4GB=%s)  AvailVirtual=%llu MB  AvailPhys=%llu MB",
                           ms.ullTotalVirtual / (1024ULL * 1024ULL),
                           (ms.ullTotalVirtual > (2200ULL * 1024ULL * 1024ULL)) ? "YES" : "NO_2GB_CAP",
                           ms.ullAvailVirtual / (1024ULL * 1024ULL),
                           ms.ullAvailPhys / (1024ULL * 1024ULL));
        }

        PROCESS_MEMORY_COUNTERS_EX pmc{};
        pmc.cb = sizeof(pmc);
        if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc))) {
            write_raw_line(h, "Process Memory: WorkingSet=%u MB  PeakWorkingSet=%u MB  PrivateCommit=%u MB",
                           static_cast<unsigned>(pmc.WorkingSetSize / (1024 * 1024)),
                           static_cast<unsigned>(pmc.PeakWorkingSetSize / (1024 * 1024)),
                           static_cast<unsigned>(pmc.PrivateUsage / (1024 * 1024)));
        }

        const CrashBreadcrumb bc = g_breadcrumb;
        write_raw_line(h, "Breadcrumb: frame=%u game_time=%.2f role=%s conn=%u slot=%u peers=%u rtt=%.1fms loss=%.1f%% lua_errs=%u",
                       bc.engine_frame, bc.game_time, bc.is_host ? "HOST" : "GUEST", bc.is_connected,
                       bc.local_slot, bc.peer_count, bc.rtt_ms, bc.packet_loss_pct, bc.lua_error_count);
        write_raw_line(h, "PlayerState: player_id=%llu pos=(%.2f, %.2f, %.2f)",
                       static_cast<unsigned long long>(bc.local_player_id),
                       bc.player_pos[0], bc.player_pos[1], bc.player_pos[2]);

        uintptr_t fault_addr = 0;
        if (ep && ep->ExceptionRecord) {
            const auto* er = ep->ExceptionRecord;
            fault_addr = reinterpret_cast<uintptr_t>(er->ExceptionAddress);
            write_raw_line(h, "ExceptionCode: 0x%08lX  ExceptionAddress: 0x%08X  Flags: 0x%08lX",
                           er->ExceptionCode, static_cast<unsigned>(fault_addr), er->ExceptionFlags);
            if (er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && er->NumberParameters >= 2) {
                const char* op = (er->ExceptionInformation[0] == 0) ? "READ"
                               : (er->ExceptionInformation[0] == 1) ? "WRITE" : "EXEC";
                write_raw_line(h, "AccessViolation: %s at target address 0x%08X",
                               op, static_cast<unsigned>(er->ExceptionInformation[1]));
            }
        }

        if (ep && ep->ContextRecord) {
            const auto* ctx = ep->ContextRecord;
            write_raw_line(h, "Registers: EAX=0x%08lX EBX=0x%08lX ECX=0x%08lX EDX=0x%08lX",
                           ctx->Eax, ctx->Ebx, ctx->Ecx, ctx->Edx);
            write_raw_line(h, "           ESI=0x%08lX EDI=0x%08lX EBP=0x%08lX ESP=0x%08lX EIP=0x%08lX",
                           ctx->Esi, ctx->Edi, ctx->Ebp, ctx->Esp, ctx->Eip);
        }

        // Enumerate all loaded 32-bit modules and resolve faulting module + RVA
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
        if (snap != INVALID_HANDLE_VALUE) {
            MODULEENTRY32W me{};
            me.dwSize = sizeof(me);
            bool resolved_fault = false;

            if (Module32FirstW(snap, &me)) {
                do {
                    const auto base = reinterpret_cast<uintptr_t>(me.modBaseAddr);
                    const auto size = static_cast<uintptr_t>(me.modBaseSize);
                    if (fault_addr >= base && fault_addr < base + size) {
                        char mod_utf8[256] = {};
                        WideCharToMultiByte(CP_UTF8, 0, me.szModule, -1, mod_utf8, sizeof(mod_utf8), nullptr, nullptr);
                        write_raw_line(h, "FaultingModule: %s + 0x%08X (Base=0x%08X Size=0x%08X)",
                                       mod_utf8,
                                       static_cast<unsigned>(fault_addr - base),
                                       static_cast<unsigned>(base),
                                       static_cast<unsigned>(size));
                        resolved_fault = true;
                    }
                } while (Module32NextW(snap, &me));
            }
            if (!resolved_fault && fault_addr != 0) {
                write_raw_line(h, "FaultingModule: <unmapped or JIT address 0x%08X>", static_cast<unsigned>(fault_addr));
            }

            // Walk EBP frame chain safely
            if (ep && ep->ContextRecord) {
                write_raw_line(h, "--- EBP Call Stack ---");
                uintptr_t frame = ep->ContextRecord->Ebp;
                for (int depth = 0; depth < 16 && frame != 0 && (frame & 3) == 0; ++depth) {
                    MEMORY_BASIC_INFORMATION mbi{};
                    if (VirtualQuery(reinterpret_cast<LPCVOID>(frame), &mbi, sizeof(mbi)) != sizeof(mbi) ||
                        mbi.State != MEM_COMMIT ||
                        !(mbi.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE))) {
                        break;
                    }
                    const uintptr_t next_frame = *reinterpret_cast<const uintptr_t*>(frame);
                    const uintptr_t ret_addr = *reinterpret_cast<const uintptr_t*>(frame + 4);
                    if (ret_addr == 0) break;

                    char hit_mod[128] = "<unknown>";
                    uintptr_t hit_rva = ret_addr;
                    me.dwSize = sizeof(me);
                    if (Module32FirstW(snap, &me)) {
                        do {
                            const auto base = reinterpret_cast<uintptr_t>(me.modBaseAddr);
                            const auto size = static_cast<uintptr_t>(me.modBaseSize);
                            if (ret_addr >= base && ret_addr < base + size) {
                                WideCharToMultiByte(CP_UTF8, 0, me.szModule, -1, hit_mod, sizeof(hit_mod), nullptr, nullptr);
                                hit_rva = ret_addr - base;
                                break;
                            }
                        } while (Module32NextW(snap, &me));
                    }
                    write_raw_line(h, "  #%02d 0x%08X (%s + 0x%08X)",
                                   depth, static_cast<unsigned>(ret_addr), hit_mod, static_cast<unsigned>(hit_rva));
                    if (next_frame <= frame || (next_frame - frame) > 0x100000) break;
                    frame = next_frame;
                }
            }

            write_raw_line(h, "--- Loaded 32-bit Modules ---");
            me.dwSize = sizeof(me);
            if (Module32FirstW(snap, &me)) {
                do {
                    char mod_utf8[128] = {};
                    char path_utf8[512] = {};
                    WideCharToMultiByte(CP_UTF8, 0, me.szModule, -1, mod_utf8, sizeof(mod_utf8), nullptr, nullptr);
                    WideCharToMultiByte(CP_UTF8, 0, me.szExePath, -1, path_utf8, sizeof(path_utf8), nullptr, nullptr);
                    write_raw_line(h, "  0x%08X 0x%08X %-28s %s",
                                   static_cast<unsigned>(reinterpret_cast<uintptr_t>(me.modBaseAddr)),
                                   static_cast<unsigned>(me.modBaseSize),
                                   mod_utf8,
                                   path_utf8);
                } while (Module32NextW(snap, &me));
            }
            CloseHandle(snap);
        }

        if (h != INVALID_HANDLE_VALUE) {
            FlushFileBuffers(h);
            CloseHandle(h);
        }

        write_minidump(ep);
    }

    if (g_prev_filter) {
        return g_prev_filter(ep);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

} // namespace

void install_crash_handler(const std::wstring& dll_dir) {
    std::wstring log_p = dll_dir + L"\\fc3_coop_crash.log";
    std::wstring dmp_p = dll_dir + L"\\fc3_coop_crash.dmp";
    std::wcsncpy(g_crash_log_path, log_p.c_str(), MAX_PATH - 1);
    std::wcsncpy(g_crash_dmp_path, dmp_p.c_str(), MAX_PATH - 1);
    g_prev_filter = SetUnhandledExceptionFilter(unhandled_exception_filter);
    log_msg("[CrashHandler] Installed SetUnhandledExceptionFilter -> fc3_coop_crash.log / .dmp");
    log_process_memory_status("Startup");
}

void update_crash_breadcrumb(const CrashBreadcrumb& bc) {
    g_breadcrumb = bc;
}

void log_process_memory_status(const char* tag) {
    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof(ms);
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    pmc.cb = sizeof(pmc);
    if (GlobalMemoryStatusEx(&ms) &&
        GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc))) {
        const unsigned total_va_mb = static_cast<unsigned>(ms.ullTotalVirtual / (1024ULL * 1024ULL));
        const unsigned avail_va_mb = static_cast<unsigned>(ms.ullAvailVirtual / (1024ULL * 1024ULL));
        const unsigned commit_mb = static_cast<unsigned>(pmc.PrivateUsage / (1024 * 1024));
        log_msg("[Memory:%s] TotalVirtual=%u MB (%s) AvailVirtual=%u MB PrivateCommit=%u MB",
                tag,
                total_va_mb,
                (total_va_mb > 2200) ? "4GB_LAA_ACTIVE" : "WARNING_2GB_CAP_NO_LAA",
                avail_va_mb,
                commit_mb);
    }
}

} // namespace fc3coop
