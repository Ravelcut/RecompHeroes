// Guest memory: one 4 GB host reservation. MEM1 (24 MB) is committed at base + 0x80000000 and
// is reached from both the cached (0x8xxxxxxx) and uncached (0xCxxxxxxx) mirrors because the
// generated code masks addresses with 0xBFFFFFFF.
#include "runtime.h"

#include "platform.h"

#include <cstring>

namespace sh {

uint8_t* g_base = nullptr;
static uint8_t g_locked_cache[kLockedCacheSize];

bool MemoryInit() {
    g_base = (uint8_t*)plat::Reserve(0x100000000ull);
    if (!g_base)
        return false;
    if (!plat::Commit(g_base + 0x80000000u, kGuestRamSize))
        return false;
    std::memset(g_locked_cache, 0, sizeof(g_locked_cache));
    return true;
}


uint8_t* GuestPtr(uint32_t address, uint32_t size) {
    uint32_t phys;
    if (address < kGuestRamSize)
        phys = address;
    else if ((address & 0x3FFFFFFFu) < kGuestRamSize && (address >> 30) == 2)  // 0x8/0x9 and 0xC/0xD
        phys = address & 0x3FFFFFFFu;
    else if (address >= 0xC0000000u && address < 0xC0000000u + kGuestRamSize)
        phys = address - 0xC0000000u;
    else if (address >= 0xE0000000u && address + size <= 0xE0000000u + kLockedCacheSize)
        return g_locked_cache + (address - 0xE0000000u);
    else
        return nullptr;
    if (uint64_t(phys) + size > kGuestRamSize)
        return nullptr;
    return g_base + 0x80000000u + phys;
}

std::string ReadCString(uint32_t ea, size_t max) {
    std::string s;
    for (size_t i = 0; i < max; i++) {
        const uint8_t* p = GuestPtr(ea + (uint32_t)i);
        if (!p || !*p)
            break;
        s += (char)*p;
    }
    return s;
}

}  // namespace sh
