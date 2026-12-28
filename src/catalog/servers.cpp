#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

#include "catalog/servers.h"
#include "core/log.h"
#include "minhook.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <memory>
#include <mutex>

namespace ServerPicker {
namespace {

// City labels for Valve's GetSDRConfig (appid 1422450), including both relay
// clusters and hosting-only game server datacenters (dsto, fsn, hel, eat).
// Only return codes also present in the current Steam session.
struct Site { const char* code; const char* region; const char* city; };
constexpr Site sites[] = {
    {"ams","EU","Амстердам"}, {"vie","EU","Вена"}, {"dvie","EU","Вена · 2"},
    {"waw","EU","Варшава"}, {"lhr","EU","Лондон"}, {"dlhr","EU","Лондон · 2"},
    {"mad","EU","Мадрид"}, {"par","EU","Париж"}, {"sto","EU","Стокгольм · Киста"},
    {"sto2","EU","Стокгольм · Бромма"}, {"dsto","EU","Стокгольм · 3"},
    {"fsn","EU","Фалькенштайн"}, {"fra","EU","Франкфурт"},
    {"dfra","EU","Франкфурт · 2"}, {"hel","EU","Хельсинки"},
    {"dhel","EU","Хельсинки · 2"},
    {"atl","NA","Атланта"}, {"dfw","NA","Даллас"}, {"lax","NA","Лос-Анджелес"},
    {"sea","NA","Сиэтл"}, {"iad","NA","Стерлинг"}, {"eat","NA","Уэнатчи"},
    {"ord","NA","Чикаго"},
    {"eze","SA","Буэнос-Айрес"}, {"lim","SA","Лима"}, {"gru","SA","Сан-Паулу"},
    {"scl","SA","Сантьяго"}, {"hkg","AS","Гонконг"}, {"bom2","AS","Мумбаи"},
    {"seo","AS","Сеул"}, {"sgp","AS","Сингапур"}, {"tyo","AS","Токио"},
    {"maa2","AS","Ченнаи"}, {"dxb","ME","Дубай"}, {"dfjr","ME","Фуджейра"},
    {"jnb","AF","Йоханнесбург"}, {"gum","OC","Гуам"}, {"syd","OC","Сидней"}
};

uint32_t PopId(std::string_view s) {
    if (s.size() < 3 || s.size() > 4) return 0;
    const uint32_t c0 = static_cast<unsigned char>(s[0]);
    const uint32_t c1 = static_cast<unsigned char>(s[1]);
    const uint32_t c2 = static_cast<unsigned char>(s[2]);
    const uint32_t c3 = s.size() == 4 ? static_cast<unsigned char>(s[3]) : 0u;
    // SteamNetworkingPOPID stores an optional fourth character in the high byte.
    return (c0 << 16) | (c1 << 8) | c2 | (c3 << 24);
}

// Deadlock populates CMsgRegionPingTimesClient by iterating GetPOPList() and
// calling ISteamNetworkingUtils::GetPingToDataCenter(popID, nullptr) (vtable
// slot 8, +0x40). Returning -1 (k_nSteamNetworkingPing_Failed) for unselected
// POPs excludes them from the matchmaking request while passing all selected
// POPs with their real pings — so the Game Coordinator searches across every
// selected server simultaneously without disturbing SDR relay routing.
using GetPingToDataCenterFn = int(__fastcall*)(void* self, uint32_t popId, uint32_t* viaRelay);

struct FilterState {
    std::vector<uint32_t> popIds;
    std::vector<std::string> codes;
};

std::atomic<std::shared_ptr<const FilterState>> g_filter;
std::atomic<GetPingToDataCenterFn> g_origGetPingToDC{nullptr};
std::atomic<unsigned> g_inFlight{0};
std::atomic<bool> g_terminating{false};
std::mutex g_hookMutex;
void* g_hookTarget = nullptr;
HMODULE g_hookModule = nullptr;
thread_local bool g_bypassHook = false;

struct BypassGuard {
    bool prev;
    BypassGuard() : prev(g_bypassHook) { g_bypassHook = true; }
    ~BypassGuard() { g_bypassHook = prev; }
    BypassGuard(const BypassGuard&) = delete;
    BypassGuard& operator=(const BypassGuard&) = delete;
};

int __fastcall HookGetPingToDataCenter(void* self, uint32_t popId, uint32_t* viaRelay) {
    struct InFlightGuard {
        InFlightGuard() { g_inFlight.fetch_add(1, std::memory_order_acquire); }
        ~InFlightGuard() { g_inFlight.fetch_sub(1, std::memory_order_release); }
    } guard;

    const auto orig = g_origGetPingToDC.load(std::memory_order_acquire);
    if (!orig) return -2;

    if (!g_bypassHook) {
        const auto filter = g_filter.load(std::memory_order_acquire);
        if (filter && !filter->popIds.empty()) {
            const bool allowed = std::find(filter->popIds.begin(), filter->popIds.end(), popId) !=
                                 filter->popIds.end();
            if (!allowed) {
                if (viaRelay) *viaRelay = 0;
                return -1;
            }
        }
    }
    return orig(self, popId, viaRelay);
}

bool ReadVtableSlot8(void* utils, void*& outTarget) {
    outTarget = nullptr;
    if (!utils) return false;
    __try {
        void** vtable = *reinterpret_cast<void***>(utils);
        if (!vtable) return false;
        outTarget = vtable[8]; // ISteamNetworkingUtils::GetPingToDataCenter (+0x40)
        return outTarget != nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        outTarget = nullptr;
        return false;
    }
}

bool IsExecutableCodePtr(void* target, HMODULE& outModule) {
    outModule = nullptr;
    if (!target) return false;
    HMODULE mod = nullptr;
    if (!GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(target), &mod) || !mod) {
        return false;
    }
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(target, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) {
        return false;
    }
    const DWORD prot = mbi.Protect & 0xFF;
    const bool exec = prot == PAGE_EXECUTE || prot == PAGE_EXECUTE_READ ||
                      prot == PAGE_EXECUTE_READWRITE || prot == PAGE_EXECUTE_WRITECOPY;
    if (!exec) return false;
    outModule = mod;
    return true;
}

bool EnsureHookLocked(void* utils) {
    void* target = nullptr;
    HMODULE mod = nullptr;
    if (!ReadVtableSlot8(utils, target) || !IsExecutableCodePtr(target, mod)) {
        return false;
    }
    if (g_hookTarget) {
        return g_hookTarget == target;
    }
    const MH_STATUS initStatus = MH_Initialize();
    if (initStatus != MH_OK && initStatus != MH_ERROR_ALREADY_INITIALIZED) {
        Log::Warn("[servers] MH_Initialize failed: %d\n", static_cast<int>(initStatus));
        return false;
    }
    void* orig = nullptr;
    const MH_STATUS createStatus = MH_CreateHook(
        target, reinterpret_cast<void*>(&HookGetPingToDataCenter), &orig);
    if (createStatus != MH_OK || !orig) {
        Log::Warn("[servers] MH_CreateHook(GetPingToDataCenter) failed: %d\n", static_cast<int>(createStatus));
        return false;
    }
    g_origGetPingToDC.store(reinterpret_cast<GetPingToDataCenterFn>(orig), std::memory_order_release);
    const MH_STATUS enableStatus = MH_EnableHook(target);
    if (enableStatus != MH_OK) {
        MH_RemoveHook(target);
        g_origGetPingToDC.store(nullptr, std::memory_order_release);
        Log::Warn("[servers] MH_EnableHook(GetPingToDataCenter) failed: %d\n", static_cast<int>(enableStatus));
        return false;
    }
    g_hookTarget = target;
    g_hookModule = mod;
    Log::Print("[servers] Hooked ISteamNetworkingUtils::GetPingToDataCenter @ 0x%p\n", target);
    return true;
}

// Steamworks flat API, ISteamNetworkingUtils v004. Use the already initialized
// networking library. Never initialize or shut down the game's Steam session.
class SteamBackend final : public Backend {
    static constexpr int ForceRelayCluster = 29;
    static constexpr int GlobalScope = 1;
    static constexpr int StringType = 4;

    struct Api {
        void* utils = nullptr;
        int (*list)(void*, uint32_t*, int) = nullptr;
        int (*pingToDC)(void*, uint32_t, uint32_t*) = nullptr;
        bool (*check)(void*, float) = nullptr;
        int (*get)(void*, int, int, intptr_t, int*, void*, size_t*) = nullptr;
        bool (*set)(void*, int, const char*) = nullptr;
    };

    static Api Connect() {
        Api api;
        auto steam = GetModuleHandleW(L"steam_api64.dll");
        if (!steam) return api;
        auto lib = GetModuleHandleW(L"steamnetworkingsockets.dll");
        using Accessor = void* (*)();
        const auto access = reinterpret_cast<Accessor>(lib
            ? GetProcAddress(lib, "SteamNetworkingUtils_LibV4")
            : GetProcAddress(steam, "SteamAPI_SteamNetworkingUtils_SteamAPI_v004"));
        if (!access) return api;
        api.list = reinterpret_cast<decltype(api.list)>(
            GetProcAddress(steam, "SteamAPI_ISteamNetworkingUtils_GetPOPList"));
        api.pingToDC = reinterpret_cast<decltype(api.pingToDC)>(
            GetProcAddress(steam, "SteamAPI_ISteamNetworkingUtils_GetPingToDataCenter"));
        api.check = reinterpret_cast<decltype(api.check)>(
            GetProcAddress(steam, "SteamAPI_ISteamNetworkingUtils_CheckPingDataUpToDate"));
        api.get = reinterpret_cast<decltype(api.get)>(
            GetProcAddress(steam, "SteamAPI_ISteamNetworkingUtils_GetConfigValue"));
        api.set = reinterpret_cast<decltype(api.set)>(
            GetProcAddress(steam, "SteamAPI_ISteamNetworkingUtils_SetGlobalConfigValueString"));
        if (api.list && api.pingToDC) api.utils = access();
        return api;
    }

    static void ClearForceRelayCluster(const Api& api) {
        if (!api.utils || !api.get || !api.set) return;
        char value[32]{};
        size_t bytes = sizeof(value);
        int type = 0;
        const int rc = api.get(api.utils, ForceRelayCluster, GlobalScope, 0, &type, value, &bytes);
        if ((rc == 1 || rc == 2) && type == StringType && bytes <= sizeof(value) && value[0] != '\0') {
            api.set(api.utils, ForceRelayCluster, "");
        }
    }

public:
    Report Read(bool refresh) override {
        Report result;
        const auto api = Connect();
        if (!api.utils) return result;
        void* target = nullptr;
        HMODULE mod = nullptr;
        result.ready = ReadVtableSlot8(api.utils, target) && IsExecutableCodePtr(target, mod);
        if (!result.ready) return result;

        if (const auto filter = g_filter.load(std::memory_order_acquire)) {
            result.active = filter->codes;
        }
        if (refresh && api.check) result.measuring = !api.check(api.utils, 60.f);

        std::array<uint32_t, 256> ids{};
        const int count = api.list(api.utils, ids.data(), static_cast<int>(ids.size()));
        if (count < 1 || count > static_cast<int>(ids.size())) return result;
        const auto end = ids.begin() + count;

        BypassGuard bypass;
        for (const auto& site : sites) {
            const auto id = PopId(site.code);
            if (!id || std::find(ids.begin(), end, id) == end) continue;
            const int ping = api.pingToDC(api.utils, id, nullptr);
            if (ping == -2) result.measuring = true;
            result.nodes.push_back({site.code, site.region, site.city, ping});
        }
        return result;
    }

    bool Set(const std::vector<std::string>& codes) override {
        const auto api = Connect();
        if (!api.utils) return false;

        ClearForceRelayCluster(api);
        if (codes.empty()) {
            g_filter.store(nullptr, std::memory_order_release);
            Log::Print("[servers] Matchmaking filter cleared (auto)\n");
            return true;
        }

        auto next = std::make_shared<FilterState>();
        next->popIds.reserve(codes.size());
        next->codes.reserve(codes.size());
        std::string joined;
        for (const auto& code : codes) {
            const uint32_t id = PopId(code);
            if (!id) return false;
            if (std::find(next->popIds.begin(), next->popIds.end(), id) != next->popIds.end()) {
                continue;
            }
            next->popIds.push_back(id);
            next->codes.push_back(code);
            if (!joined.empty()) joined.push_back(',');
            joined += code;
        }
        if (next->popIds.empty()) return false;

        std::lock_guard lock(g_hookMutex);
        if (!EnsureHookLocked(api.utils)) {
            return false;
        }
        const size_t count = next->codes.size();
        g_filter.store(std::move(next), std::memory_order_release);
        Log::Print("[servers] Matchmaking pool active (%zu): %s\n", count, joined.c_str());
        return true;
    }
};

bool ParseChoice(std::string_view key, std::vector<std::string_view>& codes) {
    if (key == "auto") return true;
    for (const auto& site : sites) {
        if (key == site.region) return true;
    }

    // At most four characters per Steam POP code plus its separator.
    if (key.size() >= std::size(sites) * 5) return false;
    for (;;) {
        const auto comma = key.find(',');
        const auto code = key.substr(0, comma);
        if (std::none_of(std::begin(sites), std::end(sites),
                         [code](const Site& site) { return code == site.code; }) ||
            std::find(codes.begin(), codes.end(), code) != codes.end()) return false;
        codes.push_back(code);
        if (comma == std::string_view::npos) return true;
        key.remove_prefix(comma + 1);
    }
}

std::vector<std::string> Resolve(const Report& report, const std::string& key, bool waitForPings = false) {
    std::vector<std::string_view> codes;
    if (key == "auto" || !ParseChoice(key, codes)) return {};

    std::vector<std::string> resolved;
    bool hasReachable = false;
    bool hasPending = false;

    auto consider = [&](const Node& node) {
        if (node.ping == -1) return;
        if (node.ping == -2) hasPending = true;
        if (node.ping >= 0) hasReachable = true;
        resolved.push_back(node.code);
    };

    if (codes.empty()) {
        for (const auto& node : report.nodes) {
            if (node.region == key) consider(node);
        }
    } else {
        for (const auto code : codes) {
            const auto it = std::find_if(report.nodes.begin(), report.nodes.end(),
                                         [code](const Node& node) { return node.code == code; });
            if (it != report.nodes.end()) consider(*it);
        }
    }

    // On startup wait while any selected server is still being measured so the
    // applied pool reflects every reachable datacenter. The final poll applies
    // what is available as long as at least one selected server responded.
    if (waitForPings && hasPending) return {};
    if (!hasReachable) return {};
    return resolved;
}

} // namespace

Backend& Steam() {
    static SteamBackend instance;
    return instance;
}

void MarkProcessTerminating() {
    g_terminating.store(true, std::memory_order_release);
}

void Shutdown() {
    g_filter.store(nullptr, std::memory_order_release);
    if (g_terminating.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard lock(g_hookMutex);
    if (g_hookTarget) {
        HMODULE currentMod = nullptr;
        const bool stillLoaded = GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(g_hookTarget), &currentMod) && currentMod == g_hookModule;
        if (stillLoaded) {
            MH_DisableHook(g_hookTarget);
            const auto deadline = GetTickCount64() + 500;
            while (g_inFlight.load(std::memory_order_acquire) > 0 && GetTickCount64() < deadline) {
                Sleep(1);
            }
            MH_RemoveHook(g_hookTarget);
        }
        g_hookTarget = nullptr;
        g_hookModule = nullptr;
        g_origGetPingToDC.store(nullptr, std::memory_order_release);
    }
}

bool Valid(std::string_view key) {
    std::vector<std::string_view> codes;
    return ParseChoice(key, codes);
}

void Controller::Restore(const std::string& key) {
    choice = Valid(key) ? key : "auto";
    pending = choice != "auto";
}

void Controller::Refresh(Backend& steam, bool refresh, bool lastPoll) {
    report = steam.Read(refresh);
    if (refresh) error.clear();
    if (!pending || !report.ready) return;
    const auto resolved = Resolve(report, choice, !lastPoll);
    if (!resolved.empty()) {
        pending = false;
        Apply(steam, choice);
    }
}

bool Controller::Choose(Backend& steam, const std::string& key) {
    if (!Valid(key)) return false;
    pending = false;
    report = steam.Read(false);
    if (key == "auto" && !report.ready) {
        choice = key;
        error = "Сохранённый выбор сброшен. Настройки Steam пока недоступны.";
        return true;
    }
    return Apply(steam, key);
}

bool Controller::Apply(Backend& steam, const std::string& key) {
    if (!report.ready) {
        error = "Steam не поддерживает выбор серверов в этом сеансе.";
        return false;
    }
    const auto resolved = Resolve(report, key, false);
    if (key != "auto" && resolved.empty()) {
        error = "Выбранные серверы недоступны. Обнови пинг или выбери другие города.";
        return false;
    }
    if (report.active != resolved) {
        const auto previous = report.active;
        const bool ok = steam.Set(resolved);
        report = steam.Read(false);
        if (!ok || !report.ready || report.active != resolved) {
            if (ok) {
                steam.Set(previous);
                report = steam.Read(false);
            }
            error = "Не удалось применить список серверов.";
            return false;
        }
    }
    choice = key;
    error.clear();
    return true;
}

} // namespace ServerPicker
