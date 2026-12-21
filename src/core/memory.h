#pragma once

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

#include <cstddef>
#include <cstdint>
#include <string>

// In-process SEH-guarded memory access and IDA pattern scanner.
namespace Mem {

// Re-entrant per-thread counter: >0 while inside a guarded Read/Write/Schema call.
extern thread_local int g_guardDepth;

template<typename T>
T Read(uintptr_t addr) {
    if (!addr) {
        return T{};
    }
    ++g_guardDepth;
    __try {
        T v = *reinterpret_cast<T*>(addr);
        --g_guardDepth;
        return v;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        --g_guardDepth;
        return T{};
    }
}

template<typename T>
bool Write(uintptr_t addr, T val) {
    if (!addr) {
        return false;
    }
    ++g_guardDepth;
    __try {
        *reinterpret_cast<T*>(addr) = val;
        --g_guardDepth;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        --g_guardDepth;
        return false;
    }
}

// Reads a pointer chain: base -> offsets[0] -> ... -> offsets[count - 1].
uintptr_t ReadChain(uintptr_t base, const int* offsets, int count);

// Reads a null-terminated string up to maxLen bytes using SEH-guarded byte reads.
std::string ReadString(uintptr_t addr, size_t maxLen = 256);

// Returns the cached base address of a loaded module, or 0 if not loaded.
uintptr_t GetModuleBase(const char* moduleName);

// Scans a raw byte buffer for an IDA-style pattern (e.g. "48 89 5C ? 10 57").
uintptr_t FindPatternInBuffer(const uint8_t* data, size_t size, const char* idaPattern);

// Scans a loaded module's image for an IDA-style pattern.
uintptr_t FindPattern(const char* moduleName, const char* idaPattern);

} // namespace Mem
