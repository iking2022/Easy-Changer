#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <winhttp.h>
#include <wincrypt.h>

#include "catalog/catalog.h"
#include "catalog/images.h"
#include "catalog/servers.h"
#include "catalog/transfer.h"
#include "core/log.h"
#include "nlohmann/json.hpp"
#include "runtime/runtime.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <functional>
#include <iomanip>
#include <memory>
#include <mutex>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <thread>

namespace SkinCatalog {
namespace {

using Json = nlohmann::json;
namespace fs = std::filesystem;

constexpr int kSkyKey = 1;
constexpr int kSkyMod = 600744;
constexpr int kSkyRealistic = 1514334;
constexpr int kSkyAnime = 1514355;
constexpr int kMaxRedirects = 5;
constexpr const char* kPreviewRoot = "panorama/images/skinmod/previews/";
constexpr const char* kMapSkies[] = {
    "materials/skybox/dl_midtown_dusk_02.vmat",
    "materials/skybox/sky_dl_hideout_storm_01.vmat",
};

Snapshot state;
ServerPicker::Controller servers;
std::atomic<uint64_t> nextServerPoll{0};
int serverPollsLeft = 0;
constexpr int kServerPolls = 20;
fs::path g_assetsDir;
fs::path g_dataDir;
bool g_offline = true;
// Lock order: applyMutex MUST always be acquired before mutex.
std::mutex applyMutex;
std::mutex mutex;
std::condition_variable_any signal;
std::deque<std::function<void()>> jobs;
std::unique_ptr<std::jthread> worker;
std::atomic<bool> g_processTerminating{false};
unsigned generation = 0;
unsigned detailGeneration = 0;
// Image jobs and cache removal run on the same worker.
unsigned previewGeneration = 0;
bool detailLoading = false;
std::atomic<uint64_t> g_revision{0};
std::map<int, Mod> details;
std::map<int, std::vector<std::string>> heroPortraits;
std::map<std::string, std::string> imageFiles;
int pendingSky = 0;

bool WorkerStopRequested() {
    return g_processTerminating.load(std::memory_order_acquire) ||
           !worker ||
           worker->get_stop_token().stop_requested();
}

uint64_t BumpRevision() {
    return g_revision.fetch_add(1, std::memory_order_acq_rel) + 1;
}

std::string PathUtf8(const fs::path& p) {
    const auto u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

fs::path Utf8ToPath(const std::string& s) {
    return fs::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
}

std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) {
        return {};
    }
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) {
        return {};
    }
    std::string out(size_t(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::string ToLowerAscii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

std::string JsonString(const Json& obj, const char* key, const std::string& fallback = {}) {
    if (!obj.is_object()) {
        return fallback;
    }
    const auto it = obj.find(key);
    return (it != obj.end() && it->is_string()) ? it->get<std::string>() : fallback;
}

int JsonInt(const Json& obj, const char* key, int fallback = 0) {
    if (!obj.is_object()) {
        return fallback;
    }
    const auto it = obj.find(key);
    return (it != obj.end() && it->is_number_integer()) ? it->get<int>() : fallback;
}

uint64_t JsonUInt64(const Json& obj, const char* key, uint64_t fallback = 0) {
    if (!obj.is_object()) {
        return fallback;
    }
    const auto it = obj.find(key);
    if (it == obj.end()) {
        return fallback;
    }
    if (it->is_number_unsigned()) {
        return it->get<uint64_t>();
    }
    if (it->is_number_integer()) {
        const auto v = it->get<int64_t>();
        return v >= 0 ? static_cast<uint64_t>(v) : fallback;
    }
    return fallback;
}

bool JsonBool(const Json& obj, const char* key, bool fallback = false) {
    if (!obj.is_object()) {
        return fallback;
    }
    const auto it = obj.find(key);
    return (it != obj.end() && it->is_boolean()) ? it->get<bool>() : fallback;
}

int SkyFile(int pak) {
    return (pak >= 15 && pak <= 27) ? kSkyAnime : (pak >= 1 && pak <= 31) ? kSkyRealistic : 0;
}

std::string SkyName(int pak) {
    int index = 0;
    const int file = SkyFile(pak);
    for (int p = 1; p <= pak; ++p) {
        if (SkyFile(p) == file) {
            ++index;
        }
    }
    char name[32];
    std::snprintf(name, sizeof(name), "%s %02d", file == kSkyAnime ? "Anime" : "Realistic", index);
    return name;
}

std::string SkyVariant(int pak) {
    char name[16];
    std::snprintf(name, sizeof(name), "pak%02d_dir", pak);
    return name;
}

fs::path PreviewFile(const fs::path& dataDir, const std::string& stem) {
    return dataDir / "resources" / kPreviewRoot / Utf8ToPath(stem + ".vtex_c");
}

std::string PreviewUri(const std::string& stem) {
    // Panorama resolves the logical texture name to the compiled file itself.
    return std::string("s2r://") + kPreviewRoot + stem + ".vtex";
}

std::string PreviewUriIfPresent(const fs::path& dataDir, const std::string& stem) {
    if (dataDir.empty() || stem.empty()) {
        return {};
    }
    std::error_code ec;
    if (fs::is_regular_file(PreviewFile(dataDir, stem), ec)) {
        return PreviewUri(stem);
    }
    return {};
}

bool TryWideFromUtf8(const std::string& s, std::wstring& out) {
    if (s.empty()) {
        return false;
    }
    for (unsigned char c : s) {
        if (c <= 0x1F || c == 0x7F || c == ' ') {
            return false;
        }
    }
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), int(s.size()), nullptr, 0);
    if (n <= 0) {
        return false;
    }
    out.assign(size_t(n), L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), int(s.size()), out.data(), n) != n) {
        return false;
    }
    return true;
}

bool AllowedDomain(std::wstring host) {
    // WinHTTP accepts characters in the host that a browser may treat as URL
    // separators. Only accept ordinary ASCII DNS labels for both callers.
    if (host.empty() || host.size() > 253) {
        return false;
    }
    size_t labelLength = 0;
    bool endsWithHyphen = false;
    for (wchar_t& ch : host) {
        if (ch == L'.') {
            if (!labelLength || endsWithHyphen) {
                return false;
            }
            labelLength = 0;
            continue;
        }
        if (ch >= L'A' && ch <= L'Z') {
            ch = static_cast<wchar_t>(ch - L'A' + L'a');
        }
        endsWithHyphen = ch == L'-';
        if (!(ch >= L'a' && ch <= L'z') && !(ch >= L'0' && ch <= L'9') &&
            !(endsWithHyphen && labelLength > 0)) {
            return false;
        }
        if (++labelLength > 63) {
            return false;
        }
    }
    constexpr std::wstring_view kRoot = L"gamebanana.com";
    constexpr std::wstring_view kSub = L".gamebanana.com";
    return host == kRoot || (host.size() > kSub.size() && host.ends_with(kSub));
}

bool ParseAllowedWideUrl(const std::wstring& wide, URL_COMPONENTS& u) {
    constexpr size_t kHostStart = std::wstring_view(L"https://").size();
    if (wide.size() <= kHostStart) {
        return false;
    }
    u = URL_COMPONENTS{sizeof(u)};
    u.dwHostNameLength = DWORD(-1);
    u.dwUrlPathLength = DWORD(-1);
    u.dwExtraInfoLength = DWORD(-1);
    u.dwUserNameLength = DWORD(-1);
    u.dwPasswordLength = DWORD(-1);
    if (!WinHttpCrackUrl(wide.c_str(), DWORD(wide.size()), 0, &u)) {
        return false;
    }
    if (u.nScheme != INTERNET_SCHEME_HTTPS || u.dwHostNameLength == 0 ||
        u.lpszHostName != wide.data() + kHostStart || // No userinfo, including an empty user.
        u.dwUserNameLength != 0 || u.dwPasswordLength != 0 ||
        u.nPort != INTERNET_DEFAULT_HTTPS_PORT) {
        return false;
    }
    return AllowedDomain(std::wstring(u.lpszHostName, u.dwHostNameLength));
}

bool ResolveRedirectUrl(const URL_COMPONENTS& base, const std::wstring& rawLocation, std::wstring& out) {
    std::wstring location = rawLocation;
    while (!location.empty() && (location.front() == L' ' || location.front() == L'\t')) {
        location.erase(location.begin());
    }
    while (!location.empty() && (location.back() == L' ' || location.back() == L'\t')) {
        location.pop_back();
    }
    if (location.empty()) {
        return false;
    }
    for (wchar_t c : location) {
        if (c <= 0x1F || c == 0x7F || c == L' ') {
            return false;
        }
    }

    const std::wstring baseHost(base.lpszHostName, base.dwHostNameLength);
    if (location.find(L"://") != std::wstring::npos) {
        out = std::move(location);
    } else if (location.starts_with(L"//")) {
        out = L"https:" + location;
    } else if (location.starts_with(L"/")) {
        out = L"https://" + baseHost + location;
    } else {
        std::wstring basePath = (base.lpszUrlPath && base.dwUrlPathLength > 0)
                                    ? std::wstring(base.lpszUrlPath, base.dwUrlPathLength)
                                    : std::wstring(L"/");
        const size_t slash = basePath.find_last_of(L'/');
        if (slash == std::wstring::npos) {
            basePath = L"/";
        } else {
            basePath.resize(slash + 1);
        }
        out = L"https://" + baseHost + basePath + location;
    }

    URL_COMPONENTS parsed{};
    return ParseAllowedWideUrl(out, parsed);
}

struct HttpHandle {
    HINTERNET value = nullptr;
    explicit HttpHandle(HINTERNET h) : value(h) {
        if (!h) {
            throw std::runtime_error("Network connection failed");
        }
    }
    ~HttpHandle() {
        WinHttpCloseHandle(value);
    }
    HttpHandle(const HttpHandle&) = delete;
    HttpHandle& operator=(const HttpHandle&) = delete;
    operator HINTERNET() const { return value; }
};

struct CryptCleanup {
    HCRYPTPROV provider = 0;
    HCRYPTHASH hash = 0;
    ~CryptCleanup() {
        if (hash) {
            CryptDestroyHash(hash);
        }
        if (provider) {
            CryptReleaseContext(provider, 0);
        }
    }
};

std::string MD5(const fs::path& file) {
    CryptCleanup crypt;
    if (!CryptAcquireContextW(&crypt.provider, nullptr, nullptr, PROV_RSA_AES, CRYPT_VERIFYCONTEXT) ||
        !CryptCreateHash(crypt.provider, CALG_MD5, 0, 0, &crypt.hash)) {
        throw std::runtime_error("Cannot verify download checksum");
    }
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        throw std::runtime_error("Cannot verify download checksum");
    }
    std::array<char, 65536> data{};
    bool ok = true;
    while (in) {
        in.read(data.data(), data.size());
        if (in.gcount() > 0 &&
            !CryptHashData(crypt.hash, reinterpret_cast<const BYTE*>(data.data()), DWORD(in.gcount()), 0)) {
            ok = false;
            break;
        }
    }
    std::array<BYTE, 16> digest{};
    DWORD size = DWORD(digest.size());
    ok = ok && CryptGetHashParam(crypt.hash, HP_HASHVAL, digest.data(), &size, 0);
    if (!ok) {
        throw std::runtime_error("Cannot verify download checksum");
    }
    std::ostringstream text;
    for (BYTE b : digest) {
        text << std::hex << std::setw(2) << std::setfill('0') << int(b);
    }
    return text.str();
}

[[noreturn]] void RequestFailed(const std::wstring& host, const char* stage, DWORD code) {
    const std::string server = WideToUtf8(host);
    Log::Warn("[catalog] %s %s WinHTTP %lu\n", server.c_str(), stage, code);
    const char* reason = code == ERROR_WINHTTP_TIMEOUT ? "Истекло время ожидания" :
                         code == ERROR_WINHTTP_NAME_NOT_RESOLVED ? "Не удалось найти сервер" :
                         code == ERROR_WINHTTP_SECURE_FAILURE ? "Ошибка защищённого соединения" :
                         "Ошибка соединения";
    const std::string message = reason + std::string(" · ") + server + " · WinHTTP " + std::to_string(code);
    if (Transfer::RetryWinHttp(code)) throw Transfer::Interrupted(message);
    throw std::runtime_error(message);
}

std::vector<char> ReadHttpResponse(HINTERNET request, const std::wstring& host, const fs::path& output,
                                   const File* archive, uint64_t limit) {
    uint64_t expected = archive ? archive->bytes : 0;
    if (archive && !expected) {
        DWORD length = 0;
        DWORD size = sizeof(length);
        if (WinHttpQueryHeaders(request, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER,
                                nullptr, &length, &size, nullptr)) {
            expected = length;
        }
    }
    if (expected > limit) {
        throw std::runtime_error("Download exceeds 512 MB");
    }

    std::ofstream file;
    if (!output.empty()) {
        fs::create_directories(output.parent_path());
        file.open(output, std::ios::binary | std::ios::trunc);
        if (!file) {
            throw std::runtime_error("Cannot write download");
        }
    }

    auto cleanupPartial = [&]() {
        if (!output.empty()) {
            if (file.is_open()) {
                file.close();
            }
            std::error_code ec;
            fs::remove(output, ec);
        }
    };

    try {
        std::vector<char> data;
        uint64_t received = 0;
        uint64_t lastReport = 0;
        const uint64_t step = expected ? std::max<uint64_t>(1, expected / 200) : 256 * 1024;
        std::array<char, 65536> buffer{};
        for (;;) {
            if (WorkerStopRequested()) {
                throw std::runtime_error("Download cancelled");
            }
            DWORD read = 0;
            if (!WinHttpReadData(request, buffer.data(), DWORD(buffer.size()), &read)) {
                RequestFailed(host, "read", GetLastError());
            }
            if (!read) {
                break;
            }
            received += read;
            if (received > limit) {
                throw std::runtime_error("Download exceeds size limit");
            }
            if (output.empty()) {
                data.insert(data.end(), buffer.data(), buffer.data() + read);
            } else {
                file.write(buffer.data(), static_cast<std::streamsize>(read));
                if (!file) {
                    throw std::runtime_error("Cannot write download");
                }
                if (expected && received > expected) {
                    throw std::runtime_error("Размер архива превышает указанный на GameBanana");
                }
                if (archive && (!lastReport || received - lastReport >= step || received == expected)) {
                    lastReport = received;
                    std::lock_guard lock(mutex);
                    state.downloadBytes = received;
                    state.downloadTotal = expected;
                    state.progress = expected ? static_cast<float>(double(received) / double(expected)) : 0.0f;
                    BumpRevision();
                }
            }
        }
        if (received == 0 || (!output.empty() && expected && received != expected)) {
            throw Transfer::Interrupted("Файл загружен не полностью · " + WideToUtf8(host));
        }
        if (!output.empty()) {
            file.flush();
            file.close();
            if (!file) {
                throw std::runtime_error("Cannot save downloaded file");
            }
            if (archive && !expected) {
                std::lock_guard lock(mutex);
                state.downloadBytes = state.downloadTotal = received;
                state.progress = 1.0f;
                BumpRevision();
            }
        }
        return data;
    } catch (...) {
        cleanupPartial();
        throw;
    }
}

std::vector<char> Fetch(const std::string& url, const fs::path& output = {}, const File* archive = nullptr,
                        uint64_t fileLimit = 512ULL * 1024 * 1024) {
    std::wstring currentUrl;
    if (!TryWideFromUtf8(url, currentUrl)) {
        throw std::runtime_error("Invalid GameBanana URL");
    }
    URL_COMPONENTS u{};
    if (!ParseAllowedWideUrl(currentUrl, u)) {
        throw std::runtime_error("Download is outside GameBanana");
    }

    HttpHandle session(WinHttpOpen(L"deadlock-skinmod/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0));
    // Archive mirrors can take much longer to send their first byte than the API.
    if (!WinHttpSetTimeouts(session, 5000, archive ? 20000 : 15000, 15000, archive ? 60000 : 15000)) {
        throw std::runtime_error("Cannot configure network timeouts");
    }

    for (int hop = 0; ; ++hop) {
        if (WorkerStopRequested()) {
            throw std::runtime_error("Download cancelled");
        }
        if (!ParseAllowedWideUrl(currentUrl, u)) {
            throw std::runtime_error("Download is outside GameBanana");
        }
        const std::wstring host(u.lpszHostName, u.dwHostNameLength);
        const std::wstring path =
            std::wstring(u.lpszUrlPath, u.dwUrlPathLength) +
            (u.dwExtraInfoLength ? std::wstring(u.lpszExtraInfo, u.dwExtraInfoLength) : std::wstring{});

        HttpHandle connection(WinHttpConnect(session, host.c_str(), u.nPort, 0));
        HttpHandle request(WinHttpOpenRequest(
            connection, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE));

        DWORD redirectPolicy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        if (!WinHttpSetOption(request, WINHTTP_OPTION_REDIRECT_POLICY, &redirectPolicy, sizeof(redirectPolicy))) {
            throw std::runtime_error("Cannot configure redirect policy");
        }

        if (!WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) {
            RequestFailed(host, "send", GetLastError());
        }
        if (!WinHttpReceiveResponse(request, nullptr)) {
            RequestFailed(host, "receive", GetLastError());
        }

        // Fail closed if final URL cannot be retrieved or violates host/scheme policy.
        DWORD finalBytes = 0;
        WinHttpQueryOption(request, WINHTTP_OPTION_URL, nullptr, &finalBytes);
        if (finalBytes < sizeof(wchar_t)) {
            throw std::runtime_error("Unexpected download redirect");
        }
        std::wstring finalUrl(finalBytes / sizeof(wchar_t), L'\0');
        if (!WinHttpQueryOption(request, WINHTTP_OPTION_URL, finalUrl.data(), &finalBytes)) {
            throw std::runtime_error("Unexpected download redirect");
        }
        while (!finalUrl.empty() && finalUrl.back() == L'\0') {
            finalUrl.pop_back();
        }
        URL_COMPONENTS finalParsed{};
        if (!ParseAllowedWideUrl(finalUrl, finalParsed)) {
            throw std::runtime_error("Unexpected download redirect");
        }

        DWORD code = 0;
        DWORD codeSize = sizeof(code);
        if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &code, &codeSize, nullptr)) {
            RequestFailed(host, "status", GetLastError());
        }

        if (code == 301 || code == 302 || code == 303 || code == 307 || code == 308) {
            if (hop >= kMaxRedirects) {
                throw std::runtime_error("Too many download redirects");
            }
            DWORD locBytes = 0;
            WinHttpQueryHeaders(
                request, WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX, nullptr, &locBytes, WINHTTP_NO_HEADER_INDEX);
            if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || locBytes < sizeof(wchar_t)) {
                throw std::runtime_error("Unexpected download redirect");
            }
            std::wstring location(locBytes / sizeof(wchar_t), L'\0');
            if (!WinHttpQueryHeaders(
                    request, WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX, location.data(), &locBytes, WINHTTP_NO_HEADER_INDEX)) {
                throw std::runtime_error("Unexpected download redirect");
            }
            while (!location.empty() && location.back() == L'\0') {
                location.pop_back();
            }
            std::wstring nextUrl;
            if (!ResolveRedirectUrl(finalParsed, location, nextUrl)) {
                throw std::runtime_error("Unexpected download redirect");
            }
            currentUrl = std::move(nextUrl);
            continue;
        }

        if (Transfer::RetryStatus(code)) {
            throw Transfer::Interrupted(WideToUtf8(host) + " · HTTP " + std::to_string(code));
        }
        if (code != 200) {
            throw std::runtime_error(code == 429 ? "GameBanana is busy; try again shortly" : "GameBanana HTTP " + std::to_string(code));
        }

        return ReadHttpResponse(request, host, output, archive, output.empty() ? 16ULL * 1024 * 1024 : fileLimit);
    }
}

Json ReadJson(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return {};
    }
    return Json::parse(in, nullptr, false);
}

void SaveJson(const fs::path& path, const Json& data) {
    fs::create_directories(path.parent_path());
    auto temporary = path;
    temporary += L".tmp";
    {
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        out << data.dump(2);
        out.flush();
        out.close();
        if (!out) {
            std::error_code ec;
            fs::remove(temporary, ec);
            throw std::runtime_error("Cannot save skin settings");
        }
    }
    if (!MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        std::error_code ec;
        fs::remove(temporary, ec);
        throw std::runtime_error("Cannot save skin settings");
    }
}

Json API(const std::string& path) {
    auto bytes = Fetch("https://gamebanana.com/apiv11/" + path);
    auto data = Json::parse(bytes);
    if (data.is_object() && data.contains("_sErrorCode")) {
        throw std::runtime_error("GameBanana rejected this request; refresh and retry");
    }
    return data;
}

std::string Escape(const std::string& input) {
    std::ostringstream s;
    for (unsigned char c : input) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.') {
            s << c;
        } else {
            s << '%' << std::uppercase << std::hex << std::setw(2) << std::setfill('0') << int(c);
        }
    }
    return s.str();
}

std::string DownloadAndConvertImage(const std::string& url,
                                    const fs::path& target,
                                    const fs::path& dataDir,
                                    const std::string& stem) {
    if (stem.empty() || dataDir.empty() || target.empty()) {
        return {};
    }
    std::error_code ec;
    const fs::path outVtex = PreviewFile(dataDir, stem);
    const std::string uri = PreviewUri(stem);
    if (fs::is_regular_file(outVtex, ec) ||
        (fs::is_regular_file(target, ec) && SkinImages::WritePreviewVtex(target, outVtex))) {
        return uri;
    }
    if (url.empty()) {
        return {};
    }

    // A cached source that failed decoding can be replaced. Publish the
    // downloaded source only after it has produced a complete preview.
    auto temporary = target;
    temporary += L".tmp";
    try {
        Fetch(url, temporary, nullptr, 64ULL * 1024 * 1024);
        if (!SkinImages::WritePreviewVtex(temporary, outVtex)) {
            fs::remove(temporary, ec);
            return {};
        }
        if (!MoveFileExW(temporary.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            fs::remove(temporary, ec);
        }
        return uri;
    } catch (...) {
        fs::remove(temporary, ec);
        throw;
    }
}

std::string ImageUrl(const Json& image, bool small) {
    if (!image.is_object()) {
        return {};
    }
    const std::string base = JsonString(image, "_sBaseUrl");
    std::string file = JsonString(image, small ? "_sFile220" : "_sFile530");
    if (file.empty()) {
        file = JsonString(image, "_sFile");
    }
    if (base.empty() || file.empty()) {
        return {};
    }
    if (base.back() == '/' || file.front() == '/') {
        return base + file;
    }
    return base + "/" + file;
}

Hero ParseHeroRow(const Json& row, const fs::path& dataDir) {
    if (!row.is_object()) {
        return {};
    }
    Hero h{
        JsonInt(row, "_idRow"),
        JsonInt(row, "_nItemCount"),
        JsonString(row, "_sName"),
        JsonString(row, "_sIconUrl"),
        {},
        {},
    };
    if (h.id > 0 && !h.name.empty() && !dataDir.empty()) {
        h.icon = PathUtf8(dataDir / "cache" / ("hero_" + std::to_string(h.id) + ".png"));
        h.iconVtex = PreviewUriIfPresent(dataDir, "hero_" + std::to_string(h.id));
    }
    return h;
}

std::vector<Hero> ParseHeroes(const Json& json, const fs::path& dataDir) {
    std::vector<Hero> result;
    if (!json.is_array()) {
        return result;
    }
    for (const auto& row : json) {
        Hero h = ParseHeroRow(row, dataDir);
        if (h.id > 0 && !h.name.empty()) {
            result.push_back(std::move(h));
        }
    }
    return result;
}

Mod ParseMod(const Json& row, const fs::path& dataDir) {
    Mod m;
    if (!row.is_object()) {
        return m;
    }
    m.id = JsonInt(row, "_idRow");
    m.name = JsonString(row, "_sName");
    m.url = JsonString(row, "_sProfileUrl");
    m.downloads = JsonUInt64(row, "_nDownloadCount");
    m.likes = JsonUInt64(row, "_nLikeCount");
    if (const auto sub = row.find("_aSubmitter"); sub != row.end() && sub->is_object()) {
        m.author = JsonString(*sub, "_sName");
    }
    if (const auto media = row.find("_aPreviewMedia"); media != row.end() && media->is_object()) {
        if (const auto imgs = media->find("_aImages"); imgs != media->end() && imgs->is_array()) {
            for (const auto& img : *imgs) {
                const size_t idx = m.images.size();
                m.imageUrls.push_back(ImageUrl(img, false));
                if (!dataDir.empty()) {
                    m.images.push_back(PathUtf8(dataDir / "cache" / ("mod_" + std::to_string(m.id) + "_" + std::to_string(idx) + ".jpg")));
                    m.imageVtexes.push_back(PreviewUriIfPresent(dataDir, "mod_" + std::to_string(m.id) + "_" + std::to_string(idx)));
                } else {
                    m.images.emplace_back();
                    m.imageVtexes.emplace_back();
                }
                m.captions.push_back(JsonString(img, "_sCaption"));
            }
            if (!imgs->empty()) {
                m.thumbnailUrl = ImageUrl((*imgs)[0], true);
            }
        }
    }
    if (!dataDir.empty()) {
        m.thumbnail = PathUtf8(dataDir / "cache" / ("thumb_" + std::to_string(m.id) + ".jpg"));
        m.thumbnailVtex = PreviewUriIfPresent(dataDir, "thumb_" + std::to_string(m.id));
    }
    if (const auto files = row.find("_aFiles"); files != row.end() && files->is_array()) {
        for (const auto& f : *files) {
            if (f.is_object() && !JsonBool(f, "_bIsArchived")) {
                m.files.push_back({
                    JsonInt(f, "_idRow"),
                    JsonUInt64(f, "_nFilesize"),
                    JsonString(f, "_sFile"),
                    JsonString(f, "_sDownloadUrl"),
                    JsonString(f, "_sMd5Checksum"),
                });
            }
        }
    }
    if (const auto tags = row.find("_aTags"); tags != row.end() && tags->is_array()) {
        for (const auto& tag : *tags) {
            if (tag.is_string()) {
                m.tags.push_back(tag.get<std::string>());
            } else if (tag.is_object()) {
                const std::string title = JsonString(tag, "_sTitle");
                if (!title.empty()) {
                    m.tags.push_back(title);
                }
            }
        }
    }
    return m;
}

void Queue(std::function<void()> job, bool priority = false) {
    {
        std::lock_guard lock(mutex);
        if (g_offline || !state.initialized) {
            return;
        }
        if (priority && !state.clearingCache) {
            jobs.push_front(std::move(job));
        } else {
            jobs.push_back(std::move(job));
        }
    }
    signal.notify_one();
}

Json Settings(const Snapshot& view) {
    Json j;
    j["version"] = 1;
    j["enabled"] = view.enabled;
    j["hotkey"] = view.hotkey ? view.hotkey : VK_F6;
    j["choices"] = Json::object();
    for (const auto& [hero, c] : view.choices) {
        j["choices"][std::to_string(hero)] = {
            {"mod", c.mod},
            {"file", c.file},
            {"variant", c.variant},
        };
    }
    return j;
}

Json Manifest(int mod,
              int file,
              int category,
              const std::string& name,
              const std::vector<SkinPackages::Variant>& variants) {
    Json manifest = {
        {"format", 3},
        {"mod", mod},
        {"file", file},
        {"category", category},
        {"name", name},
        {"variants", Json::array()},
    };
    for (const auto& v : variants) {
        Json rows = Json::array();
        if (v.routes) {
            for (const auto& r : *v.routes) {
                rows.push_back({{"original", r.original}, {"replacement", r.replacement}});
            }
        }
        manifest["variants"].push_back({{"name", v.name}, {"routes", rows}});
    }
    return manifest;
}

void LoadDownloads(const fs::path& dataDir) {
    const fs::path folder = dataDir / "cache/packages";
    std::error_code ec;
    if (!fs::exists(folder, ec)) {
        return;
    }
    for (const auto& entry : fs::directory_iterator(folder, ec)) {
        if (!entry.is_directory()) {
            continue;
        }
        const Json manifest = ReadJson(entry.path() / "manifest.json");
        if (!manifest.is_object()) {
            continue;
        }
        try {
            Download d;
            d.mod = manifest.at("mod").get<int>();
            d.file = manifest.at("file").get<int>();
            d.category = JsonInt(manifest, "category", 0);
            d.name = manifest.at("name").get<std::string>();
            if (manifest.value("format", 0) < 3) {
                fs::path archive;
                for (const char* extension : {".zip", ".7z", ".rar", ".vpk"}) {
                    const fs::path candidate = entry.path() / Utf8ToPath(std::string("download") + extension);
                    if (fs::exists(candidate, ec)) {
                        archive = candidate;
                        break;
                    }
                }
                if (archive.empty()) {
                    throw std::runtime_error("Redownload this skin to update its resource dependencies");
                }
                d.variants = SkinPackages::Import(
                    archive, entry.path(), dataDir / "resources", PathUtf8(entry.path().filename()));
                SaveJson(entry.path() / "manifest.json", Manifest(d.mod, d.file, d.category, d.name, d.variants));
                state.downloads.push_back(std::move(d));
                continue;
            }
            for (const auto& v : manifest.at("variants")) {
                SkinPackages::Variant variant;
                variant.name = v.at("name").get<std::string>();
                std::vector<SkinRuntime::Route> routes;
                for (const auto& r : v.at("routes")) {
                    SkinRuntime::Route route{
                        r.at("original").get<std::string>(),
                        r.at("replacement").get<std::string>(),
                    };
                    if (!SkinPackages::SafeRelative(route.original) ||
                        !SkinRuntime::PrivateResourcePath(route.replacement) ||
                        !SkinPackages::SafeRelative(route.replacement) ||
                        !fs::exists(dataDir / "resources" / Utf8ToPath(route.replacement + "_c"), ec)) {
                        throw std::runtime_error("Incomplete cached skin");
                    }
                    routes.push_back(std::move(route));
                }
                variant.routes = std::make_shared<const std::vector<SkinRuntime::Route>>(std::move(routes));
                d.variants.push_back(std::move(variant));
            }
            state.downloads.push_back(std::move(d));
        } catch (const std::exception& e) {
            Log::Warn("[skinmod] Cached package was not activated: %s\n", e.what());
        }
    }
}

void ResolveExistingPreviewsLocked(const fs::path& dataDir, std::vector<Hero>& heroes, std::vector<Mod>& mods) {
    if (dataDir.empty()) {
        return;
    }
    for (auto& h : heroes) {
        if (h.iconVtex.empty() && h.id > 0) {
            h.iconVtex = PreviewUriIfPresent(dataDir, "hero_" + std::to_string(h.id));
        }
    }
    for (auto& m : mods) {
        if (m.thumbnailVtex.empty() && m.id > 0) {
            m.thumbnailVtex = PreviewUriIfPresent(dataDir, "thumb_" + std::to_string(m.id));
        }
        if (m.imageVtexes.size() < m.images.size()) {
            m.imageVtexes.resize(m.images.size());
        }
        for (size_t i = 0; i < m.images.size(); ++i) {
            if (m.imageVtexes[i].empty() && m.id > 0) {
                m.imageVtexes[i] = PreviewUriIfPresent(
                    dataDir, "mod_" + std::to_string(m.id) + "_" + std::to_string(i));
            }
        }
    }
}

void QueueHeroIcons(const std::vector<Hero>& heroes, const fs::path& dataDir) {
    for (const auto& h : heroes) {
        Queue([h, dataDir, epoch = previewGeneration] {
            if (epoch != previewGeneration) return;
            try {
                const std::string uri = DownloadAndConvertImage(
                    h.iconUrl,
                    Utf8ToPath(h.icon),
                    dataDir,
                    "hero_" + std::to_string(h.id));
                if (!uri.empty()) {
                    std::lock_guard lock(mutex);
                    bool changed = false;
                    for (auto& hero : state.heroes) {
                        if (hero.id == h.id && hero.iconVtex != uri) {
                            hero.iconVtex = uri;
                            changed = true;
                        }
                    }
                    if (changed) {
                        BumpRevision();
                    }
                }
            } catch (...) {
            }
        });
    }
}

void QueueModThumbnails(const std::vector<Mod>& mods, const fs::path& dataDir) {
    for (const auto& m : mods) {
        Queue([m, dataDir, epoch = previewGeneration] {
            if (epoch != previewGeneration) return;
            try {
                const std::string uri = DownloadAndConvertImage(
                    m.thumbnailUrl,
                    Utf8ToPath(m.thumbnail),
                    dataDir,
                    "thumb_" + std::to_string(m.id));
                if (!uri.empty()) {
                    std::lock_guard lock(mutex);
                    bool changed = false;
                    for (auto& mod : state.mods) {
                        if (mod.id == m.id && mod.thumbnailVtex != uri) {
                            mod.thumbnailVtex = uri;
                            changed = true;
                        }
                    }
                    if (auto it = details.find(m.id); it != details.end() && it->second.thumbnailVtex != uri) {
                        it->second.thumbnailVtex = uri;
                        changed = true;
                    }
                    if (changed) {
                        BumpRevision();
                    }
                }
            } catch (...) {
            }
        });
    }
}

void QueueModScreenshots(const Mod& mod, const fs::path& dataDir) {
    // Priority jobs are pushed to the front. Queue in reverse so the visible
    // screenshot runs first and retain only this image's metadata per job.
    for (size_t remaining = std::min(mod.images.size(), mod.imageUrls.size()); remaining > 0; --remaining) {
        const size_t i = remaining - 1;
        Queue([id = mod.id, url = mod.imageUrls[i], path = mod.images[i], i, dataDir, epoch = previewGeneration] {
            if (epoch != previewGeneration) return;
            try {
                const std::string uri = DownloadAndConvertImage(
                    url,
                    Utf8ToPath(path),
                    dataDir,
                    "mod_" + std::to_string(id) + "_" + std::to_string(i));
                if (!uri.empty()) {
                    std::lock_guard lock(mutex);
                    bool changed = false;
                    if (auto it = details.find(id); it != details.end()) {
                        if (it->second.imageVtexes.size() <= i) {
                            it->second.imageVtexes.resize(i + 1);
                        }
                        if (it->second.imageVtexes[i] != uri) {
                            it->second.imageVtexes[i] = uri;
                            changed = true;
                        }
                    }
                    for (auto& m : state.mods) {
                        if (m.id == id) {
                            if (m.imageVtexes.size() <= i) {
                                m.imageVtexes.resize(i + 1);
                            }
                            if (m.imageVtexes[i] != uri) {
                                m.imageVtexes[i] = uri;
                                changed = true;
                            }
                        }
                    }
                    if (changed) {
                        BumpRevision();
                    }
                }
            } catch (...) {
            }
        }, true);
    }
}

// Caller MUST hold applyMutex.
bool SelectLocked(int hero, Choice choice) {
    if (hero <= 0 && choice.mod != 0) {
        std::lock_guard lock(mutex);
        state.error = "Invalid hero category";
        BumpRevision();
        return false;
    }

    Snapshot view;
    fs::path dataDir;
    {
        std::lock_guard lock(mutex);
        if (!state.initialized) {
            return false;
        }
        view = state;
        dataDir = g_dataDir;
    }

    if (choice.mod) {
        view.choices[hero] = choice;
    } else if (hero > 0) {
        view.choices.erase(hero);
    }

    std::vector<SkinRuntime::Route> routes;
    for (const auto& [category, c] : view.choices) {
        const auto download = std::find_if(view.downloads.begin(), view.downloads.end(), [&](const Download& d) {
            return d.mod == c.mod && d.file == c.file;
        });
        if (download == view.downloads.end() || c.variant < 0 || c.variant >= int(download->variants.size())) {
            std::lock_guard lock(mutex);
            state.error = "Selected skin is not downloaded";
            BumpRevision();
            return false;
        }
        const auto& r = *download->variants[size_t(c.variant)].routes;
        routes.insert(routes.end(), r.begin(), r.end());

        // The skybox pack targets sky_dl_dusk03, which current maps no longer
        // load; point the maps' present sky materials at the same replacement.
        if (category == kSkyKey) {
            for (const auto& route : r) {
                if (route.original.starts_with("materials/skybox/") && route.original.ends_with(".vmat")) {
                    for (const char* sky : kMapSkies) {
                        if (route.original != sky) {
                            routes.push_back({sky, route.replacement});
                        }
                    }
                }
            }
        }
    }

    std::string error;
    auto prepared = SkinRuntime::Prepare(routes, error);
    const bool runtimeReady = SkinRuntime::GetStatus().ready;
    if (!prepared && runtimeReady) {
        std::lock_guard lock(mutex);
        state.error = error;
        BumpRevision();
        return false;
    }

    {
        std::lock_guard lock(mutex);
        if (!state.initialized) {
            return false;
        }
    }

    if (!dataDir.empty()) {
        try {
            SaveJson(dataDir / "config.json", Settings(view));
        } catch (const std::exception& e) {
            std::lock_guard lock(mutex);
            state.error = e.what();
            BumpRevision();
            return false;
        }
    }

    if (prepared) {
        SkinRuntime::Activate(std::move(prepared), view.enabled);
    }

    {
        std::lock_guard lock(mutex);
        if (!state.initialized) {
            return false;
        }
        state.choices = std::move(view.choices);
        if (choice.mod != 0 && hero > 0) {
            for (auto& d : state.downloads) {
                if (d.mod == choice.mod && d.file == choice.file && d.category <= 0) {
                    d.category = hero;
                    break;
                }
            }
        }
        state.error.clear();
        if (!state.working) {
            state.status = runtimeReady
                               ? "Selected; existing heroes update automatically"
                               : "Saved selection (runtime inactive)";
        }
        BumpRevision();
    }
    return true;
}

void AdvancePendingSky() {
    int follow = 0;
    {
        std::lock_guard lock(mutex);
        if (!pendingSky || state.working || (detailLoading && state.detail == kSkyMod)) {
            return;
        }
        const int file = SkyFile(pendingSky);
        const bool local = std::any_of(state.downloads.begin(), state.downloads.end(), [&](const Download& d) {
            return d.mod == kSkyMod && d.file == file;
        });
        // Reuse SelectSky's file validation after the profile arrives.
        if (local || (details.contains(kSkyMod) && state.error.empty())) {
            follow = pendingSky;
        } else if (!state.error.empty()) {
            pendingSky = 0;
            BumpRevision();
        }
    }
    if (follow) {
        SelectSky(follow);
    }
}

// Caller MUST hold mutex.
SkyView BuildSkyViewLocked() {
    SkyView view;
    const auto mod = details.find(kSkyMod);
    for (int pak = 1; pak <= 31; ++pak) {
        Sky sky{pak, SkyFile(pak), SkyName(pak), {}, {}};
        if (mod != details.end()) {
            char caption[16];
            std::snprintf(caption, sizeof(caption), "pak%02d", pak);
            for (size_t i = 0; i < mod->second.captions.size() && i < mod->second.images.size(); ++i) {
                if (mod->second.captions[i] == caption) {
                    sky.preview = mod->second.images[i];
                    if (i < mod->second.imageVtexes.size()) {
                        sky.previewVtex = mod->second.imageVtexes[i];
                    }
                    if (sky.previewVtex.empty()) {
                        sky.previewVtex = PreviewUriIfPresent(
                            g_dataDir, "mod_" + std::to_string(kSkyMod) + "_" + std::to_string(i));
                    }
                    break;
                }
            }
        }
        view.skies.push_back(std::move(sky));
    }

    if (const auto choice = state.choices.find(kSkyKey); choice != state.choices.end()) {
        const auto download = std::find_if(state.downloads.begin(), state.downloads.end(), [&](const Download& d) {
            return d.mod == choice->second.mod && d.file == choice->second.file;
        });
        if (download != state.downloads.end() &&
            choice->second.variant >= 0 &&
            choice->second.variant < int(download->variants.size())) {
            const auto& name = download->variants[size_t(choice->second.variant)].name;
            if (name.size() >= 5 && name.starts_with("pak")) {
                view.current = std::atoi(name.c_str() + 3);
            }
        }
    }

    view.pending = pendingSky;
    view.loading = detailLoading && state.detail == kSkyMod && mod == details.end();
    view.downloading = state.working && pendingSky != 0;
    view.progress = state.progress;
    view.status = (state.working || detailLoading) ? state.status : state.error;
    return view;
}

// Caller MUST hold mutex.
int ResolveDownloadCategoryLocked(int mod, int file) {
    if (mod == kSkyMod) {
        return kSkyKey;
    }
    if (state.hero > 0) {
        return state.hero;
    }
    for (const auto& [cat, choice] : state.choices) {
        if (choice.mod == mod && choice.file == file) {
            return cat;
        }
    }
    for (const auto& existing : state.downloads) {
        if (existing.mod == mod && existing.file == file && existing.category > 0) {
            return existing.category;
        }
    }
    return 0;
}

} // namespace

namespace Detail {

std::string ResolveImageUrlJson(const std::string& rawJson, bool small) {
    const Json parsed = Json::parse(rawJson, nullptr, false);
    return ImageUrl(parsed, small);
}

Hero ParseHeroRecordJson(const std::string& rawJson, const fs::path& dataDir) {
    const Json parsed = Json::parse(rawJson, nullptr, false);
    return ParseHeroRow(parsed, dataDir);
}

Mod ParseModRecordJson(const std::string& rawJson, const fs::path& dataDir) {
    const Json parsed = Json::parse(rawJson, nullptr, false);
    return ParseMod(parsed, dataDir);
}

bool ValidateRedirectTarget(const std::string& baseUrl, const std::string& location, std::string& resolvedOut) {
    resolvedOut.clear();
    std::wstring wideBase;
    std::wstring wideLoc;
    if (!TryWideFromUtf8(baseUrl, wideBase) || !TryWideFromUtf8(location, wideLoc)) {
        return false;
    }
    URL_COMPONENTS baseParsed{};
    if (!ParseAllowedWideUrl(wideBase, baseParsed)) {
        return false;
    }
    std::wstring resolvedWide;
    if (!ResolveRedirectUrl(baseParsed, wideLoc, resolvedWide)) {
        return false;
    }
    resolvedOut = WideToUtf8(resolvedWide);
    return !resolvedOut.empty();
}

int ResolveDownloadCategoryForTest(int mod, int file) {
    std::lock_guard lock(mutex);
    return ResolveDownloadCategoryLocked(mod, file);
}

} // namespace Detail

bool IsAllowedUrl(const std::string& url) {
    std::wstring wide;
    if (!TryWideFromUtf8(url, wide)) {
        return false;
    }
    URL_COMPONENTS parsed{};
    return ParseAllowedWideUrl(wide, parsed);
}

void Initialize(const fs::path& assetsDir, const fs::path& dataDir, bool offline) {
    std::lock_guard applyLock(applyMutex);
    std::lock_guard lock(mutex);
    if (state.initialized) {
        return;
    }

    g_assetsDir = assetsDir;
    g_dataDir = dataDir;
    g_offline = offline;

    state = Snapshot{};
    servers = {};
    nextServerPoll = 0;
    serverPollsLeft = 0;
    state.hotkey = VK_F6;
    details.clear();
    heroPortraits.clear();
    imageFiles.clear();
    pendingSky = 0;
    generation = 0;
    detailGeneration = 0;
    detailLoading = false;

    if (!g_assetsDir.empty()) {
        if (!g_dataDir.empty()) {
            state.atlasReady = SkinImages::PrepareMenuAtlas(
                g_assetsDir / "easychanger.png", g_dataDir / "resources/panorama/images/easychanger");
        }
        state.heroes = ParseHeroes(ReadJson(g_assetsDir / "heroes.json"), g_dataDir);
        const Json portraits = ReadJson(g_assetsDir / "portraits.json");
        if (portraits.is_object()) {
            for (auto it = portraits.begin(); it != portraits.end(); ++it) {
                if (!it.value().is_array()) {
                    continue;
                }
                try {
                    heroPortraits[std::stoi(it.key())] = it.value().get<std::vector<std::string>>();
                } catch (...) {
                }
            }
        }
    }

    if (!g_dataDir.empty()) {
        if (!g_offline) {
            const Json savedHeroes = ReadJson(g_dataDir / "cache/heroes.json");
            if (savedHeroes.is_array()) {
                auto parsed = ParseHeroes(savedHeroes, g_dataDir);
                if (!parsed.empty()) {
                    state.heroes = std::move(parsed);
                }
            }
        }

        LoadDownloads(g_dataDir);

        const auto route = ReadJson(g_dataDir / "servers.json");
        if (route.is_object() && route.contains("choice") && route["choice"].is_string()) {
            servers.Restore(route["choice"].get<std::string>());
            if (servers.pending && !g_offline) {
                serverPollsLeft = kServerPolls;
                nextServerPoll = 1;
            }
        }

        const Json settings = ReadJson(g_dataDir / "config.json");
        try {
            if (settings.is_object() &&
                (!settings.contains("version") ||
                 (settings["version"].is_number_integer() && settings["version"].get<int>() == 1))) {
                if (settings.contains("enabled") && settings["enabled"].is_boolean()) {
                    state.enabled = settings["enabled"].get<bool>();
                }
                if (settings.contains("hotkey") && settings["hotkey"].is_number_integer()) {
                    const int hk = settings["hotkey"].get<int>();
                    if (hk > 0 && hk < 256) {
                        state.hotkey = hk;
                    }
                }
                if (settings.contains("choices") && settings["choices"].is_object()) {
                    for (auto it = settings["choices"].begin(); it != settings["choices"].end(); ++it) {
                        const auto& val = it.value();
                        if (!val.is_object() ||
                            !val.contains("mod") || !val.contains("file") || !val.contains("variant") ||
                            !val["mod"].is_number_integer() || !val["file"].is_number_integer() ||
                            !val["variant"].is_number_integer()) {
                            continue;
                        }
                        try {
                            state.choices[std::stoi(it.key())] = {
                                val["mod"].get<int>(),
                                val["file"].get<int>(),
                                val["variant"].get<int>(),
                            };
                        } catch (...) {
                        }
                    }
                }
            }
        } catch (...) {
            state.enabled = true;
            state.hotkey = VK_F6;
            state.choices.clear();
            Log::Warn("[skinmod] Recovered from malformed config.json\n");
        }

        std::erase_if(state.choices, [](const auto& item) {
            const auto& c = item.second;
            const auto d = std::find_if(state.downloads.begin(), state.downloads.end(), [&](const auto& download) {
                return download.mod == c.mod && download.file == c.file;
            });
            return item.first <= 0 || d == state.downloads.end() || c.variant < 0 ||
                   c.variant >= int(d->variants.size());
        });
        for (const auto& [cat, c] : state.choices) {
            for (auto& d : state.downloads) {
                if (d.mod == c.mod && d.file == c.file && d.category <= 0) {
                    d.category = cat;
                }
            }
        }
    }

    if (!g_offline) {
        worker = std::make_unique<std::jthread>([](std::stop_token stop) {
            while (!stop.stop_requested()) {
                std::function<void()> job;
                {
                    std::unique_lock lock(mutex);
                    signal.wait(lock, stop, [] { return !jobs.empty(); });
                    if (stop.stop_requested()) {
                        break;
                    }
                    job = std::move(jobs.front());
                    jobs.pop_front();
                }
                try {
                    job();
                } catch (const std::exception& error) {
                    Log::Warn("[skinmod] Catalog worker exception: %s\n", error.what());
                }
            }
        });
    }

    state.initialized = true;
    BumpRevision();
}

namespace {
struct CacheResult {
    uint64_t bytes = 0;
    size_t files = 0;
    size_t failed = 0;
};

// Visit only the three known cache locations. Never descend into packages or follow junctions.
void CleanDirectory(const fs::path& data, const fs::path& relative, const std::wregex& pattern, CacheResult& result) {
    fs::path dir = data;
    for (const auto& part : fs::path(".") / relative) {
        if (part != ".") dir /= part;
        const DWORD attr = GetFileAttributesW(dir.c_str());
        if (attr == INVALID_FILE_ATTRIBUTES) {
            const auto code = GetLastError();
            if (code != ERROR_FILE_NOT_FOUND && code != ERROR_PATH_NOT_FOUND) ++result.failed;
            return;
        }
        if ((attr & FILE_ATTRIBUTE_REPARSE_POINT) || !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
            ++result.failed;
            return;
        }
    }
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        if (WorkerStopRequested()) return;
        const auto& file = it->path();
        if (!std::regex_match(file.filename().native(), pattern)) continue;
        const DWORD attr = GetFileAttributesW(file.c_str());
        if (attr == INVALID_FILE_ATTRIBUTES || (attr & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) {
            ++result.failed;
            continue;
        }
        std::error_code sizeError;
        const auto size = it->file_size(sizeError);
        if (sizeError || !DeleteFileW(file.c_str())) {
            ++result.failed;
            continue;
        }
        ++result.files;
        result.bytes += size;
    }
    if (ec) ++result.failed;
}

void CleanCacheFiles(const fs::path& data) {
    CacheResult result;
    ++previewGeneration;
    try {
        CleanDirectory(data, "cache", std::wregex(LR"((heroes[.]json|mod_[0-9]+[.]json|hero_[0-9]+[.]png|thumb_[0-9]+[.]jpg|mod_[0-9]+_[0-9]+[.]jpg)([.]tmp)?)"), result);
        CleanDirectory(data, "cache/downloads", std::wregex(LR"([0-9]+[.](zip|rar|7z|vpk)[.]part)"), result);
        CleanDirectory(data, "resources/panorama/images/skinmod/previews",
                       std::wregex(LR"(((hero|thumb)_[0-9]+|mod_[0-9]+_[0-9]+)[.]vtex_c([.]tmp)?)"), result);
    } catch (const std::exception& e) {
        Log::Warn("[catalog] Cache cleanup: %s\n", e.what());
        ++result.failed;
    }
    std::lock_guard lock(mutex);
    details.clear();
    state.mods.clear();
    for (auto& hero : state.heroes) hero.iconVtex.clear();
    state.clearingCache = false;
    std::ostringstream message;
    if (!result.files && !result.failed) message << "Кэш уже пуст";
    else {
        message << "Удалено файлов " << result.files << " · освобождено " << std::fixed
                << std::setprecision(1) << (result.bytes / 1048576.0) << " МБ";
        if (result.failed) message << " · пропущено " << result.failed;
    }
    state.cacheReport = message.str();
    BumpRevision();
}
} // namespace

void RefreshServers() {
    std::lock_guard lock(mutex);
    if (!state.initialized || g_offline) return;
    serverPollsLeft = kServerPolls;
    nextServerPoll = 1;
}

void PollServers(uint64_t now) {
    const uint64_t due = nextServerPoll.load();
    if (!due || now < due) return;
    std::lock_guard lock(mutex);
    if (!state.initialized || g_offline || !serverPollsLeft) return;
    const auto previous = servers;
    servers.Refresh(ServerPicker::Steam(), serverPollsLeft == kServerPolls, serverPollsLeft == 1);
    --serverPollsLeft;
    if (!serverPollsLeft && servers.pending) {
        servers.pending = false;
        servers.error = "Сохранённые серверы недоступны. Обнови список или выбери другие города.";
    }
    if (!serverPollsLeft) servers.report.measuring = false;
    nextServerPoll = serverPollsLeft ? now + 1000 : 0;
    if (previous != servers || serverPollsLeft == kServerPolls - 1) BumpRevision();
}

void SetServer(const std::string& key) {
    std::lock_guard lock(mutex);
    if (!state.initialized || g_offline || !ServerPicker::Valid(key)) return;
    if (servers.Choose(ServerPicker::Steam(), key)) {
        try {
            if (g_dataDir.empty()) throw std::runtime_error("No data directory");
            SaveJson(g_dataDir / "servers.json", Json{{"choice", key}});
        } catch (const std::exception&) {
            servers.error = "Выбор серверов изменён только до перезапуска. Не удалось сохранить настройку.";
        }
    }
    BumpRevision();
}

void ClearCache() {
    std::lock_guard lock(mutex);
    if (!state.initialized || g_offline || !g_dataDir.is_absolute() || state.clearingCache) return;
    if (state.working || state.loading || detailLoading || pendingSky) return;
    state.clearingCache = true;
    state.error.clear();
    state.status.clear();
    state.cacheReport.clear();
    jobs.push_front([data = g_dataDir] { CleanCacheFiles(data); });
    BumpRevision();
    signal.notify_one();
}

void RefreshHeroes() {
    fs::path dataDir;
    unsigned browseAtStart = 0;
    {
        std::lock_guard lock(mutex);
        if (!state.initialized || state.loading || g_offline) {
            return;
        }
        dataDir = g_dataDir;
        browseAtStart = generation;
        state.loading = true;
        state.error.clear();
        BumpRevision();
    }
    Queue([dataDir, browseAtStart] {
        try {
            const Json json = API("Mod/Categories?_idCategoryRow=33295&_sSort=a_to_z&_bShowEmpty=true");
            auto heroes = ParseHeroes(json, dataDir);
            if (heroes.empty()) {
                throw std::runtime_error("GameBanana returned no heroes");
            }
            SaveJson(dataDir / "cache/heroes.json", json);
            {
                std::lock_guard lock(mutex);
                if (WorkerStopRequested()) {
                    return;
                }
                state.heroes = heroes;
                // A later browse owns the shared loading indicator and error.
                if (generation == browseAtStart) {
                    state.loading = false;
                }
                BumpRevision();
            }
            QueueHeroIcons(heroes, dataDir);
        } catch (const std::exception& error) {
            std::lock_guard lock(mutex);
            if (WorkerStopRequested() || generation != browseAtStart) {
                return;
            }
            state.loading = false;
            state.error = error.what();
            BumpRevision();
        }
    });
}

void Browse(int category, int page, const std::string& search, int sort) {
    if (category <= 0 || page < 1 || page > 10000 || search.size() > 256) {
        return;
    }
    unsigned request = 0;
    fs::path dataDir;
    {
        std::lock_guard lock(mutex);
        if (!state.initialized) {
            return;
        }
        if (g_offline) {
            state.hero = category;
            state.page = page;
            state.loading = false;
            BumpRevision();
            return;
        }
        dataDir = g_dataDir;
        request = ++generation;
        state.hero = category;
        state.page = page;
        state.mods.clear();
        state.total = 0;
        state.hasMore = false;
        state.loading = true;
        state.error.clear();
        BumpRevision();
    }
    Queue([=] {
        try {
            {
                std::lock_guard lock(mutex);
                if (request != generation || WorkerStopRequested()) {
                    return;
                }
            }
            constexpr const char* kOrders[] = {"Generic_MostDownloaded", "Generic_Alphabetically", "Generic_Newest"};
            const std::string endpoint =
                "Mod/Index?_aFilters[Generic_Game]=20948&_aFilters[Generic_Category]=" + std::to_string(category) +
                "&_nPerpage=24&_nPage=" + std::to_string(page) +
                "&_sSort=" + kOrders[std::clamp(sort, 0, 2)] +
                (search.empty() ? std::string{} : "&_aFilters[Generic_Name]=" + Escape("contains," + search));
            const Json json = API(endpoint);
            std::vector<Mod> mods;
            if (const auto records = json.find("_aRecords"); records != json.end() && records->is_array()) {
                for (const auto& row : *records) {
                    mods.push_back(ParseMod(row, dataDir));
                }
            }
            {
                std::lock_guard lock(mutex);
                if (request != generation || WorkerStopRequested()) {
                    return;
                }
                state.mods = mods;
                const auto meta = json.find("_aMetadata");
                state.total = (meta != json.end() && meta->is_object())
                                  ? JsonInt(*meta, "_nRecordCount", int(mods.size()))
                                  : int(mods.size());
                state.hasMore = page * 24 < state.total;
                state.loading = false;
                BumpRevision();
            }
            QueueModThumbnails(mods, dataDir);
        } catch (const std::exception& error) {
            std::lock_guard lock(mutex);
            if (request != generation || WorkerStopRequested()) {
                return;
            }
            state.loading = false;
            state.error = error.what();
            BumpRevision();
        }
    }, true);
}

void Details(int id) {
    if (id <= 0) {
        return;
    }
    unsigned detailReq = 0;
    fs::path dataDir;
    {
        std::lock_guard lock(mutex);
        if (!state.initialized) {
            return;
        }
        if (detailLoading && state.detail == id) {
            return;
        }
        detailReq = ++detailGeneration;
        state.detail = id;
        state.error.clear();
        if (g_offline) {
            BumpRevision();
            return;
        }
        if (!state.clearingCache && details.contains(id)) {
            if (detailLoading && !state.working) {
                state.status.clear();
            }
            detailLoading = false;
            for (auto& mod : state.mods) {
                if (mod.id == id) {
                    mod = details[id];
                }
            }
            BumpRevision();
            return;
        }
        dataDir = g_dataDir;
        detailLoading = true;
        if (!state.working) {
            state.status = "Loading skin details";
        }
        BumpRevision();
    }
    Queue([id, detailReq, dataDir] {
        try {
            const Json json = API("Mod/" + std::to_string(id) + "/ProfilePage");
            const auto game = json.find("_aGame");
            if (game == json.end() || !game->is_object() || JsonInt(*game, "_idRow") != 20948) {
                throw std::runtime_error("This mod is not for Deadlock");
            }
            Mod mod = ParseMod(json, dataDir);
            SaveJson(dataDir / "cache" / ("mod_" + std::to_string(id) + ".json"), json);
            {
                std::lock_guard lock(mutex);
                if (WorkerStopRequested()) {
                    return;
                }
                details[id] = mod;
                for (auto& m : state.mods) {
                    if (m.id == id) {
                        m = mod;
                    }
                }
                if (detailReq == detailGeneration) {
                    detailLoading = false;
                    if (!state.working) {
                        state.status.clear();
                    }
                }
                BumpRevision();
            }
            QueueModScreenshots(mod, dataDir);
        } catch (const std::exception& error) {
            std::lock_guard lock(mutex);
            if (WorkerStopRequested()) {
                return;
            }
            if (detailReq != detailGeneration) {
                if (id == kSkyMod && pendingSky && state.detail != kSkyMod) {
                    pendingSky = 0;
                    state.error = error.what();
                    BumpRevision();
                }
                return;
            }
            detailLoading = false;
            if (!state.working) {
                state.status.clear();
            }
            state.error = error.what();
            BumpRevision();
        }
    }, true);
}

void DownloadFile(int mod, int file) {
    File item;
    std::string name;
    int category = 0;
    fs::path dataDir;
    {
        std::lock_guard lock(mutex);
        if (!state.initialized || state.working || state.clearingCache || g_offline) {
            return;
        }
        const auto d = details.find(mod);
        if (d == details.end()) {
            return;
        }
        const auto f = std::find_if(d->second.files.begin(), d->second.files.end(), [&](const File& v) {
            return v.id == file;
        });
        if (f == d->second.files.end()) {
            return;
        }
        item = *f;
        name = d->second.name;
        category = ResolveDownloadCategoryLocked(mod, file);
        dataDir = g_dataDir;
        state.working = true;
        state.progress = 0.0f;
        state.downloadBytes = 0;
        state.downloadTotal = item.bytes;
        state.error.clear();
        state.status = "Downloading " + name;
        BumpRevision();
    }
    Queue([mod, file, category, item, name, dataDir] {
        try {
            std::string checksum = item.checksum;
            if (checksum.size() != 32 || checksum.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) {
                checksum = std::string(32, '0');
            }
            const fs::path staging = dataDir / "cache/downloads";
            fs::create_directories(staging);
            const std::string extension = ToLowerAscii(PathUtf8(Utf8ToPath(item.name).extension()));
            if (extension != ".zip" && extension != ".7z" && extension != ".rar" && extension != ".vpk") {
                throw std::runtime_error("Supported downloads: ZIP, 7Z, RAR or VPK");
            }
            const fs::path temporary = staging / Utf8ToPath(std::to_string(file) + extension + ".part");
            Transfer::Download([&] {
                // Start at the original URL each time so GameBanana can pick a fresh mirror.
                Fetch(item.url, temporary, &item);
            }, [&](int attempt, const Transfer::Interrupted& failure) {
                Log::Warn("[catalog] Retrying file %d after attempt %d: %s\n", file, attempt, failure.what());
                std::unique_lock lock(mutex);
                state.status = "Retrying download";
                state.downloadBytes = 0;
                state.downloadTotal = item.bytes;
                state.progress = 0.0f;
                BumpRevision();
                if (signal.wait_for(lock, std::chrono::seconds(attempt), WorkerStopRequested)) {
                    throw std::runtime_error("Download cancelled");
                }
                state.status = "Downloading " + name;
                BumpRevision();
            });

            std::string digest;
            try {
                digest = MD5(temporary);
            } catch (...) {
                std::error_code ec;
                fs::remove(temporary, ec);
                throw;
            }
            checksum = ToLowerAscii(std::move(checksum));
            if (checksum != std::string(32, '0') && checksum != digest) {
                std::error_code ec;
                fs::remove(temporary, ec);
                throw std::runtime_error("GameBanana download checksum does not match");
            }

            const std::string identity = std::to_string(mod) + "_" + std::to_string(file) + "_" + digest.substr(0, 12);
            const fs::path cache = dataDir / "cache/packages" / Utf8ToPath(identity);
            fs::create_directories(cache);
            const fs::path archive = cache / Utf8ToPath("download" + extension);
            if (!MoveFileExW(temporary.c_str(), archive.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
                std::error_code ec;
                fs::remove(temporary, ec);
                throw std::runtime_error("Cannot save downloaded archive");
            }

            {
                std::lock_guard lock(mutex);
                state.status = "Preparing skin resources";
                BumpRevision();
            }

            auto variants = SkinPackages::Import(archive, cache, dataDir / "resources", identity);
            SaveJson(cache / "manifest.json", Manifest(mod, file, category, name, variants));
            {
                std::lock_guard lock(mutex);
                if (WorkerStopRequested()) {
                    return;
                }
                std::erase_if(state.downloads, [&](const Download& d) {
                    return d.mod == mod && d.file == file;
                });
                state.downloads.push_back({mod, file, category, name, std::move(variants)});
                state.progress = 1.0f;
                state.working = false;
                state.status = "Downloaded; choose a variant and Apply";
                state.error.clear();
                BumpRevision();
            }
        } catch (const std::exception& error) {
            Log::Warn("[catalog] Download failed for mod %d file %d: %s\n", mod, file, error.what());
            std::lock_guard lock(mutex);
            if (WorkerStopRequested()) {
                return;
            }
            state.working = false;
            state.progress = 0.0f;
            state.downloadBytes = state.downloadTotal = 0;
            state.status.clear();
            state.error = error.what();
            BumpRevision();
        }
    }, true);
}

bool Select(int hero, Choice choice) {
    std::lock_guard applyLock(applyMutex);
    return SelectLocked(hero, choice);
}

bool SetEnabled(bool on) {
    std::lock_guard applyLock(applyMutex);
    Snapshot view;
    fs::path dataDir;
    bool before = true;
    {
        std::lock_guard lock(mutex);
        if (!state.initialized) {
            return false;
        }
        view = state;
        dataDir = g_dataDir;
        before = state.enabled;
    }

    if (!on) {
        std::string error;
        auto prepared = SkinRuntime::Prepare({}, error);
        const bool runtimeReady = SkinRuntime::GetStatus().ready;
        if (!prepared && runtimeReady) {
            std::lock_guard lock(mutex);
            state.error = error;
            BumpRevision();
            return false;
        }
        view.enabled = false;
        {
            std::lock_guard lock(mutex);
            if (!state.initialized) {
                return false;
            }
        }
        if (!dataDir.empty()) {
            try {
                SaveJson(dataDir / "config.json", Settings(view));
            } catch (const std::exception& e) {
                std::lock_guard lock(mutex);
                state.error = e.what();
                BumpRevision();
                return false;
            }
        }
        if (prepared) {
            SkinRuntime::Activate(std::move(prepared), false);
        }
        {
            std::lock_guard lock(mutex);
            if (!state.initialized) {
                return false;
            }
            state.enabled = false;
            state.error.clear();
            if (!state.working) {
                state.status = "Disabled; restoring original hero models";
            }
            BumpRevision();
        }
        return true;
    }

    {
        std::lock_guard lock(mutex);
        state.enabled = true;
    }
    if (!SelectLocked(0, {})) {
        std::lock_guard lock(mutex);
        state.enabled = before;
        BumpRevision();
        return false;
    }
    {
        std::lock_guard lock(mutex);
        if (!state.working) {
            state.status = "Enabled; applying selected skins";
        }
        BumpRevision();
    }
    return true;
}

void LoadSkies() {
    {
        std::lock_guard lock(mutex);
        if (!state.initialized || g_offline || (!state.clearingCache && details.contains(kSkyMod))) {
            return;
        }
    }
    Details(kSkyMod);
}

SkyView Skies() {
    AdvancePendingSky();
    std::lock_guard lock(mutex);
    return BuildSkyViewLocked();
}

bool SelectSky(int pak) {
    if (pak <= 0) {
        {
            std::lock_guard lock(mutex);
            pendingSky = 0;
            BumpRevision();
        }
        return Select(kSkyKey, {});
    }

    const int file = SkyFile(pak);
    if (!file) {
        return false;
    }

    int variant = -1;
    bool known = false;
    {
        std::lock_guard lock(mutex);
        if (!state.initialized) {
            return false;
        }
        known = !state.clearingCache && details.contains(kSkyMod);
        const auto download = std::find_if(state.downloads.begin(), state.downloads.end(), [&](const Download& d) {
            return d.mod == kSkyMod && d.file == file;
        });
        if (download != state.downloads.end()) {
            const std::string target = SkyVariant(pak);
            for (size_t i = 0; i < download->variants.size(); ++i) {
                if (download->variants[i].name == target) {
                    variant = int(i);
                    break;
                }
            }
            if (variant < 0) {
                state.error = "This skybox is missing from the downloaded archive";
                pendingSky = 0;
                BumpRevision();
                return false;
            }
        }
        if (variant < 0 && known) {
            const auto& files = details.at(kSkyMod).files;
            if (std::none_of(files.begin(), files.end(), [file](const File& f) { return f.id == file; })) {
                state.error = "The selected skybox archive is unavailable on GameBanana";
                pendingSky = 0;
                BumpRevision();
                return false;
            }
        }
        if (variant < 0 && g_offline) {
            return false;
        }
        pendingSky = (variant < 0) ? pak : 0;
        if (variant < 0) {
            state.error.clear();
        }
        BumpRevision();
    }

    if (variant >= 0) {
        return Select(kSkyKey, {kSkyMod, file, variant});
    }
    if (!known) {
        LoadSkies();
    } else {
        DownloadFile(kSkyMod, file);
    }
    return true;
}

int ToggleKey() {
    std::lock_guard lock(mutex);
    return state.hotkey ? state.hotkey : VK_F6;
}

Snapshot Get() {
    std::lock_guard lock(mutex);
    return state;
}

uint64_t Revision() {
    return g_revision.load(std::memory_order_acquire);
}

std::string SnapshotJson() {
    AdvancePendingSky();

    Snapshot snap;
    ServerPicker::Controller routes;
    SkyView skyView;
    bool loadingDetails = false;
    uint64_t rev = 0;
    {
        std::lock_guard lock(mutex);
        snap = state;
        routes = servers;
        skyView = BuildSkyViewLocked();
        loadingDetails = detailLoading;
        rev = Revision();
    }
    const SkinRuntime::Status rt = SkinRuntime::GetStatus();

    Json root;
    root["revision"] = rev;
    root["initialized"] = snap.initialized;
    root["atlasReady"] = snap.atlasReady;
    root["enabled"] = snap.enabled;
    root["hotkey"] = snap.hotkey ? snap.hotkey : VK_F6;
    root["hero"] = snap.hero;
    root["page"] = snap.page;
    root["total"] = snap.total;
    root["detail"] = snap.detail;
    root["hasMore"] = snap.hasMore;
    root["loading"] = snap.loading;
    root["working"] = snap.working;
    root["clearingCache"] = snap.clearingCache;
    root["cacheReport"] = snap.cacheReport;
    root["cacheBusy"] = snap.clearingCache || snap.working || snap.loading || skyView.pending || loadingDetails;
    root["progress"] = snap.progress;
    root["downloadBytes"] = snap.downloadBytes;
    root["downloadTotal"] = snap.downloadTotal;
    root["status"] = snap.status;
    root["error"] = snap.error;
    auto& network = root["servers"];
    network = {{"ready", routes.report.ready}, {"measuring", routes.report.measuring},
               {"choice", routes.choice}, {"active", routes.report.active},
               {"pending", routes.pending}, {"error", routes.error}, {"nodes", Json::array()}};
    for (const auto& node : routes.report.nodes) {
        network["nodes"].push_back({{"code", node.code}, {"city", node.city},
                                    {"region", node.region}, {"ping", node.ping}});
    }

    Json heroesArr = Json::array();
    for (const auto& h : snap.heroes) {
        heroesArr.push_back({
            {"id", h.id},
            {"count", h.count},
            {"name", h.name},
            {"icon", h.icon},
            {"iconVtex", h.iconVtex},
        });
    }
    root["heroes"] = std::move(heroesArr);

    Json modsArr = Json::array();
    for (const auto& m : snap.mods) {
        Json filesArr = Json::array();
        for (const auto& f : m.files) {
            filesArr.push_back({
                {"id", f.id},
                {"bytes", f.bytes},
                {"name", f.name},
                {"url", f.url},
                {"checksum", f.checksum},
            });
        }
        modsArr.push_back({
            {"id", m.id},
            {"name", m.name},
            {"author", m.author},
            {"url", m.url},
            {"downloads", m.downloads},
            {"likes", m.likes},
            {"thumbnail", m.thumbnail},
            {"thumbnailVtex", m.thumbnailVtex},
            {"images", m.images},
            {"imageVtexes", m.imageVtexes},
            {"tags", m.tags},
            {"captions", m.captions},
            {"files", std::move(filesArr)},
        });
    }
    root["mods"] = std::move(modsArr);

    Json downloadsArr = Json::array();
    for (const auto& d : snap.downloads) {
        Json variantsArr = Json::array();
        for (const auto& v : d.variants) {
            variantsArr.push_back({
                {"name", v.name},
                {"routeCount", v.routes ? v.routes->size() : 0},
            });
        }
        downloadsArr.push_back({
            {"mod", d.mod},
            {"file", d.file},
            {"category", d.category},
            {"name", d.name},
            {"variants", std::move(variantsArr)},
        });
    }
    root["downloads"] = std::move(downloadsArr);

    Json choicesObj = Json::object();
    for (const auto& [categoryId, c] : snap.choices) {
        choicesObj[std::to_string(categoryId)] = {
            {"mod", c.mod},
            {"file", c.file},
            {"variant", c.variant},
        };
    }
    root["choices"] = std::move(choicesObj);

    Json skyItems = Json::array();
    for (const auto& s : skyView.skies) {
        skyItems.push_back({
            {"pak", s.pak},
            {"file", s.file},
            {"name", s.name},
            {"preview", s.preview},
            {"previewVtex", s.previewVtex},
        });
    }
    root["skies"] = {
        {"current", skyView.current},
        {"pending", skyView.pending},
        {"loading", skyView.loading},
        {"downloading", skyView.downloading},
        {"progress", skyView.progress},
        {"status", skyView.status},
        {"items", std::move(skyItems)},
    };

    root["runtime"] = {
        {"ready", rt.ready},
        {"enabled", rt.enabled},
        {"refreshing", rt.refreshing},
        {"routes", rt.routes},
        {"redirects", rt.redirects},
        {"modelChanges", rt.modelChanges},
        {"dataRedirects", rt.dataRedirects},
        {"textureRedirects", rt.textureRedirects},
        {"message", rt.message},
    };

    // Localized exceptions may include bytes in the system code page. Keep
    // the UI snapshot valid UTF-8 even if one diagnostic is malformed.
    return root.dump(-1, ' ', false, Json::error_handler_t::replace);
}

std::string Image(const std::string& originalResource) {
    const std::string replacement = SkinRuntime::ReplacementPath(originalResource);
    if (replacement.empty()) {
        return {};
    }
    std::lock_guard lock(mutex);
    if (g_dataDir.empty()) {
        return {};
    }
    if (const auto found = imageFiles.find(replacement); found != imageFiles.end()) {
        return found->second;
    }
    const fs::path path = g_dataDir / "resources" / Utf8ToPath(replacement + ".png");
    std::error_code ec;
    const std::string image = fs::exists(path, ec) ? PathUtf8(path) : std::string{};
    imageFiles[replacement] = image;
    return image;
}

std::string HeroPortrait(int nativeHeroId) {
    std::vector<std::string> candidates;
    {
        std::lock_guard lock(mutex);
        const auto found = heroPortraits.find(nativeHeroId);
        if (found != heroPortraits.end()) {
            candidates = found->second;
        }
    }
    for (const auto& resource : candidates) {
        const std::string image = Image(resource);
        if (!image.empty()) {
            return image;
        }
    }
    return {};
}

std::string CategoryPortrait(int category) {
    std::vector<std::string> candidates;
    {
        std::lock_guard lock(mutex);
        const auto choice = state.choices.find(category);
        if (choice == state.choices.end()) {
            return {};
        }
        const auto& c = choice->second;
        const auto download = std::find_if(state.downloads.begin(), state.downloads.end(), [&](const Download& d) {
            return d.mod == c.mod && d.file == c.file;
        });
        if (download == state.downloads.end() || c.variant < 0 || c.variant >= int(download->variants.size())) {
            return {};
        }
        for (const auto& route : *download->variants[size_t(c.variant)].routes) {
            if (route.original.starts_with("panorama/images/heroes/") &&
                (route.original.ends_with("_sm_psd.vtex") || route.original.ends_with("_sm_png.vtex"))) {
                candidates.push_back(route.original);
            }
        }
    }
    for (const auto& resource : candidates) {
        const std::string image = Image(resource);
        if (!image.empty()) {
            return image;
        }
    }
    return {};
}

void SetOfflineData(std::vector<Hero> heroes, std::vector<Mod> mods) {
    std::lock_guard lock(mutex);
    g_offline = true;
    state.heroes = std::move(heroes);
    state.mods = std::move(mods);
    ResolveExistingPreviewsLocked(g_dataDir, state.heroes, state.mods);
    state.total = int(state.mods.size());
    state.page = 1;
    state.hasMore = false;
    state.loading = false;
    state.working = false;
    detailLoading = false;
    details.clear();
    for (const auto& m : state.mods) {
        details[m.id] = m;
    }
    BumpRevision();
}

void Shutdown() {
    // Serialize ownership of the worker with Initialize and other shutdowns.
    // Jobs use mutex, so acquire that only after the worker has exited.
    std::lock_guard applyLock(applyMutex);
    if (worker) {
        if (worker->joinable()) {
            worker->request_stop();
            signal.notify_all();
            worker->join();
        }
        worker.reset();
    }
    std::lock_guard lock(mutex);
    jobs.clear();
    g_assetsDir.clear();
    g_dataDir.clear();
    state = Snapshot{};
    nextServerPoll = 0;
    serverPollsLeft = 0;
    ServerPicker::Shutdown();
    servers = {};
    state.hotkey = VK_F6;
    details.clear();
    heroPortraits.clear();
    imageFiles.clear();
    pendingSky = 0;
    generation = 0;
    detailGeneration = 0;
    detailLoading = false;
    g_offline = true;
    BumpRevision();
}

void MarkProcessTerminating() {
    g_processTerminating.store(true, std::memory_order_release);
    ServerPicker::MarkProcessTerminating();
    (void)worker.release();
}

} // namespace SkinCatalog
