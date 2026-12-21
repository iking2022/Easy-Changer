#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <KnownFolders.h>
#include <ShlObj.h>
#include <objbase.h>

#include "catalog/catalog.h"
#include "catalog/packages.h"
#include "core/log.h"
#include "core/paths.h"
#include "minhook.hpp"
#include "runtime/game_tick.h"
#include "runtime/runtime.h"
#include "sdk/schema.h"
#include "ui/panorama_bridge.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <string>

namespace {

namespace fs = std::filesystem;

constexpr wchar_t kInjectedMutexName[] = L"Local\\deadlock_skinmod_injected";
constexpr ULONGLONG kModuleWaitTimeoutMs = 30000;
constexpr DWORD kStopPollIntervalMs = 100;

HMODULE g_module = nullptr;
HANDLE g_mutex = nullptr;
HANDLE g_stopEvent = nullptr;
PTP_WORK g_work = nullptr;

std::atomic<bool> g_attached{false};
std::atomic<bool> g_shutdownDone{false};
std::atomic<bool> g_logInitialized{false};
std::atomic<bool> g_mhInitialized{false};
std::atomic<bool> g_runtimeInitialized{false};
std::atomic<bool> g_catalogInitialized{false};
std::atomic<bool> g_gameTickInitialized{false};
std::atomic<bool> g_panoramaInitialized{false};

bool StopRequested() {
    return g_stopEvent != nullptr && WaitForSingleObject(g_stopEvent, 0) == WAIT_OBJECT_0;
}

std::string PathToUtf8(const fs::path& p) {
    const auto u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

fs::path ResolveLocalAppDataDir() {
    // Prefer kernel32 environment lookup first so normal runs never delay-load
    // Shell/COM DLLs while an explicit FreeLibrary could acquire the loader lock.
    std::wstring buf(MAX_PATH, L'\0');
    for (;;) {
        const DWORD len = GetEnvironmentVariableW(
            L"LOCALAPPDATA", buf.data(), static_cast<DWORD>(buf.size()));
        if (len == 0) {
            break;
        }
        if (len < buf.size()) {
            buf.resize(len);
            if (!buf.empty()) {
                return fs::path(buf);
            }
            break;
        }
        if (buf.size() >= 32768) {
            break;
        }
        buf.resize(len + 1, L'\0');
    }

    PWSTR rawPath = nullptr;
    const HRESULT hr = SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &rawPath);
    if (SUCCEEDED(hr) && rawPath != nullptr) {
        fs::path result(rawPath);
        CoTaskMemFree(rawPath);
        return result;
    }
    if (rawPath != nullptr) {
        CoTaskMemFree(rawPath);
    }
    return {};
}

bool RequiredGameModulesLoaded() {
    return GetModuleHandleW(L"client.dll") != nullptr &&
           GetModuleHandleW(L"resourcesystem.dll") != nullptr &&
           GetModuleHandleW(L"filesystem_stdio.dll") != nullptr &&
           GetModuleHandleW(L"panorama.dll") != nullptr;
}

bool WaitInterruptibleUntil(ULONGLONG deadlineMs, bool (*predicate)()) {
    while (!StopRequested()) {
        if (predicate()) {
            return true;
        }
        const ULONGLONG now = GetTickCount64();
        if (now >= deadlineMs) {
            return false;
        }
        const ULONGLONG remaining = deadlineMs - now;
        const DWORD sliceMs = static_cast<DWORD>(
            remaining < kStopPollIntervalMs ? remaining : kStopPollIntervalMs);
        if (WaitForSingleObject(g_stopEvent, sliceMs) == WAIT_OBJECT_0) {
            return false;
        }
    }
    return false;
}

bool ClientSchemaRegistered() {
    return Schema::Init() &&
           Schema::FieldOffset("client.dll", "C_BaseEntity", "m_pGameSceneNode") >= 0;
}

void RunMainInit() {
    if (StopRequested()) {
        return;
    }

    const fs::path dllDir = Paths::ModuleDir(g_module);
    if (dllDir.empty()) {
        OutputDebugStringW(L"[skinmod] Cannot resolve module directory. Initialization stopped.\n");
        return;
    }
    const fs::path localAppData = ResolveLocalAppDataDir();
    const fs::path fallbackDataDir =
        localAppData.is_absolute() ? (localAppData / L"DeadlockSkinMod") : fs::path{};
    const fs::path dataDir = Paths::ResolveDataDir(dllDir / L"data", fallbackDataDir);
    if (dataDir.empty() || !dataDir.is_absolute()) {
        OutputDebugStringW(L"[skinmod] No writable data directory. Initialization stopped.\n");
        return;
    }

    Log::Init(dataDir / L"skinmod.log");
    g_logInitialized.store(true, std::memory_order_release);
    Log::Print("[dll] skinmod loaded; dllDir=%s dataDir=%s\n",
               PathToUtf8(dllDir).c_str(),
               PathToUtf8(dataDir).c_str());

    if (StopRequested()) {
        return;
    }

    const MH_STATUS mhStatus = MH_Initialize();
    if (mhStatus == MH_OK || mhStatus == MH_ERROR_ALREADY_INITIALIZED) {
        g_mhInitialized.store(true, std::memory_order_release);
    } else {
        Log::Warn("[dll] MH_Initialize failed: %d\n", static_cast<int>(mhStatus));
    }

    SkinPackages::SetExtractorTool(dllDir / L"tools" / L"7z.exe");
    if (StopRequested()) {
        return;
    }

    const ULONGLONG deadline = GetTickCount64() + kModuleWaitTimeoutMs;
    const bool modulesReady = WaitInterruptibleUntil(deadline, RequiredGameModulesLoaded);
    if (StopRequested()) {
        return;
    }
    if (!modulesReady) {
        Log::Warn("[dll] Timed out waiting 30s for game modules; continuing initialization\n");
    }
    if (StopRequested()) {
        return;
    }

    if (modulesReady) {
        if (!WaitInterruptibleUntil(deadline, ClientSchemaRegistered) && !StopRequested()) {
            Log::Warn("[dll] Timed out waiting for client.dll schema registration; continuing\n");
        }
    } else {
        Schema::Init();
    }
    if (StopRequested()) {
        return;
    }

    if (SkinRuntime::Initialize(dataDir / L"resources")) {
        g_runtimeInitialized.store(true, std::memory_order_release);
    } else {
        const SkinRuntime::Status st = SkinRuntime::GetStatus();
        Log::Warn("[dll] SkinRuntime::Initialize failed: %s\n", st.message.c_str());
    }
    if (StopRequested()) {
        return;
    }

    SkinCatalog::Initialize(dllDir / L"assets", dataDir, false);
    g_catalogInitialized.store(true, std::memory_order_release);
    if (StopRequested()) {
        return;
    }

    const bool runtimeReady = SkinRuntime::GetStatus().ready;
    if (runtimeReady && !SkinCatalog::Get().choices.empty()) {
        SkinCatalog::Select(0, {});
        if (StopRequested()) {
            return;
        }
    }

    if (runtimeReady) {
        if (GameTick::Init()) {
            g_gameTickInitialized.store(true, std::memory_order_release);
        } else {
            Log::Warn("[dll] GameTick::Init failed\n");
        }
        if (StopRequested()) {
            return;
        }
    }

    if (PanoramaBridge::Init(SkinCatalog::ToggleKey())) {
        g_panoramaInitialized.store(true, std::memory_order_release);
    } else {
        Log::Warn("[dll] PanoramaBridge::Init failed\n");
    }
}

// Run startup on a Windows threadpool work item instead of CreateThread so explicit
// FreeLibrary under DLL_PROCESS_DETACH can call WaitForThreadpoolWorkCallbacks without
// deadlocking against LdrShutdownThread's loader-lock acquisition.
VOID CALLBACK MainWorkCallback(PTP_CALLBACK_INSTANCE, PVOID, PTP_WORK) {
    RunMainInit();
}

void ShutdownOnDetach(bool processTerminating) {
    if (g_shutdownDone.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    if (!g_attached.load(std::memory_order_acquire)) {
        return;
    }

    if (g_stopEvent != nullptr) {
        SetEvent(g_stopEvent);
    }

    if (!processTerminating) {
        if (g_work != nullptr) {
            WaitForThreadpoolWorkCallbacks(g_work, TRUE);
            CloseThreadpoolWork(g_work);
            g_work = nullptr;
        }

        if (g_panoramaInitialized.exchange(false, std::memory_order_acq_rel)) {
            PanoramaBridge::Shutdown();
        }
        if (g_gameTickInitialized.exchange(false, std::memory_order_acq_rel)) {
            GameTick::Shutdown();
        }
        if (g_catalogInitialized.exchange(false, std::memory_order_acq_rel)) {
            SkinCatalog::Shutdown();
        }
        if (g_runtimeInitialized.exchange(false, std::memory_order_acq_rel)) {
            SkinRuntime::Shutdown();
        }
        if (g_mhInitialized.exchange(false, std::memory_order_acq_rel)) {
            MH_Uninitialize();
        }
        if (g_logInitialized.exchange(false, std::memory_order_acq_rel)) {
            Log::Print("[dll] Clean unload complete\n");
            Log::Shutdown();
        }
    } else {
        // Under ExitProcess (lpReserved != nullptr), the OS has already terminated other
        // threads (which may have held g_logMutex or CRT locks). Never call Log::Print,
        // Log::Shutdown, or join threads/callbacks under loader lock; only close our OS
        // handles and let the kernel close flushed log file handles cleanly on exit.
        SkinCatalog::MarkProcessTerminating();
        SkinRuntime::MarkProcessTerminating();
        g_work = nullptr;
        g_logInitialized.store(false, std::memory_order_release);
    }

    if (g_stopEvent != nullptr) {
        CloseHandle(g_stopEvent);
        g_stopEvent = nullptr;
    }
    if (g_mutex != nullptr) {
        CloseHandle(g_mutex);
        g_mutex = nullptr;
    }
}

} // namespace

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID lpReserved) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hModule);

        HANDLE mutex = CreateMutexW(nullptr, FALSE, kInjectedMutexName);
        if (mutex == nullptr) {
            return FALSE;
        }
        if (GetLastError() == ERROR_ALREADY_EXISTS) {
            CloseHandle(mutex);
            return TRUE;
        }

        HANDLE stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (stopEvent == nullptr) {
            CloseHandle(mutex);
            return FALSE;
        }

        g_module = hModule;
        g_mutex = mutex;
        g_stopEvent = stopEvent;
        g_shutdownDone.store(false, std::memory_order_release);

        PTP_WORK work = CreateThreadpoolWork(MainWorkCallback, nullptr, nullptr);
        if (work == nullptr) {
            g_stopEvent = nullptr;
            g_mutex = nullptr;
            CloseHandle(stopEvent);
            CloseHandle(mutex);
            return FALSE;
        }

        g_work = work;
        g_attached.store(true, std::memory_order_release);
        SubmitThreadpoolWork(work);
        return TRUE;
    }

    if (reason == DLL_PROCESS_DETACH) {
        ShutdownOnDetach(lpReserved != nullptr);
        return TRUE;
    }

    return TRUE;
}
