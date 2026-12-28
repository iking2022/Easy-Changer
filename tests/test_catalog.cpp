#ifdef NDEBUG
#undef NDEBUG
#endif

#include <atomic>
#include <barrier>
#include <cassert>
#include <chrono>
#include <crtdbg.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

#include "catalog/catalog.h"
#include "catalog/images.h"
#include "catalog/transfer.h"
#include "core/paths.h"
#include "nlohmann/json.hpp"

namespace SkinCatalog::Detail {
std::string ResolveImageUrlJson(const std::string& rawJson, bool small);
Hero ParseHeroRecordJson(const std::string& rawJson, const std::filesystem::path& dataDir);
Mod ParseModRecordJson(const std::string& rawJson, const std::filesystem::path& dataDir);
bool ValidateRedirectTarget(const std::string& baseUrl, const std::string& location, std::string& resolvedOut);
int ResolveDownloadCategoryForTest(int mod, int file);
} // namespace SkinCatalog::Detail

namespace fs = std::filesystem;
using Json = nlohmann::json;

namespace {

fs::path Utf8ToPath(const std::string& s) {
    return fs::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
}

std::string PathToUtf8(const fs::path& p) {
    const auto u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

void AppendU16(std::vector<char>& out, uint16_t v) {
    const char* p = reinterpret_cast<const char*>(&v);
    out.insert(out.end(), p, p + 2);
}

void AppendU32(std::vector<char>& out, uint32_t v) {
    const char* p = reinterpret_cast<const char*>(&v);
    out.insert(out.end(), p, p + 4);
}

// Minimal Source 2 v12 compiled resource stub for cached Format 3 tests.
std::vector<char> BuildMinimalV12Resource() {
    std::vector<char> out;
    // Header (16) + 1 DATA block descriptor (12) + 8 bytes DATA payload = 36
    AppendU32(out, 36);
    AppendU16(out, 12);
    AppendU16(out, 1);
    AppendU32(out, 8);
    AppendU32(out, 1);
    out.insert(out.end(), {'D', 'A', 'T', 'A'});
    AppendU32(out, 8);
    AppendU32(out, 8);
    AppendU32(out, 0);
    AppendU32(out, 0);
    return out;
}

void WriteBytes(const fs::path& path, const void* data, size_t size) {
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    assert(out.is_open());
    out.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
    out.close();
    assert(out.good());
}

void WriteText(const fs::path& path, const std::string& text) {
    WriteBytes(path, text.data(), text.size());
}

std::string ReadText(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    assert(in.is_open());
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

void SeedCachedPackage(const fs::path& dataDir,
                       int modId,
                       int fileId,
                       const std::string& modName,
                       const std::string& variantName,
                       const std::string& originalPath,
                       const std::string& replacementPath,
                       int category = -1) {
    const std::string identity = std::to_string(modId) + "_" + std::to_string(fileId) + "_abcdef012345";
    const fs::path pkgDir = dataDir / "cache" / "packages" / Utf8ToPath(identity);
    const std::vector<char> resourceBytes = BuildMinimalV12Resource();
    WriteBytes(dataDir / "resources" / Utf8ToPath(replacementPath + "_c"),
               resourceBytes.data(),
               resourceBytes.size());

    Json manifest = {
        {"format", 3},
        {"mod", modId},
        {"file", fileId},
        {"name", modName},
        {"variants", Json::array({
            {
                {"name", variantName},
                {"routes", Json::array({
                    {{"original", originalPath}, {"replacement", replacementPath}}
                })}
            }
        })}
    };
    if (category >= 0) {
        manifest["category"] = category;
    }
    WriteText(pkgDir / "manifest.json", manifest.dump(2));
}

fs::path FindAssetsDir(int argc, char** argv) {
    if (argc >= 2 && argv[1] && argv[1][0] != '\0') {
        return Utf8ToPath(argv[1]);
    }
    for (const fs::path& candidate : {fs::path("assets"), fs::path("../assets"), fs::path("../../assets")}) {
        if (fs::exists(candidate / "heroes.json")) {
            return candidate;
        }
    }
    return fs::path("assets");
}

} // namespace

int main(int argc, char** argv) {
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);

    const fs::path assetsDir = FindAssetsDir(argc, argv);
    assert(fs::exists(assetsDir / "heroes.json"));
    assert(fs::exists(assetsDir / "portraits.json"));
    assert(fs::is_regular_file(assetsDir / "easychanger.png"));
    assert(fs::is_regular_file(assetsDir / "Phosphor-LICENSE.txt"));

    const fs::path tempRoot = fs::temp_directory_path() / "deadlock_skinmod_test_catalog";
    std::error_code ec;
    fs::remove_all(tempRoot, ec);
    fs::create_directories(tempRoot, ec);
    assert(fs::exists(tempRoot));

    // Archive GETs retry only transient transport failures. No network required.
    {
        using namespace SkinCatalog::Transfer;
        assert(RetryWinHttp(ERROR_WINHTTP_TIMEOUT) && RetryWinHttp(ERROR_WINHTTP_CONNECTION_ERROR));
        assert(RetryWinHttp(ERROR_WINHTTP_CANNOT_CONNECT) && RetryWinHttp(ERROR_WINHTTP_NAME_NOT_RESOLVED));
        assert(!RetryWinHttp(ERROR_WINHTTP_SECURE_FAILURE));
        assert(RetryStatus(408) && RetryStatus(502) && RetryStatus(503) && RetryStatus(504));
        assert(!RetryStatus(403) && !RetryStatus(404) && !RetryStatus(429));
        int requests = 0, waits = 0;
        auto wait = [&](int attempt, const Interrupted&) {
            ++waits;
            assert(attempt == waits && attempt == requests);
        };
        Download([&] { if (++requests < 3) throw Interrupted("connection lost"); }, wait);
        assert(requests == 3 && waits == 2);
        requests = waits = 0;
        try {
            Download([&] { ++requests; throw Interrupted("timeout"); }, wait);
            assert(false);
        } catch (const Interrupted&) {
            assert(requests == 3 && waits == 2);
        }
        requests = waits = 0;
        try {
            Download([&] { ++requests; throw std::runtime_error("invalid redirect"); }, wait);
            assert(false);
        } catch (const std::runtime_error&) {
            assert(requests == 1 && waits == 0);
        }
    }

    // 1. URL domain whitelist enforcement.
    {
        assert(SkinCatalog::IsAllowedUrl("https://gamebanana.com/mods/650634"));
        assert(SkinCatalog::IsAllowedUrl("https://files.gamebanana.com/mods/test.zip"));
        assert(SkinCatalog::IsAllowedUrl("https://images.gamebanana.com/img/ico/ModCategory/6931c832e8ce3.png"));
        assert(SkinCatalog::IsAllowedUrl("https://GameBanana.COM/apiv11/Mod/600744/ProfilePage"));
        assert(SkinCatalog::IsAllowedUrl("https://cdn-2.files.gamebanana.com:443/a%20b.png?x=1"));

        assert(!SkinCatalog::IsAllowedUrl("http://gamebanana.com/mods/650634"));
        assert(!SkinCatalog::IsAllowedUrl("https://evil-gamebanana.com/file.zip"));
        assert(!SkinCatalog::IsAllowedUrl("https://gamebanana.com.evil.com/file.zip"));
        assert(!SkinCatalog::IsAllowedUrl("https://gamebanana.com:8443/mods/650634"));
        assert(!SkinCatalog::IsAllowedUrl("https://user@gamebanana.com/mods/650634"));
        assert(!SkinCatalog::IsAllowedUrl("https://@gamebanana.com/mods/650634"));
        assert(!SkinCatalog::IsAllowedUrl("https://cdn\\files.gamebanana.com/x"));
        assert(!SkinCatalog::IsAllowedUrl("https://cdn%2Ffiles.gamebanana.com/x"));
        assert(!SkinCatalog::IsAllowedUrl("https://-cdn.gamebanana.com/x"));
        assert(!SkinCatalog::IsAllowedUrl("https://cdn-.gamebanana.com/x"));
        assert(!SkinCatalog::IsAllowedUrl("https://" + std::string(64, 'a') + ".gamebanana.com/x"));
        assert(!SkinCatalog::IsAllowedUrl("https://..gamebanana.com/file.zip"));
        assert(!SkinCatalog::IsAllowedUrl("file:///C:/Windows/win.ini"));
        assert(!SkinCatalog::IsAllowedUrl("cmd://calc"));
        assert(!SkinCatalog::IsAllowedUrl(""));
    }

    // 2. Corrupt/truncated config.json recovers gracefully without throwing and preserves enabled=true, empty choices.
    {
        const fs::path corruptData = tempRoot / "corrupt_data";
        WriteText(corruptData / "config.json", "{broken json");
        WriteText(corruptData / "servers.json", R"({"choice":"unlisted"})");

        SkinCatalog::Initialize(assetsDir, corruptData, true);
        const auto snap = SkinCatalog::Get();
        assert(snap.initialized);
        assert(snap.enabled);
        assert(snap.choices.empty());
        assert(Json::parse(SkinCatalog::SnapshotJson()).at("servers").at("choice") == "auto");
        assert(!snap.heroes.empty());
        assert(SkinCatalog::ToggleKey() == VK_F6);
        SkinCatalog::Shutdown();
        assert(!SkinCatalog::Get().initialized);
    }

    // 3. Valid config.json round-trips enabled flag, hotkey, hero choice, and skybox selection across Shutdown + re-Initialize.
    {
        // Use a non-ASCII UTF-8 directory component to validate UTF-8 path handling.
        const fs::path roundTripData = tempRoot / Utf8ToPath("roundtrip_\xD0\xB4\xD0\xB0\xD0\xBD\xD0\xBD\xD1\x8B\xD0\xB5");
        SeedCachedPackage(roundTripData,
                          9001,
                          8001,
                          "Haze Cyber Skin",
                          "Default variant",
                          "models/heroes_wip/haze/haze.vmdl",
                          "models/skinmod/9001_8001_abcdef012345_3/11111111.vmdl");
        SeedCachedPackage(roundTripData,
                          600744,
                          1514334,
                          "Skybox Replacement",
                          "pak05_dir",
                          "materials/skybox/sky_dl_dusk03.vmat",
                          "materials/skinmod/600744_1514334_abcdef012345_3/22222222.vmat");

        WriteText(roundTripData / "servers.json", R"({"choice":"sto2"})");
        SkinCatalog::Initialize(assetsDir, roundTripData, true);
        assert(SkinCatalog::Get().initialized);
        assert(SkinCatalog::Get().downloads.size() == 2);
        assert(SkinCatalog::ToggleKey() == VK_F6);

        assert(SkinCatalog::Select(33306, {9001, 8001, 0}));
        assert(SkinCatalog::SelectSky(5));
        assert(SkinCatalog::Skies().current == 5);
        assert(SkinCatalog::SetEnabled(false));
        assert(!SkinCatalog::Get().enabled);
        SkinCatalog::Shutdown();

        // Re-initialize offline and verify persisted state.
        SkinCatalog::Initialize(assetsDir, roundTripData, true);
        const auto reloaded = SkinCatalog::Get();
        const auto servers = Json::parse(SkinCatalog::SnapshotJson()).at("servers");
        assert(servers.at("choice") == "sto2" && servers.at("active").is_array() &&
               servers.at("active").empty() && servers.at("pending") == true);
        assert(reloaded.initialized);
        assert(!reloaded.enabled);
        assert(reloaded.choices.size() == 2);
        assert(reloaded.choices.at(33306).mod == 9001);
        assert(reloaded.choices.at(33306).file == 8001);
        assert(reloaded.choices.at(33306).variant == 0);
        assert(reloaded.choices.at(1).mod == 600744);
        assert(reloaded.choices.at(1).file == 1514334);
        assert(reloaded.choices.at(1).variant == 0);
        assert(SkinCatalog::Skies().current == 5);
        assert(SkinCatalog::ToggleKey() == VK_F6);
        SkinCatalog::Shutdown();

        // Verify custom hotkey persistence from config.json survives re-initialization and SaveJson.
        WriteText(roundTripData / "servers.json", R"({"choice":"sto2,dsto,hel,dhel,waw"})");
        auto cfg = Json::parse(ReadText(roundTripData / "config.json"));
        cfg["hotkey"] = VK_F7;
        WriteText(roundTripData / "config.json", cfg.dump(2));

        SkinCatalog::Initialize(assetsDir, roundTripData, true);
        const auto multiple = Json::parse(SkinCatalog::SnapshotJson()).at("servers");
        assert(multiple.at("choice") == "sto2,dsto,hel,dhel,waw" && multiple.at("pending") == true);
        assert(SkinCatalog::ToggleKey() == VK_F7);
        assert(SkinCatalog::SetEnabled(true));
        SkinCatalog::Shutdown();

        SkinCatalog::Initialize(assetsDir, roundTripData, true);
        assert(SkinCatalog::Get().enabled);
        assert(SkinCatalog::ToggleKey() == VK_F7);

        // Verify clearing skybox and invalid selection error handling.
        assert(SkinCatalog::SelectSky(0));
        assert(SkinCatalog::Skies().current == 0);
        assert(!SkinCatalog::SelectSky(99));
        // The profile can stop listing one archive. A local sky still works,
        // and a missing remote archive must not leave the UI waiting.
        SkinCatalog::Mod skyProfile{};
        skyProfile.id = 600744;
        SkinCatalog::SetOfflineData({}, {skyProfile});
        assert(SkinCatalog::SelectSky(5));
        assert(!SkinCatalog::SelectSky(15));
        const auto skies = SkinCatalog::Skies();
        assert(skies.current == 5 && skies.pending == 0);
        assert(skies.status.find("unavailable") != std::string::npos);
        assert(!SkinCatalog::Select(33306, {999999, 1, 0}));
        assert(!SkinCatalog::Get().error.empty());
        assert(!SkinCatalog::Select(0, {9001, 8001, 0}));
        assert(SkinCatalog::HeroPortrait(1).empty());
        assert(SkinCatalog::CategoryPortrait(33306).empty());
        SkinCatalog::Shutdown();
    }

    // Exercise the real cleanup worker on generated files and an installed skin.
    {
        const auto data = tempRoot / "cleanup";
        const auto previews = data / "resources/panorama/images/skinmod/previews";
        const std::vector<fs::path> temporary = {
            data / "cache/hero_33311.png", data / "cache/hero_33311.png.tmp",
            data / "cache/mod_789.json", data / "cache/hero_1.png", data / "cache/heroes.json.tmp",
            data / "cache/mod_789_2.jpg", data / "cache/thumb_789.jpg", data / "cache/downloads/123.zip.part",
            previews / "thumb_789.vtex_c", previews / "mod_789_0.vtex_c.tmp", previews / "hero_33311.vtex_c"
        };
        const std::vector<fs::path> keep = {
            data / "cache/custom.jpg", data / "cache/downloads/123.zip", data / "cache/downloads/custom.part",
            data / "cache/packages/test/download.zip", previews / "custom.vtex_c", data / "cache/nested/hero_12.png"
        };
        for (const auto& file : temporary) WriteText(file, "cache");
        for (const auto& file : keep) WriteText(file, "keep");
        SeedCachedPackage(data, 9001, 8001, "Haze", "Default", "models/heroes_wip/haze/haze.vmdl",
                          "models/skinmod/9001_8001_abcdef012345_3/11111111.vmdl", 33311);
        WriteText(data / "config.json", R"({"enabled":false,"choices":{"33311":{"mod":9001,"file":8001,"variant":0}}})");
        const auto config = ReadText(data / "config.json");
        SkinCatalog::Initialize(assetsDir, data, false);
        auto clean = [] {
            SkinCatalog::ClearCache();
            for (int i = 0; i < 500 && SkinCatalog::Get().clearingCache; ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            assert(!SkinCatalog::Get().clearingCache);
        };
        clean();
        for (const auto& file : temporary) assert(!fs::exists(file));
        for (const auto& file : keep) assert(ReadText(file) == "keep");
        assert(ReadText(data / "config.json") == config);
        assert(fs::exists(data / "resources/panorama/images/easychanger/tile_0.vtex_c"));
        assert(SkinCatalog::Get().choices.at(33311).file == 8001);
        clean();
        assert(SkinCatalog::Get().cacheReport == "Кэш уже пуст");
        SkinCatalog::Shutdown();
        SkinCatalog::Initialize(assetsDir, data, true);
        assert(SkinCatalog::Get().downloads.size() == 1 && SkinCatalog::Get().choices.at(33311).file == 8001);
        SkinCatalog::Shutdown();
    }

    // 4. Online mode Initialize + clean immediate Shutdown (worker thread start/stop without network calls).
    {
        const fs::path onlineLifecycleData = tempRoot / "online_lifecycle";
        WriteText(onlineLifecycleData / "config.json",
                  R"({"version":1,"enabled":true,"hotkey":"bad","choices":{"bad_key":{"mod":1,"file":2,"variant":0}}})");
        SkinCatalog::Initialize(assetsDir, onlineLifecycleData, false);
        assert(SkinCatalog::Get().initialized);
        assert(SkinCatalog::Get().enabled);
        assert(SkinCatalog::ToggleKey() == VK_F6);
        assert(SkinCatalog::Get().choices.empty());
        SkinCatalog::Browse(0, 1);
        SkinCatalog::Details(0);
        // Two teardown callers must never join the same worker concurrently.
        std::barrier start(3);
        auto stop = [&] {
            start.arrive_and_wait();
            SkinCatalog::Shutdown();
        };
        std::thread first(stop);
        std::thread second(stop);
        start.arrive_and_wait();
        first.join();
        second.join();
        assert(!SkinCatalog::Get().initialized);
        SkinCatalog::Initialize(assetsDir, onlineLifecycleData, false);
        assert(SkinCatalog::Get().initialized);
        SkinCatalog::Shutdown();
        assert(!SkinCatalog::Get().initialized);
    }

    // 5. Read-only preferred dataDir fallback + Revision() + SetOfflineData + SnapshotJson() + preview vtex_c path.
    {
        const fs::path blockedPreferred = tempRoot / "readonly_anchor_file";
        WriteText(blockedPreferred, "not a directory");
        const fs::path fallbackData = tempRoot / "fallback_data";
        const fs::path resolvedData = Paths::ResolveDataDir(blockedPreferred, fallbackData);
        assert(resolvedData == fallbackData);

        SeedCachedPackage(resolvedData,
                          9002,
                          8002,
                          "Abrams Classic",
                          "Variant A",
                          "models/heroes_wip/bull/bull.vmdl",
                          "models/skinmod/9002_8002_abcdef012345_3/33333333.vmdl");

        // Panorama resolves s2r://.../*.vtex to the mounted *.vtex_c on disk.
        const auto previewDir = resolvedData / "resources/panorama/images/skinmod/previews";
        const auto sample = resolvedData / "cache/sample.pgm";
        WriteText(sample, "P5\n2 1\n255\nAB");
        for (const auto* name : {"hero_33306", "thumb_777", "mod_777_0", "mod_600744_0"}) {
            assert(SkinImages::WritePreviewVtex(sample, previewDir / (std::string(name) + ".vtex_c")));
        }

        SkinCatalog::Initialize(assetsDir, resolvedData, true);
        assert(SkinCatalog::Select(33306, {9002, 8002, 0}));

        const uint64_t revBeforeOffline = SkinCatalog::Revision();
        SkinCatalog::Hero h{};
        h.id = 33306;
        h.count = 1;
        h.name = "Abrams";
        h.iconUrl = "https://images.gamebanana.com/img/ico/ModCategory/abrams.png";
        h.icon = PathToUtf8(resolvedData / "cache/hero_33306.png");

        SkinCatalog::Mod m{};
        m.id = 777;
        m.name = "Test Skin";
        m.author = "Maker";
        m.url = "https://gamebanana.com/mods/777";
        m.downloads = 42;
        m.likes = 7;
        m.thumbnailUrl = "https://images.gamebanana.com/img/ss/mods/777.jpg";
        m.thumbnail = PathToUtf8(resolvedData / "cache/thumb_777.jpg");
        m.imageUrls = {"https://images.gamebanana.com/img/ss/mods/777_0.jpg"};
        m.images = {PathToUtf8(resolvedData / "cache/mod_777_0.jpg")};
        m.tags = {"Model"};
        m.captions = {"Front"};
        m.files = {{8002, 1024, "abrams.zip", "https://files.gamebanana.com/mods/abrams.zip", "0123456789abcdef0123456789abcdef"}};

        SkinCatalog::SetOfflineData({h}, {m});
        const uint64_t revAfterOffline = SkinCatalog::Revision();
        assert(revAfterOffline > revBeforeOffline);

        assert(SkinCatalog::SetEnabled(false));
        const uint64_t revAfterDisable = SkinCatalog::Revision();
        assert(revAfterDisable > revAfterOffline);

        assert(SkinCatalog::SetEnabled(true));
        const uint64_t revAfterEnable = SkinCatalog::Revision();
        assert(revAfterEnable > revAfterDisable);

        const std::string rawJson = SkinCatalog::SnapshotJson();
        const Json snap = Json::parse(rawJson);
        assert(snap.is_object());

        for (const char* key : {"revision", "enabled", "hotkey", "hero", "page", "total", "hasMore",
                                "loading", "working", "progress", "downloadBytes", "downloadTotal", "status", "error", "heroes",
                                "mods", "downloads", "choices", "skies", "runtime"}) {
            assert(snap.contains(key));
        }

        assert(snap.at("revision").get<uint64_t>() == SkinCatalog::Revision());
        assert(snap.at("enabled").get<bool>() == true);
        assert(snap.at("hotkey").get<int>() == VK_F6);

        assert(snap.at("heroes").is_array() && snap.at("heroes").size() == 1);
        const auto& jHero = snap.at("heroes").at(0);
        for (const char* key : {"id", "count", "name", "icon", "iconVtex"}) {
            assert(jHero.contains(key));
        }
        assert(jHero.at("iconVtex") == "s2r://panorama/images/skinmod/previews/hero_33306.vtex");

        assert(snap.at("mods").is_array() && snap.at("mods").size() == 1);
        const auto& jMod = snap.at("mods").at(0);
        for (const char* key : {"id", "name", "author", "url", "downloads", "likes", "thumbnail",
                                "thumbnailVtex", "images", "imageVtexes", "tags", "captions", "files"}) {
            assert(jMod.contains(key));
        }
        assert(jMod.at("thumbnailVtex") == "s2r://panorama/images/skinmod/previews/thumb_777.vtex");
        assert(jMod.at("imageVtexes").is_array() && jMod.at("imageVtexes").size() == 1);
        assert(jMod.at("imageVtexes").at(0) == "s2r://panorama/images/skinmod/previews/mod_777_0.vtex");

        assert(snap.at("downloads").is_array() && snap.at("downloads").size() == 1);
        const auto& jDl = snap.at("downloads").at(0);
        for (const char* key : {"mod", "file", "category", "name", "variants"}) {
            assert(jDl.contains(key));
        }

        assert(snap.at("choices").is_object() && snap.at("choices").contains("33306"));
        const auto& jChoice = snap.at("choices").at("33306");
        assert(jChoice.at("mod").get<int>() == 9002);
        assert(jChoice.at("file").get<int>() == 8002);
        assert(jChoice.at("variant").get<int>() == 0);

        const auto& jSkies = snap.at("skies");
        assert(jSkies.is_object());
        for (const char* key : {"current", "pending", "loading", "downloading", "progress", "status", "items"}) {
            assert(jSkies.contains(key));
        }
        assert(jSkies.at("items").is_array() && jSkies.at("items").size() == 31);
        const auto& jSky0 = jSkies.at("items").at(0);
        for (const char* key : {"pak", "file", "name", "preview", "previewVtex"}) {
            assert(jSky0.contains(key));
        }

        const auto& jRuntime = snap.at("runtime");
        assert(jRuntime.is_object());
        for (const char* key : {"ready", "enabled", "refreshing", "routes", "redirects", "modelChanges", "message"}) {
            assert(jRuntime.contains(key));
        }
        assert(jRuntime.at("ready").get<bool>() == false);

        SkinCatalog::Mod sky{};
        sky.id = 600744;
        sky.images = {"sky.jpg", "missing.jpg"};
        sky.captions = {"pak01", "pak02"};
        SkinCatalog::SetOfflineData({h}, {sky});
        const auto skies = SkinCatalog::Skies();
        assert(skies.skies.at(0).previewVtex == "s2r://panorama/images/skinmod/previews/mod_600744_0.vtex");
        assert(skies.skies.at(1).previewVtex.empty());

        // A non-UTF-8 byte in a local string cannot invalidate the whole UI snapshot.
        m.name = "Skin \xFF!";
        SkinCatalog::SetOfflineData({h}, {m});
        const auto repaired = Json::parse(SkinCatalog::SnapshotJson());
        assert(repaired.at("mods").at(0).at("name") == "Skin \xEF\xBF\xBD!");
        assert(repaired.at("heroes").at(0).at("name") == h.name);

        SkinCatalog::Shutdown();
    }

    // 6. Null JSON fields in GameBanana hero/mod parsing, empty ImageUrl, and redirect hop validation.
    {
        assert(SkinCatalog::Detail::ResolveImageUrlJson(R"({"_sBaseUrl":null,"_sFile":"a.jpg"})", false).empty());
        assert(SkinCatalog::Detail::ResolveImageUrlJson(R"({"_sBaseUrl":"https://images.gamebanana.com","_sFile530":null,"_sFile":null})", false).empty());
        assert(SkinCatalog::Detail::ResolveImageUrlJson(R"({"_sBaseUrl":"https://images.gamebanana.com","_sFile220":null,"_sFile":"fallback.jpg"})", true) ==
               "https://images.gamebanana.com/fallback.jpg");
        assert(SkinCatalog::Detail::ResolveImageUrlJson(R"({"_sBaseUrl":"https://images.gamebanana.com/","_sFile530":"big.jpg"})", false) ==
               "https://images.gamebanana.com/big.jpg");

        const auto nullHero = SkinCatalog::Detail::ParseHeroRecordJson(
            R"({"_idRow":33306,"_nItemCount":null,"_sName":"Abrams","_sIconUrl":null})",
            tempRoot / "null_parse");
        assert(nullHero.id == 33306);
        assert(nullHero.count == 0);
        assert(nullHero.name == "Abrams");
        assert(nullHero.iconUrl.empty());

        const auto badHero = SkinCatalog::Detail::ParseHeroRecordJson(
            R"({"_idRow":null,"_nItemCount":5,"_sName":null,"_sIconUrl":null})",
            tempRoot / "null_parse");
        assert(badHero.id == 0 && badHero.name.empty());

        const std::string nullModPayload = R"({
            "_idRow": 555,
            "_sName": null,
            "_sProfileUrl": null,
            "_nDownloadCount": null,
            "_nLikeCount": null,
            "_aSubmitter": { "_sName": null },
            "_aPreviewMedia": {
                "_aImages": [
                    { "_sBaseUrl": "https://images.gamebanana.com", "_sFile220": null, "_sFile530": null, "_sFile": null, "_sCaption": null }
                ]
            },
            "_aFiles": [
                { "_idRow": 10, "_nFilesize": null, "_sFile": "skin.zip", "_sDownloadUrl": null, "_sMd5Checksum": null, "_bIsArchived": null },
                { "_idRow": 11, "_nFilesize": 100, "_sFile": "old.zip", "_sDownloadUrl": "https://files.gamebanana.com/mods/old.zip", "_sMd5Checksum": "abc", "_bIsArchived": true }
            ],
            "_aTags": [ null, { "_sTitle": null }, "Skin" ]
        })";
        const auto parsedMod = SkinCatalog::Detail::ParseModRecordJson(nullModPayload, tempRoot / "null_parse");
        assert(parsedMod.id == 555);
        assert(parsedMod.name.empty());
        assert(parsedMod.author.empty());
        assert(parsedMod.downloads == 0 && parsedMod.likes == 0);
        assert(parsedMod.thumbnailUrl.empty());
        assert(parsedMod.imageUrls.size() == 1 && parsedMod.imageUrls[0].empty());
        assert(parsedMod.captions.size() == 1 && parsedMod.captions[0].empty());
        assert(parsedMod.files.size() == 1 && parsedMod.files[0].id == 10 && parsedMod.files[0].bytes == 0);
        assert(parsedMod.tags.size() == 1 && parsedMod.tags[0] == "Skin");

        std::string resolved;
        assert(SkinCatalog::Detail::ValidateRedirectTarget("https://gamebanana.com/dl/1", "https://files.gamebanana.com/mods/a.zip", resolved));
        assert(resolved == "https://files.gamebanana.com/mods/a.zip");
        assert(SkinCatalog::Detail::ValidateRedirectTarget("https://gamebanana.com/dl/1", "/mods/a.zip", resolved));
        assert(resolved == "https://gamebanana.com/mods/a.zip");
        assert(!SkinCatalog::Detail::ValidateRedirectTarget("https://gamebanana.com/dl/1", "https://evil.com/a.zip", resolved));
        assert(!SkinCatalog::Detail::ValidateRedirectTarget("https://gamebanana.com/dl/1", "http://gamebanana.com/mods/a.zip", resolved));
        assert(!SkinCatalog::Detail::ValidateRedirectTarget("https://gamebanana.com/dl/1", "//evil.com/a.zip", resolved));
        assert(!SkinCatalog::Detail::ValidateRedirectTarget("https://gamebanana.com/dl/1", "//cdn\\files.gamebanana.com/a.zip", resolved));
        assert(!SkinCatalog::Detail::ValidateRedirectTarget("https://gamebanana.com/dl/1", "file:///C:/Windows/win.ini", resolved));
    }

    // 7. Concurrent Select / SetEnabled / SelectSky serialization & atomic SnapshotJson() consistency.
    {
        const fs::path concData = tempRoot / "concurrent_data";
        SeedCachedPackage(concData,
                          9101,
                          8101,
                          "Skin A",
                          "Default",
                          "models/heroes_wip/haze/haze.vmdl",
                          "models/skinmod/9101_8101_abcdef012345_3/44444444.vmdl");
        SeedCachedPackage(concData,
                          600744,
                          1514334,
                          "Skybox Replacement",
                          "pak05_dir",
                          "materials/skybox/sky_dl_dusk03.vmat",
                          "materials/skinmod/600744_1514334_abcdef012345_3/55555555.vmat");

        SkinCatalog::Initialize(assetsDir, concData, true);
        std::atomic<bool> stop{false};
        std::atomic<uint64_t> maxReaderRev{0};

        std::thread tSelect([&] {
            for (int i = 0; i < 60; ++i) {
                if (i % 2 == 0) {
                    assert(SkinCatalog::Select(33306, {9101, 8101, 0}));
                } else {
                    assert(SkinCatalog::Select(33306, {}));
                }
            }
        });
        std::thread tEnable([&] {
            for (int i = 0; i < 60; ++i) {
                assert(SkinCatalog::SetEnabled((i % 2) == 0));
            }
        });
        std::thread tSky([&] {
            for (int i = 0; i < 60; ++i) {
                assert(SkinCatalog::SelectSky((i % 2) == 0 ? 5 : 0));
            }
        });
        std::thread tReader([&] {
            uint64_t lastRev = 0;
            while (!stop.load()) {
                const Json snap = Json::parse(SkinCatalog::SnapshotJson());
                const uint64_t rev = snap.at("revision").get<uint64_t>();
                assert(rev >= lastRev);
                lastRev = rev;

                const auto& choices = snap.at("choices");
                const int skyCur = snap.at("skies").at("current").get<int>();
                if (choices.contains("1")) {
                    assert(skyCur == 5);
                } else {
                    assert(skyCur == 0);
                }
            }
            maxReaderRev.store(lastRev);
        });

        tSelect.join();
        tEnable.join();
        tSky.join();
        stop.store(true);
        tReader.join();

        assert(maxReaderRev.load() > 0);
        const auto finalSnap = SkinCatalog::Get();
        const Json persisted = Json::parse(ReadText(concData / "config.json"));
        assert(persisted.at("enabled").get<bool>() == finalSnap.enabled);
        assert(persisted.at("choices").size() == finalSnap.choices.size());
        SkinCatalog::Shutdown();
    }

    // 8. Download::category persistence across reload, legacy manifest fallback, SnapshotJson exposure, and offline equip.
    {
        const fs::path catData = tempRoot / "category_persistence";
        // Legacy manifest without "category" field must load with category == 0.
        SeedCachedPackage(catData,
                          9201,
                          8201,
                          "Legacy Hero Skin",
                          "Default",
                          "models/heroes_wip/haze/haze.vmdl",
                          "models/skinmod/9201_8201_abcdef012345_3/66666666.vmdl",
                          -1);
        // Modern manifest with "category": 33306 and two variants.
        {
            const std::string identity = "9202_8202_abcdef012345";
            const fs::path pkgDir = catData / "cache" / "packages" / Utf8ToPath(identity);
            const std::vector<char> resourceBytes = BuildMinimalV12Resource();
            WriteBytes(catData / "resources" / "models/skinmod/9202_8202_abcdef012345_3/77777777.vmdl_c",
                       resourceBytes.data(),
                       resourceBytes.size());
            WriteBytes(catData / "resources" / "models/skinmod/9202_8202_abcdef012345_3/88888888.vmdl_c",
                       resourceBytes.data(),
                       resourceBytes.size());
            Json manifest = {
                {"format", 3},
                {"mod", 9202},
                {"file", 8202},
                {"category", 33306},
                {"name", "Abrams Dual Variant"},
                {"variants", Json::array({
                    {
                        {"name", "Style One"},
                        {"routes", Json::array({
                            {{"original", "models/heroes_wip/bull/bull.vmdl"},
                             {"replacement", "models/skinmod/9202_8202_abcdef012345_3/77777777.vmdl"}}
                        })}
                    },
                    {
                        {"name", "Style Two"},
                        {"routes", Json::array({
                            {{"original", "models/heroes_wip/bull/bull.vmdl"},
                             {"replacement", "models/skinmod/9202_8202_abcdef012345_3/88888888.vmdl"}}
                        })}
                    }
                })}
            };
            WriteText(pkgDir / "manifest.json", manifest.dump(2));
        }

        SkinCatalog::Initialize(assetsDir, catData, true);
        const auto dls = SkinCatalog::Get().downloads;
        assert(dls.size() == 2);
        auto findDl = [&](int modId) -> const SkinCatalog::Download* {
            for (const auto& d : dls) {
                if (d.mod == modId) return &d;
            }
            return nullptr;
        };
        assert(findDl(9201) && findDl(9201)->category == 0);
        assert(findDl(9202) && findDl(9202)->category == 33306 && findDl(9202)->variants.size() == 2);

        // Verify SnapshotJson()["downloads"] exposes category for every entry.
        const Json snap = Json::parse(SkinCatalog::SnapshotJson());
        bool sawLegacy = false;
        bool sawAbrams = false;
        for (const auto& entry : snap.at("downloads")) {
            assert(entry.contains("category"));
            if (entry.at("mod").get<int>() == 9201) {
                assert(entry.at("category").get<int>() == 0);
                sawLegacy = true;
            } else if (entry.at("mod").get<int>() == 9202) {
                assert(entry.at("category").get<int>() == 33306);
                sawAbrams = true;
            }
        }
        assert(sawLegacy && sawAbrams);

        // Verify DownloadFile category resolution rules (skybox overrides hero, hero browse, active choice, existing download).
        assert(SkinCatalog::Detail::ResolveDownloadCategoryForTest(9202, 8202) == 33306);
        assert(SkinCatalog::Detail::ResolveDownloadCategoryForTest(600744, 1514334) == 1);
        SkinCatalog::Browse(33307, 1);
        assert(SkinCatalog::Detail::ResolveDownloadCategoryForTest(9999, 1111) == 33307);
        assert(SkinCatalog::Detail::ResolveDownloadCategoryForTest(600744, 1514334) == 1);

        // Offline equip of variant 1, reload persistence, and Reset to Default.
        assert(SkinCatalog::Select(33306, {9202, 8202, 1}));
        SkinCatalog::Shutdown();

        SkinCatalog::Initialize(assetsDir, catData, true);
        const auto reloaded = SkinCatalog::Get();
        assert(reloaded.choices.at(33306).mod == 9202);
        assert(reloaded.choices.at(33306).variant == 1);
        bool persistedCat = false;
        for (const auto& d : reloaded.downloads) {
            if (d.mod == 9202 && d.category == 33306) {
                persistedCat = true;
            }
        }
        assert(persistedCat);
        assert(SkinCatalog::Select(33306, {}));
        assert(!SkinCatalog::Get().choices.contains(33306));
        SkinCatalog::Shutdown();
    }

    // 9. Valid grayscale images exercise both the single-axis and pixel limits.
    {
        const fs::path dir = tempRoot / "preview_limits";
        const fs::path source = dir / "source.pgm";
        const fs::path target = dir / "preview.vtex_c";
        const auto writePgm = [&](size_t w, size_t h) {
            std::string pixels = "P5\n" + std::to_string(w) + " " + std::to_string(h) + "\n255\n";
            pixels.append(w * h, 'x');
            WriteText(source, pixels);
        };
        writePgm(8193, 1);
        assert(!SkinImages::WritePreviewVtex(source, target));
        assert(!fs::exists(target));
        writePgm(4097, 4096);
        assert(!SkinImages::WritePreviewVtex(source, target));
        assert(!fs::exists(target));
        writePgm(8192, 1);
        assert(SkinImages::WritePreviewVtex(source, target));
        assert(fs::file_size(target) == 68 + 1024 * 4);
    }

    // 10. The packaged atlas must work offline and preserve RGBA through each tile boundary.
    {
        const auto dataDir = tempRoot / "atlas_data";
        const auto tiles = dataDir / "resources/panorama/images/easychanger";
        const auto atlasFile = assetsDir / "easychanger.png";
        SkinCatalog::Initialize(assetsDir, dataDir, true);
        assert(Json::parse(SkinCatalog::SnapshotJson()).at("atlasReady") == true);
        SkinCatalog::Shutdown();

        assert(SkinImages::WritePreviewVtex(atlasFile, tempRoot / "atlas.vtex_c"));
        const auto atlas = ReadText(tempRoot / "atlas.vtex_c");
        assert(atlas.size() == 68 + 1024 * 896 * 4);
        for (int i = 0; i < 54; ++i) {
            const auto tile = ReadText(tiles / ("tile_" + std::to_string(i) + ".vtex_c"));
            assert(tile.size() == 68 + 120 * 120 * 4);
            assert(tile[48] == 120 && tile[50] == 120 && tile[54] == 4);
            const int x = (i % 8) * 128 + 4;
            const int y = (i / 8) * 128 + 4;
            for (int row = 0; row < 120; ++row) {
                const auto* src = atlas.data() + 68 + ((y + row) * 1024 + x) * 4;
                assert(std::memcmp(src, tile.data() + 68 + row * 120 * 4, 120 * 4) == 0);
            }
        }
        const auto portrait = tiles / "tile_0.vtex_c";
        const auto logo = tiles / "tile_42.vtex_c";
        fs::last_write_time(portrait, fs::last_write_time(portrait) - std::chrono::hours(1));
        const auto previousTime = fs::last_write_time(portrait);
        const auto original = ReadText(logo);
        WriteText(logo, std::string(original.size(), 'x'));
        assert(SkinImages::PrepareMenuAtlas(atlasFile, tiles));
        assert(ReadText(logo) == original);
        assert(fs::last_write_time(portrait) == previousTime);

        SkinCatalog::Initialize(tempRoot / "missing_assets", dataDir, true);
        assert(SkinCatalog::Get().initialized && !SkinCatalog::Get().atlasReady);
        SkinCatalog::Shutdown();
    }

    fs::remove_all(tempRoot, ec);
    return 0;
}
