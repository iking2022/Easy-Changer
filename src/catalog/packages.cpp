#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include "catalog/packages.h"

#include "catalog/images.h"
#include "core/paths.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <fstream>
#include <iomanip>
#include <map>
#include <mutex>
#include <sstream>
#include <stdexcept>

namespace SkinPackages {
namespace {

namespace fs = std::filesystem;

constexpr uint64_t kMaxBytes = 1024ULL * 1024 * 1024;
constexpr size_t kMaxArchiveFiles = 30000;

struct ScopedDirCleanup {
    fs::path dir;
    ~ScopedDirCleanup() {
        if (!dir.empty()) {
            std::error_code ec;
            fs::remove_all(dir, ec);
        }
    }
};

std::mutex g_extractorMutex;
bool g_hasCustomExtractor = false;
fs::path g_customExtractor;

std::string PathUtf8(const fs::path& p) {
    const auto u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

std::string PathGenericUtf8(const fs::path& p) {
    const auto u8 = p.generic_u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

fs::path Utf8ToPath(const std::string& utf8) {
    return fs::path(std::u8string(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
}

std::string PathExtensionLower(const std::string& p) {
    const size_t slash = p.find_last_of("/\\");
    const size_t dot = p.rfind('.');
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) {
        return {};
    }
    std::string ext = p.substr(dot);
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return ext;
}

std::string ToLowerAscii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

uint64_t Hash(const std::string& s) {
    uint64_t h = 14695981039346656037ULL;
    for (unsigned char c : s) {
        h ^= c;
        h *= 1099511628211ULL;
    }
    return h;
}

std::string Hex(uint64_t n) {
    std::ostringstream s;
    s << std::hex << n;
    return s.str();
}

uint32_t CRC(const std::vector<char>& bytes) {
    uint32_t c = ~0u;
    for (unsigned char b : bytes) {
        c ^= b;
        for (int i = 0; i < 8; ++i) {
            c = (c >> 1) ^ (0xedb88320u & static_cast<uint32_t>(-static_cast<int>(c & 1)));
        }
    }
    return ~c;
}

template <class T>
T Read(std::istream& in) {
    T t{};
    if (!in.read(reinterpret_cast<char*>(&t), sizeof(t))) {
        throw std::runtime_error("Truncated VPK");
    }
    return t;
}

std::string Z(std::istream& in) {
    std::string s;
    char c = 0;
    while (in.get(c) && c) {
        if (s.size() > 1024) {
            throw std::runtime_error("Invalid VPK path");
        }
        s += c;
    }
    if (!in) {
        throw std::runtime_error("Truncated VPK tree");
    }
    return s;
}

std::vector<char> Bytes(const fs::path& path, uint64_t offset, uint64_t count) {
    std::error_code ec;
    const uint64_t fileSize = fs::file_size(path, ec);
    if (ec || count > kMaxBytes || offset > fileSize || count > fileSize - offset) {
        throw std::runtime_error("Invalid resource size");
    }
    std::ifstream in(path, std::ios::binary);
    in.seekg(static_cast<std::streamoff>(offset));
    std::vector<char> data(static_cast<size_t>(count), 0);
    if (count && !in.read(data.data(), static_cast<std::streamsize>(count))) {
        throw std::runtime_error("Cannot read resource file");
    }
    return data;
}

bool Compiled(const std::string& p) {
    const std::string e = PathExtensionLower(p);
    return e.size() > 3 && e.ends_with("_c") && e.starts_with(".v") && e.size() <= 12;
}

using Resources = std::map<std::string, std::vector<char>>;
using Names = std::map<std::string, std::string>;

void ValidateResourceHeader(const std::string& name, const std::vector<char>& bytes) {
    // Source 2 header version 12. Streaming sound/texture bytes may follow the
    // declared metadata size; block offsets remain relative to that metadata.
    const auto fail = [&] {
        throw std::runtime_error("Damaged or unsupported skin resource: " + name);
    };
    if (bytes.size() < 16) {
        fail();
    }
    const auto word = [&](size_t at) {
        uint32_t value = 0;
        if (at + 4 > bytes.size()) {
            fail();
        }
        std::memcpy(&value, bytes.data() + at, 4);
        return value;
    };
    uint16_t version = 0;
    std::memcpy(&version, bytes.data() + 4, 2);
    const uint64_t size = word(0);
    const uint64_t table = 8ULL + word(8);
    const uint64_t count = word(12);
    if (version != 12 || size < 16 || size > bytes.size() || count > 256 || table > size || count * 12 > size - table) {
        fail();
    }
    for (uint64_t i = 0; i < count; ++i) {
        const auto entry = table + i * 12;
        const uint64_t offset = entry + 4 + word(static_cast<size_t>(entry + 4));
        const uint64_t length = word(static_cast<size_t>(entry + 8));
        if (offset > size || length > size - offset) {
            fail();
        }
    }
}

Resources VPK(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    if (Read<uint32_t>(file) != 0x55aa1234) {
        throw std::runtime_error("Not a Valve VPK");
    }
    const auto version = Read<uint32_t>(file);
    const auto treeBytes = Read<uint32_t>(file);
    if ((version != 1 && version != 2) || treeBytes > 32 * 1024 * 1024) {
        throw std::runtime_error("Unsupported VPK header");
    }
    const uint64_t header = (version == 2) ? 28 : 12;
    const uint64_t fileSize = fs::file_size(path);
    if (header + treeBytes > fileSize) {
        throw std::runtime_error("Invalid VPK tree");
    }
    const uint64_t remaining = fileSize - header - treeBytes;
    uint64_t inlineBytes = remaining;
    if (version == 2) {
        inlineBytes = Read<uint32_t>(file);
        uint64_t sectionBytes = inlineBytes;
        for (int i = 0; i < 3; ++i) { // Archive MD5, other MD5, signature.
            sectionBytes += Read<uint32_t>(file);
        }
        if (sectionBytes > remaining) {
            throw std::runtime_error("Invalid VPK section sizes");
        }
    }

    // Keep strings, skipped entries and preload data inside the declared tree.
    std::string tree(treeBytes, '\0');
    if (!file.read(tree.data(), treeBytes)) {
        throw std::runtime_error("Truncated VPK tree");
    }
    std::istringstream in(std::move(tree), std::ios::binary);
    Resources resources;
    uint64_t total = 0;
    for (auto ext = Z(in); !ext.empty(); ext = Z(in)) {
        for (auto dir = Z(in); !dir.empty(); dir = Z(in)) {
            for (auto name = Z(in); !name.empty(); name = Z(in)) {
                const auto crc = Read<uint32_t>(in);
                const auto preload = Read<uint16_t>(in);
                const auto index = Read<uint16_t>(in);
                const auto offset = Read<uint32_t>(in);
                const auto length = Read<uint32_t>(in);
                if (Read<uint16_t>(in) != 0xffff) {
                    throw std::runtime_error("Invalid VPK entry");
                }
                // Empty and preload-only entries can use 0xffffffff as an unused body offset.
                if (length != 0 && index == 0x7fff && uint64_t(offset) + length > inlineBytes) {
                    throw std::runtime_error("Invalid VPK inline data range");
                }
                std::vector<char> data(preload);
                if (preload && !in.read(data.data(), preload)) {
                    throw std::runtime_error("Truncated VPK preload");
                }
                const auto relative = (dir == " " ? "" : dir + "/") + name + "." + ext;
                if (!SafeRelative(relative)) {
                    throw std::runtime_error("Unsafe path inside VPK");
                }
                if (!Compiled(relative)) {
                    continue;
                }
                total += preload + uint64_t(length);
                if (total > kMaxBytes || resources.size() >= 20000) {
                    throw std::runtime_error("Skin package is too large");
                }
                if (length != 0) {
                    fs::path segment = path;
                    uint64_t start = offset;
                    if (index == 0x7fff) {
                        start += header + treeBytes;
                    } else {
                        auto stem = path.stem().wstring();
                        if (stem.ends_with(L"_dir")) {
                            stem.resize(stem.size() - 4);
                        }
                        wchar_t suffix[24];
                        std::swprintf(suffix, sizeof(suffix) / sizeof(suffix[0]), L"_%03u.vpk", static_cast<unsigned>(index));
                        segment = path.parent_path() / (stem + suffix);
                    }
                    auto body = Bytes(segment, start, length);
                    data.insert(data.end(), body.begin(), body.end());
                }
                if (CRC(data) != crc) {
                    throw std::runtime_error("VPK resource checksum failed");
                }
                if (!resources.emplace(relative, std::move(data)).second) {
                    throw std::runtime_error("Duplicate VPK resource");
                }
            }
        }
    }
    return resources;
}

std::wstring Quote(const fs::path& path) {
    return L"\"" + path.wstring() + L"\"";
}

fs::path ResolveExtractorTool() {
    std::lock_guard<std::mutex> lock(g_extractorMutex);
    std::error_code ec;
    if (g_hasCustomExtractor) {
        return (!g_customExtractor.empty() && fs::exists(g_customExtractor, ec)) ? g_customExtractor : fs::path{};
    }
    const fs::path bundled = Paths::ModuleDir(nullptr) / "tools" / "7z.exe";
    return fs::exists(bundled, ec) ? bundled : fs::path{};
}

std::string RunTool(const fs::path& exe, const std::wstring& args, const fs::path& log, const char* missingError) {
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE output = CreateFileW(log.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (output == INVALID_HANDLE_VALUE) {
        throw std::runtime_error("Cannot create archive log");
    }
    STARTUPINFOW si{sizeof(si)};
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    HANDLE input = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    si.hStdOutput = output;
    si.hStdError = output;
    si.hStdInput = input;

    PROCESS_INFORMATION pi{};
    std::wstring command = Quote(exe) + L" " + args;
    const bool started = CreateProcessW(
        exe.c_str(),
        command.data(),
        nullptr,
        nullptr,
        TRUE,
        CREATE_NO_WINDOW,
        nullptr,
        nullptr,
        &si,
        &pi) != FALSE;
    CloseHandle(output);
    if (input != INVALID_HANDLE_VALUE) {
        CloseHandle(input);
    }
    if (!started) {
        throw std::runtime_error(missingError);
    }

    const DWORD wait = WaitForSingleObject(pi.hProcess, 120000);
    if (wait != WAIT_OBJECT_0) {
        TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, 5000);
    }
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    if (wait != WAIT_OBJECT_0) {
        throw std::runtime_error("Archive extraction timed out");
    }
    if (code != 0) {
        throw std::runtime_error("Cannot read this archive format");
    }

    const auto bytes = Bytes(log, 0, fs::file_size(log));
    return {bytes.begin(), bytes.end()};
}

bool HasPosixSymlinkMode(const std::string& token) {
    return token.size() >= 10 &&
           token[0] == 'l' &&
           (token[1] == 'r' || token[1] == '-') &&
           (token[2] == 'w' || token[2] == '-') &&
           (token[3] == 'x' || token[3] == '-');
}

void CheckSevenZipListing(const std::string& listing) {
    std::istringstream lines(listing);
    std::string line;
    uint64_t totalSize = 0;
    size_t entryCount = 0;
    while (std::getline(lines, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        const size_t eq = line.find('=');
        if (eq == std::string::npos) {
            continue;
        }
        std::string key = line.substr(0, eq);
        while (!key.empty() && key.back() == ' ') {
            key.pop_back();
        }
        std::string val = line.substr(eq + 1);
        if (!val.empty() && val.front() == ' ') {
            val.erase(val.begin());
        }

        if (key == "Path") {
            if (!SafeRelative(val)) {
                throw std::runtime_error("Unsafe archive path");
            }
            if (++entryCount > kMaxArchiveFiles) {
                throw std::runtime_error("Skin archive is too large");
            }
        } else if (key == "Size" && !val.empty()) {
            uint64_t entrySize = 0;
            const auto [ptr, ec] = std::from_chars(val.data(), val.data() + val.size(), entrySize);
            if (ec != std::errc{} || ptr != val.data() + val.size()) {
                throw std::runtime_error("Invalid archive entry size");
            }
            if (entrySize > kMaxBytes || totalSize > kMaxBytes - entrySize) {
                throw std::runtime_error("Skin archive is too large");
            }
            totalSize += entrySize;
        } else if (key == "Attributes") {
            std::istringstream tokens(val);
            std::string token;
            while (tokens >> token) {
                if (HasPosixSymlinkMode(token) || token.find('L') != std::string::npos) {
                    throw std::runtime_error("Skin archive contains links");
                }
            }
        } else if ((key == "Symbolic Link" || key == "Hard Link" || key == "Link") && !val.empty()) {
            throw std::runtime_error("Skin archive contains links");
        }
    }
}

void ExtractArchive(const fs::path& archive, const fs::path& cache, const fs::path& unpack) {
    const fs::path sevenZip = ResolveExtractorTool();
    if (sevenZip.empty()) {
        // tar's name-only listing cannot enforce the size limit before extraction.
        throw std::runtime_error("Bundled 7z extractor is unavailable");
    }
    const std::string listing = RunTool(
        sevenZip,
        L"l -slt -ba -sccUTF-8 " + Quote(archive),
        cache / "archive-list.txt",
        "Bundled 7z extractor is unavailable");
    CheckSevenZipListing(listing);

    std::wstring cleanUnpack = unpack.lexically_normal().wstring();
    while (cleanUnpack.size() > 3 && (cleanUnpack.back() == L'\\' || cleanUnpack.back() == L'/')) {
        cleanUnpack.pop_back();
    }
    RunTool(
        sevenZip,
        L"x -y -bd -sccUTF-8 -o" + Quote(cleanUnpack) + L" " + Quote(archive),
        cache / "archive-extract.txt",
        "Bundled 7z extractor is unavailable");
}

std::string Normalize(std::string name) {
    std::replace(name.begin(), name.end(), '\\', '/');
    name = ToLowerAscii(std::move(name));
    if (name.ends_with("_c")) {
        name.resize(name.size() - 2);
    }
    return name;
}

Variant Store(Resources data, const fs::path& mounted, const std::string& identity, const std::string& label) {
    Variant v;
    v.name = label;
    std::vector<SkinRuntime::Route> routes;
    Names names;
    for (const auto& [path, bytes] : data) {
        const auto original = Normalize(path);
        const auto slash = original.find('/');
        std::string prefix = (slash == std::string::npos) ? "" : original.substr(0, slash + 1);
        if (original.starts_with("panorama/images/")) {
            prefix = "panorama/images/";
        }
        if (prefix != "models/" && prefix != "materials/" && prefix != "particles/" &&
            prefix != "sounds/" && prefix != "panorama/images/" && prefix != "panorama/" &&
            prefix != "scripts/" && prefix != "animation/" && prefix != "animgraphs/") {
            prefix.clear();
        }
        names.emplace(original, prefix + "skinmod/" + identity + "_3/" + Hex(Hash(label + "/" + path)) + PathExtensionLower(original));
    }

    // Older mods contain _psd textures while newer Panorama asks for _psd_png.
    // Alias only a suffix-equivalent file from this package; never a stock image.
    Names aliases;
    for (const auto& [name, to] : names) {
        if (name.starts_with("panorama/images/") && name.ends_with("_psd.vtex")) {
            const auto png = name.substr(0, name.size() - 5) + "_png.vtex";
            if (!names.contains(png)) {
                aliases.emplace(png, to);
            }
        }
    }
    names.insert(aliases.begin(), aliases.end());

    // Validate every resource before creating directories or writing files to mounted.
    for (const auto& [path, bytes] : data) {
        ValidateResourceBytes(path, bytes);
    }

    for (auto& [path, bytes] : data) {
        const auto original = Normalize(path);
        const auto replacement = names.at(original);
        const auto output = mounted / Utf8ToPath(replacement + "_c");
        fs::create_directories(output.parent_path());
        if (!fs::exists(output)) {
            auto temporary = output;
            temporary += L".tmp";
            std::ofstream file(temporary, std::ios::binary);
            file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
            file.close();
            if (!file) {
                throw std::runtime_error("Cannot save skin resource");
            }
            fs::rename(temporary, output);
        }
        routes.push_back({original, replacement});
        if (original.starts_with("panorama/images/") && original.ends_with(".vtex")) {
            SkinImages::ExportPNG(bytes, mounted / Utf8ToPath(replacement + ".png"));
        }
    }
    for (const auto& [from, to] : aliases) {
        routes.push_back({from, to});
    }
    v.routes = std::make_shared<const std::vector<SkinRuntime::Route>>(std::move(routes));
    return v;
}

} // namespace

void SetExtractorTool(const fs::path& sevenZipExe) {
    std::lock_guard<std::mutex> lock(g_extractorMutex);
    if (sevenZipExe.empty()) {
        g_hasCustomExtractor = false;
        g_customExtractor.clear();
    } else {
        g_hasCustomExtractor = true;
        g_customExtractor = sevenZipExe;
    }
}

bool SafeRelative(const std::string& p) {
    if (p.empty() || p.size() > 1024 || p.front() == '/' || p.front() == '\\' ||
        p.find(':') != std::string::npos || p.find('\0') != std::string::npos) {
        return false;
    }
    std::string normalized = p;
    std::replace(normalized.begin(), normalized.end(), '\\', '/');
    std::istringstream parts(normalized);
    std::string piece;
    while (std::getline(parts, piece, '/')) {
        if (piece == "..") {
            return false;
        }
    }
    return true;
}

void ValidateResourceBytes(const std::string& name, const std::vector<char>& bytes) {
    ValidateResourceHeader(name, bytes);
    const auto read32 = [&](size_t at) {
        uint32_t value = 0;
        std::memcpy(&value, bytes.data() + at, 4);
        return value;
    };
    const auto table = 8 + read32(8);
    const auto count = read32(12);
    for (size_t i = 0; i < count; ++i) {
        const auto entry = table + i * 12;
        const auto pos = entry + 4 + read32(entry + 4);
        const auto length = read32(entry + 8);
        if (std::memcmp(bytes.data() + entry, "RERL", 4) != 0 || !length) {
            continue;
        }
        if (length < 8) {
            throw std::runtime_error("Invalid dependency table: " + name);
        }
        const auto offset = read32(pos);
        const auto refs = read32(pos + 4);
        if (offset > length || static_cast<uint64_t>(refs) * 16 > length - offset) {
            throw std::runtime_error("Invalid dependencies: " + name);
        }
        for (size_t j = 0; j < refs; ++j) {
            const auto row = pos + offset + j * 16;
            const auto start = row + 8 + read32(row + 8);
            const auto end = pos + length;
            if (start >= end) {
                throw std::runtime_error("Invalid dependency name: " + name);
            }
            const auto* zero = static_cast<const char*>(std::memchr(bytes.data() + start, 0, end - start));
            if (!zero || !SafeRelative(std::string(bytes.data() + start, zero))) {
                throw std::runtime_error("Invalid dependency name: " + name);
            }
        }
    }
    // Preserve the ENTIRE compiled resource. DATA, NTRO, RERL IDs, metadata
    // offsets and streaming payload are one engine ABI; rewriting just the
    // external names breaks that ABI despite passing a structural bounds check.
}

std::vector<Variant> Import(const fs::path& archive,
                            const fs::path& cache,
                            const fs::path& mounted,
                            const std::string& identity) {
    if (identity.empty() || identity.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyz_-") != std::string::npos) {
        throw std::runtime_error("Invalid package identity");
    }
    fs::create_directories(cache);
    const auto unpack = cache / "unpacked";
    std::error_code cleanupEc;
    fs::remove_all(unpack, cleanupEc);
    const ScopedDirCleanup unpackGuard{unpack};

    const bool isVpkArchive = ToLowerAscii(PathUtf8(archive.extension())) == ".vpk";
    if (!isVpkArchive) {
        fs::create_directories(unpack);
        ExtractArchive(archive, cache, unpack);
    }

    std::vector<fs::path> vpks;
    Resources loose;
    uint64_t total = 0;
    size_t files = 0;
    if (isVpkArchive) {
        vpks.push_back(archive);
    } else {
        for (const auto& entry : fs::recursive_directory_iterator(unpack)) {
            if (entry.is_symlink() || (GetFileAttributesW(entry.path().c_str()) & FILE_ATTRIBUTE_REPARSE_POINT)) {
                throw std::runtime_error("Skin archive contains links");
            }
            if (!entry.is_regular_file()) {
                continue;
            }
            total += entry.file_size();
            if (total > kMaxBytes || ++files > kMaxArchiveFiles) {
                throw std::runtime_error("Skin archive is too large");
            }
            if (ToLowerAscii(PathUtf8(entry.path().extension())) == ".vpk" && entry.file_size() > 12) {
                std::ifstream file(entry.path(), std::ios::binary);
                if (Read<uint32_t>(file) == 0x55aa1234) {
                    vpks.push_back(entry.path());
                }
            } else {
                auto path = PathGenericUtf8(fs::relative(entry.path(), unpack));
                // Author archives may wrap the game folders in an extra directory.
                for (const auto& prefix : {"models/", "materials/", "particles/", "sounds/", "scripts/", "panorama/", "animation/", "animgraphs/"}) {
                    const auto offset = path.find(prefix);
                    if (offset != std::string::npos) {
                        path = path.substr(offset);
                        break;
                    }
                }
                if (Compiled(path) && SafeRelative(path)) {
                    loose.emplace(path, Bytes(entry.path(), 0, entry.file_size()));
                }
            }
        }
    }

    std::sort(vpks.begin(), vpks.end());
    std::map<fs::path, size_t> stemCounts;
    for (const auto& vpk : vpks) {
        ++stemCounts[vpk.stem()];
    }
    struct Set {
        std::string label;
        Resources data;
    };
    std::vector<Set> sets;
    for (const auto& vpk : vpks) {
        auto data = VPK(vpk);
        if (!data.empty()) {
            // Store uses the label in the output path. Keep existing labels for
            // unique stems and disambiguate same-named VPKs by their folders.
            auto label = vpk.stem();
            if (stemCounts.at(label) > 1) {
                label = vpk.lexically_relative(unpack);
                label.replace_extension();
            }
            sets.push_back({PathGenericUtf8(label), std::move(data)});
        }
    }
    if (!loose.empty()) {
        sets.push_back({"Loose resources", std::move(loose)});
    }
    if (sets.empty()) {
        throw std::runtime_error("No compiled Source 2 resources in this download");
    }

    // Validate all compiled resources across all sets before writing anything into mounted.
    for (const auto& s : sets) {
        for (const auto& [path, bytes] : s.data) {
            ValidateResourceBytes(path, bytes);
        }
    }

    const auto model = [](const Set& s) {
        return std::any_of(s.data.begin(), s.data.end(), [](const auto& r) {
            return r.first.ends_with(".vmdl_c");
        });
    };
    Resources common;
    const auto count = std::count_if(sets.begin(), sets.end(), model);
    const bool singleBase = (count == 1 && sets.size() > 1);
    // A single model package is the base for material/recolor alternatives.
    // Separate non-conflicting sound/VFX packages accompany every variant.
    if (singleBase) {
        const auto base = std::find_if(sets.begin(), sets.end(), model);
        common = std::move(base->data);
        sets.erase(base);
    }

    const auto conflicts = [](const Set& a, const Set& b) {
        for (const auto& [path, bytes] : a.data) {
            const auto other = b.data.find(path);
            if (other != b.data.end() && other->second != bytes) {
                return true;
            }
        }
        return false;
    };

    std::vector<std::vector<size_t>> groups;
    std::vector<bool> seen(sets.size());
    for (size_t i = 0; i < sets.size(); ++i) {
        if (!seen[i]) {
            std::vector<size_t> group{i};
            seen[i] = true;
            for (size_t p = 0; p < group.size(); ++p) {
                for (size_t j = 0; j < sets.size(); ++j) {
                    if (!seen[j] && conflicts(sets[group[p]], sets[j])) {
                        seen[j] = true;
                        group.push_back(j);
                    }
                }
            }
            if (group.size() == 1) {
                for (const auto& [path, bytes] : sets[i].data) {
                    common[path] = bytes;
                }
            } else {
                groups.push_back(std::move(group));
            }
        }
    }

    size_t variantCount = (singleBase && !groups.empty()) ? 1 : 0;
    size_t comboCount = 1;
    for (const auto& g : groups) {
        if (g.size() > 64 || comboCount > 64 / g.size()) {
            throw std::runtime_error("Too many skin variants in one archive");
        }
        comboCount *= g.size();
    }
    variantCount += comboCount;
    if (variantCount > 64) {
        throw std::runtime_error("Too many skin variants in one archive");
    }

    std::vector<Variant> result;
    std::vector<size_t> selected;
    if (singleBase && !groups.empty()) {
        result.push_back(Store(common, mounted, identity, "Default variant"));
    }
    const auto generate = [&](auto&& self, size_t at) -> void {
        if (result.size() >= 64) {
            throw std::runtime_error("Too many skin variants in one archive");
        }
        if (at < groups.size()) {
            for (auto id : groups[at]) {
                selected.push_back(id);
                self(self, at + 1);
                selected.pop_back();
            }
            return;
        }
        Resources data = common;
        std::string label;
        for (auto id : selected) {
            if (!label.empty()) {
                label += " + ";
            }
            label += sets[id].label;
            for (const auto& [path, bytes] : sets[id].data) {
                data[path] = bytes;
            }
        }
        if (label.empty()) {
            label = (sets.size() == 1) ? sets[0].label : "Default variant";
        }
        result.push_back(Store(std::move(data), mounted, identity, label));
    };
    generate(generate, 0);

    std::stable_sort(result.begin(), result.end(), [](const Variant& a, const Variant& b) {
        const auto hasModel = [](const Variant& v) {
            return std::any_of(v.routes->begin(), v.routes->end(), [](const auto& r) {
                return r.original.ends_with(".vmdl");
            });
        };
        return hasModel(a) > hasModel(b);
    });
    return result;
}

} // namespace SkinPackages
