#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include "ui/panorama_bridge.h"
#include "ui/ui_bundle.h"
#include "ui/ui_controller.h"
#include "catalog/catalog.h"
#include "core/log.h"
#include "core/memory.h"
#include "minhook.hpp"
#include "hde/hde64.hpp"

#include <array>
#include <atomic>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace PanoramaBridge {
namespace {

// CUIEngine panel handle table offsets (verified against panorama.dll build 6913).
constexpr uintptr_t kTableCountOffset = 0x210;
constexpr uintptr_t kTableCapacityOffset = 0x214;
constexpr uintptr_t kTableDataOffset = 0x218;
constexpr uintptr_t kEntrySize = 0x20;
constexpr uintptr_t kEntryPanelOffset = 0x10;
constexpr uintptr_t kPanelClientOffset = 0x08;
constexpr uintptr_t kPanelIdOffset = 0x10;

constexpr uint64_t kPanelScanIntervalMs = 250;
constexpr uint64_t kInjectCooldownMs = 500;
constexpr uint64_t kPushIntervalMs = 100; // <= 10 Hz push throttle
constexpr size_t kMaxRpcQueue = 64;
constexpr size_t kMaxRpcPayload = 16 * 1024;
constexpr size_t kMaxScriptBytes = 1024 * 1024;

constexpr char kRpcPrefix[] = "__SKINMOD_RPC__";
constexpr size_t kRpcPrefixLen = sizeof(kRpcPrefix) - 1;
constexpr char kDashboardPanelId[] = "CitadelDashboardRoot";
constexpr char kHudPanelId[] = "CitadelHudRoot";
constexpr char kDashUiRootPanelId[] = "SkinModDashRoot";
constexpr char kHudUiRootPanelId[] = "SkinModHudRoot";

using CreateInterfaceFn = void* (*)(const char*, int*);
using RunFrameFn = void(__fastcall*)(void* engine);
using RunScriptFn = uint64_t(__fastcall*)(void* engine,
                                          void* panel,
                                          const char* script,
                                          const char* origin,
                                          uint64_t position);
using InternalLogFn = int(__fastcall*)(void* loggingSystem,
                                       int channelId,
                                       int severity,
                                       const void* metaData,
                                       const char* msgOrFmt,
                                       va_list* pArgs);

// Fallback export signatures for tier0.dll LoggingSystem_LogDirect / LoggingSystem_Log.
using LogDirect0Fn = int(__fastcall*)(int channelId, int severity, const char* msg);
using LogDirectColorFn = int(__fastcall*)(int channelId, int severity, uint32_t color, const char* msg);
using LogDirectMetaFn = int(__fastcall*)(int channelId, int severity, const void* meta, const char* msg);
using LogDirectColorMetaFn = int(__fastcall*)(int channelId, int severity, uint32_t color, const void* meta, const char* msg);
using LogDirectRareFn = int(__fastcall*)(int channelId, int severity, const void* rare, const char* msg);
using LogDirectRareColorFn = int(__fastcall*)(int channelId, int severity, const void* rare, uint32_t color, const char* msg);
using LogDirectRareMetaFn = int(__fastcall*)(int channelId, int severity, const void* rare, const void* meta, const char* msg);
using LogDirectRareColorMetaFn = int(__fastcall*)(int channelId, int severity, const void* rare, uint32_t color, const void* meta, const char* msg);
using LogVarargsFn = int(__cdecl*)(int channelId, int severity, const char* fmt, ...);

uintptr_t g_panoramaBase = 0;
uintptr_t g_panoramaSize = 0;
void* g_engine = nullptr;
RunFrameFn g_origFrame = nullptr;
RunScriptFn g_runScript = nullptr;

InternalLogFn g_origInternalLog = nullptr;
LogDirect0Fn g_origLogDirect0 = nullptr;
LogDirectColorFn g_origLogDirectColor = nullptr;
LogDirectMetaFn g_origLogDirectMeta = nullptr;
LogDirectColorMetaFn g_origLogDirectColorMeta = nullptr;
LogDirectRareFn g_origLogDirectRare = nullptr;
LogDirectRareColorFn g_origLogDirectRareColor = nullptr;
LogDirectRareMetaFn g_origLogDirectRareMeta = nullptr;
LogDirectRareColorMetaFn g_origLogDirectRareColorMeta = nullptr;
LogVarargsFn g_origLogVarargs = nullptr;

std::vector<void*> g_hookTargets;
std::atomic<bool> g_active{false};
std::atomic<uint32_t> g_inFlight{0};
std::atomic<int> g_toggleVk{VK_F6};
std::atomic<bool> g_toggleRequested{false};

std::mutex g_lifecycleMutex;
std::mutex g_rpcMutex;
std::vector<std::string> g_rpcQueue;
UiController::Actions g_actions;

uintptr_t g_cachedDashboard = 0;
uintptr_t g_cachedDashUiRoot = 0;
uintptr_t g_cachedHud = 0;
uintptr_t g_cachedHudUiRoot = 0;
uint64_t g_lastScanMs = 0;
uint64_t g_lastInjectDashMs = 0;
uint64_t g_lastInjectHudMs = 0;
uint64_t g_lastPushMs = 0;
uint64_t g_lastPushedRev = 0;
bool g_forcePush = false;
bool g_toggleKeyWasDown = false;
std::optional<std::array<uintptr_t, 4>> g_lastPanelState;

struct InFlightGuard {
    InFlightGuard() { g_inFlight.fetch_add(1, std::memory_order_acquire); }
    ~InFlightGuard() { g_inFlight.fetch_sub(1, std::memory_order_release); }
    InFlightGuard(const InFlightGuard&) = delete;
    InFlightGuard& operator=(const InFlightGuard&) = delete;
};

bool InPanoramaModule(uintptr_t addr) {
    return addr >= g_panoramaBase && addr < g_panoramaBase + g_panoramaSize;
}

bool GetModuleBounds(const char* moduleName, uintptr_t& baseOut, uintptr_t& sizeOut) {
    baseOut = 0;
    sizeOut = 0;
    HMODULE mod = GetModuleHandleA(moduleName);
    if (!mod) {
        return false;
    }
    const auto base = reinterpret_cast<uintptr_t>(mod);
    const auto dosMagic = Mem::Read<uint16_t>(base);
    const auto lfanew = Mem::Read<int32_t>(base + 0x3C);
    if (dosMagic != IMAGE_DOS_SIGNATURE || lfanew <= 0 || lfanew > 0x1000) {
        return false;
    }
    const auto ntSig = Mem::Read<uint32_t>(base + static_cast<uintptr_t>(lfanew));
    const auto imgSize = Mem::Read<uint32_t>(base + static_cast<uintptr_t>(lfanew) + 0x50);
    if (ntSig != IMAGE_NT_SIGNATURE || imgSize == 0) {
        return false;
    }
    baseOut = base;
    sizeOut = imgSize;
    return true;
}

void* CallCreateInterface(CreateInterfaceFn fn, const char* name) {
    if (!fn || !name) {
        return nullptr;
    }
    void* result = nullptr;
    ++Mem::g_guardDepth;
    __try {
        result = fn(name, nullptr);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        result = nullptr;
    }
    --Mem::g_guardDepth;
    return result;
}

uintptr_t FindStringInPanorama(const char* text) {
    const size_t len = std::strlen(text) + 1;
    const auto* base = reinterpret_cast<const uint8_t*>(g_panoramaBase);
    uintptr_t found = 0;
    ++Mem::g_guardDepth;
    __try {
        for (uintptr_t i = 1; i + len < g_panoramaSize; ++i) {
            if (base[i - 1] == 0 && base[i] == static_cast<uint8_t>(text[0]) &&
                std::memcmp(base + i, text, len) == 0) {
                found = g_panoramaBase + i;
                break;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        found = 0;
    }
    --Mem::g_guardDepth;
    return found;
}

bool CopyCodeBytesRaw(uintptr_t fn, uint8_t* out, size_t maxBytes, size_t& outRead) {
    outRead = 0;
    bool ok = false;
    ++Mem::g_guardDepth;
    __try {
        std::memcpy(out, reinterpret_cast<const void*>(fn), maxBytes);
        outRead = maxBytes;
        ok = true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
    }
    --Mem::g_guardDepth;
    return ok;
}

bool HasValidX64Prologue(uintptr_t fn, uintptr_t modBase, uintptr_t modSize) {
    if (fn < modBase || fn >= modBase + modSize) {
        return false;
    }
    constexpr size_t kProbeBytes = 32;
    const size_t avail = static_cast<size_t>((modBase + modSize) - fn);
    const size_t readLen = avail < kProbeBytes ? avail : kProbeBytes;
    if (readLen < 8) {
        return false;
    }
    uint8_t code[kProbeBytes + 16]{};
    size_t copied = 0;
    if (!CopyCodeBytesRaw(fn, code, readLen, copied) || copied < 8) {
        return false;
    }
    // Reject obvious padding or non-prologue starts (int3 / nop / ret / 0x00).
    if (code[0] == 0xCC || code[0] == 0xC3 || code[0] == 0xC2 || code[0] == 0x00) {
        return false;
    }

    const bool looksLikeMsvcPrologue =
        (code[0] == 0x48 || code[0] == 0x4C || code[0] == 0x44) ||
        (code[0] == 0x40 && code[1] >= 0x50 && code[1] <= 0x57) ||
        (code[0] == 0x41 && code[1] >= 0x50 && code[1] <= 0x57) ||
        (code[0] >= 0x50 && code[0] <= 0x57);
    if (!looksLikeMsvcPrologue) {
        return false;
    }

    size_t offset = 0;
    while (offset < copied && offset < 12) {
        hde64s hs{};
        const unsigned int len = hde64_disasm(code + offset, &hs);
        if (len == 0 || offset + len > copied || (hs.flags & F_ERROR)) {
            return false;
        }
        const uint8_t op = code[offset];
        if (op == 0xCC || op == 0xC3 || op == 0xC2) {
            return false;
        }
        offset += len;
    }
    return offset >= 5;
}

bool ReferencesString(uintptr_t fn, uintptr_t target, size_t span) {
    if (!InPanoramaModule(fn) || span == 0) {
        return false;
    }
    constexpr size_t kMaxSpan = 0x400;
    const size_t boundedSpan = span < kMaxSpan ? span : kMaxSpan;
    const size_t avail = static_cast<size_t>((g_panoramaBase + g_panoramaSize) - fn);
    const size_t readLen = avail < boundedSpan ? avail : boundedSpan;
    uint8_t code[kMaxSpan + 16]{};
    size_t copied = 0;
    if (!CopyCodeBytesRaw(fn, code, readLen, copied) || copied < 7) {
        return false;
    }

    size_t offset = 0;
    while (offset < copied) {
        hde64s hs{};
        const unsigned int len = hde64_disasm(code + offset, &hs);
        if (len == 0 || offset + len > copied || (hs.flags & F_ERROR)) {
            break;
        }
        const uint8_t op0 = code[offset];
        if (op0 == 0xC3 || op0 == 0xC2 || op0 == 0xCC) {
            break;
        }
        if (len == 7 && (op0 == 0x48 || op0 == 0x4C) && code[offset + 1] == 0x8D &&
            (code[offset + 2] & 0xC7) == 0x05) {
            int32_t disp = 0;
            std::memcpy(&disp, code + offset + 3, sizeof(disp));
            if (fn + offset + len + disp == target) {
                return true;
            }
        }
        offset += len;
    }
    return false;
}

int FindVtableSlotByString(uintptr_t vtable, const char* text, size_t span) {
    const uintptr_t strAddr = FindStringInPanorama(text);
    if (!strAddr) {
        return -1;
    }
    for (int slot = 0; slot < 256; ++slot) {
        const uintptr_t fn = Mem::Read<uintptr_t>(vtable + static_cast<uintptr_t>(slot) * 8);
        if (!InPanoramaModule(fn)) {
            break;
        }
        if (ReferencesString(fn, strAddr, span)) {
            return slot;
        }
    }
    return -1;
}

bool IsPanel(uintptr_t p) {
    if (p < 0x10000 || p > 0x7FFFFFFFFFFFull) {
        return false;
    }
    const uintptr_t client = Mem::Read<uintptr_t>(p + kPanelClientOffset);
    return client >= 0x10000 && client <= 0x7FFFFFFFFFFFull &&
           Mem::Read<uintptr_t>(client + kPanelClientOffset) == p;
}

bool IdEqualsRaw(uintptr_t panel, const char* id, size_t idLen) {
    const uintptr_t ptr = Mem::Read<uintptr_t>(panel + kPanelIdOffset);
    if (ptr < 0x10000 || ptr > 0x7FFFFFFFFFFFull) {
        return false;
    }
    bool equal = false;
    ++Mem::g_guardDepth;
    __try {
        equal = std::strncmp(reinterpret_cast<const char*>(ptr), id, idLen + 1) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        equal = false;
    }
    --Mem::g_guardDepth;
    return equal;
}

bool CallRunScriptRaw(void* engine, void* panel, const char* script) {
    if (!g_runScript || !engine || !panel || !script) {
        return false;
    }
    bool ok = false;
    ++Mem::g_guardDepth;
    __try {
        g_runScript(engine, panel, script, "skinmod://ui", 1);
        ok = true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
    }
    --Mem::g_guardDepth;
    return ok;
}

void PushRpcEnvelope(const char* payload, size_t len) {
    if (!payload || len == 0 || len > kMaxRpcPayload) {
        return;
    }
    std::string msg(payload, len);
    std::lock_guard lock(g_rpcMutex);
    if (g_rpcQueue.size() >= kMaxRpcQueue) {
        return;
    }
    g_rpcQueue.push_back(std::move(msg));
}

bool CopyPrefixedPayloadUnchecked(const char* text, char* outBuf, size_t outCap, size_t& outLen) {
    outLen = 0;
    if (!text || reinterpret_cast<uintptr_t>(text) < 0x10000 || outCap < 2) {
        return false;
    }
    if (std::strncmp(text, kRpcPrefix, kRpcPrefixLen) != 0) {
        return false;
    }
    const char* p = text + kRpcPrefixLen;
    const size_t maxPayload = ((outCap - 1) < kMaxRpcPayload) ? (outCap - 1) : kMaxRpcPayload;
    size_t n = 0;
    while (n < maxPayload && p[n] != '\0') {
        outBuf[n] = p[n];
        ++n;
    }
    if (n > 0 && n <= kMaxRpcPayload && p[n] == '\0') {
        outBuf[n] = '\0';
        outLen = n;
        return true;
    }
    return false;
}

bool CopyPrefixedPayloadRaw(const char* text, char* outBuf, size_t outCap, size_t& outLen) {
    outLen = 0;
    if (!text || reinterpret_cast<uintptr_t>(text) < 0x10000) {
        return false;
    }
    bool matched = false;
    ++Mem::g_guardDepth;
    __try {
        matched = CopyPrefixedPayloadUnchecked(text, outBuf, outCap, outLen);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        matched = false;
        outLen = 0;
    }
    --Mem::g_guardDepth;
    return matched;
}

bool ExtractVaFirstStringRaw(const char* fmt, va_list* pArgs, char* outBuf, size_t outCap, size_t& outLen, bool& isRpc) {
    isRpc = false;
    outLen = 0;
    if (!fmt || !pArgs || reinterpret_cast<uintptr_t>(fmt) < 0x10000) {
        return false;
    }
    bool handled = false;
    ++Mem::g_guardDepth;
    __try {
        if (std::strcmp(fmt, "%s") == 0) {
            va_list ap;
            va_copy(ap, *pArgs);
            const char* s = va_arg(ap, const char*);
            va_end(ap);
            isRpc = CopyPrefixedPayloadUnchecked(s, outBuf, outCap, outLen);
            handled = true;
        } else if (std::strncmp(fmt, "%s", 2) == 0 || std::strncmp(fmt, kRpcPrefix, kRpcPrefixLen) == 0) {
            va_list ap;
            va_copy(ap, *pArgs);
            const int written = std::vsnprintf(outBuf, outCap, fmt, ap);
            va_end(ap);
            if (written > static_cast<int>(kRpcPrefixLen) &&
                static_cast<size_t>(written) < outCap &&
                std::strncmp(outBuf, kRpcPrefix, kRpcPrefixLen) == 0) {
                const size_t payloadLen = static_cast<size_t>(written) - kRpcPrefixLen;
                if (payloadLen > 0 && payloadLen <= kMaxRpcPayload) {
                    std::memmove(outBuf, outBuf + kRpcPrefixLen, payloadLen + 1);
                    outLen = payloadLen;
                    isRpc = true;
                }
            }
            handled = true;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        isRpc = false;
        outLen = 0;
        handled = false;
    }
    --Mem::g_guardDepth;
    return handled;
}

__declspec(noinline) bool HandleDirectRpc(const char* text) {
    char buf[kMaxRpcPayload + 2]{};
    size_t len = 0;
    if (!CopyPrefixedPayloadRaw(text, buf, sizeof(buf), len)) {
        return false;
    }
    PushRpcEnvelope(buf, len);
    return true;
}

__declspec(noinline) bool HandleFormattedRpc(const char* fmt, va_list* pArgs) {
    char buf[kMaxRpcPayload + kRpcPrefixLen + 2]{};
    size_t len = 0;
    bool isRpc = false;
    ExtractVaFirstStringRaw(fmt, pArgs, buf, sizeof(buf), len, isRpc);
    if (!isRpc) {
        return false;
    }
    PushRpcEnvelope(buf, len);
    return true;
}

bool CouldBeRpcPrefixOrFormat(const char* s) {
    if (!s || reinterpret_cast<uintptr_t>(s) < 0x10000) {
        return false;
    }
    bool maybe = false;
    ++Mem::g_guardDepth;
    __try {
        const char c0 = s[0];
        maybe = (c0 == '_' || c0 == '%');
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        maybe = false;
    }
    --Mem::g_guardDepth;
    return maybe;
}

int __fastcall hk_InternalLog(void* loggingSystem,
                              int channelId,
                              int severity,
                              const void* metaData,
                              const char* msgOrFmt,
                              va_list* pArgs) {
    InFlightGuard guard;
    if (g_active.load(std::memory_order_acquire) && CouldBeRpcPrefixOrFormat(msgOrFmt)) {
        if (!pArgs) {
            if (HandleDirectRpc(msgOrFmt)) {
                return 0;
            }
        } else if (HandleFormattedRpc(msgOrFmt, pArgs)) {
            return 0;
        }
    }
    const auto orig = g_origInternalLog;
    return orig ? orig(loggingSystem, channelId, severity, metaData, msgOrFmt, pArgs) : 0;
}

// Fallback detours for LoggingSystem_LogDirect overloads & LoggingSystem_Log.
int __fastcall hk_LogDirect0(int ch, int sev, const char* msg) {
    InFlightGuard guard;
    if (g_active.load(std::memory_order_acquire) && CouldBeRpcPrefixOrFormat(msg) && HandleDirectRpc(msg)) {
        return 0;
    }
    const auto orig = g_origLogDirect0;
    return orig ? orig(ch, sev, msg) : 0;
}

int __fastcall hk_LogDirectColor(int ch, int sev, uint32_t color, const char* msg) {
    InFlightGuard guard;
    if (g_active.load(std::memory_order_acquire) && CouldBeRpcPrefixOrFormat(msg) && HandleDirectRpc(msg)) {
        return 0;
    }
    const auto orig = g_origLogDirectColor;
    return orig ? orig(ch, sev, color, msg) : 0;
}

int __fastcall hk_LogDirectMeta(int ch, int sev, const void* meta, const char* msg) {
    InFlightGuard guard;
    if (g_active.load(std::memory_order_acquire) && CouldBeRpcPrefixOrFormat(msg) && HandleDirectRpc(msg)) {
        return 0;
    }
    const auto orig = g_origLogDirectMeta;
    return orig ? orig(ch, sev, meta, msg) : 0;
}

int __fastcall hk_LogDirectColorMeta(int ch, int sev, uint32_t color, const void* meta, const char* msg) {
    InFlightGuard guard;
    if (g_active.load(std::memory_order_acquire) && CouldBeRpcPrefixOrFormat(msg) && HandleDirectRpc(msg)) {
        return 0;
    }
    const auto orig = g_origLogDirectColorMeta;
    return orig ? orig(ch, sev, color, meta, msg) : 0;
}

int __fastcall hk_LogDirectRare(int ch, int sev, const void* rare, const char* msg) {
    InFlightGuard guard;
    if (g_active.load(std::memory_order_acquire) && CouldBeRpcPrefixOrFormat(msg) && HandleDirectRpc(msg)) {
        return 0;
    }
    const auto orig = g_origLogDirectRare;
    return orig ? orig(ch, sev, rare, msg) : 0;
}

int __fastcall hk_LogDirectRareColor(int ch, int sev, const void* rare, uint32_t color, const char* msg) {
    InFlightGuard guard;
    if (g_active.load(std::memory_order_acquire) && CouldBeRpcPrefixOrFormat(msg) && HandleDirectRpc(msg)) {
        return 0;
    }
    const auto orig = g_origLogDirectRareColor;
    return orig ? orig(ch, sev, rare, color, msg) : 0;
}

int __fastcall hk_LogDirectRareMeta(int ch, int sev, const void* rare, const void* meta, const char* msg) {
    InFlightGuard guard;
    if (g_active.load(std::memory_order_acquire) && CouldBeRpcPrefixOrFormat(msg) && HandleDirectRpc(msg)) {
        return 0;
    }
    const auto orig = g_origLogDirectRareMeta;
    return orig ? orig(ch, sev, rare, meta, msg) : 0;
}

int __fastcall hk_LogDirectRareColorMeta(
    int ch, int sev, const void* rare, uint32_t color, const void* meta, const char* msg) {
    InFlightGuard guard;
    if (g_active.load(std::memory_order_acquire) && CouldBeRpcPrefixOrFormat(msg) && HandleDirectRpc(msg)) {
        return 0;
    }
    const auto orig = g_origLogDirectRareColorMeta;
    return orig ? orig(ch, sev, rare, color, meta, msg) : 0;
}

bool FormatFallbackVarargsRaw(char* out, size_t cap, const char* fmt, va_list ap, int& neededOut) {
    neededOut = -1;
    if (!out || cap == 0) {
        return false;
    }
    out[0] = '\0';
    if (!fmt || reinterpret_cast<uintptr_t>(fmt) < 0x10000) {
        return false;
    }
    bool ok = false;
    ++Mem::g_guardDepth;
    __try {
        va_list apCopy;
        va_copy(apCopy, ap);
        neededOut = std::vsnprintf(out, cap, fmt, apCopy);
        va_end(apCopy);
        ok = (neededOut >= 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out[0] = '\0';
        neededOut = -1;
        ok = false;
    }
    --Mem::g_guardDepth;
    return ok;
}

int __cdecl hk_LogVarargs(int ch, int sev, const char* fmt, ...) {
    InFlightGuard guard;
    va_list ap;
    va_start(ap, fmt);
    if (g_active.load(std::memory_order_acquire) && CouldBeRpcPrefixOrFormat(fmt) && HandleFormattedRpc(fmt, &ap)) {
        va_end(ap);
        return 0;
    }
    char stackBuf[2048]{};
    int needed = -1;
    const bool ok = FormatFallbackVarargsRaw(stackBuf, sizeof(stackBuf), fmt, ap, needed);
    const auto origDirect0 = g_origLogDirect0;
    if (ok && needed >= static_cast<int>(sizeof(stackBuf))) {
        std::string dynamicBuf(static_cast<size_t>(needed) + 1, '\0');
        int unusedNeeded = 0;
        FormatFallbackVarargsRaw(dynamicBuf.data(), dynamicBuf.size(), fmt, ap, unusedNeeded);
        va_end(ap);
        return origDirect0 ? origDirect0(ch, sev, dynamicBuf.c_str()) : 0;
    }
    va_end(ap);
    return origDirect0 ? origDirect0(ch, sev, stackBuf) : 0;
}

std::vector<uintptr_t> CollectStubCallTargets(uintptr_t fn, uintptr_t modBase, uintptr_t modSize) {
    std::vector<uintptr_t> targets;
    if (fn < modBase || fn >= modBase + modSize) {
        return targets;
    }
    constexpr size_t kStubSpan = 0x60;
    const size_t avail = static_cast<size_t>((modBase + modSize) - fn);
    const size_t readLen = avail < kStubSpan ? avail : kStubSpan;
    uint8_t code[kStubSpan + 16]{};
    size_t copied = 0;
    if (!CopyCodeBytesRaw(fn, code, readLen, copied) || copied == 0) {
        return targets;
    }

    size_t offset = 0;
    while (offset < copied) {
        hde64s hs{};
        const unsigned int len = hde64_disasm(code + offset, &hs);
        if (len == 0 || offset + len > copied || (hs.flags & F_ERROR)) {
            break;
        }
        const uint8_t op = code[offset];
        if ((op == 0xE8 || op == 0xE9) && len == 5) {
            int32_t rel = 0;
            std::memcpy(&rel, code + offset + 1, sizeof(rel));
            const uintptr_t target = fn + offset + 5 + rel;
            if (target >= modBase && target < modBase + modSize) {
                targets.push_back(target);
            }
            if (op == 0xE9) {
                break;
            }
        } else if (op == 0xC3 || op == 0xC2 || op == 0xCC) {
            break;
        }
        offset += len;
    }
    return targets;
}

bool MatchesTier0InternalLogPrologue(uintptr_t candidate, uintptr_t modBase, uintptr_t modSize) {
    if (!HasValidX64Prologue(candidate, modBase, modSize)) {
        return false;
    }
    // Verified on tier0.dll build 6913 (0x180127D50): saves (r9, r8d, edx) and pushes non-volatile regs.
    static constexpr uint8_t kExpectedPrefix[] = {
        0x4C, 0x89, 0x4C, 0x24, 0x20, // mov [rsp+20h], r9
        0x44, 0x89, 0x44, 0x24, 0x18, // mov [rsp+18h], r8d
        0x89, 0x54, 0x24, 0x10,       // mov [rsp+10h], edx
        0x55, 0x53, 0x56, 0x57,       // push rbp, rbx, rsi, rdi
        0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57, // push r12..r15
        0x48, 0x81, 0xEC              // sub rsp, imm32
    };
    uint8_t bytes[sizeof(kExpectedPrefix)]{};
    size_t copied = 0;
    if (!CopyCodeBytesRaw(candidate, bytes, sizeof(bytes), copied) || copied < sizeof(kExpectedPrefix)) {
        return false;
    }
    return std::memcmp(bytes, kExpectedPrefix, sizeof(kExpectedPrefix)) == 0;
}

void* TryResolveSharedInternalLog(HMODULE tier0, uintptr_t modBase, uintptr_t modSize) {
    const auto fnLog = reinterpret_cast<uintptr_t>(GetProcAddress(tier0, "LoggingSystem_Log"));
    const auto fnDirect = reinterpret_cast<uintptr_t>(GetProcAddress(tier0, "LoggingSystem_LogDirect"));
    if (!fnLog || !fnDirect) {
        return nullptr;
    }
    const auto targetsLog = CollectStubCallTargets(fnLog, modBase, modSize);
    const auto targetsDirect = CollectStubCallTargets(fnDirect, modBase, modSize);
    if (targetsDirect.size() != 1) {
        return nullptr;
    }
    const uintptr_t candidate = targetsDirect[0];
    for (uintptr_t t : targetsLog) {
        if (t == candidate) {
            if (!MatchesTier0InternalLogPrologue(candidate, modBase, modSize)) {
                Log::Warn("[panorama_ui] tier0 internal logger prologue mismatch; falling back to export hooks\n");
                return nullptr;
            }
            return reinterpret_cast<void*>(candidate);
        }
    }
    return nullptr;
}

bool InstallDetour(void* target, void* detour, void* origOut) {
    if (!target) {
        return false;
    }
    const MH_STATUS c = MH_CreateHook(target, detour, reinterpret_cast<void**>(origOut));
    if (c != MH_OK) {
        return false;
    }
    const MH_STATUS e = MH_EnableHook(target);
    if (e != MH_OK) {
        MH_RemoveHook(target);
        return false;
    }
    g_hookTargets.push_back(target);
    return true;
}

bool InstallTier0Hooks() {
    uintptr_t tierBase = 0;
    uintptr_t tierSize = 0;
    if (!GetModuleBounds("tier0.dll", tierBase, tierSize)) {
        Log::Warn("[panorama_ui] tier0.dll unavailable\n");
        return false;
    }
    HMODULE tier0 = reinterpret_cast<HMODULE>(tierBase);

    if (void* sharedInternal = TryResolveSharedInternalLog(tier0, tierBase, tierSize)) {
        if (InstallDetour(sharedInternal, reinterpret_cast<void*>(&hk_InternalLog), &g_origInternalLog)) {
            Log::Print("[panorama_ui] Hooked tier0 shared internal logger @ 0x%llX\n",
                       static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(sharedInternal)));
            return true;
        }
    }

    struct ExportHook {
        const char* name;
        void* detour;
        void* origPtr;
        bool required;
    };
    const ExportHook hooks[] = {
        {"LoggingSystem_LogDirect", reinterpret_cast<void*>(&hk_LogDirect0), &g_origLogDirect0, true},
        {"?LoggingSystem_LogDirect@@YA?AW4LoggingResponse_t@@HW4LoggingSeverity_t@@VColor@@PEBD@Z",
         reinterpret_cast<void*>(&hk_LogDirectColor), &g_origLogDirectColor, false},
        {"?LoggingSystem_LogDirect@@YA?AW4LoggingResponse_t@@HW4LoggingSeverity_t@@PEBULoggingMetaData_t@@PEBD@Z",
         reinterpret_cast<void*>(&hk_LogDirectMeta), &g_origLogDirectMeta, false},
        {"?LoggingSystem_LogDirect@@YA?AW4LoggingResponse_t@@HW4LoggingSeverity_t@@VColor@@PEBULoggingMetaData_t@@PEBD@Z",
         reinterpret_cast<void*>(&hk_LogDirectColorMeta), &g_origLogDirectColorMeta, false},
        {"?LoggingSystem_LogDirect@@YA?AW4LoggingResponse_t@@HW4LoggingSeverity_t@@AEBULoggingRareOptions_t@@PEBD@Z",
         reinterpret_cast<void*>(&hk_LogDirectRare), &g_origLogDirectRare, false},
        {"?LoggingSystem_LogDirect@@YA?AW4LoggingResponse_t@@HW4LoggingSeverity_t@@AEBULoggingRareOptions_t@@VColor@@PEBD@Z",
         reinterpret_cast<void*>(&hk_LogDirectRareColor), &g_origLogDirectRareColor, false},
        {"?LoggingSystem_LogDirect@@YA?AW4LoggingResponse_t@@HW4LoggingSeverity_t@@AEBULoggingRareOptions_t@@PEBULoggingMetaData_t@@PEBD@Z",
         reinterpret_cast<void*>(&hk_LogDirectRareMeta), &g_origLogDirectRareMeta, false},
        {"?LoggingSystem_LogDirect@@YA?AW4LoggingResponse_t@@HW4LoggingSeverity_t@@AEBULoggingRareOptions_t@@VColor@@PEBULoggingMetaData_t@@PEBD@Z",
         reinterpret_cast<void*>(&hk_LogDirectRareColorMeta), &g_origLogDirectRareColorMeta, false},
        {"LoggingSystem_Log", reinterpret_cast<void*>(&hk_LogVarargs), &g_origLogVarargs, true},
    };

    for (const auto& h : hooks) {
        void* addr = reinterpret_cast<void*>(GetProcAddress(tier0, h.name));
        if (!addr) {
            if (h.required) {
                Log::Warn("[panorama_ui] Required tier0 export missing: %s\n", h.name);
                return false;
            }
            continue;
        }
        if (!InstallDetour(addr, h.detour, h.origPtr)) {
            Log::Warn("[panorama_ui] Failed to hook tier0 export: %s\n", h.name);
            return false;
        }
    }
    Log::Print("[panorama_ui] Hooked tier0 LoggingSystem exports (fallback mode)\n");
    return true;
}

void CleanupAllHooks() {
    if (g_hookTargets.empty()) {
        return;
    }
    for (void* t : g_hookTargets) {
        MH_DisableHook(t);
    }
    while (g_inFlight.load(std::memory_order_acquire) > 0) {
        Sleep(1);
    }
    Sleep(20);
    for (void* t : g_hookTargets) {
        MH_RemoveHook(t);
    }
    g_hookTargets.clear();
    g_origFrame = nullptr;
    g_origInternalLog = nullptr;
    g_origLogDirect0 = nullptr;
    g_origLogDirectColor = nullptr;
    g_origLogDirectMeta = nullptr;
    g_origLogDirectColorMeta = nullptr;
    g_origLogDirectRare = nullptr;
    g_origLogDirectRareColor = nullptr;
    g_origLogDirectRareMeta = nullptr;
    g_origLogDirectRareColorMeta = nullptr;
    g_origLogVarargs = nullptr;
}

bool IsGameForegroundWindow() {
    HWND fg = GetForegroundWindow();
    if (!fg) {
        return false;
    }
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    return pid == GetCurrentProcessId();
}

void ScanUiPanels(uintptr_t& dashboardOut,
                  uintptr_t& dashUiRootOut,
                  uintptr_t& hudOut,
                  uintptr_t& hudUiRootOut) {
    dashboardOut = 0;
    dashUiRootOut = 0;
    hudOut = 0;
    hudUiRootOut = 0;
    const auto engine = reinterpret_cast<uintptr_t>(g_engine);
    const int count = Mem::Read<int>(engine + kTableCountOffset);
    const uint32_t rawCap = Mem::Read<uint32_t>(engine + kTableCapacityOffset);
    const int capacity = static_cast<int>(rawCap & 0x7FFFFFFFu);
    const uintptr_t data = Mem::Read<uintptr_t>(engine + kTableDataOffset);
    if (!data || capacity <= 0 || capacity > (1 << 21) || count < 0 || count > capacity) {
        return;
    }
    for (int i = 0; i < capacity; ++i) {
        const uintptr_t panel = Mem::Read<uintptr_t>(data + static_cast<uintptr_t>(i) * kEntrySize + kEntryPanelOffset);
        if (!IsPanel(panel)) {
            continue;
        }
        if (!dashboardOut && IdEqualsRaw(panel, kDashboardPanelId, sizeof(kDashboardPanelId) - 1)) {
            dashboardOut = panel;
        } else if (!dashUiRootOut && IdEqualsRaw(panel, kDashUiRootPanelId, sizeof(kDashUiRootPanelId) - 1)) {
            dashUiRootOut = panel;
        } else if (!hudOut && IdEqualsRaw(panel, kHudPanelId, sizeof(kHudPanelId) - 1)) {
            hudOut = panel;
        } else if (!hudUiRootOut && IdEqualsRaw(panel, kHudUiRootPanelId, sizeof(kHudUiRootPanelId) - 1)) {
            hudUiRootOut = panel;
        }
        if (dashboardOut && dashUiRootOut && hudOut && hudUiRootOut) {
            break;
        }
    }
}

// Escape JS line separators in one pass. Count the wrapper and expansion
// against the script limit, even for a snapshot full of non-ASCII text.
std::string BuildSnapshotScript(std::string_view json) {
    constexpr std::string_view prefix =
        "(function(s){var p=$.GetContextPanel();var fn=(p&&p.__skinmod_update)||"
        "(typeof __skinmod_update===\"function\"?__skinmod_update:"
        "(typeof window!==\"undefined\"?window.__skinmod_update:null));"
        "if(fn)fn(s);})(";
    constexpr std::string_view suffix = ");";
    constexpr size_t budget = kMaxScriptBytes - prefix.size() - suffix.size();
    if (json.empty() || json.size() > budget) {
        return {};
    }
    std::string script(prefix);
    script.reserve(prefix.size() + json.size() + suffix.size());
    size_t remaining = budget - json.size();
    size_t start = 0;
    for (size_t i = 0; i + 2 < json.size(); ++i) {
        if (json[i] != '\xE2' || json[i + 1] != '\x80' ||
            (json[i + 2] != '\xA8' && json[i + 2] != '\xA9')) {
            continue;
        }
        if (remaining < 3) {
            return {};
        }
        remaining -= 3;
        script.append(json.substr(start, i - start));
        script += json[i + 2] == '\xA8' ? "\\u2028" : "\\u2029";
        i += 2;
        start = i + 1;
    }
    script.append(json.substr(start));
    script.append(suffix);
    return script;
}

void PushSnapshotIfDue(void* hudPanel, void* dashboardPanel, uint64_t now) {
    if (!hudPanel && !dashboardPanel) {
        return;
    }
    SkinCatalog::PollServers(now);
    const uint64_t rev = SkinCatalog::Revision();
    if (!g_forcePush && (rev == g_lastPushedRev || (now - g_lastPushMs) < kPushIntervalMs)) {
        return;
    }

    const std::string script = BuildSnapshotScript(SkinCatalog::SnapshotJson());
    if (script.empty()) {
        Log::Warn("[panorama_ui] Skipping empty snapshot or script over 1 MiB\n");
        g_lastPushMs = now;
        g_lastPushedRev = rev;
        g_forcePush = false;
        return;
    }

    if (hudPanel) {
        CallRunScriptRaw(g_engine, hudPanel, script.c_str());
    }
    if (dashboardPanel) {
        CallRunScriptRaw(g_engine, dashboardPanel, script.c_str());
    }
    g_lastPushMs = now;
    g_lastPushedRev = rev;
    g_forcePush = false;
}

void DrainRpcQueue() {
    std::vector<std::string> batch;
    {
        std::lock_guard lock(g_rpcMutex);
        if (g_rpcQueue.empty()) {
            return;
        }
        batch.swap(g_rpcQueue);
    }
    for (const std::string& rawJson : batch) {
        const auto res = UiController::DispatchJson(rawJson, g_actions);
        if (!res.ok) {
            Log::Warn("[panorama_ui] Rejected RPC: %s\n", res.error.c_str());
        }
    }
}

bool UpdateToggleKeyEdge(bool foreground, bool keyDown, bool& wasDown) {
    if (!foreground) {
        wasDown = false;
        return false;
    }
    const bool triggered = keyDown && !wasDown;
    wasDown = keyDown;
    return triggered;
}

void ProcessUiFrame() {
    const uint64_t now = GetTickCount64();

    // 1. Always drain queued RPC commands even while roots transition.
    DrainRpcQueue();

    // 2. Verify cached CitadelHudRoot (active in Hideout/Match) and CitadelDashboardRoot handles.
    bool dashValid = IsPanel(g_cachedDashboard) &&
                     IdEqualsRaw(g_cachedDashboard, kDashboardPanelId, sizeof(kDashboardPanelId) - 1);
    if (!dashValid) {
        g_cachedDashboard = 0;
    }
    bool dashRootValid = IsPanel(g_cachedDashUiRoot) &&
                         IdEqualsRaw(g_cachedDashUiRoot, kDashUiRootPanelId, sizeof(kDashUiRootPanelId) - 1);
    if (!dashRootValid) {
        g_cachedDashUiRoot = 0;
    }
    bool hudValid = IsPanel(g_cachedHud) &&
                    IdEqualsRaw(g_cachedHud, kHudPanelId, sizeof(kHudPanelId) - 1);
    if (!hudValid) {
        g_cachedHud = 0;
    }
    bool hudRootValid = IsPanel(g_cachedHudUiRoot) &&
                        IdEqualsRaw(g_cachedHudUiRoot, kHudUiRootPanelId, sizeof(kHudUiRootPanelId) - 1);
    if (!hudRootValid) {
        g_cachedHudUiRoot = 0;
    }

    if (!dashValid || !dashRootValid || !hudValid || !hudRootValid) {
        if (now - g_lastScanMs >= kPanelScanIntervalMs) {
            g_lastScanMs = now;
            ScanUiPanels(g_cachedDashboard, g_cachedDashUiRoot, g_cachedHud, g_cachedHudUiRoot);
            dashValid = g_cachedDashboard != 0;
            dashRootValid = g_cachedDashUiRoot != 0;
            hudValid = g_cachedHud != 0;
            hudRootValid = g_cachedHudUiRoot != 0;
        }
    }

    // 3. Inject UI bundle into CitadelHudRoot (Hideout/Match/EscapeMenu) and CitadelDashboardRoot.
    const bool needHudInject = hudValid && !hudRootValid && (now - g_lastInjectHudMs >= kInjectCooldownMs);
    const bool needDashInject = dashValid && !dashRootValid && (now - g_lastInjectDashMs >= kInjectCooldownMs);
    if (needHudInject || needDashInject) {
        const std::string bundle = UiBundle::Script();
        bool injectedAny = false;
        if (needHudInject) {
            g_lastInjectHudMs = now;
            if (CallRunScriptRaw(g_engine, reinterpret_cast<void*>(g_cachedHud), bundle.c_str())) {
                injectedAny = true;
            }
        }
        if (needDashInject) {
            g_lastInjectDashMs = now;
            if (CallRunScriptRaw(g_engine, reinterpret_cast<void*>(g_cachedDashboard), bundle.c_str())) {
                injectedAny = true;
            }
        }
        if (injectedAny) {
            ScanUiPanels(g_cachedDashboard, g_cachedDashUiRoot, g_cachedHud, g_cachedHudUiRoot);
            dashValid = g_cachedDashboard != 0;
            dashRootValid = g_cachedDashUiRoot != 0;
            hudValid = g_cachedHud != 0;
            hudRootValid = g_cachedHudUiRoot != 0;
            if (needHudInject && hudRootValid) {
                Log::Print("[panorama_ui] Mounted UI on CitadelHudRoot (0x%llX)\n",
                           static_cast<unsigned long long>(g_cachedHud));
            }
            if (needDashInject && dashRootValid) {
                Log::Print("[panorama_ui] Mounted UI on CitadelDashboardRoot (0x%llX)\n",
                           static_cast<unsigned long long>(g_cachedDashboard));
            }
        }
    }

    // A second host can finish mounting after the first has already received
    // this revision. A replacement panel also needs its own initial snapshot.
    const std::array panelState{g_cachedHud, g_cachedHudUiRoot, g_cachedDashboard, g_cachedDashUiRoot};
    if (g_lastPanelState != panelState) {
        Log::Print("[panorama_ui] HUD host=%d mounted=%d, dashboard host=%d mounted=%d\n",
                   hudValid, hudRootValid, dashValid, dashRootValid);
        g_lastPanelState = panelState;
        g_forcePush = true;
    }
    if (!dashValid && !hudValid) {
        return;
    }

    // 4. Check hotkey (rising edge only while foreground belongs to this PID) and RequestToggle().
    const int vk = g_toggleVk.load(std::memory_order_relaxed);
    bool shouldToggle = g_toggleRequested.exchange(false, std::memory_order_acq_rel);
    const bool foreground = (vk > 0 && vk < 256) && IsGameForegroundWindow();
    const bool down = foreground && ((GetAsyncKeyState(vk) & 0x8000) != 0);
    if (UpdateToggleKeyEdge(foreground, down, g_toggleKeyWasDown)) {
        shouldToggle = true;
    }

    if (shouldToggle) {
        // In Hideout and Matches, CitadelHudRoot is the live visible Panorama root owning #EscapeMenu.
        // Fall back to CitadelDashboardRoot when CitadelHudRoot is not present (pre-Hideout dashboard).
        void* targetHost = nullptr;
        const char* targetName = nullptr;
        if (hudValid && hudRootValid) {
            targetHost = reinterpret_cast<void*>(g_cachedHud);
            targetName = kHudPanelId;
        } else if (dashValid && dashRootValid) {
            targetHost = reinterpret_cast<void*>(g_cachedDashboard);
            targetName = kDashboardPanelId;
        }
        if (targetHost) {
            static constexpr char kToggleScript[] =
                "(function(){var p=$.GetContextPanel();var fn=(p&&p.__skinmod_toggle)||"
                "(typeof __skinmod_toggle===\"function\"?__skinmod_toggle:"
                "(typeof window!==\"undefined\"?window.__skinmod_toggle:null));"
                "if(fn)fn();})();";
            Log::Print("[panorama_ui] Toggle -> %s\n", targetName);
            CallRunScriptRaw(g_engine, targetHost, kToggleScript);
        }
    }

    // 5. Push catalog/runtime state snapshot to all mounted roots (throttled <= 10 Hz).
    PushSnapshotIfDue(
        (hudValid && hudRootValid) ? reinterpret_cast<void*>(g_cachedHud) : nullptr,
        (dashValid && dashRootValid) ? reinterpret_cast<void*>(g_cachedDashboard) : nullptr,
        now);
}

void __fastcall hk_RunFrame(void* engine) {
    InFlightGuard guard;
    if (g_origFrame) {
        g_origFrame(engine);
    }
    if (engine == g_engine && g_active.load(std::memory_order_acquire)) {
        ProcessUiFrame();
    }
}

} // namespace

bool Init(int toggleVirtualKey) {
    std::lock_guard lock(g_lifecycleMutex);
    if (g_active.load(std::memory_order_acquire)) {
        if (toggleVirtualKey > 0 && toggleVirtualKey < 256) {
            g_toggleVk.store(toggleVirtualKey, std::memory_order_relaxed);
        }
        return true;
    }

    g_toggleVk.store((toggleVirtualKey > 0 && toggleVirtualKey < 256) ? toggleVirtualKey : VK_F6,
                     std::memory_order_relaxed);
    g_toggleRequested.store(false, std::memory_order_relaxed);

    if (!GetModuleBounds("panorama.dll", g_panoramaBase, g_panoramaSize)) {
        Log::Warn("[panorama_ui] panorama.dll unavailable\n");
        return false;
    }

    HMODULE panoramaMod = reinterpret_cast<HMODULE>(g_panoramaBase);
    auto create = reinterpret_cast<CreateInterfaceFn>(GetProcAddress(panoramaMod, "CreateInterface"));
    void* iface = CallCreateInterface(create, "PanoramaUIEngine001");
    if (!iface) {
        Log::Warn("[panorama_ui] PanoramaUIEngine001 unavailable\n");
        return false;
    }

    // Locate AccessUIEngine (`mov rax, [rcx+disp8]; ret`) in PanoramaUIEngine001 vtable.
    const uintptr_t ifaceVt = Mem::Read<uintptr_t>(reinterpret_cast<uintptr_t>(iface));
    int engineOffset = -1;
    for (int slot = 8; slot < 24 && engineOffset < 0; ++slot) {
        const uintptr_t fn = Mem::Read<uintptr_t>(ifaceVt + static_cast<uintptr_t>(slot) * 8);
        if (InPanoramaModule(fn) &&
            Mem::Read<uint8_t>(fn) == 0x48 &&
            Mem::Read<uint8_t>(fn + 1) == 0x8B &&
            Mem::Read<uint8_t>(fn + 2) == 0x41 &&
            Mem::Read<uint8_t>(fn + 4) == 0xC3) {
            engineOffset = Mem::Read<uint8_t>(fn + 3);
        }
    }
    if (engineOffset < 0) {
        Log::Warn("[panorama_ui] CUIEngine accessor unavailable\n");
        return false;
    }

    g_engine = Mem::Read<void*>(reinterpret_cast<uintptr_t>(iface) + static_cast<uintptr_t>(engineOffset));
    if (!g_engine) {
        Log::Warn("[panorama_ui] CUIEngine pointer null\n");
        return false;
    }

    const uintptr_t engineVt = Mem::Read<uintptr_t>(reinterpret_cast<uintptr_t>(g_engine));
    const int frameSlot = FindVtableSlotByString(engineVt, "CUIEngine::RunFrame", 0x100);
    const int scriptSlot = FindVtableSlotByString(engineVt, "CUIEngine::RunScript (compile+run)", 0x180);
    if (frameSlot < 0 || scriptSlot < 0) {
        Log::Warn("[panorama_ui] CUIEngine::RunFrame/RunScript vtable layout unavailable\n");
        g_engine = nullptr;
        return false;
    }

    void* frameTarget = reinterpret_cast<void*>(Mem::Read<uintptr_t>(engineVt + static_cast<uintptr_t>(frameSlot) * 8));
    g_runScript = reinterpret_cast<RunScriptFn>(Mem::Read<uintptr_t>(engineVt + static_cast<uintptr_t>(scriptSlot) * 8));
    if (!frameTarget || !g_runScript ||
        !HasValidX64Prologue(reinterpret_cast<uintptr_t>(frameTarget), g_panoramaBase, g_panoramaSize) ||
        !HasValidX64Prologue(reinterpret_cast<uintptr_t>(g_runScript), g_panoramaBase, g_panoramaSize)) {
        Log::Warn("[panorama_ui] CUIEngine::RunFrame/RunScript prologue validation failed\n");
        g_engine = nullptr;
        g_runScript = nullptr;
        return false;
    }

    const MH_STATUS mhInit = MH_Initialize();
    if (mhInit != MH_OK && mhInit != MH_ERROR_ALREADY_INITIALIZED) {
        Log::Warn("[panorama_ui] MH_Initialize failed: %d\n", static_cast<int>(mhInit));
        g_engine = nullptr;
        g_runScript = nullptr;
        return false;
    }

    g_actions = UiController::DefaultActions();
    g_cachedDashboard = 0;
    g_cachedDashUiRoot = 0;
    g_cachedHud = 0;
    g_cachedHudUiRoot = 0;
    g_lastScanMs = 0;
    g_lastInjectDashMs = 0;
    g_lastInjectHudMs = 0;
    g_lastPushMs = 0;
    g_lastPushedRev = 0;
    g_forcePush = false;
    g_toggleKeyWasDown = false;
    g_lastPanelState.reset();

    if (!InstallTier0Hooks() ||
        !InstallDetour(frameTarget, reinterpret_cast<void*>(&hk_RunFrame), &g_origFrame)) {
        CleanupAllHooks();
        g_engine = nullptr;
        g_runScript = nullptr;
        Log::Warn("[panorama_ui] Hook installation failed\n");
        return false;
    }

    g_active.store(true, std::memory_order_release);
    Log::Print("[panorama_ui] CUIEngine 0x%llX, RunFrame slot %d, RunScript slot %d, hotkey 0x%X\n",
               static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(g_engine)),
               frameSlot,
               scriptSlot,
               g_toggleVk.load(std::memory_order_relaxed));
    return true;
}

void RequestToggle() {
    if (g_active.load(std::memory_order_acquire)) {
        g_toggleRequested.store(true, std::memory_order_release);
    }
}

void Shutdown() {
    std::lock_guard lock(g_lifecycleMutex);
    g_active.store(false, std::memory_order_release);
    g_toggleRequested.store(false, std::memory_order_relaxed);
    CleanupAllHooks();

    {
        std::lock_guard rpcLock(g_rpcMutex);
        g_rpcQueue.clear();
    }
    g_actions = {};
    g_engine = nullptr;
    g_runScript = nullptr;
    g_panoramaBase = 0;
    g_panoramaSize = 0;
    g_cachedDashboard = 0;
    g_cachedDashUiRoot = 0;
    g_cachedHud = 0;
    g_cachedHudUiRoot = 0;
    g_lastScanMs = 0;
    g_lastInjectDashMs = 0;
    g_lastInjectHudMs = 0;
    g_lastPushMs = 0;
    g_lastPushedRev = 0;
    g_forcePush = false;
    g_toggleKeyWasDown = false;
}

namespace Detail {

std::string BuildSnapshotScriptForTest(const std::string& json) {
    return BuildSnapshotScript(json);
}

bool TryExtractDirectRpcForTest(const char* text, std::string& out) {
    out.clear();
    char buf[kMaxRpcPayload + 2]{};
    size_t len = 0;
    if (!CopyPrefixedPayloadRaw(text, buf, sizeof(buf), len)) {
        return false;
    }
    out.assign(buf, len);
    return true;
}

bool TryExtractFormattedRpcForTest(std::string& out, const char* fmt, ...) {
    out.clear();
    char buf[kMaxRpcPayload + kRpcPrefixLen + 2]{};
    size_t len = 0;
    bool isRpc = false;
    va_list ap;
    va_start(ap, fmt);
    ExtractVaFirstStringRaw(fmt, &ap, buf, sizeof(buf), len, isRpc);
    va_end(ap);
    if (!isRpc) {
        return false;
    }
    out.assign(buf, len);
    return true;
}

bool StepToggleHotkeyForTest(bool foreground, bool keyDown, bool& wasDown) {
    return UpdateToggleKeyEdge(foreground, keyDown, wasDown);
}

} // namespace Detail

} // namespace PanoramaBridge
