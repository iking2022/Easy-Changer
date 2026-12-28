#ifdef NDEBUG
#undef NDEBUG
#endif

#include <cassert>
#include <climits>
#include <crtdbg.h>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

#include "catalog/catalog.h"
#include "nlohmann/json.hpp"
#include "ui/panorama_bridge.h"
#include "ui/ui_bundle.h"
#include "ui/ui_controller.h"

namespace PanoramaBridge::Detail {
std::string BuildSnapshotScriptForTest(const std::string& json);
bool TryExtractDirectRpcForTest(const char* text, std::string& out);
bool TryExtractFormattedRpcForTest(std::string& out, const char* fmt, ...);
bool StepToggleHotkeyForTest(bool foreground, bool keyDown, bool& wasDown);
} // namespace PanoramaBridge::Detail

namespace fs = std::filesystem;
using Json = nlohmann::json;

namespace {

struct RecordedCalls {
    int total = 0;
    int refreshHeroes = 0;
    int browseCalls = 0;
    int browseCategory = 0;
    int browsePage = 0;
    std::string browseSearch;
    int browseSort = 0;
    int detailsCalls = 0;
    int detailsMod = 0;
    int downloadCalls = 0;
    int downloadMod = 0;
    int downloadFile = 0;
    int selectCalls = 0;
    int selectCategory = 0;
    int selectMod = 0;
    int selectFile = 0;
    int selectVariant = 0;
    int clearHeroCalls = 0;
    int clearHeroCategory = 0;
    int loadSkies = 0;
    int selectSkyCalls = 0;
    int selectSkyPak = 0;
    int setEnabledCalls = 0;
    bool setEnabledValue = false;
    int openUrlCalls = 0;
    std::string openUrlValue;
    int closeCalls = 0;
};

UiController::Actions MakeRecorder(RecordedCalls& rec) {
    UiController::Actions a;
    a.refreshHeroes = [&] {
        ++rec.total;
        ++rec.refreshHeroes;
    };
    a.browse = [&](int category, int page, const std::string& search, int sort) {
        ++rec.total;
        ++rec.browseCalls;
        rec.browseCategory = category;
        rec.browsePage = page;
        rec.browseSearch = search;
        rec.browseSort = sort;
    };
    a.details = [&](int mod) {
        ++rec.total;
        ++rec.detailsCalls;
        rec.detailsMod = mod;
    };
    a.download = [&](int mod, int file) {
        ++rec.total;
        ++rec.downloadCalls;
        rec.downloadMod = mod;
        rec.downloadFile = file;
    };
    a.select = [&](int category, int mod, int file, int variant) {
        ++rec.total;
        ++rec.selectCalls;
        rec.selectCategory = category;
        rec.selectMod = mod;
        rec.selectFile = file;
        rec.selectVariant = variant;
    };
    a.clearHero = [&](int category) {
        ++rec.total;
        ++rec.clearHeroCalls;
        rec.clearHeroCategory = category;
    };
    a.loadSkies = [&] {
        ++rec.total;
        ++rec.loadSkies;
    };
    a.selectSky = [&](int pak) {
        ++rec.total;
        ++rec.selectSkyCalls;
        rec.selectSkyPak = pak;
    };
    a.setEnabled = [&](bool enabled) {
        ++rec.total;
        ++rec.setEnabledCalls;
        rec.setEnabledValue = enabled;
    };
    a.openUrl = [&](const std::string& url) {
        ++rec.total;
        ++rec.openUrlCalls;
        rec.openUrlValue = url;
    };
    a.close = [&] {
        ++rec.total;
        ++rec.closeCalls;
    };
    return a;
}

fs::path FindAssetsDir() {
    for (const fs::path& candidate : {fs::path("assets"), fs::path("../assets"), fs::path("../../assets")}) {
        if (fs::exists(candidate / "heroes.json")) {
            return candidate;
        }
    }
    return fs::path("assets");
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string(argv[1]) == "--print-bundle") {
        return std::fputs(UiBundle::Script().c_str(), stdout) == EOF ? 1 : 0;
    }
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);

    {
        UiController::Actions actions;
        std::string choice;
        int requests = 0;
        actions.refreshServers = [&] { ++requests; };
        actions.setServer = [&](const std::string& value) { choice = value; };
        assert(UiController::DispatchJson(R"({"cmd":"refresh_servers"})", actions).ok);
        assert(requests == 1);
        for (const std::string value : {"auto", "EU", "NA", "ord", "sto,dhel", "sto,sto2,dsto,hel,dhel,waw", "fsn,eat", "sto2"}) {
            assert(UiController::DispatchJson(Json{{"cmd","set_server"},{"choice",value}}.dump(), actions).ok);
            assert(choice == value);
        }
        for (const std::string value : {"", "xx", "ZZ", "fra;quit", "127.0.0.1", "unknown",
                                        "RU", "sto2,EU", "sto,sto", "fra,", "ord,unlisted"}) {
            assert(!UiController::DispatchJson(Json{{"cmd","set_server"},{"choice",value}}.dump(), actions).ok);
            assert(choice == "sto2");
        }
        assert(!UiController::DispatchJson(R"({"cmd":"set_server","choice":"EU","extra":0})", actions).ok);
    }

    // 1. Every documented RPC action routes with exact arguments.
    {
        RecordedCalls rec;
        const auto actions = MakeRecorder(rec);

        {
            const auto r = UiController::DispatchJson(R"({"cmd":"refresh_heroes"})", actions);
            assert(r.ok && r.error.empty());
            assert(rec.refreshHeroes == 1 && rec.total == 1);
        }
        {
            const auto r = UiController::DispatchJson(
                R"({"cmd":"browse","category":33306,"page":2,"search":"punkchild haze","sort":1})", actions);
            assert(r.ok && r.error.empty());
            assert(rec.browseCalls == 1 && rec.browseCategory == 33306 && rec.browsePage == 2 &&
                   rec.browseSearch == "punkchild haze" && rec.browseSort == 1);
        }
        {
            const auto r = UiController::DispatchJson(R"({"cmd":"browse","category":33306})", actions);
            assert(r.ok && r.error.empty());
            assert(rec.browseCalls == 2 && rec.browseCategory == 33306 && rec.browsePage == 1 &&
                   rec.browseSearch.empty() && rec.browseSort == 0);
        }
        {
            const auto r = UiController::DispatchJson(R"({"cmd":"details","mod":650634})", actions);
            assert(r.ok && r.error.empty());
            assert(rec.detailsCalls == 1 && rec.detailsMod == 650634);
        }
        {
            const auto r = UiController::DispatchJson(R"({"cmd":"download","mod":650634,"file":12345})", actions);
            assert(r.ok && r.error.empty());
            assert(rec.downloadCalls == 1 && rec.downloadMod == 650634 && rec.downloadFile == 12345);
        }
        {
            const auto r = UiController::DispatchJson(
                R"({"cmd":"select","category":33306,"mod":650634,"file":12345,"variant":2})", actions);
            assert(r.ok && r.error.empty());
            assert(rec.selectCalls == 1 && rec.selectCategory == 33306 && rec.selectMod == 650634 &&
                   rec.selectFile == 12345 && rec.selectVariant == 2);
        }
        {
            const auto r = UiController::DispatchJson(R"({"cmd":"clear_hero","category":33306})", actions);
            assert(r.ok && r.error.empty());
            assert(rec.clearHeroCalls == 1 && rec.clearHeroCategory == 33306);
        }
        {
            const auto r = UiController::DispatchJson(R"({"cmd":"load_skies"})", actions);
            assert(r.ok && r.error.empty());
            assert(rec.loadSkies == 1);
        }
        {
            const auto r = UiController::DispatchJson(R"({"cmd":"select_sky","pak":17})", actions);
            assert(r.ok && r.error.empty());
            assert(rec.selectSkyCalls == 1 && rec.selectSkyPak == 17);
        }
        {
            const auto r = UiController::DispatchJson(R"({"cmd":"select_sky","pak":0})", actions);
            assert(r.ok && r.error.empty());
            assert(rec.selectSkyCalls == 2 && rec.selectSkyPak == 0);
        }
        {
            const auto r1 = UiController::DispatchJson(R"({"cmd":"set_enabled","enabled":false})", actions);
            assert(r1.ok && rec.setEnabledCalls == 1 && rec.setEnabledValue == false);
            const auto r2 = UiController::DispatchJson(R"({"cmd":"set_enabled","enabled":true})", actions);
            assert(r2.ok && rec.setEnabledCalls == 2 && rec.setEnabledValue == true);
        }
        {
            const auto r = UiController::DispatchJson(
                R"({"cmd":"open_url","url":"https://gamebanana.com/mods/650634"})", actions);
            assert(r.ok && r.error.empty());
            assert(rec.openUrlCalls == 1 && rec.openUrlValue == "https://gamebanana.com/mods/650634");
        }
        {
            const auto r = UiController::DispatchJson(R"({"cmd":"close"})", actions);
            assert(r.ok && r.error.empty());
            assert(rec.closeCalls == 1);
        }
        assert(rec.total == 14);
        bool cleared = false;
        auto cleaner = actions;
        cleaner.clearCache = [&] { cleared = true; };
        assert(!UiController::DispatchJson(R"({"cmd":"clear_cache","path":"anything"})", cleaner).ok);
        assert(!cleared);
        assert(UiController::DispatchJson(R"({"cmd":"clear_cache"})", cleaner).ok && cleared);
    }

    // 2. Malformed JSON, non-object JSON, missing/unknown cmd, wrong field types, and payloads > 16 KB.
    {
        RecordedCalls rec;
        const auto actions = MakeRecorder(rec);

        const std::vector<std::string> invalidPayloads = {
            "",
            "{",
            "[]",
            "123",
            "\"refresh_heroes\"",
            "true",
            "null",
            "{}",
            R"({"cmd":123})",
            R"({"cmd":null})",
            R"({"cmd":"unknown_action"})",
            R"({"cmd":"browse"})",
            R"({"cmd":"browse","category":"33306"})",
            R"({"cmd":"browse","category":33306.5})",
            R"({"cmd":"browse","category":true})",
            R"({"cmd":"browse","category":33306,"page":"1"})",
            R"({"cmd":"browse","category":33306,"page":1.5})",
            R"({"cmd":"browse","category":33306,"search":123})",
            R"({"cmd":"browse","category":33306,"sort":false})",
            R"({"cmd":"browse","category":9999999999999})",
            R"({"cmd":"details"})",
            R"({"cmd":"details","mod":"650634"})",
            R"({"cmd":"download","mod":1})",
            R"({"cmd":"download","mod":1,"file":"2"})",
            R"({"cmd":"select","category":33306,"mod":1,"file":2,"variant":"0"})",
            R"({"cmd":"select","category":33306,"mod":1,"file":null,"variant":0})",
            R"({"cmd":"clear_hero"})",
            R"({"cmd":"clear_hero","category":false})",
            R"({"cmd":"select_sky"})",
            R"({"cmd":"select_sky","pak":"5"})",
            R"({"cmd":"set_enabled"})",
            R"({"cmd":"set_enabled","enabled":1})",
            R"({"cmd":"set_enabled","enabled":"true"})",
            R"({"cmd":"open_url"})",
            R"({"cmd":"open_url","url":42})",
        };

        for (const auto& payload : invalidPayloads) {
            const auto res = UiController::DispatchJson(payload, actions);
            assert(!res.ok);
            assert(!res.error.empty());
        }
        assert(rec.total == 0);

        // Exact 16 KB boundary check.
        const std::string prefix = R"({"cmd":"browse","category":33306,"page":1,"sort":0,"search":")";
        const std::string suffix = R"("})";
        const size_t exactPad = (16 * 1024) - prefix.size() - suffix.size();
        const std::string exact16k = prefix + std::string(exactPad, 'a') + suffix;
        assert(exact16k.size() == 16 * 1024);
        const auto okExact = UiController::DispatchJson(exact16k, actions);
        assert(okExact.ok);
        assert(rec.total == 1 && rec.browseSearch.size() == exactPad);

        const std::string over16k = prefix + std::string(exactPad + 1, 'a') + suffix;
        assert(over16k.size() == (16 * 1024) + 1);
        const auto failOver = UiController::DispatchJson(over16k, actions);
        assert(!failOver.ok && !failOver.error.empty());
        assert(rec.total == 1);

        // Deep nesting attack payloads <= 16 KB must be rejected before Json::parse.
        const std::string deepArrays(16 * 1024, '[');
        const auto failDeepArr = UiController::DispatchJson(deepArrays, actions);
        assert(!failDeepArr.ok && !failDeepArr.error.empty());

        const std::string deepBraces(16 * 1024, '{');
        const auto failDeepBraces = UiController::DispatchJson(deepBraces, actions);
        assert(!failDeepBraces.ok && !failDeepBraces.error.empty());

        std::string deepObjects;
        for (int i = 0; i < 2000; ++i) {
            deepObjects += "{\"a\":";
        }
        deepObjects += "1" + std::string(2000, '}');
        assert(deepObjects.size() <= 16 * 1024);
        const auto failDeepObj = UiController::DispatchJson(deepObjects, actions);
        assert(!failDeepObj.ok && !failDeepObj.error.empty());

        // Depth 17 valid JSON object must also be rejected without calling callback.
        const std::string depth17 = R"({"cmd":"refresh_heroes","x":[[[[[[[[[[[[[[[[1]]]]]]]]]]]]]]]]})";
        const auto failDepth17 = UiController::DispatchJson(depth17, actions);
        assert(!failDepth17.ok && !failDepth17.error.empty());

        // Brackets/braces inside quoted JSON strings (including escaped quotes) must NOT trip depth limit.
        const std::string stringWithBrackets =
            R"({"cmd":"browse","category":33306,"page":1,"sort":0,"search":"[[[[[[[[[[[[[[[[[[[[[[{{{{{{{{{{{{{{{{\\\"}}}\""})";
        const auto okStringBrackets = UiController::DispatchJson(stringWithBrackets, actions);
        assert(okStringBrackets.ok && rec.total == 2);
    }

    // 3. open_url whitelist enforcement.
    {
        RecordedCalls rec;
        const auto actions = MakeRecorder(rec);

        const std::vector<std::string> blockedUrls = {
            "",
            "file:///C:/Windows/System32/cmd.exe",
            "cmd://calc",
            "https://evil.com/x",
            "http://gamebanana.com/mods/650634",
            "https://evil-gamebanana.com/mods/650634",
            "https://gamebanana.com.evil.com/mods/650634",
            "https://gamebanana.com:8443/mods/650634",
            "https://user@gamebanana.com/mods/650634",
            "https://gamebanana.com/mods/650634 with space",
        };
        for (const auto& u : blockedUrls) {
            const std::string payload = Json{{"cmd", "open_url"}, {"url", u}}.dump();
            const auto res = UiController::DispatchJson(payload, actions);
            assert(!res.ok && !res.error.empty());
        }
        assert(rec.openUrlCalls == 0 && rec.total == 0);

        for (const char* allowed : {
                 "https://gamebanana.com/mods/650634",
                 "https://files.gamebanana.com/mods/skin.zip",
             }) {
            const std::string payload = Json{{"cmd", "open_url"}, {"url", allowed}}.dump();
            const auto res = UiController::DispatchJson(payload, actions);
            assert(res.ok && res.error.empty());
            assert(rec.openUrlValue == allowed);
        }
        assert(rec.openUrlCalls == 2);
    }

    // 4. DefaultActions integration with offline SkinCatalog and blocked URL safety.
    {
        const fs::path tempRoot = fs::temp_directory_path() / "deadlock_skinmod_test_ui";
        std::error_code ec;
        fs::remove_all(tempRoot, ec);
        fs::create_directories(tempRoot, ec);

        SkinCatalog::Initialize(FindAssetsDir(), tempRoot, true);
        const auto defaults = UiController::DefaultActions();

        assert(SkinCatalog::Get().enabled == true);
        assert(UiController::DispatchJson(R"({"cmd":"set_enabled","enabled":false})", defaults).ok);
        assert(SkinCatalog::Get().enabled == false);
        assert(UiController::DispatchJson(R"({"cmd":"set_enabled","enabled":true})", defaults).ok);
        assert(SkinCatalog::Get().enabled == true);

        const auto blockedDefault = UiController::DispatchJson(
            R"({"cmd":"open_url","url":"file:///C:/Windows/System32/cmd.exe"})", defaults);
        assert(!blockedDefault.ok);

        assert(UiController::DispatchJson(R"({"cmd":"close"})", defaults).ok);

        SkinCatalog::Shutdown();
        fs::remove_all(tempRoot, ec);
    }

    // 5. PanoramaBridge offline safety & embedded UI bundle sanity checks.
    {
        assert(!PanoramaBridge::Init(VK_F6));
        PanoramaBridge::RequestToggle();
        PanoramaBridge::Shutdown();
        PanoramaBridge::Shutdown();

        // Empty/null callbacks in Actions do not crash and return ok=true when payload is valid.
        const UiController::Actions emptyActions{};
        assert(UiController::DispatchJson(R"({"cmd":"refresh_heroes"})", emptyActions).ok);
        assert(UiController::DispatchJson(R"({"cmd":"browse","category":33306})", emptyActions).ok);
        assert(UiController::DispatchJson(R"({"cmd":"details","mod":1})", emptyActions).ok);
        assert(UiController::DispatchJson(R"({"cmd":"download","mod":1,"file":2})", emptyActions).ok);
        assert(UiController::DispatchJson(R"({"cmd":"select","category":1,"mod":2,"file":3,"variant":0})", emptyActions).ok);
        assert(UiController::DispatchJson(R"({"cmd":"clear_hero","category":1})", emptyActions).ok);
        assert(UiController::DispatchJson(R"({"cmd":"load_skies"})", emptyActions).ok);
        assert(UiController::DispatchJson(R"({"cmd":"select_sky","pak":1})", emptyActions).ok);
        assert(UiController::DispatchJson(R"({"cmd":"set_enabled","enabled":true})", emptyActions).ok);
        assert(UiController::DispatchJson(R"({"cmd":"open_url","url":"https://gamebanana.com/mods/650634"})", emptyActions).ok);
        assert(UiController::DispatchJson(R"({"cmd":"close"})", emptyActions).ok);

        const std::string bundle = UiBundle::Script();
        assert(!bundle.empty());
        assert(bundle.find("$.GetContextPanel") != std::string::npos);
        assert(bundle.find("SkinModHudRoot") != std::string::npos);
        assert(bundle.find("SkinModDashRoot") != std::string::npos);
        assert(bundle.find("ShowEscapeMenu") != std::string::npos);
        assert(bundle.find("zIndex: \"9999\"") != std::string::npos);
        assert(bundle.find("toCssProp") != std::string::npos);
        assert(bundle.find("__skinmod_update") != std::string::npos);
        assert(bundle.find("__skinmod_toggle") != std::string::npos);
        assert(bundle.find("__SKINMOD_RPC__") != std::string::npos);
        assert(bundle.find("CitadelToggleEscapeMenu") != std::string::npos);
        assert(bundle.find("easychanger") != std::string::npos);
        assert(bundle.find("Применить") != std::string::npos);
        assert(bundle.find("Снять") != std::string::npos);
        assert(bundle.find("Герой #") != std::string::npos);
        assert(bundle.find("clear_hero") != std::string::npos);

        // Include wrapper bytes and JS line separator escaping in the size limit.
        using PanoramaBridge::Detail::BuildSnapshotScriptForTest;
        const auto script = BuildSnapshotScriptForTest("{\"name\":\"a\xE2\x80\xA8\xE2\x80\xA9" "b\"}");
        assert(script.ends_with(R"js(({"name":"a\u2028\u2029b"});)js"));
        assert(BuildSnapshotScriptForTest("").empty());
        constexpr size_t limit = 1024 * 1024;
        const size_t room = limit - BuildSnapshotScriptForTest("\"\"").size();
        const auto full = BuildSnapshotScriptForTest("\"" + std::string(room, 'a') + "\"");
        assert(full.size() == limit);
        std::string expanded = "\"";
        while (expanded.size() < room / 2 + 10) expanded += "\xE2\x80\xA8";
        expanded += "\"";
        assert(expanded.size() < limit - 256);
        assert(BuildSnapshotScriptForTest(expanded).empty());

        // Hotkey rising-edge and Alt-Tab focus suppression checks.
        bool wasDown = false;
        // Key pressed & released while unfocused must NOT trigger or latch.
        assert(!PanoramaBridge::Detail::StepToggleHotkeyForTest(false, true, wasDown));
        assert(!wasDown);
        assert(!PanoramaBridge::Detail::StepToggleHotkeyForTest(false, false, wasDown));
        assert(!wasDown);
        // Alt-Tab back into foreground with key up must NOT trigger phantom toggle.
        assert(!PanoramaBridge::Detail::StepToggleHotkeyForTest(true, false, wasDown));
        assert(!wasDown);
        // Rising edge while foreground triggers once; holding does NOT re-trigger.
        assert(PanoramaBridge::Detail::StepToggleHotkeyForTest(true, true, wasDown));
        assert(wasDown);
        assert(!PanoramaBridge::Detail::StepToggleHotkeyForTest(true, true, wasDown));
        assert(wasDown);
        // Unfocusing while held resets wasDown.
        assert(!PanoramaBridge::Detail::StepToggleHotkeyForTest(false, true, wasDown));
        assert(!wasDown);
        // Release and press again in foreground triggers once more.
        assert(!PanoramaBridge::Detail::StepToggleHotkeyForTest(true, false, wasDown));
        assert(PanoramaBridge::Detail::StepToggleHotkeyForTest(true, true, wasDown));

        // RPC prefix extractor boundary checks across direct, "%s", and formatted paths.
        std::string extracted;
        const std::string emptyRpc = "__SKINMOD_RPC__";
        const std::string exactRpcPayload(16 * 1024, 'x');
        const std::string exactRpc = emptyRpc + exactRpcPayload;
        const std::string overRpc = emptyRpc + std::string(16 * 1024 + 1, 'y');

        assert(!PanoramaBridge::Detail::TryExtractDirectRpcForTest(emptyRpc.c_str(), extracted));
        assert(PanoramaBridge::Detail::TryExtractDirectRpcForTest(exactRpc.c_str(), extracted));
        assert(extracted == exactRpcPayload);
        assert(!PanoramaBridge::Detail::TryExtractDirectRpcForTest(overRpc.c_str(), extracted));

        assert(!PanoramaBridge::Detail::TryExtractFormattedRpcForTest(extracted, "%s", emptyRpc.c_str()));
        assert(PanoramaBridge::Detail::TryExtractFormattedRpcForTest(extracted, "%s", exactRpc.c_str()));
        assert(extracted == exactRpcPayload);
        assert(!PanoramaBridge::Detail::TryExtractFormattedRpcForTest(extracted, "%s", overRpc.c_str()));

        assert(!PanoramaBridge::Detail::TryExtractFormattedRpcForTest(extracted, "__SKINMOD_RPC__%s", ""));
        const std::string exactFmtPayload(16 * 1024, 'z');
        assert(PanoramaBridge::Detail::TryExtractFormattedRpcForTest(
            extracted, "__SKINMOD_RPC__%s", exactFmtPayload.c_str()));
        assert(extracted == exactFmtPayload);
        const std::string overFmtPayload(16 * 1024 + 1, 'w');
        assert(!PanoramaBridge::Detail::TryExtractFormattedRpcForTest(
            extracted, "__SKINMOD_RPC__%s", overFmtPayload.c_str()));
    }

    std::puts("PASS: ui_controller RPC routing, bounds, URL whitelist, DefaultActions, and offline bridge");
    return 0;
}
