#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "runtime/runtime.h"
#include "core/log.h"
#include "core/memory.h"
#include "sdk/iface.h"
#include "sdk/schema.h"
#include "minhook.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <condition_variable>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <intrin.h>
#include <memory>
#include <mutex>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>

namespace SkinRuntime {
namespace {

// Non-schema ABI, verified against ResourceSystem013 in installed build 6913.
// Slot 79 receives CResourceNameTyped (not a char*). Its inline CUtlString has
// 200 bytes; the engine constructor normalizes the path and computes both hashes.
struct ResourceName {
    uint32_t length = 0;
    uint32_t capacity = 0xc00000c8;
    char inlineName[200]{};
    uint64_t pathHash = 0;
    uint64_t type = 0;
};
static_assert(sizeof(ResourceName) == 224);
static_assert(offsetof(ResourceName, pathHash) == 208);
static_assert(offsetof(ResourceName, type) == 216);

using Construct = bool(__fastcall*)(ResourceName*, const char*);
using Find = uintptr_t(__fastcall*)(void*, const ResourceName*, bool);

// Slot 29 resolves an external resource ID + type to the engine-owned data
// indirection. Compiled RERL references retain original IDs, even when their
// names were routed through slot 79. Route the ID argument here as well; never
// alter binding IDs, refcounts, or the shared loader's internal hash table.
using ResolveData = uintptr_t(__fastcall*)(void*, uint64_t, uint64_t);
using Mount = void(__fastcall*)(void*, const char*, const char*, int, int, int);
using Exists = bool(__fastcall*)(void*, const char*, const char*);
using Remove = bool(__fastcall*)(void*, const char*, const char*);

// Resource request ABI used by the engine's own synchronous helper. Blocking
// byte is zero here: slot 22 copies names into its lock-free loader queue.
struct LoadRequest {
    uint32_t count = 1;
    uint32_t pad0 = 0;
    const char** names = nullptr;
    uint8_t blocking = 0;
    uint8_t flags = 0;
    uint8_t pad1[6]{};
    void* context = nullptr;
    uint8_t priority = 0xff;
    uint8_t pad2[7]{};
    void* callback = nullptr;
    void* user = nullptr;
};
static_assert(sizeof(LoadRequest) == 56 && offsetof(LoadRequest, context) == 24);

using Load = void*(__fastcall*)(void*, const LoadRequest*);
using Release = void(__fastcall*)(void*, void*);
using State = int(__fastcall*)(void*, uintptr_t);
using SetModel = void(__fastcall*)(uintptr_t, uintptr_t);

struct Key {
    uint64_t path;
    uint64_t type;
    bool operator==(const Key&) const = default;
};

struct Hash {
    size_t operator()(const Key& k) const {
        return static_cast<size_t>(
            k.path ^ (k.type + 0x9e3779b97f4a7c15ULL + (k.path << 6) + (k.path >> 2)));
    }
};

using Map = std::unordered_map<Key, ResourceName, Hash>;

std::atomic<std::shared_ptr<const Map>> current;
std::atomic<std::shared_ptr<const Map>> lastGood;
std::atomic<std::shared_ptr<const Map>> currentImages;
std::atomic<std::shared_ptr<const Map>> lastGoodImages;
std::atomic_bool lastGoodEnabled{false};
std::atomic_bool enabled{false};
std::atomic_bool ready{false};
std::atomic<uint64_t> redirects{0};
std::atomic<uint64_t> dataRedirects{0};
std::atomic<uint64_t> textureRedirects{0};
std::atomic<unsigned> inFlight{0};

Construct construct = nullptr;
Find original = nullptr;
ResolveData originalData = nullptr;
void* dataTarget = nullptr;
void* target = nullptr;
void* filesystem = nullptr;
void* resourceSystem = nullptr;
HMODULE resourceModule = nullptr;
HMODULE filesystemModule = nullptr;
std::string mountedPath;
std::string message;
std::mutex statusMutex;

Load loadModel = nullptr;
Release releaseRequest = nullptr;
State resourceState = nullptr;
SetModel setModel = nullptr;
int sceneOffset = -1;
int modelStateOffset = -1;
int modelHandleOffset = -1;
int modelNameOffset = -1;
thread_local const ResourceName* ownResourceLookup = nullptr;

struct RefreshPlan {
    uint64_t generation = 0;
    std::unordered_map<std::string, std::string> aliases;
    std::unordered_map<std::string, std::string> desired;
    std::unordered_map<std::string, ResourceName> names;
    std::vector<std::shared_ptr<void>> tickets;
    std::unordered_map<std::string, std::shared_ptr<void>> requests;
    std::shared_ptr<const Map> routes;
    std::shared_ptr<const Map> images;
    bool on = false;
};

std::mutex refreshMutex;
std::condition_variable_any refreshSignal;
std::unique_ptr<std::jthread> loader;
std::shared_ptr<const RefreshPlan> pending;
std::atomic<std::shared_ptr<const RefreshPlan>> loaded;
std::atomic<bool> g_processTerminating{false};

// Redirected external IDs do not rewrite the engine's dependency ownership
// graph. Keep each successfully loaded private resource resident for this
// session, including old particles/SFX carriers after the route table changes.
// Deduplicate by path; toggling does not accumulate extra loader requests.
std::unordered_map<std::string, std::shared_ptr<void>> sessionRequests;
std::unordered_map<std::string, std::string> knownModels;
std::atomic<uint64_t> generation{0};
std::atomic<uint64_t> modelChanges{0};
std::atomic_bool refreshing{false};

// Skybox handles. Resource binding layout (verified live, build 25841406):
// +0x00 data, +0x08 name, +0x10 path hash, +0x20 32-bit reference count.
// C_EnvSky::m_hSkyMaterial is a strong handle to such a binding. The map's own
// binding keeps the reference the entity took; a routed binding gets one extra
// reference while an entity holds it, released when the entity is restored.
constexpr uint64_t MaterialType = 0x74616d76; // "vmat"
int skyMaterialOffset = -1;

struct SkyState {
    uintptr_t original = 0;
    uintptr_t applied = 0;
};

std::unordered_map<uintptr_t, SkyState> skyStates;
std::unordered_map<std::string, std::shared_ptr<void>> skyRequests;

// A map loaded while a skybox is chosen binds the routed replacement, whose
// path is not a route key. Remember, for the session, which map skies each
// replacement stands in for, so a later choice (or none) still resolves.
std::mutex skyMutex;
std::unordered_map<uint64_t, std::vector<ResourceName>> skyBases;

// The sky's scene object (not in the schema) keeps its own copy of the
// material handle from spawn; the renderer draws that one. Found once per
// build: a pointer just past the entity's sky fields to an object holding the
// entity's handle.
int skySceneOffset = -1;
int skySceneHandleOffset = -1;

void ReleaseTicket(void* ticket) {
    if (g_processTerminating.load(std::memory_order_acquire)) {
        return;
    }
    // Process teardown can unload the engine before our static snapshots are
    // destroyed. Its requests die with that module; never jump to stale code.
    if (resourceModule && GetModuleHandleA("resourcesystem.dll") != resourceModule) {
        return;
    }
    if (!releaseRequest) {
        return;
    }
    __try {
        releaseRequest(resourceSystem, ticket);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void* QueueResource(const ResourceName* name) {
    ownResourceLookup = name;
    void* result = nullptr;
    const char* path = name->inlineName;
    LoadRequest request;
    request.names = &path;
    __try {
        result = loadModel(resourceSystem, &request);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    ownResourceLookup = nullptr;
    return result;
}

bool Resident(const ResourceName* name) {
    __try {
        const auto binding = original(resourceSystem, name, false);
        return binding && resourceState(resourceSystem, binding) == 3;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

uintptr_t Binding(const ResourceName* name) {
    __try {
        return original(resourceSystem, name, false);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

// Existing binding only (flag=true does not register a missing name).
uintptr_t ExistingBinding(const ResourceName* name) {
    __try {
        return original(resourceSystem, name, true);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

bool ResidentBinding(uintptr_t binding) {
    __try {
        return binding && resourceState(resourceSystem, binding) == 3;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void AdjustReferences(uintptr_t binding, long delta) {
    __try {
        auto* count = reinterpret_cast<volatile long*>(binding + 0x20);
        if (delta > 0) {
            _InterlockedIncrement(count);
        } else {
            _InterlockedDecrement(count);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

bool ApplyModel(uintptr_t scene, const ResourceName* name, uintptr_t oldBinding) {
    uintptr_t binding = 0;
    __try {
        binding = original(resourceSystem, name, false);
        if (binding && binding != oldBinding && resourceState(resourceSystem, binding) == 3) {
            setModel(scene, binding);
        } else {
            binding = 0;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        binding = 0;
    }
    return binding && Mem::Read<uintptr_t>(scene + modelStateOffset + modelHandleOffset) == binding;
}

void LoadRefreshPlans(std::stop_token stop) {
    while (!stop.stop_requested()) {
        std::shared_ptr<const RefreshPlan> plan;
        {
            std::unique_lock lock(refreshMutex);
            refreshSignal.wait(lock, stop, [] { return bool(pending); });
            if (stop.stop_requested()) {
                break;
            }
            plan = std::move(pending);
        }

        auto residentPlan = std::make_shared<RefreshPlan>(*plan);
        bool success = true;
        for (const auto& [path, name] : plan->names) {
            if (stop.stop_requested() || plan->generation != generation.load()) {
                success = false;
                break;
            }
            // Keep each owned request until this plan is replaced; it pins the
            // model and dependencies between loading and the game-thread setter.
            std::shared_ptr<void> request;
            {
                std::lock_guard lock(refreshMutex);
                const auto found = sessionRequests.find(path);
                if (found != sessionRequests.end()) {
                    request = found->second;
                }
            }
            if (!request) {
                auto* ticket = QueueResource(&name);
                if (!ticket) {
                    success = false;
                    break;
                }
                request = {ticket, ReleaseTicket};
            }
            residentPlan->tickets.push_back(request);
            residentPlan->requests.emplace(path, std::move(request));
        }

        const auto deadline = GetTickCount64() + 15000;
        const auto allResident = [&] {
            for (const auto& [path, name] : plan->names) {
                if (!Resident(&name)) {
                    return false;
                }
            }
            return true;
        };
        while (success && !allResident() && !stop.stop_requested() &&
               plan->generation == generation.load() && GetTickCount64() < deadline) {
            Sleep(10);
        }
        if (stop.stop_requested() || plan->generation != generation.load() || !allResident()) {
            success = false;
        }

        std::lock_guard refreshLock(refreshMutex);
        if (stop.stop_requested()) {
            refreshing.store(false);
            break;
        }
        if (plan->generation != generation.load()) {
            continue;
        }
        if (success) {
            for (const auto& [path, request] : residentPlan->requests) {
                sessionRequests.try_emplace(path, request);
            }
            current.store(plan->routes, std::memory_order_release);
            enabled.store(plan->on, std::memory_order_release);
            currentImages.store(plan->images, std::memory_order_release);
            lastGood.store(plan->routes);
            lastGoodEnabled.store(plan->on);
            lastGoodImages.store(plan->images);
            loaded.store(std::move(residentPlan), std::memory_order_release);
        } else {
            current.store(lastGood.load());
            enabled.store(lastGoodEnabled.load());
            currentImages.store(lastGoodImages.load());
        }
        {
            std::lock_guard lock(statusMutex);
            message = success
                ? "Ready; skin resources loaded"
                : "Could not load skin resources; previous appearance was kept";
        }
        refreshing.store(false);
    }
}

bool BuildName(ResourceName* out, const char* path) {
    __try {
        return construct(out, path);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool RegisterAlias(const ResourceName* name) {
    // The verified slot uses flag=false to register a missing binding; flag=true
    // only looks for an existing one. Prepare aliases before publishing so both
    // caller paths can find them. This registers names without loading models.
    __try {
        return original(resourceSystem, name, false) != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

struct InFlightGuard {
    InFlightGuard() { inFlight.fetch_add(1, std::memory_order_acquire); }
    ~InFlightGuard() { inFlight.fetch_sub(1, std::memory_order_release); }
    InFlightGuard(const InFlightGuard&) = delete;
    InFlightGuard& operator=(const InFlightGuard&) = delete;
};

void CallRemove(Remove removeFn, void* fs, const char* root) {
    __try {
        removeFn(fs, root, "GAME");
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void UnmountRoot(void* fs, const char* root) {
    if (!fs || !root || !*root) {
        return;
    }
    if (filesystemModule && GetModuleHandleA("filesystem_stdio.dll") != filesystemModule) {
        return;
    }
    const auto table = Mem::Read<uintptr_t>(reinterpret_cast<uintptr_t>(fs));
    if (!table) {
        return;
    }
    const auto removeFn = reinterpret_cast<Remove>(Mem::Read<uintptr_t>(table + 32 * 8));
    if (removeFn) {
        CallRemove(removeFn, fs, root);
    }
}

bool MountRoot(void* fs, Mount mount, Exists exists, const char* root) {
    __try {
        mount(fs, root, "GAME", 0, 0, 0);
        return exists(fs, "skinmod/mount.ready", "GAME");
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

uintptr_t __fastcall Redirect(void* self, const ResourceName* name, bool create) {
    InFlightGuard guard;
    // The disabled path does no allocations, logging, disk I/O, or map loads.
    if (enabled.load(std::memory_order_relaxed) && name) {
        const Key key{
            Mem::Read<uint64_t>(reinterpret_cast<uintptr_t>(name) + 208),
            Mem::Read<uint64_t>(reinterpret_cast<uintptr_t>(name) + 216)};
        const auto map = current.load(std::memory_order_acquire);
        const auto entry = map ? map->find(key) : Map::const_iterator{};
        const bool bypass = ownResourceLookup &&
                            key == Key{ownResourceLookup->pathHash, ownResourceLookup->type};
        if (!bypass && map && entry != map->end()) {
            redirects.fetch_add(1, std::memory_order_relaxed);
            return original(self, &entry->second, create);
        }
    }
    return original(self, name, create);
}

uintptr_t __fastcall RedirectData(void* self, uint64_t id, uint64_t type) {
    InFlightGuard guard;
    if (enabled.load(std::memory_order_relaxed)) {
        const auto map = current.load(std::memory_order_acquire);
        if (map) {
            const auto entry = map->find(Key{id, type});
            if (entry != map->end()) {
                id = entry->second.pathHash;
                dataRedirects.fetch_add(1, std::memory_order_relaxed);
                const std::string_view path(entry->second.inlineName);
                if (path.ends_with(".vtex")) {
                    textureRedirects.fetch_add(1, std::memory_order_relaxed);
                }
            }
        }
    }
    return originalData(self, id, type);
}

// A skin that ships the hero's animation skeleton (.vnmskel) without its own
// clips or graph carries a copy from an older build: bone order and count no
// longer match the stock clips, and the hero stands in T-pose (Toon Paige:
// 104 bones with the book bones before pelvis, stock has 105). The skin model
// keeps the stock bone names, so the stock skeleton animates it correctly.
bool StaleAnimationSkeleton(const std::string& path, const std::vector<Route>& routes) {
    if (!path.ends_with(".vnmskel")) {
        return false;
    }
    const auto slash = path.rfind('/');
    const size_t baseStart = (slash == std::string::npos) ? 0 : slash + 1;
    const std::string folder = (slash == std::string::npos) ? std::string{} : path.substr(0, slash + 1);
    const std::string hero = path.substr(baseStart, path.size() - baseStart - 8);
    return std::none_of(routes.begin(), routes.end(), [&](const Route& r) {
        return (!folder.empty() && r.original.ends_with(".vnmclip") && r.original.starts_with(folder)) ||
               (!hero.empty() && r.original.ends_with(".vnmgraph") && r.original.find(hero) != std::string::npos);
    });
}

// Camera rig. Deadlock places the third-person camera from the hero model's
// root_motion attachments (aim, standing/crouching_pivot, near/far/gunaim_*).
// Older skin models were compiled with a rotated root frame (their offsets are
// the stock ones with axes permuted), which shifts the camera. Each skin model
// gets the stock model's root_motion attachments copied in once; everything
// else stays as authored. Verified live on Punkchild Haze (build 25841406).
//
// CModel keeps its attachments as {uint32 count; ...; entries*} with 0x30-byte
// entries holding a CAttachment* at +8 (not in the schema; located at runtime).
// CAttachment: +0 name, +8/+0x10/+0x18 influence bone names, +0x20 rotation
// quaternion and +0x50 offset of the first influence.
struct Attachment {
    uintptr_t at;
    std::string name;
    std::string parent;
    bool single;
};

int attachmentTable = -1;
std::unordered_map<uintptr_t, uintptr_t> rigFixed;                  // skin binding -> CModel patched
std::unordered_map<std::string, std::shared_ptr<void>> rigRequests; // stock models loading for it

bool ReadAttachmentTable(uintptr_t model, int offset, std::vector<Attachment>* out) {
    const auto count = Mem::Read<uint32_t>(model + offset);
    const auto entries = Mem::Read<uintptr_t>(model + offset + 8);
    if (!count || count > 512 || entries < 0x10000) {
        return false;
    }
    bool rooted = false;
    for (uint32_t i = 0; i < count; ++i) {
        const auto at = Mem::Read<uintptr_t>(entries + static_cast<uintptr_t>(i) * 0x30 + 8);
        if (at < 0x10000) {
            return false;
        }
        auto name = Mem::ReadString(Mem::Read<uintptr_t>(at), 63);
        auto parent = Mem::ReadString(Mem::Read<uintptr_t>(at + 8), 63);
        if (name.empty()) {
            return false;
        }
        rooted |= (parent == "root_motion");
        if (out) {
            out->push_back({at, std::move(name), std::move(parent), !Mem::Read<uintptr_t>(at + 0x10)});
        }
    }
    return rooted;
}

bool ReadAttachments(uintptr_t model, std::vector<Attachment>& out) {
    if (!model) {
        return false;
    }
    if (attachmentTable < 0) {
        for (int offset = 0x100; offset < 0x600; offset += 8) {
            if (ReadAttachmentTable(model, offset, nullptr)) {
                attachmentTable = offset;
                break;
            }
        }
    }
    return attachmentTable >= 0 && ReadAttachmentTable(model, attachmentTable, &out);
}

void FixCameraRig(uintptr_t binding, const std::string& stockPath) {
    const auto model = Mem::Read<uintptr_t>(binding);
    if (!model) {
        return;
    }
    if (const auto fixed = rigFixed.find(binding); fixed != rigFixed.end() && fixed->second == model) {
        return;
    }
    ResourceName stockName;
    if (!BuildName(&stockName, stockPath.c_str())) {
        rigFixed[binding] = model;
        return;
    }
    const auto stock = Binding(&stockName);
    if (!ResidentBinding(stock)) {
        // Load the stock model just long enough to read its rig.
        if (stock && !rigRequests.contains(stockPath)) {
            if (auto* ticket = QueueResource(&stockName)) {
                rigRequests.emplace(stockPath, std::shared_ptr<void>(ticket, ReleaseTicket));
            }
        }
        return;
    }
    std::vector<Attachment> skin;
    std::vector<Attachment> originalRig;
    size_t copied = 0;
    if (ReadAttachments(model, skin) && ReadAttachments(Mem::Read<uintptr_t>(stock), originalRig)) {
        for (const auto& a : skin) {
            if (a.parent != "root_motion" || !a.single) {
                continue;
            }
            const auto match = std::find_if(originalRig.begin(), originalRig.end(), [&](const Attachment& o) {
                return o.name == a.name && o.parent == a.parent && o.single;
            });
            if (match == originalRig.end()) {
                continue;
            }
            for (int at = 0x20; at < 0x30; at += 4) {
                Mem::Write<float>(a.at + at, Mem::Read<float>(match->at + at));
            }
            for (int at = 0x50; at < 0x5C; at += 4) {
                Mem::Write<float>(a.at + at, Mem::Read<float>(match->at + at));
            }
            ++copied;
        }
    }
    if (copied) {
        Log::Print("[skinmod] camera rig: %zu attachments from %s\n", copied, stockPath.c_str());
    }
    rigFixed[binding] = model;
    rigRequests.erase(stockPath);
}

void FindSkyScene(uintptr_t entity, uintptr_t handle) {
    if (skySceneOffset >= 0) {
        return;
    }
    for (int field = skyMaterialOffset + 0x30; field <= skyMaterialOffset + 0x80; field += 8) {
        const auto object = Mem::Read<uintptr_t>(entity + field);
        if (object < 0x10000 || !Mem::Read<uintptr_t>(object)) {
            continue; // needs a vtable
        }
        for (int at = 0x08; at < 0x200; at += 8) {
            if (Mem::Read<uintptr_t>(object + at) == handle) {
                skySceneOffset = field;
                skySceneHandleOffset = at;
                return;
            }
        }
    }
}

// Binding for `name`, or 0 after queueing a session-long load of it.
uintptr_t SkyBinding(const ResourceName* name) {
    const auto binding = Binding(name);
    if (ResidentBinding(binding)) {
        return binding;
    }
    const std::string path = name->inlineName;
    if (binding && !skyRequests.contains(path)) {
        if (auto* ticket = QueueResource(name)) {
            skyRequests.emplace(path, std::shared_ptr<void>(ticket, ReleaseTicket));
        }
    }
    return 0;
}

} // namespace

class Prepared {
public:
    std::shared_ptr<const Map> map;
    std::shared_ptr<const Map> images;
    std::vector<Route> models;
    std::vector<std::pair<uint64_t, ResourceName>> skyBases;
};

bool Initialize(const std::filesystem::path& resourceRoot) {
    if (ready.load()) {
        return true;
    }
    std::lock_guard lock(statusMutex);
    resourceModule = GetModuleHandleA("resourcesystem.dll");
    filesystemModule = GetModuleHandleA("filesystem_stdio.dll");
    auto* resource = Iface::Create("resourcesystem.dll", "ResourceSystem013");
    resourceSystem = resource;
    filesystem = Iface::Create("filesystem_stdio.dll", "VFileSystem017");
    if (!resource || !filesystem) {
        message = "Game resource interfaces are unavailable";
        Log::Warn("[skinmod] %s\n", message.c_str());
        resourceSystem = nullptr;
        filesystem = nullptr;
        resourceModule = nullptr;
        filesystemModule = nullptr;
        return false;
    }

    const auto table = Mem::Read<uintptr_t>(reinterpret_cast<uintptr_t>(resource));
    target = reinterpret_cast<void*>(Mem::Read<uintptr_t>(table + 79 * 8));
    dataTarget = reinterpret_cast<void*>(Mem::Read<uintptr_t>(table + 29 * 8));
    const auto verifiedData = Mem::FindPattern(
        "resourcesystem.dll",
        "48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 20 49 8B F8 48 8B DA 48 8B F1 48 85 D2");
    const auto verified = Mem::FindPattern(
        "resourcesystem.dll",
        "48 89 5C 24 18 48 89 74 24 20 57 48 81 EC A0 00 00 00 F7 02 FF FF FF 3F");
    construct = reinterpret_cast<Construct>(Mem::FindPattern(
        "resourcesystem.dll",
        "48 89 5C 24 10 57 48 83 EC 30 8B 41 04 48 8D 79 08 48 8B D9 A9 FF FF FF 3F"));

    const auto fsTable = Mem::Read<uintptr_t>(reinterpret_cast<uintptr_t>(filesystem));
    const auto mountAddress = Mem::Read<uintptr_t>(fsTable + 31 * 8);
    const auto existsAddress = Mem::Read<uintptr_t>(fsTable + 21 * 8);
    const auto removeAddress = Mem::Read<uintptr_t>(fsTable + 32 * 8);
    const auto verifiedMount = Mem::FindPattern(
        "filesystem_stdio.dll",
        "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 EC 40 8B 44 24 78 41 8B F9");
    const auto verifiedExists = Mem::FindPattern(
        "filesystem_stdio.dll",
        "4C 89 44 24 18 48 89 54 24 10 55 53 56 57 41 54 48 8D AC 24 E0 FC FF FF 48 81 EC 20 04 00 00");
    const auto verifiedRemove = Mem::FindPattern(
        "filesystem_stdio.dll",
        "40 55 57 41 56 48 81 EC F0 00 00 00 4D 8B F0 48 8B EA 48 8B F9 48 85 D2 75 0E 32 C0");

    if (!verified || verified != reinterpret_cast<uintptr_t>(target) ||
        !verifiedData || verifiedData != reinterpret_cast<uintptr_t>(dataTarget) ||
        !construct ||
        !verifiedMount || mountAddress != verifiedMount ||
        !verifiedExists || existsAddress != verifiedExists ||
        !verifiedRemove || removeAddress != verifiedRemove) {
        message = "Skin replacement is unavailable in this game build";
        Log::Warn("[skinmod] %s\n", message.c_str());
        return false;
    }

    // Non-schema methods are pattern-verified; every reflected member below is
    // resolved in the client schema. Never call SetModel with a nonresident asset.
    const auto loadAddress = Mem::Read<uintptr_t>(table + 22 * 8);
    const auto releaseAddress = Mem::Read<uintptr_t>(table + 25 * 8);
    const auto stateAddress = Mem::Read<uintptr_t>(table + 49 * 8);
    const auto verifiedLoad = Mem::FindPattern(
        "resourcesystem.dll",
        "41 B0 01 E9 08 00 00 00 CC CC CC CC CC CC CC CC 40 56 57 41 56 48 83 EC 30 80 B9 EC 2D 00 00 00");
    const auto verifiedRelease = Mem::FindPattern(
        "resourcesystem.dll",
        "48 85 D2 0F 84 ? ? ? ? 53 41 56 48 83 EC 28 48 89 74 24 50 4C 8B F2 48 89 7C 24 58 48 8B D9");
    const auto verifiedState = Mem::FindPattern(
        "resourcesystem.dll",
        "48 85 D2 75 03 33 C0 C3 0F B7 4A 18 F6 C1 01 74 1A 8B 42 20 85 C0 74 13");
    setModel = reinterpret_cast<SetModel>(Mem::FindPattern(
        "client.dll",
        "40 55 53 56 57 41 56 48 8D AC 24 F0 FB FF FF 48 81 EC 10 05 00 00 45 33 F6 48 8D 3D ? ? ? ? 48 8B DA 48 8B F1"));

    sceneOffset = Schema::FieldOffset("client.dll", "C_BaseEntity", "m_pGameSceneNode");
    modelStateOffset = Schema::FieldOffset("client.dll", "CSkeletonInstance", "m_modelState");
    modelHandleOffset = Schema::FieldOffset("client.dll", "CModelState", "m_hModel");
    modelNameOffset = Schema::FieldOffset("client.dll", "CModelState", "m_ModelName");
    skyMaterialOffset = Schema::FieldOffset("client.dll", "C_EnvSky", "m_hSkyMaterial"); // optional: skies only

    if (!verifiedLoad || loadAddress != verifiedLoad ||
        !verifiedRelease || releaseAddress != verifiedRelease ||
        !verifiedState || stateAddress != verifiedState ||
        !setModel ||
        sceneOffset < 0 || modelStateOffset < 0 || modelHandleOffset < 0 || modelNameOffset < 0) {
        message = "Skin model refresh methods or client schema are unavailable in this build";
        Log::Warn("[skinmod] %s\n", message.c_str());
        return false;
    }

    loadModel = reinterpret_cast<Load>(loadAddress);
    releaseRequest = reinterpret_cast<Release>(releaseAddress);
    resourceState = reinterpret_cast<State>(stateAddress);

    std::error_code ec;
    std::filesystem::create_directories(resourceRoot / "skinmod", ec);
    if (ec) {
        message = "Cannot create skin resource directory";
        Log::Warn("[skinmod] %s\n", message.c_str());
        return false;
    }
    {
        std::ofstream marker(resourceRoot / "skinmod/mount.ready", std::ios::binary | std::ios::trunc);
        marker << "skinmod";
    }
    const auto u8 = resourceRoot.u8string();
    mountedPath.assign(reinterpret_cast<const char*>(u8.data()), u8.size());
    if (!MountRoot(filesystem,
                   reinterpret_cast<Mount>(mountAddress),
                   reinterpret_cast<Exists>(existsAddress),
                   mountedPath.c_str())) {
        mountedPath.clear();
        message = "Skin resource directory could not be mounted";
        Log::Warn("[skinmod] %s\n", message.c_str());
        return false;
    }

    const MH_STATUS mhInit = MH_Initialize();
    if (mhInit != MH_OK && mhInit != MH_ERROR_ALREADY_INITIALIZED) {
        message = "Cannot initialize hooking engine";
        Log::Warn("[skinmod] MH_Initialize failed: %d\n", static_cast<int>(mhInit));
        return false;
    }

    if (MH_CreateHook(target, reinterpret_cast<void*>(Redirect), reinterpret_cast<void**>(&original)) != MH_OK ||
        MH_CreateHook(dataTarget, reinterpret_cast<void*>(RedirectData), reinterpret_cast<void**>(&originalData)) != MH_OK ||
        MH_EnableHook(target) != MH_OK ||
        MH_EnableHook(dataTarget) != MH_OK) {
        for (void* address : {target, dataTarget}) {
            MH_DisableHook(address);
            MH_RemoveHook(address);
        }
        original = nullptr;
        originalData = nullptr;
        message = "Cannot install resource name and ID hooks";
        Log::Warn("[skinmod] %s\n", message.c_str());
        return false;
    }

    current.store(std::make_shared<const Map>());
    lastGood.store(current.load());
    currentImages.store(current.load());
    lastGoodImages.store(current.load());
    ready.store(true);
    message = "Ready; existing heroes update immediately";
    loader = std::make_unique<std::jthread>(LoadRefreshPlans);
    Log::Print("[skinmod] ResourceSystem013 slots 79/29 and mounted GAME path verified; native HUD icons and sound assets preserved\n");
    return true;
}

PreparedPtr Prepare(const std::vector<Route>& routes, std::string& error) {
    if (!ready.load()) {
        error = GetStatus().message;
        return {};
    }
    auto map = std::make_shared<Map>();
    map->reserve(routes.size());
    auto images = std::make_shared<Map>();
    std::vector<std::pair<uint64_t, ResourceName>> bases;

    for (const auto& route : routes) {
        if (route.original.empty() || route.original.size() >= 200 ||
            route.replacement.size() >= 200 || !PrivateResourcePath(route.replacement)) {
            error = "Invalid resource path in skin package";
            return {};
        }
        ResourceName from;
        ResourceName to;
        if (!BuildName(&from, route.original.c_str()) ||
            !BuildName(&to, route.replacement.c_str()) ||
            !from.pathHash ||
            from.type != to.type) {
            error = "Game rejected a skin resource name";
            return {};
        }
        if (AudioResource(route.original)) {
            continue; // User disabled mod sounds, including voice response rules.
        }
        if (StaleAnimationSkeleton(route.original, routes)) {
            continue;
        }
        if (from.type == MaterialType && route.original.starts_with("materials/skybox/")) {
            bases.emplace_back(to.pathHash, from);
        }
        // Native Panorama retains its stock icon bindings. UI can still use
        // exported PNGs without replacing the game's image resource IDs.
        if (route.original.starts_with("panorama/images/")) {
            if (!images->emplace(Key{from.pathHash, from.type}, to).second) {
                error = "Selected skins replace the same image; deselect one";
                return {};
            }
        }
        if (NativeHudImage(route.original)) {
            continue;
        }
        if (NativePanoramaCode(route.original)) {
            continue;
        }
        if (!map->emplace(Key{from.pathHash, from.type}, to).second) {
            error = "Selected skins replace the same resource; deselect one";
            return {};
        }
    }

    for (const auto& [key, name] : *map) {
        if (!RegisterAlias(&name)) {
            error = "Game could not register a skin resource";
            return {};
        }
    }

    auto prepared = std::make_shared<Prepared>();
    prepared->map = std::move(map);
    prepared->images = std::move(images);
    prepared->skyBases = std::move(bases);
    for (const auto& r : routes) {
        if (r.original.ends_with(".vmdl")) {
            prepared->models.push_back(r);
        }
    }
    return prepared;
}

void Activate(PreparedPtr prepared, bool on) {
    if (!prepared) {
        return;
    }
    {
        std::lock_guard lock(skyMutex);
        for (const auto& [replacement, base] : prepared->skyBases) {
            auto& known = skyBases[replacement];
            if (std::none_of(known.begin(), known.end(),
                             [&](const ResourceName& n) { return n.pathHash == base.pathHash; })) {
                known.push_back(base);
            }
        }
    }

    std::lock_guard lock(refreshMutex);
    // Keep original compiled references intact. Engine dependency loads must
    // see these routes too, including dependencies requested on loader threads.
    current.store(prepared->map, std::memory_order_release);
    enabled.store(on, std::memory_order_release);
    currentImages.store(prepared->images, std::memory_order_release);
    if (!on) {
        lastGood.store(prepared->map);
        lastGoodImages.store(prepared->images);
        lastGoodEnabled.store(false);
    }

    auto plan = std::make_shared<RefreshPlan>();
    plan->generation = ++generation;
    plan->routes = prepared->map;
    plan->images = prepared->images;
    plan->on = on;
    for (const auto& r : prepared->models) {
        knownModels[r.original] = r.original;
        knownModels[r.replacement] = r.original;
        if (on) {
            plan->desired[r.original] = r.replacement;
        }
    }
    plan->aliases = knownModels;
    for (const auto& [alias, base] : knownModels) {
        if (!plan->desired.contains(base)) {
            plan->desired[base] = base;
        }
    }
    for (const auto& [base, path] : plan->desired) {
        ResourceName name;
        if (BuildName(&name, path.c_str())) {
            plan->names.emplace(path, name);
        }
    }
    if (on) {
        for (const auto& [key, name] : *prepared->map) {
            const std::string path = name.inlineName;
            // Native HUD images and audio were excluded during Prepare. Only
            // model/effect resources are loaded by this renderer.
            if (path.ends_with(".vmdl") || path.ends_with(".vmesh") ||
                path.ends_with(".vmat") || path.ends_with(".vtex") ||
                path.ends_with(".vpcf")) {
                plan->names.emplace(path, name);
            }
        }
    }

    loaded.store({});
    pending = std::move(plan);
    refreshing.store(!pending->names.empty());
    refreshSignal.notify_one();
}

bool Publish(const std::vector<Route>& routes, bool on, std::string& error) {
    auto prepared = Prepare(routes, error);
    if (!prepared) {
        return false;
    }
    Activate(std::move(prepared), on);
    return true;
}

size_t UpdateModels(const std::vector<uintptr_t>& pawns) {
    InFlightGuard guard;
    const auto plan = loaded.load(std::memory_order_acquire);
    if (!ready.load(std::memory_order_acquire) || !plan || plan->generation != generation.load()) {
        return 0;
    }
    size_t changed = 0;
    for (const auto pawn : pawns) {
        if (!pawn) {
            continue;
        }
        const auto scene = Mem::Read<uintptr_t>(pawn + sceneOffset);
        if (!scene) {
            continue;
        }
        const auto binding = Mem::Read<uintptr_t>(scene + modelStateOffset + modelHandleOffset);
        if (!binding) {
            continue;
        }
        const auto path = Mem::ReadString(Mem::Read<uintptr_t>(scene + modelStateOffset + modelNameOffset), 199);
        const auto alias = plan->aliases.find(path);
        if (alias == plan->aliases.end()) {
            continue;
        }
        if (alias->second != path) {
            FixCameraRig(binding, alias->second); // a skin model is on this pawn
        }
        const auto desired = plan->desired.find(alias->second);
        if (desired == plan->desired.end() || path == desired->second) {
            continue;
        }
        const auto name = plan->names.find(desired->second);
        if (name == plan->names.end()) {
            continue;
        }
        if (plan->generation != generation.load()) {
            break;
        }
        if (ApplyModel(scene, &name->second, binding)) {
            ++changed;
        }
    }
    modelChanges.fetch_add(changed);
    return changed;
}

size_t UpdateSkies(const std::vector<uintptr_t>& skies) {
    InFlightGuard guard;
    if (!ready.load(std::memory_order_acquire) || skyMaterialOffset < 0) {
        return 0;
    }
    const auto map = current.load(std::memory_order_acquire);
    const bool on = enabled.load();
    std::unordered_map<uintptr_t, SkyState> seen;
    size_t changed = 0;

    for (const auto entity : skies) {
        if (!entity) {
            continue;
        }
        const auto handle = Mem::Read<uintptr_t>(entity + skyMaterialOffset);
        if (!handle) {
            continue;
        }
        FindSkyScene(entity, handle);
        auto state = skyStates.contains(entity) ? skyStates[entity] : SkyState{};
        // Anything we did not write is the map's (or server's) own binding.
        if (handle != state.applied) {
            state = {handle, 0};
        }
        // Route key: the material's own path, or, for a replacement bound at
        // map load, the map sky it stands in for. All map skies route to the
        // same replacement, so the first known one serves as the key.
        const uint64_t own = Mem::Read<uint64_t>(state.original + 0x10);
        std::vector<ResourceName> bases;
        {
            std::lock_guard lock(skyMutex);
            if (const auto found = skyBases.find(own); found != skyBases.end()) {
                bases = found->second;
            }
        }
        const uint64_t key = bases.empty() ? own : bases.front().pathHash;
        uintptr_t desired = state.original;
        const auto route = (on && map) ? map->find(Key{key, MaterialType}) : Map::const_iterator{};
        if (on && map && route != map->end()) {
            if (const auto binding = SkyBinding(&route->second)) {
                desired = binding;
            }
        } else if (!bases.empty()) {
            // No skybox chosen any more: back to the map's own sky, preferring
            // the map sky the engine already knows about.
            const ResourceName* base = &bases.front();
            for (const auto& candidate : bases) {
                if (ExistingBinding(&candidate)) {
                    base = &candidate;
                    break;
                }
            }
            if (const auto binding = SkyBinding(base)) {
                desired = binding;
            }
        }
        if (desired != handle) {
            const auto scene = skySceneOffset >= 0 ? Mem::Read<uintptr_t>(entity + skySceneOffset) : 0;
            const bool sceneInStep = scene && Mem::Read<uintptr_t>(scene + skySceneHandleOffset) == handle;
            // Same reference bookkeeping for the entity and its scene object.
            for (int holder = 0; holder < (sceneInStep ? 2 : 1); ++holder) {
                if (state.applied) {
                    AdjustReferences(state.applied, -1);
                }
                if (desired != state.original) {
                    AdjustReferences(desired, +1);
                }
            }
            if (Mem::Write<uintptr_t>(entity + skyMaterialOffset, desired)) {
                if (sceneInStep) {
                    Mem::Write<uintptr_t>(scene + skySceneHandleOffset, desired);
                }
                state.applied = (desired == state.original) ? 0 : desired;
                ++changed;
            }
        }
        seen[entity] = state;
    }
    skyStates = std::move(seen);
    return changed;
}

std::string ReplacementPath(const std::string& path) {
    InFlightGuard guard;
    if (!ready.load(std::memory_order_acquire) || !enabled.load(std::memory_order_acquire) || path.size() >= 200) {
        return {};
    }
    const auto map = currentImages.load(std::memory_order_acquire);
    if (!map) {
        return {};
    }
    ResourceName name;
    if (!BuildName(&name, path.c_str())) {
        return {};
    }
    const auto found = map->find(Key{name.pathHash, name.type});
    return (found == map->end()) ? std::string{} : std::string(found->second.inlineName);
}

Status GetStatus() {
    std::lock_guard lock(statusMutex);
    const auto map = current.load();
    Status st;
    st.ready = ready.load();
    st.enabled = enabled.load();
    st.refreshing = refreshing.load();
    st.routes = map ? map->size() : 0;
    st.redirects = redirects.load();
    st.modelChanges = modelChanges.load();
    st.dataRedirects = dataRedirects.load();
    st.textureRedirects = textureRedirects.load();
    st.message = message;
    return st;
}

void Shutdown() {
    enabled.store(false, std::memory_order_seq_cst);
    ready.store(false, std::memory_order_seq_cst);

    if (target && original) {
        MH_DisableHook(target);
        if (dataTarget && originalData) {
            MH_DisableHook(dataTarget);
        }
    }

    if (loader) {
        if (loader->joinable()) {
            loader->request_stop();
            refreshSignal.notify_all();
            loader->join();
        }
        loader.reset();
    }
    enabled.store(false, std::memory_order_seq_cst);
    ready.store(false, std::memory_order_seq_cst);

    while (inFlight.load(std::memory_order_seq_cst) > 0) {
        Sleep(1);
    }

    if (target && original) {
        MH_RemoveHook(target);
        original = nullptr;
        if (dataTarget && originalData) {
            MH_RemoveHook(dataTarget);
            originalData = nullptr;
        }
    }

    {
        std::lock_guard lock(refreshMutex);
        pending.reset();
        knownModels.clear();
        loaded.store({});
        sessionRequests.clear();
        skyRequests.clear();
        skyStates.clear();
        rigFixed.clear();
        rigRequests.clear();
    }
    {
        std::lock_guard lock(skyMutex);
        skyBases.clear();
    }

    UnmountRoot(filesystem, mountedPath.c_str());

    current.store({});
    lastGood.store({});
    currentImages.store({});
    lastGoodImages.store({});
    lastGoodEnabled.store(false);
    refreshing.store(false);
    target = nullptr;
    dataTarget = nullptr;
    filesystem = nullptr;
    filesystemModule = nullptr;
    resourceSystem = nullptr;
    resourceModule = nullptr;
    construct = nullptr;
    loadModel = nullptr;
    releaseRequest = nullptr;
    resourceState = nullptr;
    setModel = nullptr;
    sceneOffset = -1;
    modelStateOffset = -1;
    modelHandleOffset = -1;
    modelNameOffset = -1;
    skyMaterialOffset = -1;
    skySceneOffset = -1;
    skySceneHandleOffset = -1;
    attachmentTable = -1;
    mountedPath.clear();
}

void MarkProcessTerminating() {
    g_processTerminating.store(true, std::memory_order_release);
    enabled.store(false, std::memory_order_release);
    ready.store(false, std::memory_order_release);
    (void)loader.release();
}

} // namespace SkinRuntime
