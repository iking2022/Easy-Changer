#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <shellapi.h>

#include "ui/ui_controller.h"
#include "catalog/catalog.h"
#include "catalog/servers.h"
#include "nlohmann/json.hpp"

#include <climits>
#include <cstdint>
#include <string>

namespace UiController {
namespace {

using Json = nlohmann::json;

constexpr size_t kMaxRpcBytes = 16 * 1024;
constexpr int kMaxJsonDepth = 16;

bool ExceedsMaxJsonDepth(const std::string& raw, int maxDepth) {
    bool inString = false;
    bool escaped = false;
    int depth = 0;
    for (unsigned char c : raw) {
        if (inString) {
            if (escaped) {
                escaped = false;
            } else if (c == '\\') {
                escaped = true;
            } else if (c == '"') {
                inString = false;
            }
        } else {
            if (c == '"') {
                inString = true;
            } else if (c == '{' || c == '[') {
                ++depth;
                if (depth > maxDepth) {
                    return true;
                }
            } else if (c == '}' || c == ']') {
                if (depth > 0) {
                    --depth;
                }
            }
        }
    }
    return false;
}

bool TryReadInt(const Json& obj, const char* key, int& out, bool required) {
    const auto it = obj.find(key);
    if (it == obj.end()) {
        return !required;
    }
    if (it->is_number_unsigned()) {
        const uint64_t v = it->get<uint64_t>();
        if (v > static_cast<uint64_t>(INT_MAX)) {
            return false;
        }
        out = static_cast<int>(v);
        return true;
    }
    if (it->is_number_integer()) {
        const int64_t v = it->get<int64_t>();
        if (v < static_cast<int64_t>(INT_MIN) || v > static_cast<int64_t>(INT_MAX)) {
            return false;
        }
        out = static_cast<int>(v);
        return true;
    }
    return false;
}

bool TryReadString(const Json& obj, const char* key, std::string& out, bool required) {
    const auto it = obj.find(key);
    if (it == obj.end()) {
        return !required;
    }
    if (!it->is_string()) {
        return false;
    }
    out = it->get<std::string>();
    return true;
}

bool TryReadBool(const Json& obj, const char* key, bool& out, bool required) {
    const auto it = obj.find(key);
    if (it == obj.end()) {
        return !required;
    }
    if (!it->is_boolean()) {
        return false;
    }
    out = it->get<bool>();
    return true;
}

DispatchResult Fail(const char* message) {
    return {false, message};
}

} // namespace

DispatchResult DispatchJson(const std::string& rawJson, const Actions& actions) {
    if (rawJson.empty()) {
        return Fail("Empty RPC payload");
    }
    if (rawJson.size() > kMaxRpcBytes) {
        return Fail("RPC payload exceeds 16 KB limit");
    }
    if (ExceedsMaxJsonDepth(rawJson, kMaxJsonDepth)) {
        return Fail("JSON nesting depth exceeds limit");
    }

    const Json doc = Json::parse(rawJson, nullptr, false);
    if (doc.is_discarded() || !doc.is_object()) {
        return Fail("RPC payload must be a JSON object");
    }

    std::string cmd;
    if (!TryReadString(doc, "cmd", cmd, true) || cmd.empty()) {
        return Fail("Missing or invalid cmd");
    }

    if (cmd == "refresh_servers") {
        if (doc.size() != 1) return Fail("Unexpected refresh_servers arguments");
        if (actions.refreshServers) actions.refreshServers();
        return {true, {}};
    }

    if (cmd == "set_server") {
        std::string choice;
        if (doc.size() != 2 || !TryReadString(doc, "choice", choice, true) || !ServerPicker::Valid(choice))
            return Fail("Invalid server choice");
        if (actions.setServer) actions.setServer(choice);
        return {true, {}};
    }

    if (cmd == "clear_cache") {
        if (doc.size() != 1) return Fail("Unexpected clear_cache arguments");
        if (actions.clearCache) actions.clearCache();
        return {true, {}};
    }

    if (cmd == "refresh_heroes") {
        if (actions.refreshHeroes) {
            actions.refreshHeroes();
        }
        return {true, {}};
    }

    if (cmd == "browse") {
        int category = 0;
        int page = 1;
        std::string search;
        int sort = 0;
        if (!TryReadInt(doc, "category", category, true) ||
            !TryReadInt(doc, "page", page, false) ||
            !TryReadString(doc, "search", search, false) ||
            !TryReadInt(doc, "sort", sort, false)) {
            return Fail("Invalid browse arguments");
        }
        if (actions.browse) {
            actions.browse(category, page, search, sort);
        }
        return {true, {}};
    }

    if (cmd == "details") {
        int mod = 0;
        if (!TryReadInt(doc, "mod", mod, true)) {
            return Fail("Invalid details arguments");
        }
        if (actions.details) {
            actions.details(mod);
        }
        return {true, {}};
    }

    if (cmd == "download") {
        int mod = 0;
        int file = 0;
        if (!TryReadInt(doc, "mod", mod, true) ||
            !TryReadInt(doc, "file", file, true)) {
            return Fail("Invalid download arguments");
        }
        if (actions.download) {
            actions.download(mod, file);
        }
        return {true, {}};
    }

    if (cmd == "select") {
        int category = 0;
        int mod = 0;
        int file = 0;
        int variant = 0;
        if (!TryReadInt(doc, "category", category, true) ||
            !TryReadInt(doc, "mod", mod, true) ||
            !TryReadInt(doc, "file", file, true) ||
            !TryReadInt(doc, "variant", variant, false)) {
            return Fail("Invalid select arguments");
        }
        if (actions.select) {
            actions.select(category, mod, file, variant);
        }
        return {true, {}};
    }

    if (cmd == "clear_hero") {
        int category = 0;
        if (!TryReadInt(doc, "category", category, true)) {
            return Fail("Invalid clear_hero arguments");
        }
        if (actions.clearHero) {
            actions.clearHero(category);
        }
        return {true, {}};
    }

    if (cmd == "load_skies") {
        if (actions.loadSkies) {
            actions.loadSkies();
        }
        return {true, {}};
    }

    if (cmd == "select_sky") {
        int pak = 0;
        if (!TryReadInt(doc, "pak", pak, true)) {
            return Fail("Invalid select_sky arguments");
        }
        if (actions.selectSky) {
            actions.selectSky(pak);
        }
        return {true, {}};
    }

    if (cmd == "set_enabled") {
        bool enabled = false;
        if (!TryReadBool(doc, "enabled", enabled, true)) {
            return Fail("Invalid set_enabled arguments");
        }
        if (actions.setEnabled) {
            actions.setEnabled(enabled);
        }
        return {true, {}};
    }

    if (cmd == "open_url") {
        std::string url;
        if (!TryReadString(doc, "url", url, true)) {
            return Fail("Invalid open_url arguments");
        }
        if (!SkinCatalog::IsAllowedUrl(url)) {
            return Fail("URL is not on the GameBanana HTTPS whitelist");
        }
        if (actions.openUrl) {
            actions.openUrl(url);
        }
        return {true, {}};
    }

    if (cmd == "close") {
        if (actions.close) {
            actions.close();
        }
        return {true, {}};
    }

    return Fail("Unknown cmd");
}

Actions DefaultActions() {
    Actions a;
    a.refreshHeroes = [] { SkinCatalog::RefreshHeroes(); };
    a.clearCache = [] { SkinCatalog::ClearCache(); };
    a.refreshServers = [] { SkinCatalog::RefreshServers(); };
    a.setServer = [](const std::string& key) { SkinCatalog::SetServer(key); };
    a.browse = [](int category, int page, const std::string& search, int sort) {
        SkinCatalog::Browse(category, page, search, sort);
    };
    a.details = [](int mod) { SkinCatalog::Details(mod); };
    a.download = [](int mod, int file) { SkinCatalog::DownloadFile(mod, file); };
    a.select = [](int category, int mod, int file, int variant) {
        SkinCatalog::Select(category, SkinCatalog::Choice{mod, file, variant});
    };
    a.clearHero = [](int category) { SkinCatalog::Select(category, SkinCatalog::Choice{}); };
    a.loadSkies = [] { SkinCatalog::LoadSkies(); };
    a.selectSky = [](int pak) { SkinCatalog::SelectSky(pak); };
    a.setEnabled = [](bool enabled) { SkinCatalog::SetEnabled(enabled); };
    a.openUrl = [](const std::string& url) {
        if (!SkinCatalog::IsAllowedUrl(url)) {
            return;
        }
        const int len = MultiByteToWideChar(
            CP_UTF8, MB_ERR_INVALID_CHARS, url.data(), static_cast<int>(url.size()), nullptr, 0);
        if (len <= 0) {
            return;
        }
        std::wstring wide(static_cast<size_t>(len), L'\0');
        if (MultiByteToWideChar(
                CP_UTF8, MB_ERR_INVALID_CHARS, url.data(), static_cast<int>(url.size()), wide.data(), len) != len) {
            return;
        }
        ShellExecuteW(nullptr, L"open", wide.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    };
    a.close = [] {};
    return a;
}

} // namespace UiController
