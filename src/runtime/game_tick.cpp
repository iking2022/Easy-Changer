#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "runtime/game_tick.h"
#include "runtime/runtime.h"
#include "core/log.h"
#include "core/memory.h"
#include "sdk/iface.h"
#include "minhook.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace GameTick {
namespace {

constexpr ptrdiff_t kEntitySystemFromResourceOffset = 0x58; // CGameResourceService -> CGameEntitySystem*
constexpr ptrdiff_t kChunkArrayOffset = 0x10;               // CGameEntitySystem: inline m_pIdentityChunks[64]
constexpr ptrdiff_t kIdentityStride = 0x70;                 // sizeof(CEntityIdentity)
constexpr int kMaxChunks = 64;
constexpr int kSlotsPerChunk = 512;
constexpr uint64_t kTickIntervalMs = 100;                   // 10 Hz model/sky refresh

// Verified on Deadlock build 6913 client.dll (match 0x1994480, function start +8 at 0x1994488):
// straddles previous function tail (85 D2 0F 85 ...) and CreateMove prologue (48 8B C4 44 88 40 18).
constexpr const char* kCreateMovePattern = "85 D2 0F 85 ? ? ? ? 48 8B C4 44 88 40 18";

using CreateMoveFn = void(__fastcall*)(void* input, uint32_t slot, bool active);

CreateMoveFn s_createMoveOrig = nullptr;
void* s_createMoveTarget = nullptr;
void* s_resourceService = nullptr;
std::atomic<bool> s_hooked{false};
std::atomic<uint32_t> s_inFlight{0};
std::atomic<uint64_t> s_lastTickMs{0};

struct InFlightGuard {
    InFlightGuard() { s_inFlight.fetch_add(1, std::memory_order_acquire); }
    ~InFlightGuard() { s_inFlight.fetch_sub(1, std::memory_order_release); }
    InFlightGuard(const InFlightGuard&) = delete;
    InFlightGuard& operator=(const InFlightGuard&) = delete;
};

// Minimal read-only CreateMove detour: never reads or modifies CUserCmd or view angles.
void __fastcall Hook_CreateMove(void* input, uint32_t slot, bool active) {
    InFlightGuard guard;
    if (s_createMoveOrig) {
        s_createMoveOrig(input, slot, active);
    }

    if (!s_hooked.load(std::memory_order_acquire) || !s_resourceService) {
        return;
    }

    const uint64_t now = GetTickCount64();
    uint64_t prev = s_lastTickMs.load(std::memory_order_relaxed);
    if (now - prev < kTickIntervalMs ||
        !s_lastTickMs.compare_exchange_strong(prev, now, std::memory_order_relaxed)) {
        return;
    }

    const uintptr_t entitySystem = Mem::Read<uintptr_t>(
        reinterpret_cast<uintptr_t>(s_resourceService) + kEntitySystemFromResourceOffset);
    if (!entitySystem) {
        return;
    }

    std::vector<uintptr_t> pawns;
    std::vector<uintptr_t> skies;
    CollectEntities(entitySystem, pawns, skies);

    if (!pawns.empty()) {
        SkinRuntime::UpdateModels(pawns);
    }
    SkinRuntime::UpdateSkies(skies);
}

} // namespace

void CollectEntities(uintptr_t entitySystem,
                     std::vector<uintptr_t>& pawns,
                     std::vector<uintptr_t>& skies) {
    pawns.clear();
    skies.clear();
    if (!entitySystem) {
        return;
    }

    const uintptr_t chunkArray = entitySystem + kChunkArrayOffset;
    for (int chunk = 0; chunk < kMaxChunks; ++chunk) {
        const uintptr_t chunkPtr = Mem::Read<uintptr_t>(chunkArray + static_cast<uintptr_t>(chunk) * 8);
        if (!chunkPtr) {
            continue;
        }
        for (int slot = 0; slot < kSlotsPerChunk; ++slot) {
            const uintptr_t identity = chunkPtr + static_cast<uintptr_t>(slot) * kIdentityStride;
            const uintptr_t entity = Mem::Read<uintptr_t>(identity);
            if (!entity) {
                continue;
            }
            // CEntityIdentity+0x08 -> binding wrapper -> +0x08 SchemaClassInfoData -> +0x08 class name
            const uintptr_t schemaClass = Mem::Read<uintptr_t>(identity + 0x08);
            if (!schemaClass) {
                continue;
            }
            const uintptr_t classInfo = Mem::Read<uintptr_t>(schemaClass + 0x08);
            if (!classInfo) {
                continue;
            }
            const uintptr_t namePtr = Mem::Read<uintptr_t>(classInfo + 0x08);
            if (!namePtr) {
                continue;
            }
            const std::string cls = Mem::ReadString(namePtr, 64);
            if (cls == "C_CitadelPlayerPawn" || cls == "CCitadelPlayerPawn") {
                pawns.push_back(entity);
            } else if (cls == "C_EnvSky") {
                skies.push_back(entity);
            }
        }
    }
}

bool Init() {
    if (s_hooked.load()) {
        return true;
    }

    void* rs = Iface::Create("engine2.dll", "GameResourceServiceClientV001");
    if (!rs) {
        Log::Warn("[game_tick] GameResourceServiceClientV001 unavailable\n");
        return false;
    }

    const uintptr_t cmMatch = Mem::FindPattern("client.dll", kCreateMovePattern);
    if (!cmMatch) {
        Log::Warn("[game_tick] CreateMove pattern not found in client.dll\n");
        return false;
    }
    const uintptr_t cmAddr = cmMatch + 8;

    const MH_STATUS mhInit = MH_Initialize();
    if (mhInit != MH_OK && mhInit != MH_ERROR_ALREADY_INITIALIZED) {
        Log::Warn("[game_tick] MH_Initialize failed: %d\n", static_cast<int>(mhInit));
        return false;
    }

    void* target = reinterpret_cast<void*>(cmAddr);
    if (MH_CreateHook(target, reinterpret_cast<void*>(Hook_CreateMove),
                      reinterpret_cast<void**>(&s_createMoveOrig)) != MH_OK) {
        Log::Warn("[game_tick] MH_CreateHook failed for CreateMove @ 0x%llX\n",
                  static_cast<unsigned long long>(cmAddr));
        s_createMoveOrig = nullptr;
        return false;
    }

    if (MH_EnableHook(target) != MH_OK) {
        Log::Warn("[game_tick] MH_EnableHook failed for CreateMove @ 0x%llX\n",
                  static_cast<unsigned long long>(cmAddr));
        MH_RemoveHook(target);
        s_createMoveOrig = nullptr;
        return false;
    }

    s_resourceService = rs;
    s_createMoveTarget = target;
    s_lastTickMs.store(0, std::memory_order_relaxed);
    s_hooked.store(true, std::memory_order_release);
    Log::Print("[game_tick] CreateMove hooked @ 0x%llX (read-only 10 Hz tick)\n",
               static_cast<unsigned long long>(cmAddr));
    return true;
}

void Shutdown() {
    if (!s_hooked.exchange(false, std::memory_order_acq_rel)) {
        return;
    }
    if (s_createMoveTarget) {
        MH_DisableHook(s_createMoveTarget);
    }
    while (s_inFlight.load(std::memory_order_acquire) > 0) {
        Sleep(1);
    }
    if (s_createMoveTarget) {
        MH_RemoveHook(s_createMoveTarget);
    }
    s_createMoveTarget = nullptr;
    s_createMoveOrig = nullptr;
    s_resourceService = nullptr;
    s_lastTickMs.store(0, std::memory_order_relaxed);
}

} // namespace GameTick
