#ifdef NDEBUG
#undef NDEBUG
#endif

#include "runtime/runtime.cpp"
#include "runtime/game_tick.h"

#include <cassert>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <crtdbg.h>
#include <cstring>
#include <filesystem>
#include <functional>
#include <latch>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace fs = std::filesystem;
using namespace SkinRuntime;

namespace {

uint64_t NameHash(const char* p) {
    uint64_t h = 14695981039346656037ULL;
    for (; *p; ++p) {
        h ^= static_cast<uint8_t>(*p);
        h *= 1099511628211ULL;
    }
    return h;
}

bool __fastcall MockBuildName(ResourceName* n, const char* p) {
    if (!n || !p) return false;
    const size_t len = std::strlen(p);
    if (len == 0 || len >= 200) return false;
    n->length = static_cast<uint32_t>(len);
    std::memcpy(n->inlineName, p, len + 1);
    n->pathHash = NameHash(p);
    const std::string ext = fs::path(p).extension().string();
    if (ext.size() <= 1) return false;
    const std::string rawExt = ext.substr(1);
    if (rawExt.size() > 8) return false;
    n->type = 0;
    std::memcpy(&n->type, rawExt.data(), rawExt.size());
    return true;
}

std::unordered_map<uintptr_t, std::string> g_residentNames;
std::unordered_map<uintptr_t, uintptr_t> g_residentModels;
std::atomic<int> g_loadDelayMs{0};
std::atomic<int> g_requests{0};
std::atomic<int> g_releases{0};
std::atomic<int> g_removes{0};
std::string g_removedRoot;
std::string g_removedPathId;
std::atomic_bool g_rejectParticle{false};
thread_local uint64_t g_resolvedType = 0;
thread_local void* g_resolvedSelf = nullptr;

uintptr_t __fastcall MockFindOrRegister(void*, const ResourceName* n, bool) {
    if (!n) return 0;
    return static_cast<uintptr_t>(n->pathHash);
}

uintptr_t __fastcall MockResolveData(void* self, uint64_t id, uint64_t type) {
    g_resolvedSelf = self;
    g_resolvedType = type;
    return static_cast<uintptr_t>(id);
}

void* __fastcall MockLoad(void* self, const LoadRequest* request) {
    assert(request != nullptr);
    assert(!request->context && !request->blocking && request->count == 1 && request->priority == 0xff);
    assert(ownResourceLookup != nullptr);

    ResourceName value;
    assert(MockBuildName(&value, *request->names));
    if (g_rejectParticle.load() && std::string(value.inlineName).ends_with(".vpcf")) {
        return nullptr;
    }

    const uintptr_t binding = Redirect(self, &value, false);
    assert(binding != 0 && binding == original(self, &value, false));
    const int delay = g_loadDelayMs.load();
    if (delay > 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(delay));
    }
    g_residentNames[binding] = value.inlineName;
    ++g_requests;
    return reinterpret_cast<void*>(binding);
}

void __fastcall MockRelease(void*, void*) {
    ++g_releases;
}

bool __fastcall MockRemoveSearchPath(void*, const char* root, const char* pathId) {
    ++g_removes;
    g_removedRoot = root ? root : "";
    g_removedPathId = pathId ? pathId : "";
    return true;
}

struct MockFilesystem {
    uintptr_t* vtable = nullptr;
};

int __fastcall MockState(void*, uintptr_t binding) {
    return g_residentNames.contains(binding) ? 3 : 1;
}

struct MockScene {
    uintptr_t binding = 0;
    const char* name = nullptr;
};

struct MockPawn {
    MockScene* scene = nullptr;
};

void __fastcall MockSetModel(uintptr_t sceneAddr, uintptr_t binding) {
    auto* s = reinterpret_cast<MockScene*>(sceneAddr);
    s->binding = binding;
    s->name = g_residentNames.at(binding).c_str();
}

void AwaitRefreshPlan() {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (refreshing.load()) {
        assert(std::chrono::steady_clock::now() < deadline);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

struct MockSkyBinding {
    uintptr_t data = 1;
    const char* name = nullptr;
    uint64_t pathHash = 0;
    uint64_t type = MaterialType;
    long refCount = 1;
};
static_assert(offsetof(MockSkyBinding, pathHash) == 0x10);
static_assert(offsetof(MockSkyBinding, refCount) == 0x20);

struct MockSkyScene {
    uintptr_t vtable = 1;
    uintptr_t skyHandle = 0;
};

struct MockSkyEntity {
    uintptr_t skyMaterial = 0;
    uint8_t pad[0x30]{};
    MockSkyScene* skyScene = nullptr;
};

struct MockAttachment {
    const char* name = nullptr;
    const char* parent = nullptr;
    uintptr_t secondInfluence = 0;
    uintptr_t pad0 = 0;
    float rot[4]{};
    uint8_t pad1[0x20]{};
    float offset[3]{};
};
static_assert(offsetof(MockAttachment, rot) == 0x20);
static_assert(offsetof(MockAttachment, offset) == 0x50);

struct MockAttachmentEntry {
    uintptr_t pad0 = 0;
    MockAttachment* ptr = nullptr;
    uintptr_t pad1[4]{};
};
static_assert(sizeof(MockAttachmentEntry) == 0x30);

struct MockModel {
    uint8_t pad[0x100]{};
    uint32_t attachmentCount = 0;
    uint32_t padCount = 0;
    MockAttachmentEntry* entries = nullptr;
};

struct MockClassName {
    uintptr_t pad = 0;
    const char* name = nullptr;
};

struct MockSchemaWrapper {
    uintptr_t pad = 0;
    MockClassName* classInfo = nullptr;
};

struct MockEntityIdentity {
    uintptr_t entity = 0;
    MockSchemaWrapper* schemaClass = nullptr;
    uint8_t pad[0x70 - 0x10]{};
};
static_assert(sizeof(MockEntityIdentity) == 0x70);

struct MockEntitySystem {
    uint8_t pad[0x10]{};
    uintptr_t chunks[64]{};
};

} // namespace

int main() {
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);

    const fs::path tempRoot = fs::temp_directory_path() / "deadlock_skinmod_test_runtime";
    std::error_code ec;
    fs::remove_all(tempRoot, ec);
    fs::create_directories(tempRoot, ec);

    // 0. Offline safety when game DLLs are not loaded.
    {
        assert(!SkinRuntime::Initialize(tempRoot));
        const Status st = GetStatus();
        assert(!st.ready);
        assert(!st.message.empty());
        assert(!GameTick::Init());
        GameTick::Shutdown();
    }

    // Wire up mock ResourceSystem013/SetModel/Schema state.
    construct = MockBuildName;
    original = MockFindOrRegister;
    originalData = MockResolveData;
    ready.store(true);
    current.store(std::make_shared<const Map>());
    lastGood.store(current.load());
    currentImages.store(current.load());
    lastGoodImages.store(current.load());

    const std::string hazeOriginal = "models/heroes_wip/haze/haze.vmdl";
    const std::string hazeSkin1 = "models/skinmod/1/haze.vmdl";
    const std::string hazeSkin2 = "models/skinmod/2/haze.vmdl";

    ResourceName hazeSource;
    assert(MockBuildName(&hazeSource, hazeOriginal.c_str()));
    std::string error;

    // 1. Route redirection for slot 79 (Redirect) and slot 29 (RedirectData) by {pathHash, type}.
    {
        assert(Publish({{hazeOriginal, hazeSkin1}}, true, error));
        assert(Redirect(nullptr, &hazeSource, true) == NameHash(hazeSkin1.c_str()));

        void* dataSelf = reinterpret_cast<void*>(0x1234);
        assert(RedirectData(dataSelf, hazeSource.pathHash, hazeSource.type) == NameHash(hazeSkin1.c_str()));
        assert(g_resolvedSelf == dataSelf && g_resolvedType == hazeSource.type);

        // Mismatched type must stay untouched.
        assert(RedirectData(dataSelf, hazeSource.pathHash, hazeSource.type + 1) == hazeSource.pathHash);
        assert(g_resolvedType == hazeSource.type + 1);

        // Unmapped ID stays untouched.
        assert(RedirectData(dataSelf, 0x42, hazeSource.type) == 0x42);

        const Status st = GetStatus();
        assert(st.ready && st.enabled && st.routes == 1);
        assert(st.redirects >= 1 && st.dataRedirects >= 1);

        // Disabled route table returns stock hash.
        assert(Publish({{hazeOriginal, hazeSkin1}}, false, error));
        assert(Redirect(nullptr, &hazeSource, true) == hazeSource.pathHash);
        assert(RedirectData(dataSelf, hazeSource.pathHash, hazeSource.type) == hazeSource.pathHash);
    }

    // 3. Conflict and invalid route rejection.
    {
        assert(!Publish({{hazeOriginal, hazeSkin1}, {hazeOriginal, hazeSkin2}}, true, error));
        assert(!error.empty());

        error.clear();
        assert(!Publish({{hazeOriginal, "models/skinmod/1/wrong.vtex"}}, true, error));
        assert(!error.empty());

        error.clear();
        assert(!Publish({{hazeOriginal, "models/vibe_skins/1/haze.vmdl"}}, true, error));
        assert(!error.empty());

        error.clear();
        const std::string tooLong = "models/skinmod/" + std::string(195, 'a') + ".vmdl";
        assert(!Publish({{hazeOriginal, tooLong}}, true, error));
        assert(!error.empty());
    }

    // 4. Exclusion filters: AudioResource, NativeHudImage, NativePanoramaCode, StaleAnimationSkeleton.
    {
        const std::vector<Route> filteredRoutes{
            {"panorama/images/cartoon_cloud.vtex", "panorama/images/skinmod/3/cloud.vtex"},
            {"panorama/images/heroes/hornet_sm_png.vtex", "panorama/images/skinmod/3/portrait.vtex"},
            {"panorama/images/hud/abilities/hornet/ult_psd_png.vtex", "panorama/images/skinmod/3/ability.vtex"},
            {"sounds/vo/haze/ping.vsnd", "sounds/skinmod/3/ping.vsnd"},
            {"soundevents/hero/haze.vsndevts", "skinmod/3/haze.vsndevts"},
            {"scripts/talker/haze.vrr", "scripts/skinmod/3/haze.vrr"},
            {"panorama/layout/popups/citadel_popup_roster_select.vxml", "panorama/skinmod/3/roster.vxml"},
            {"panorama/styles/citadel_hero_spotlight.vcss", "panorama/skinmod/3/spotlight.vcss"},
            {"panorama/scripts/custom.vjs", "panorama/skinmod/3/custom.vjs"},
            {"panorama/scripts/custom.vts", "panorama/skinmod/3/custom.vts"},
            {"models/heroes_wip/paige/paige.vnmskel", "models/skinmod/3/paige.vnmskel"},
        };

        assert(Publish(filteredRoutes, true, error));
        assert(GetStatus().routes == 1); // Only cartoon_cloud.vtex enters the active map.

        for (const auto& r : filteredRoutes) {
            ResourceName rn;
            assert(MockBuildName(&rn, r.original.c_str()));
            const bool excluded =
                AudioResource(r.original) ||
                NativeHudImage(r.original) ||
                NativePanoramaCode(r.original) ||
                r.original.ends_with(".vnmskel");
            const uint64_t expectedHash = excluded ? rn.pathHash : NameHash(r.replacement.c_str());
            assert(Redirect(nullptr, &rn, true) == expectedHash);
            assert(RedirectData(nullptr, rn.pathHash, rn.type) == expectedHash);

            const std::string expectedReplacement =
                (AudioResource(r.original) || NativePanoramaCode(r.original) || r.original.ends_with(".vnmskel"))
                    ? std::string{}
                    : r.replacement;
            assert(ReplacementPath(r.original) == expectedReplacement);
        }

        // Texture redirect counter incremented for cartoon_cloud.vtex, sound stayed 0.
        assert(GetStatus().textureRedirects >= 1);

        // ReplacementPath respects enabled=false.
        assert(Publish(filteredRoutes, false, error));
        assert(ReplacementPath("panorama/images/heroes/hornet_sm_png.vtex").empty());

        // Non-stale .vnmskel paired with .vnmclip in the same folder IS kept.
        const std::vector<Route> animatedRoutes{
            {"models/heroes_wip/paige/paige.vnmskel", "models/skinmod/3/paige.vnmskel"},
            {"models/heroes_wip/paige/idle.vnmclip", "models/skinmod/3/idle.vnmclip"},
        };
        assert(Publish(animatedRoutes, true, error));
        assert(GetStatus().routes == 2);
        ResourceName skelName;
        assert(MockBuildName(&skelName, "models/heroes_wip/paige/paige.vnmskel"));
        assert(Redirect(nullptr, &skelName, true) == NameHash("models/skinmod/3/paige.vnmskel"));
    }

    // 6. 4-thread concurrent Redirect / RedirectData stress while rapidly publishing new route tables.
    {
        std::atomic<bool> stop{false};
        std::atomic<unsigned> calls{0};
        std::vector<std::thread> readers;
        std::latch started(4);

        for (int i = 0; i < 4; ++i) {
            readers.emplace_back([&] {
                Redirect(nullptr, &hazeSource, true);
                ++calls;
                started.count_down();
                while (!stop.load(std::memory_order_relaxed)) {
                    for (const auto result : {
                             Redirect(nullptr, &hazeSource, true),
                             RedirectData(nullptr, hazeSource.pathHash, hazeSource.type)}) {
                        assert(result == hazeSource.pathHash ||
                               result == NameHash(hazeSkin1.c_str()) ||
                               result == NameHash(hazeSkin2.c_str()));
                    }
                    ++calls;
                }
            });
        }
        started.wait();
        for (int i = 0; i < 400; ++i) {
            assert(Publish({{hazeOriginal, (i % 2) ? hazeSkin1 : hazeSkin2}}, (i % 3) != 0, error));
        }
        stop.store(true, std::memory_order_relaxed);
        for (auto& t : readers) {
            t.join();
        }
        assert(calls.load() > 0 && inFlight.load() == 0);
    }

    // 2 & 5. External addon layering, clean revert, UpdateModels/SetModel, and async load rollback.
    loadModel = MockLoad;
    releaseRequest = MockRelease;
    resourceState = MockState;
    setModel = MockSetModel;
    sceneOffset = 0;
    modelStateOffset = 0;
    modelHandleOffset = 0;
    modelNameOffset = sizeof(uintptr_t);
    loader = std::make_unique<std::jthread>(LoadRefreshPlans);

    g_residentNames[NameHash(hazeOriginal.c_str())] = hazeOriginal;
    MockScene scene{NameHash(hazeOriginal.c_str()), hazeOriginal.c_str()};
    MockPawn pawn{&scene};
    const std::vector<uintptr_t> pawns{reinterpret_cast<uintptr_t>(&pawn)};

    // Equip skin1 -> redirects slot 79 & updates pawn via SetModel.
    assert(Publish({{hazeOriginal, hazeSkin1}}, true, error));
    AwaitRefreshPlan();
    assert(Redirect(nullptr, &hazeSource, true) == NameHash(hazeSkin1.c_str()));
    // Loader lookup for a stock path bypasses active route redirection.
    ownResourceLookup = &hazeSource;
    assert(Redirect(nullptr, &hazeSource, false) == hazeSource.pathHash);
    ownResourceLookup = nullptr;
    assert(UpdateModels(pawns) == 1 && scene.name == hazeSkin1);
    assert(UpdateModels(pawns) == 0); // No repeated SetModel on subsequent ticks.

    // Switch variant to skin2.
    assert(Publish({{hazeOriginal, hazeSkin2}}, true, error));
    AwaitRefreshPlan();
    assert(UpdateModels(pawns) == 1 && scene.name == hazeSkin2);

    // Disable -> returns stock hash & reverts pawn back to stock binding.
    assert(Publish({}, false, error));
    AwaitRefreshPlan();
    assert(Redirect(nullptr, &hazeSource, true) == hazeSource.pathHash);
    assert(UpdateModels(pawns) == 1 && scene.name == hazeOriginal);

    // Re-equip skin1, then Reset to Default (Publish empty with enabled=true).
    assert(Publish({{hazeOriginal, hazeSkin1}}, true, error));
    AwaitRefreshPlan();
    assert(UpdateModels(pawns) == 1 && scene.name == hazeSkin1);
    assert(Publish({}, true, error));
    AwaitRefreshPlan();
    assert(Redirect(nullptr, &hazeSource, true) == hazeSource.pathHash);
    assert(UpdateModels(pawns) == 1 && scene.name == hazeOriginal);

    // Rapid selection while loading: latest selection wins.
    g_loadDelayMs = 20;
    assert(Publish({{hazeOriginal, hazeSkin1}}, true, error));
    assert(Publish({{hazeOriginal, hazeSkin2}}, true, error));
    AwaitRefreshPlan();
    g_loadDelayMs = 0;
    assert(UpdateModels(pawns) == 1 && scene.name == hazeSkin2);
    assert(GetStatus().modelChanges == 6);

    // Disabling with an equipped route selected reverts pawn to stock model and slot 79 to stock hash.
    assert(Publish({{hazeOriginal, hazeSkin1}}, true, error));
    AwaitRefreshPlan();
    assert(UpdateModels(pawns) == 1 && scene.name == hazeSkin1);
    assert(Publish({{hazeOriginal, hazeSkin1}}, false, error));
    AwaitRefreshPlan();
    assert(Redirect(nullptr, &hazeSource, true) == hazeSource.pathHash);
    assert(UpdateModels(pawns) == 1 && scene.name == hazeOriginal);
    assert(Publish({{hazeOriginal, hazeSkin2}}, true, error));
    AwaitRefreshPlan();
    assert(UpdateModels(pawns) == 1 && scene.name == hazeSkin2);

    // Repeating same selection does not re-queue requests.
    const int reqBeforeRepeat = g_requests.load();
    assert(Publish({{hazeOriginal, hazeSkin2}}, true, error));
    AwaitRefreshPlan();
    assert(UpdateModels(pawns) == 0 && g_requests.load() == reqBeforeRepeat);
    assert(sessionRequests.contains(hazeSkin1) &&
           sessionRequests.contains(hazeSkin2) &&
           sessionRequests.contains(hazeOriginal));

    // 5. Async load rollback: MockLoad fails on particle -> rolls back current routes to lastGood (skin2).
    g_rejectParticle = true;
    assert(Publish({{hazeOriginal, hazeSkin1}, {"particles/fx.vpcf", "particles/skinmod/3/fx.vpcf"}}, true, error));
    AwaitRefreshPlan();
    assert(UpdateModels(pawns) == 0);
    assert(scene.name == hazeSkin2);
    assert(Redirect(nullptr, &hazeSource, true) == NameHash(hazeSkin2.c_str()));
    assert(!GetStatus().message.empty());
    g_rejectParticle = false;

    // 7. UpdateSkies + FixCameraRig + ReleaseTicket guard.
    {
        const std::string stockSkyPath = "materials/skybox/sky_day.vmat";
        const std::string modSkyPath = "materials/skinmod/9/sky_night.vmat";

        MockSkyBinding stockSkyBinding;
        stockSkyBinding.name = stockSkyPath.c_str();
        stockSkyBinding.pathHash = NameHash(stockSkyPath.c_str());

        MockSkyBinding modSkyBinding;
        modSkyBinding.name = modSkyPath.c_str();
        modSkyBinding.pathHash = NameHash(modSkyPath.c_str());

        const auto prevFind = original;
        const auto prevState = resourceState;
        const auto prevLoad = loadModel;
        const auto prevRelease = releaseRequest;

        static std::unordered_map<uint64_t, uintptr_t> skyBindings;
        skyBindings[stockSkyBinding.pathHash] = reinterpret_cast<uintptr_t>(&stockSkyBinding);
        skyBindings[modSkyBinding.pathHash] = reinterpret_cast<uintptr_t>(&modSkyBinding);

        g_residentNames[reinterpret_cast<uintptr_t>(&stockSkyBinding)] = stockSkyPath;
        g_residentNames[reinterpret_cast<uintptr_t>(&modSkyBinding)] = modSkyPath;

        original = +[](void*, const ResourceName* n, bool) -> uintptr_t {
            if (!n) return 0;
            const auto it = skyBindings.find(n->pathHash);
            return it == skyBindings.end() ? static_cast<uintptr_t>(n->pathHash) : it->second;
        };

        MockSkyScene skyScene{1, reinterpret_cast<uintptr_t>(&stockSkyBinding)};
        MockSkyEntity skyEntity;
        skyEntity.skyMaterial = reinterpret_cast<uintptr_t>(&stockSkyBinding);
        skyEntity.skyScene = &skyScene;
        skyMaterialOffset = static_cast<int>(offsetof(MockSkyEntity, skyMaterial));
        skySceneOffset = -1;
        skySceneHandleOffset = -1;

        assert(Publish({{stockSkyPath, modSkyPath}}, true, error));
        AwaitRefreshPlan();
        const std::vector<uintptr_t> skies{reinterpret_cast<uintptr_t>(&skyEntity)};
        assert(UpdateSkies(skies) == 1);
        assert(skyEntity.skyMaterial == reinterpret_cast<uintptr_t>(&modSkyBinding));
        assert(skyScene.skyHandle == reinterpret_cast<uintptr_t>(&modSkyBinding));
        assert(modSkyBinding.refCount == 3); // +1 entity, +1 scene

        // Revert sky on Reset to Default.
        assert(Publish({}, true, error));
        AwaitRefreshPlan();
        assert(UpdateSkies(skies) == 1);
        assert(skyEntity.skyMaterial == reinterpret_cast<uintptr_t>(&stockSkyBinding));
        assert(skyScene.skyHandle == reinterpret_cast<uintptr_t>(&stockSkyBinding));
        assert(modSkyBinding.refCount == 1);

        // Test FixCameraRig copying root_motion attachments from stock CModel to skin CModel.
        MockAttachment stockRoot{"aim", "root_motion", 0, 0, {0.1f, 0.2f, 0.3f, 0.4f}, {}, {10.0f, 20.0f, 30.0f}};
        MockAttachment skinRoot{"aim", "root_motion", 0, 0, {0.0f, 0.0f, 0.0f, 1.0f}, {}, {0.0f, 0.0f, 0.0f}};
        MockAttachmentEntry stockEntries[1]{{0, &stockRoot, {}}};
        MockAttachmentEntry skinEntries[1]{{0, &skinRoot, {}}};
        MockModel stockModel{};
        stockModel.attachmentCount = 1;
        stockModel.entries = stockEntries;
        MockModel skinModel{};
        skinModel.attachmentCount = 1;
        skinModel.entries = skinEntries;

        uintptr_t stockBindingSlot = reinterpret_cast<uintptr_t>(&stockModel);
        uintptr_t skinBindingSlot = reinterpret_cast<uintptr_t>(&skinModel);
        g_residentNames[reinterpret_cast<uintptr_t>(&stockBindingSlot)] = hazeOriginal;
        skyBindings[NameHash(hazeOriginal.c_str())] = reinterpret_cast<uintptr_t>(&stockBindingSlot);
        attachmentTable = -1;
        rigFixed.clear();

        FixCameraRig(reinterpret_cast<uintptr_t>(&skinBindingSlot), hazeOriginal);
        assert(skinRoot.rot[0] == 0.1f && skinRoot.rot[3] == 0.4f);
        assert(skinRoot.offset[0] == 10.0f && skinRoot.offset[2] == 30.0f);

        original = prevFind;
        resourceState = prevState;
        loadModel = prevLoad;
        releaseRequest = prevRelease;
    }

    // Verify ReleaseTicket and UnmountRoot module-unload guards before full Shutdown().
    const int releasedBefore = g_releases.load();
    resourceModule = reinterpret_cast<HMODULE>(1);
    ReleaseTicket(reinterpret_cast<void*>(1));
    assert(g_releases.load() == releasedBefore);
    resourceModule = nullptr;

    g_processTerminating.store(true, std::memory_order_release);
    ReleaseTicket(reinterpret_cast<void*>(1));
    assert(g_releases.load() == releasedBefore);
    g_processTerminating.store(false, std::memory_order_release);

    filesystem = reinterpret_cast<void*>(1);
    filesystemModule = reinterpret_cast<HMODULE>(1);
    mountedPath = "C:/mock/skinmod";
    UnmountRoot(filesystem, mountedPath.c_str());
    assert(g_removes.load() == 0);

    // Exercise SkinRuntime::Shutdown() end-to-end: drains, releases tickets, unmounts safely, resets state.
    uintptr_t mockFsVtable[40]{};
    mockFsVtable[32] = reinterpret_cast<uintptr_t>(&MockRemoveSearchPath);
    MockFilesystem mockFs{mockFsVtable};
    filesystem = &mockFs;
    filesystemModule = nullptr;
    mountedPath = "C:/mock/skinmod";

    assert(g_requests.load() > g_releases.load());
    // Trigger an active delayed refresh and call Shutdown() mid-flight; enabled/ready must stay false.
    g_loadDelayMs = 80;
    assert(Publish({{hazeOriginal, "models/skinmod/4/slow_haze.vmdl"}}, true, error));
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    SkinRuntime::Shutdown();
    g_loadDelayMs = 0;
    assert(g_releases.load() == g_requests.load());
    assert(g_removes.load() == 1);
    assert(g_removedRoot == "C:/mock/skinmod");
    assert(g_removedPathId == "GAME");
    assert(mountedPath.empty());
    assert(filesystem == nullptr && resourceSystem == nullptr);
    assert(!lastGoodEnabled.load() && !refreshing.load());
    assert(inFlight.load() == 0);

    {
        const Status st = GetStatus();
        assert(!st.ready && !st.enabled && !st.refreshing && st.routes == 0);
    }

    // Post-Shutdown calls must safely no-op without touching cleared state.
    assert(UpdateModels(pawns) == 0);
    assert(UpdateSkies({reinterpret_cast<uintptr_t>(&pawn)}) == 0);
    assert(ReplacementPath("panorama/images/heroes/hornet_sm_png.vtex").empty());
    assert(inFlight.load() == 0);

    // Idempotent second Shutdown() does not re-invoke slot 32.
    SkinRuntime::Shutdown();
    assert(g_removes.load() == 1);

    // 8. GameTick::CollectEntities walks CGameEntitySystem chunks (stride 0x70, +0x08 -> +0x08 -> +0x08).
    {
        MockClassName clsPawn1{0, "C_CitadelPlayerPawn"};
        MockClassName clsPawn2{0, "CCitadelPlayerPawn"};
        MockClassName clsSky{0, "C_EnvSky"};
        MockClassName clsOther{0, "C_BaseEntity"};

        MockSchemaWrapper wrapPawn1{0, &clsPawn1};
        MockSchemaWrapper wrapPawn2{0, &clsPawn2};
        MockSchemaWrapper wrapSky{0, &clsSky};
        MockSchemaWrapper wrapOther{0, &clsOther};
        MockSchemaWrapper wrapNullInfo{0, nullptr};

        MockEntityIdentity chunk0[512]{};
        MockEntityIdentity chunk2[512]{};

        chunk0[0].entity = 0x10001000;
        chunk0[0].schemaClass = &wrapPawn1;
        chunk0[1].entity = 0x10002000;
        chunk0[1].schemaClass = &wrapOther;
        chunk0[2].entity = 0; // empty slot
        chunk0[2].schemaClass = &wrapSky;
        chunk0[3].entity = 0x10003000;
        chunk0[3].schemaClass = &wrapNullInfo; // partial chain
        chunk0[5].entity = 0x10004000;
        chunk0[5].schemaClass = &wrapSky;

        chunk2[7].entity = 0x20001000;
        chunk2[7].schemaClass = &wrapPawn2;
        chunk2[9].entity = 0x20002000;
        chunk2[9].schemaClass = &wrapSky;

        MockEntitySystem es{};
        es.chunks[0] = reinterpret_cast<uintptr_t>(chunk0);
        es.chunks[2] = reinterpret_cast<uintptr_t>(chunk2); // non-contiguous chunk

        std::vector<uintptr_t> collectedPawns;
        std::vector<uintptr_t> collectedSkies;
        GameTick::CollectEntities(reinterpret_cast<uintptr_t>(&es), collectedPawns, collectedSkies);

        assert(collectedPawns.size() == 2);
        assert(collectedPawns[0] == 0x10001000);
        assert(collectedPawns[1] == 0x20001000);
        assert(collectedSkies.size() == 2);
        assert(collectedSkies[0] == 0x10004000);
        assert(collectedSkies[1] == 0x20002000);
    }

    fs::remove_all(tempRoot, ec);
    std::puts("PASS: runtime routing, addon revert, exclusions, rollback, stress, skies, camera rig, and entity walker");
    return 0;
}
