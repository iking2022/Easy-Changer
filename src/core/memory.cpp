#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <Psapi.h>

#include "core/memory.h"

#include <cctype>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <vector>

namespace Mem {

thread_local int g_guardDepth = 0;

} // namespace Mem

namespace {

struct ModCacheEntry {
    const char* name;
    uintptr_t base;
};

constexpr int kModCacheCap = 32;
ModCacheEntry g_modCache[kModCacheCap] = {};
int g_modCacheLen = 0;
SRWLOCK g_modCacheLock = SRWLOCK_INIT;

struct PatternByte {
    uint8_t value;
    bool mask;
};

bool StrEqICase(const char* a, const char* b) {
    return _stricmp(a, b) == 0;
}

bool ParsePattern(const char* pattern, std::vector<PatternByte>& out) {
    out.clear();
    if (!pattern) {
        return false;
    }

    const char* p = pattern;
    while (*p) {
        while (*p && std::isspace(static_cast<unsigned char>(*p))) {
            ++p;
        }
        if (!*p) {
            break;
        }
        if (p[0] == '?') {
            out.push_back({0, false});
            ++p;
            if (p[0] == '?') {
                ++p;
            }
            if (*p && !std::isspace(static_cast<unsigned char>(*p))) {
                return false;
            }
        } else {
            if (!std::isxdigit(static_cast<unsigned char>(p[0])) ||
                !std::isxdigit(static_cast<unsigned char>(p[1]))) {
                return false;
            }
            char hex[3] = {p[0], p[1], '\0'};
            out.push_back({static_cast<uint8_t>(std::strtoul(hex, nullptr, 16)), true});
            p += 2;
            if (*p && !std::isspace(static_cast<unsigned char>(*p))) {
                return false;
            }
        }
    }
    return !out.empty();
}

bool IsReadableMemory(const MEMORY_BASIC_INFORMATION& mbi) {
    if (mbi.State != MEM_COMMIT) {
        return false;
    }
    if (mbi.Protect == 0 || (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0) {
        return false;
    }
    const DWORD baseProt = mbi.Protect & 0xFF;
    return baseProt == PAGE_READONLY ||
           baseProt == PAGE_READWRITE ||
           baseProt == PAGE_WRITECOPY ||
           baseProt == PAGE_EXECUTE_READ ||
           baseProt == PAGE_EXECUTE_READWRITE ||
           baseProt == PAGE_EXECUTE_WRITECOPY;
}

// Plain C++-unwind-free helper so MSVC __try/__except can guard raw byte reads.
uintptr_t ScanSliceSEH(const uint8_t* data, size_t size,
                       const PatternByte* pat, size_t patLen) {
    if (!data || !pat || patLen == 0 || size < patLen) {
        return 0;
    }
    ++Mem::g_guardDepth;
    __try {
        for (size_t i = 0; i + patLen <= size; ++i) {
            bool match = true;
            for (size_t j = 0; j < patLen; ++j) {
                if (pat[j].mask && data[i + j] != pat[j].value) {
                    match = false;
                    break;
                }
            }
            if (match) {
                --Mem::g_guardDepth;
                return reinterpret_cast<uintptr_t>(data + i);
            }
        }
        --Mem::g_guardDepth;
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        --Mem::g_guardDepth;
        return 0;
    }
}

uintptr_t ScanRangeGuarded(uintptr_t start, size_t size,
                           const PatternByte* pat, size_t patLen) {
    if (!start || !pat || patLen == 0 || size < patLen) {
        return 0;
    }

    const uintptr_t maxEnd = (std::numeric_limits<uintptr_t>::max)();
    const uintptr_t end = (size > maxEnd - start) ? maxEnd : (start + size);
    uintptr_t cur = start;

    while (cur < end) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<const void*>(cur), &mbi, sizeof(mbi)) == 0) {
            break;
        }
        const uintptr_t regionBase = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
        const uintptr_t regionEnd = (mbi.RegionSize > maxEnd - regionBase)
            ? maxEnd
            : (regionBase + mbi.RegionSize);
        if (mbi.RegionSize == 0 || regionEnd <= cur) {
            break;
        }

        const uintptr_t sliceEnd = (regionEnd < end) ? regionEnd : end;
        if (IsReadableMemory(mbi) && sliceEnd > cur) {
            const uintptr_t hit = ScanSliceSEH(
                reinterpret_cast<const uint8_t*>(cur),
                sliceEnd - cur,
                pat,
                patLen);
            if (hit) {
                return hit;
            }
        }
        cur = sliceEnd;
    }
    return 0;
}

} // namespace

namespace Mem {

uintptr_t ReadChain(uintptr_t base, const int* offsets, int count) {
    uintptr_t cur = base;
    for (int i = 0; i < count; ++i) {
        cur = Read<uintptr_t>(cur);
        if (!cur) {
            return 0;
        }
        cur += offsets[i];
    }
    return cur;
}

std::string ReadString(uintptr_t addr, size_t maxLen) {
    if (!addr || maxLen == 0) {
        return {};
    }
    std::string out;
    out.reserve(maxLen < 64 ? maxLen : 64);
    for (size_t i = 0; i < maxLen; ++i) {
        const char c = Read<char>(addr + i);
        if (!c) {
            break;
        }
        out.push_back(c);
    }
    return out;
}

uintptr_t GetModuleBase(const char* moduleName) {
    if (!moduleName || !*moduleName) {
        return 0;
    }

    AcquireSRWLockShared(&g_modCacheLock);
    for (int i = 0; i < g_modCacheLen; ++i) {
        if (StrEqICase(g_modCache[i].name, moduleName)) {
            const uintptr_t b = g_modCache[i].base;
            ReleaseSRWLockShared(&g_modCacheLock);
            return b;
        }
    }
    ReleaseSRWLockShared(&g_modCacheLock);

    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleA(moduleName));
    if (!base) {
        return 0;
    }

    AcquireSRWLockExclusive(&g_modCacheLock);
    for (int i = 0; i < g_modCacheLen; ++i) {
        if (StrEqICase(g_modCache[i].name, moduleName)) {
            ReleaseSRWLockExclusive(&g_modCacheLock);
            return base;
        }
    }
    if (g_modCacheLen < kModCacheCap) {
        const size_t n = std::strlen(moduleName) + 1;
        char* dup = static_cast<char*>(HeapAlloc(GetProcessHeap(), 0, n));
        if (dup) {
            std::memcpy(dup, moduleName, n);
            g_modCache[g_modCacheLen].name = dup;
            g_modCache[g_modCacheLen].base = base;
            ++g_modCacheLen;
        }
    }
    ReleaseSRWLockExclusive(&g_modCacheLock);
    return base;
}

uintptr_t FindPatternInBuffer(const uint8_t* data, size_t size, const char* idaPattern) {
    if (!data || size == 0) {
        return 0;
    }

    std::vector<PatternByte> bytes;
    if (!ParsePattern(idaPattern, bytes)) {
        return 0;
    }

    return ScanRangeGuarded(reinterpret_cast<uintptr_t>(data), size, bytes.data(), bytes.size());
}

uintptr_t FindPattern(const char* moduleName, const char* idaPattern) {
    if (!moduleName || !*moduleName) {
        return 0;
    }

    HMODULE hMod = GetModuleHandleA(moduleName);
    if (!hMod) {
        return 0;
    }

    MODULEINFO mi{};
    if (!GetModuleInformation(GetCurrentProcess(), hMod, &mi, sizeof(mi)) || mi.SizeOfImage == 0) {
        return 0;
    }

    const uint8_t* base = mi.lpBaseOfDll
        ? reinterpret_cast<const uint8_t*>(mi.lpBaseOfDll)
        : reinterpret_cast<const uint8_t*>(hMod);
    return FindPatternInBuffer(base, mi.SizeOfImage, idaPattern);
}

} // namespace Mem
