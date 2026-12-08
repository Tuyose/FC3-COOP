#pragma once
#include <windows.h>
#include <cstdint>
#include <cstring>
#include <vector>

namespace fc3coop {

struct ModuleRange {
    uintptr_t base = 0;
    size_t size = 0;
};

inline ModuleRange get_module_range(HMODULE mod) {
    ModuleRange r{};
    if (!mod) return r;
    auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(mod);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return r;
    auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(
        reinterpret_cast<const uint8_t*>(mod) + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return r;
    r.base = reinterpret_cast<uintptr_t>(mod);
    r.size = nt->OptionalHeader.SizeOfImage;
    return r;
}

inline uint8_t* find_ascii_in_module(const ModuleRange& mod, const char* needle) {
    if (!mod.base || !mod.size || !needle) return nullptr;
    const size_t nlen = std::strlen(needle);
    if (nlen == 0 || nlen > mod.size) return nullptr;
    auto* start = reinterpret_cast<uint8_t*>(mod.base);
    auto* end = start + (mod.size - nlen);
    for (uint8_t* p = start; p <= end; ++p) {
        if (p[0] == static_cast<uint8_t>(needle[0]) && std::memcmp(p, needle, nlen) == 0) {
            return p;
        }
    }
    return nullptr;
}

inline bool patch_bytes_safe(void* addr, const void* data, size_t len) {
    if (!addr || !data || len == 0) return false;
    DWORD old_prot = 0;
    if (!VirtualProtect(addr, len, PAGE_READWRITE, &old_prot)) {
        return false;
    }
    std::memcpy(addr, data, len);
    DWORD dummy = 0;
    VirtualProtect(addr, len, old_prot, &dummy);
    FlushInstructionCache(GetCurrentProcess(), addr, len);
    return true;
}

} // namespace fc3coop
