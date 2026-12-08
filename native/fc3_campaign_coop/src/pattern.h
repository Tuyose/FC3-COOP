#pragma once
#include <windows.h>
#include <cstdint>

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

} // namespace fc3coop
