#ifdef NDEBUG
#undef NDEBUG
#endif

#include <cassert>
#include <crtdbg.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

#include "stb_image.h"

#include "catalog/images.h"
#include "catalog/packages.h"
#include "core/paths.h"
#include "runtime/route.h"

#define REQUIRE(cond)                                                               \
    do {                                                                            \
        if (!(cond)) {                                                              \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << ": " #cond    \
                      << std::endl;                                                 \
            std::exit(1);                                                           \
        }                                                                           \
    } while (false)

namespace fs = std::filesystem;

namespace {

void AppendU16(std::vector<char>& out, uint16_t v) {
    const char* p = reinterpret_cast<const char*>(&v);
    out.insert(out.end(), p, p + 2);
}

void AppendU32(std::vector<char>& out, uint32_t v) {
    const char* p = reinterpret_cast<const char*>(&v);
    out.insert(out.end(), p, p + 4);
}

void AppendU32BE(std::vector<char>& out, uint32_t v) {
    out.push_back(static_cast<char>((v >> 24) & 0xFF));
    out.push_back(static_cast<char>((v >> 16) & 0xFF));
    out.push_back(static_cast<char>((v >> 8) & 0xFF));
    out.push_back(static_cast<char>(v & 0xFF));
}

void AppendBytes(std::vector<char>& out, const void* data, size_t n) {
    const auto* p = static_cast<const char*>(data);
    out.insert(out.end(), p, p + n);
}

uint32_t Crc32(const void* data, size_t len) {
    uint32_t c = ~0u;
    const auto* bytes = static_cast<const uint8_t*>(data);
    for (size_t idx = 0; idx < len; ++idx) {
        c ^= bytes[idx];
        for (int b = 0; b < 8; ++b) {
            c = (c >> 1) ^ (0xEDB88320u & static_cast<uint32_t>(-static_cast<int32_t>(c & 1u)));
        }
    }
    return ~c;
}

uint32_t Adler32(const uint8_t* data, size_t len) {
    uint32_t s1 = 1;
    uint32_t s2 = 0;
    for (size_t i = 0; i < len; ++i) {
        s1 = (s1 + data[i]) % 65521u;
        s2 = (s2 + s1) % 65521u;
    }
    return (s2 << 16) | s1;
}

// Builds a minimal valid Source 2 v12 compiled resource with RERL and DATA blocks.
std::vector<char> BuildResourceV12(const std::vector<std::string>& refs, const std::vector<char>& dataBlock) {
    std::vector<char> rerl;
    // RERL header: offset to entries (8), count
    AppendU32(rerl, 8);
    AppendU32(rerl, static_cast<uint32_t>(refs.size()));
    const size_t tableStart = rerl.size();
    for (size_t i = 0; i < refs.size(); ++i) {
        AppendU32(rerl, 0); // id low
        AppendU32(rerl, 0); // id high
        AppendU32(rerl, 0); // rel offset placeholder (at row + 8)
        AppendU32(rerl, 0); // padding
    }
    for (size_t i = 0; i < refs.size(); ++i) {
        const size_t row = tableStart + i * 16;
        const uint32_t strOffset = static_cast<uint32_t>(rerl.size() - (row + 8));
        std::memcpy(rerl.data() + row + 8, &strOffset, 4);
        AppendBytes(rerl, refs[i].data(), refs[i].size());
        rerl.push_back('\0');
    }

    // Header (16 bytes) + 2 block descriptors (24 bytes) + rerl + dataBlock
    const uint32_t headerSize = 16;
    const uint32_t tableSize = 24;
    const uint32_t rerlPos = headerSize + tableSize;
    const uint32_t dataPos = rerlPos + static_cast<uint32_t>(rerl.size());
    const uint32_t totalSize = dataPos + static_cast<uint32_t>(dataBlock.size());

    std::vector<char> out;
    out.reserve(totalSize);
    AppendU32(out, totalSize);
    AppendU16(out, 12); // header version 12
    AppendU16(out, 1);  // resource version
    AppendU32(out, 8);  // table offset relative to byte 8 => 8 + 8 = 16
    AppendU32(out, 2);  // 2 blocks

    // Block 0: RERL (entry starts at offset 16; entry+4 is offset 20)
    AppendBytes(out, "RERL", 4);
    AppendU32(out, rerlPos - 20);
    AppendU32(out, static_cast<uint32_t>(rerl.size()));

    // Block 1: DATA (entry starts at offset 28; entry+4 is offset 32)
    AppendBytes(out, "DATA", 4);
    AppendU32(out, dataPos - 32);
    AppendU32(out, static_cast<uint32_t>(dataBlock.size()));

    out.insert(out.end(), rerl.begin(), rerl.end());
    out.insert(out.end(), dataBlock.begin(), dataBlock.end());
    return out;
}

struct VpkEntryInput {
    std::string ext;
    std::string dir;
    std::string name;
    std::vector<char> bytes;
    std::vector<char> preload;
    std::optional<uint32_t> offset = std::nullopt;
};

// Builds a synthetic VPK v2 archive in memory and writes it to disk.
void WriteVpkV2(const fs::path& path, const std::vector<VpkEntryInput>& entries) {
    // Group by ext -> dir -> name
    std::vector<char> tree;
    struct PayloadChunk {
        uint32_t treeOffsetFieldPos;
        std::vector<char> body;
    };
    std::vector<PayloadChunk> chunks;
    uint32_t bodyCursor = 0;

    for (const auto& e : entries) {
        AppendBytes(tree, e.ext.c_str(), e.ext.size() + 1);
        AppendBytes(tree, e.dir.c_str(), e.dir.size() + 1);
        AppendBytes(tree, e.name.c_str(), e.name.size() + 1);

        std::vector<char> full = e.preload;
        full.insert(full.end(), e.bytes.begin(), e.bytes.end());
        const uint32_t crc = Crc32(full.data(), full.size());

        AppendU32(tree, crc);
        AppendU16(tree, static_cast<uint16_t>(e.preload.size()));
        AppendU16(tree, 0x7fff);
        const uint32_t offsetPos = static_cast<uint32_t>(tree.size());
        AppendU32(tree, e.offset.value_or(bodyCursor));
        AppendU32(tree, static_cast<uint32_t>(e.bytes.size()));
        AppendU16(tree, 0xffff);
        if (!e.preload.empty()) {
            tree.insert(tree.end(), e.preload.begin(), e.preload.end());
        }
        tree.push_back('\0'); // end names for dir
        tree.push_back('\0'); // end dirs for ext

        chunks.push_back({offsetPos, e.bytes});
        bodyCursor += static_cast<uint32_t>(e.bytes.size());
    }
    tree.push_back('\0'); // end exts

    std::vector<char> vpk;
    AppendU32(vpk, 0x55aa1234);
    AppendU32(vpk, 2); // version 2
    AppendU32(vpk, static_cast<uint32_t>(tree.size()));
    AppendU32(vpk, bodyCursor); // FileDataSectionSize
    AppendU32(vpk, 0);          // ArchiveMD5SectionSize
    AppendU32(vpk, 0);          // OtherMD5SectionSize
    AppendU32(vpk, 0);          // SignatureSectionSize
    vpk.insert(vpk.end(), tree.begin(), tree.end());
    for (const auto& c : chunks) {
        vpk.insert(vpk.end(), c.body.begin(), c.body.end());
    }

    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(vpk.data(), static_cast<std::streamsize>(vpk.size()));
    assert(out.good());
}

// Writes a minimal valid ZIP archive with a single entry (supports arbitrary names, attributes, and spoofed uncompressed size).
void WriteRawZipSingleEntry(const fs::path& zipPath,
                            const std::string& entryName,
                            const std::vector<char>& payload,
                            uint16_t versionMadeBy = 20,
                            uint32_t externalAttrs = 0,
                            uint16_t method = 0,
                            uint32_t uncompressedSizeOverride = 0) {
    const uint32_t crc = Crc32(payload.data(), payload.size());
    const uint32_t packedSz = static_cast<uint32_t>(payload.size());
    const uint32_t uncompSz = uncompressedSizeOverride ? uncompressedSizeOverride : packedSz;
    const uint16_t nameLen = static_cast<uint16_t>(entryName.size());

    std::vector<char> zip;
    // Local file header
    const uint32_t localOffset = 0;
    AppendU32(zip, 0x04034b50);
    AppendU16(zip, 20);      // version needed
    AppendU16(zip, 0);       // flags
    AppendU16(zip, method);  // compression method
    AppendU16(zip, 0);       // mod time
    AppendU16(zip, 0x5421);  // mod date
    AppendU32(zip, crc);
    AppendU32(zip, packedSz);
    AppendU32(zip, uncompSz);
    AppendU16(zip, nameLen);
    AppendU16(zip, 0);       // extra len
    AppendBytes(zip, entryName.data(), nameLen);
    zip.insert(zip.end(), payload.begin(), payload.end());

    // Central directory header
    const uint32_t cdOffset = static_cast<uint32_t>(zip.size());
    AppendU32(zip, 0x02014b50);
    AppendU16(zip, versionMadeBy);
    AppendU16(zip, 20);      // version needed
    AppendU16(zip, 0);       // flags
    AppendU16(zip, method);  // compression method
    AppendU16(zip, 0);       // mod time
    AppendU16(zip, 0x5421);  // mod date
    AppendU32(zip, crc);
    AppendU32(zip, packedSz);
    AppendU32(zip, uncompSz);
    AppendU16(zip, nameLen);
    AppendU16(zip, 0);       // extra len
    AppendU16(zip, 0);       // comment len
    AppendU16(zip, 0);       // disk start
    AppendU16(zip, 0);       // int attrs
    AppendU32(zip, externalAttrs);
    AppendU32(zip, localOffset);
    AppendBytes(zip, entryName.data(), nameLen);
    const uint32_t cdSize = static_cast<uint32_t>(zip.size()) - cdOffset;

    // End of central directory
    AppendU32(zip, 0x06054b50);
    AppendU16(zip, 0);       // disk number
    AppendU16(zip, 0);       // cd start disk
    AppendU16(zip, 1);       // entries on disk
    AppendU16(zip, 1);       // total entries
    AppendU32(zip, cdSize);
    AppendU32(zip, cdOffset);
    AppendU16(zip, 0);       // comment len

    fs::create_directories(zipPath.parent_path());
    std::ofstream out(zipPath, std::ios::binary | std::ios::trunc);
    out.write(zip.data(), static_cast<std::streamsize>(zip.size()));
    assert(out.good());
}

void AppendPngChunk(std::vector<char>& png, const char type[4], const std::vector<uint8_t>& body) {
    AppendU32BE(png, static_cast<uint32_t>(body.size()));
    const size_t crcStart = png.size();
    AppendBytes(png, type, 4);
    if (!body.empty()) {
        AppendBytes(png, body.data(), body.size());
    }
    const uint32_t crc = Crc32(png.data() + crcStart, 4 + body.size());
    AppendU32BE(png, crc);
}

// Writes a valid uncompressed RGBA PNG file for any width/height.
void WriteUncompressedRgbaPng(const fs::path& pngPath, uint32_t width, uint32_t height, const std::vector<uint8_t>& rgba) {
    assert(rgba.size() == size_t(width) * height * 4);
    std::vector<char> png;
    const uint8_t sig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    AppendBytes(png, sig, 8);

    std::vector<uint8_t> ihdr;
    ihdr.push_back(static_cast<uint8_t>((width >> 24) & 0xFF));
    ihdr.push_back(static_cast<uint8_t>((width >> 16) & 0xFF));
    ihdr.push_back(static_cast<uint8_t>((width >> 8) & 0xFF));
    ihdr.push_back(static_cast<uint8_t>(width & 0xFF));
    ihdr.push_back(static_cast<uint8_t>((height >> 24) & 0xFF));
    ihdr.push_back(static_cast<uint8_t>((height >> 16) & 0xFF));
    ihdr.push_back(static_cast<uint8_t>((height >> 8) & 0xFF));
    ihdr.push_back(static_cast<uint8_t>(height & 0xFF));
    ihdr.push_back(8); // bit depth
    ihdr.push_back(6); // color type: RGBA
    ihdr.push_back(0); // compression
    ihdr.push_back(0); // filter
    ihdr.push_back(0); // interlace
    AppendPngChunk(png, "IHDR", ihdr);

    // Raw scanlines (filter byte 0 per row)
    std::vector<uint8_t> raw;
    raw.reserve(size_t(height) * (1 + size_t(width) * 4));
    for (uint32_t y = 0; y < height; ++y) {
        raw.push_back(0);
        const uint8_t* row = rgba.data() + size_t(y) * width * 4;
        raw.insert(raw.end(), row, row + size_t(width) * 4);
    }

    // Wrap raw scanlines in zlib stored blocks (max 65535 bytes per deflate block)
    std::vector<uint8_t> idat;
    idat.push_back(0x78); // CMF: deflate, 32K window
    idat.push_back(0x01); // FLG: no preset dict, fastest
    size_t offset = 0;
    while (offset < raw.size()) {
        const size_t chunk = std::min<size_t>(65535, raw.size() - offset);
        const bool last = (offset + chunk == raw.size());
        idat.push_back(last ? 0x01 : 0x00);
        const uint16_t len = static_cast<uint16_t>(chunk);
        const uint16_t nlen = static_cast<uint16_t>(~len);
        idat.push_back(static_cast<uint8_t>(len & 0xFF));
        idat.push_back(static_cast<uint8_t>((len >> 8) & 0xFF));
        idat.push_back(static_cast<uint8_t>(nlen & 0xFF));
        idat.push_back(static_cast<uint8_t>((nlen >> 8) & 0xFF));
        idat.insert(idat.end(), raw.begin() + offset, raw.begin() + offset + chunk);
        offset += chunk;
    }
    const uint32_t adler = Adler32(raw.data(), raw.size());
    idat.push_back(static_cast<uint8_t>((adler >> 24) & 0xFF));
    idat.push_back(static_cast<uint8_t>((adler >> 16) & 0xFF));
    idat.push_back(static_cast<uint8_t>((adler >> 8) & 0xFF));
    idat.push_back(static_cast<uint8_t>(adler & 0xFF));
    AppendPngChunk(png, "IDAT", idat);
    AppendPngChunk(png, "IEND", {});

    fs::create_directories(pngPath.parent_path());
    std::ofstream out(pngPath, std::ios::binary | std::ios::trunc);
    out.write(png.data(), static_cast<std::streamsize>(png.size()));
    assert(out.good());
}

std::vector<char> ReadAllBytes(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    assert(in.is_open());
    in.seekg(0, std::ios::end);
    const auto sz = static_cast<size_t>(in.tellg());
    in.seekg(0, std::ios::beg);
    std::vector<char> buf(sz);
    if (sz > 0) {
        assert(in.read(buf.data(), static_cast<std::streamsize>(sz)));
    }
    return buf;
}

void Run7zCreate(const fs::path& sevenZip, const fs::path& archive, const fs::path& workDir, const std::string& typeFlag) {
    const std::wstring cmd = L"\"" + sevenZip.wstring() + L"\" a " +
        std::wstring(typeFlag.begin(), typeFlag.end()) + L" -y \"" + archive.wstring() + L"\" *";
    STARTUPINFOW si{sizeof(si)};
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    std::wstring mutableCmd = cmd;
    const BOOL ok = CreateProcessW(
        sevenZip.c_str(),
        mutableCmd.data(),
        nullptr,
        nullptr,
        FALSE,
        CREATE_NO_WINDOW,
        nullptr,
        workDir.c_str(),
        &si,
        &pi);
    assert(ok != FALSE);
    assert(WaitForSingleObject(pi.hProcess, 30000) == WAIT_OBJECT_0);
    DWORD code = 1;
    assert(GetExitCodeProcess(pi.hProcess, &code) && code == 0);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
}

fs::path Resolve7zForTest(int argc, char** argv) {
    if (argc >= 2 && argv[1][0] != '\0') {
        fs::path p(argv[1]);
        if (fs::exists(p)) {
            return p;
        }
    }
    for (fs::path cur : {Paths::ModuleDir(nullptr), fs::current_path()}) {
        for (int depth = 0; depth < 6 && !cur.empty(); ++depth) {
            fs::path candidate = cur / "dist" / "tools" / "7z.exe";
            if (fs::exists(candidate)) {
                return candidate;
            }
            cur = cur.parent_path();
        }
    }
    return {};
}

} // namespace

int main(int argc, char** argv) try {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    _set_error_mode(_OUT_TO_STDERR);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#ifdef _DEBUG
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
#endif

    const fs::path sevenZip = Resolve7zForTest(argc, argv);
    REQUIRE(!sevenZip.empty() && fs::exists(sevenZip));
    SkinPackages::SetExtractorTool(sevenZip);

    const fs::path tempRoot = fs::temp_directory_path() / "deadlock_skinmod_test_packages";
    std::error_code ec;
    fs::remove_all(tempRoot, ec);
    fs::create_directories(tempRoot, ec);
    REQUIRE(fs::exists(tempRoot));

    // 0. Route helpers & skinmod/ private namespace checks.
    {
        REQUIRE(SkinRuntime::PrivateResourcePath("skinmod/abc/x.vmdl"));
        REQUIRE(SkinRuntime::PrivateResourcePath("models/skinmod/abc/x.vmdl"));
        REQUIRE(SkinRuntime::PrivateResourcePath("materials/skinmod/abc/x.vmat"));
        REQUIRE(SkinRuntime::PrivateResourcePath("panorama/images/skinmod/abc/x.vtex"));
        REQUIRE(!SkinRuntime::PrivateResourcePath("models/vibe_skins/abc/x.vmdl"));
        REQUIRE(!SkinRuntime::PrivateResourcePath("models/heroes_wip/haze/haze.vmdl"));
        REQUIRE(SkinRuntime::AudioResource("sounds/vo/haze/ping.vsnd"));
        REQUIRE(SkinRuntime::NativeHudImage("panorama/images/heroes/haze_card.vtex"));
        REQUIRE(SkinRuntime::NativePanoramaCode("panorama/layout/hud.vxml"));
        REQUIRE(!SkinRuntime::NativePanoramaCode("panorama/images/hud/icon.vtex"));
    }

    // 1. SafeRelative rejects traversal, absolute, drive, and null-byte paths.
    {
        REQUIRE(!SkinPackages::SafeRelative(""));
        REQUIRE(!SkinPackages::SafeRelative("../evil.vmdl_c"));
        REQUIRE(!SkinPackages::SafeRelative("models/../../evil.vmdl_c"));
        REQUIRE(!SkinPackages::SafeRelative("models\\..\\..\\evil.vmdl_c"));
        REQUIRE(!SkinPackages::SafeRelative("/etc/passwd"));
        REQUIRE(!SkinPackages::SafeRelative("\\\\server\\share\\file"));
        REQUIRE(!SkinPackages::SafeRelative("C:\\windows\\foo"));
        REQUIRE(!SkinPackages::SafeRelative(std::string("models/a\0b.vmdl_c", 16)));
        REQUIRE(!SkinPackages::SafeRelative(std::string(1025, 'a')));
        REQUIRE(SkinPackages::SafeRelative("models/heroes_wip/haze/haze.vmdl_c"));
    }

    // 1b. ValidateResourceBytes checks Source 2 v12 header, block bounds, and RERL dependency names.
    {
        const auto goodRes = BuildResourceV12({"materials/heroes_wip/haze/haze.vmat"}, {'D', 'A', 'T', 'A', 1, 2, 3, 4});
        SkinPackages::ValidateResourceBytes("haze.vmdl_c", goodRes);

        bool threwBadVer = false;
        try {
            auto bad = goodRes;
            bad[4] = 11;
            SkinPackages::ValidateResourceBytes("badver.vmdl_c", bad);
        } catch (const std::runtime_error&) {
            threwBadVer = true;
        }
        REQUIRE(threwBadVer);

        bool threwBadRef = false;
        try {
            const auto badRefRes = BuildResourceV12({"../evil.vmat"}, {'D', 'A', 'T', 'A'});
            SkinPackages::ValidateResourceBytes("badref.vmdl_c", badRefRes);
        } catch (const std::runtime_error&) {
            threwBadRef = true;
        }
        REQUIRE(threwBadRef);
    }

    const std::vector<char> modelBytes = BuildResourceV12(
        {"materials/heroes_wip/haze/haze_body.vmat"},
        {'M', 'O', 'D', 'L', 0x01, 0x02, 0x03, 0x04});

    // 2. VPK v2 import copies compiled bytes byte-identically into <mountedRoot>/<prefix>skinmod/<id>_3/... (Format 3).
    {
        const fs::path caseDir = tempRoot / "case_vpk";
        const fs::path cacheDir = caseDir / "cache";
        const fs::path mountedDir = caseDir / "mounted";
        const fs::path vpkPath = caseDir / "haze_skin.vpk";

        WriteVpkV2(vpkPath, {
            // Punkchild Haze stores its empty top-level readme with an unused offset.
            {"txt", " ", "readme", {}, {}, UINT32_MAX},
            {"vmdl_c", "models/heroes_wip/haze", "haze", modelBytes, {}},
            {"txt", "models/heroes_wip/haze", "readme", {'h', 'i'}, {}},
        });

        const auto variants = SkinPackages::Import(vpkPath, cacheDir, mountedDir, "mod1_file1");
        REQUIRE(variants.size() == 1);
        REQUIRE(variants[0].name == "haze_skin");
        REQUIRE(variants[0].routes && variants[0].routes->size() == 1);

        const auto& route = (*variants[0].routes)[0];
        REQUIRE(route.original == "models/heroes_wip/haze/haze.vmdl");
        REQUIRE(route.replacement.starts_with("models/skinmod/mod1_file1_3/"));
        REQUIRE(route.replacement.ends_with(".vmdl"));
        REQUIRE(SkinRuntime::PrivateResourcePath(route.replacement));

        const fs::path diskPath = mountedDir / fs::path(route.replacement + "_c");
        REQUIRE(fs::exists(diskPath));
        REQUIRE(ReadAllBytes(diskPath) == modelBytes);

        // A resource stored entirely in the tree also has no body to seek to.
        const auto preloaded = caseDir / "preloaded.vpk";
        WriteVpkV2(preloaded, {{"vmdl_c", "models", "hero", {}, modelBytes, UINT32_MAX}});
        const auto fromTree = SkinPackages::Import(preloaded, cacheDir, mountedDir, "mod1_preloaded");
        REQUIRE(fromTree.size() == 1 && fromTree[0].routes->size() == 1);
        REQUIRE(ReadAllBytes(mountedDir / (fromTree[0].routes->front().replacement + "_c")) == modelBytes);

        // Also verify preload splitting + _psd.vtex alias + automatic PNG export for panorama/images/.
        const fs::path preloadPng = caseDir / "portrait_src.png";
        const fs::path preloadVtex = caseDir / "portrait_src.vtex_c";
        WriteUncompressedRgbaPng(preloadPng, 2, 2, {10, 20, 30, 255, 40, 50, 60, 255, 70, 80, 90, 255, 100, 110, 120, 255});
        REQUIRE(SkinImages::WritePreviewVtex(preloadPng, preloadVtex));
        const auto vtexBytes = ReadAllBytes(preloadVtex);
        const std::vector<char> vtexPreload(vtexBytes.begin(), vtexBytes.begin() + 16);
        const std::vector<char> vtexBody(vtexBytes.begin() + 16, vtexBytes.end());

        const fs::path portraitVpk = caseDir / "portrait.vpk";
        WriteVpkV2(portraitVpk, {
            {"vtex_c", "panorama/images/heroes", "haze_card_psd", vtexBody, vtexPreload},
        });
        const auto portraitVariants = SkinPackages::Import(portraitVpk, cacheDir, mountedDir, "mod1_portrait");
        REQUIRE(portraitVariants.size() == 1);
        REQUIRE(portraitVariants[0].routes->size() == 2); // _psd.vtex + _psd_png.vtex alias
        const auto& r0 = (*portraitVariants[0].routes)[0];
        const auto& r1 = (*portraitVariants[0].routes)[1];
        REQUIRE(r0.original == "panorama/images/heroes/haze_card_psd.vtex");
        REQUIRE(r1.original == "panorama/images/heroes/haze_card_psd_png.vtex");
        REQUIRE(r0.replacement == r1.replacement);
        REQUIRE(ReadAllBytes(mountedDir / fs::path(r0.replacement + "_c")) == vtexBytes);
        REQUIRE(fs::exists(mountedDir / fs::path(r0.replacement + ".png")));
    }

    // 3. Corrupt VPK CRC throws std::runtime_error.
    {
        const fs::path caseDir = tempRoot / "case_bad_crc";
        const fs::path vpkPath = caseDir / "corrupt.vpk";
        WriteVpkV2(vpkPath, {
            {"vmdl_c", "models/heroes_wip/haze", "haze", modelBytes, {}},
        });
        auto bytes = ReadAllBytes(vpkPath);
        bytes.back() ^= 0x5A; // Flip 1 byte in VPK payload
        {
            std::ofstream out(vpkPath, std::ios::binary | std::ios::trunc);
            out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
            REQUIRE(out.good());
        }

        bool threw = false;
        try {
            (void)SkinPackages::Import(vpkPath, caseDir / "cache", caseDir / "mounted", "mod2_file1");
        } catch (const std::runtime_error&) {
            threw = true;
        }
        REQUIRE(threw);

        // Malformed multi-file VPK (1 valid .vmdl_c + 1 invalid .vmat_c with valid CRC) must leave ZERO files in mounted.
        const fs::path multiBadVpk = caseDir / "partial_bad.vpk";
        const fs::path multiMounted = caseDir / "mounted_partial";
        std::vector<char> badRes = BuildResourceV12({}, {'B', 'A', 'D'});
        badRes[4] = 99; // invalid resource version (valid VPK CRC, fails ValidateResourceBytes)
        WriteVpkV2(multiBadVpk, {
            {"vmdl_c", "models/heroes_wip/haze", "haze", modelBytes, {}},
            {"vmat_c", "materials/heroes_wip/haze", "body", badRes, {}},
        });
        bool threwMultiBad = false;
        try {
            (void)SkinPackages::Import(multiBadVpk, caseDir / "cache_partial", multiMounted, "mod2_partial");
        } catch (const std::runtime_error&) {
            threwMultiBad = true;
        }
        REQUIRE(threwMultiBad);
        REQUIRE(!fs::exists(multiMounted));
    }

    // The tree must contain all terminators. Inline payload cannot extend into VPK v2 trailers.
    {
        const auto dir = tempRoot / "case_vpk_bounds";
        const auto vpk = dir / "bounds.vpk";
        const auto write = [&](const std::vector<char>& bytes) {
            std::ofstream out(vpk, std::ios::binary | std::ios::trunc);
            out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
            REQUIRE(out.good());
        };
        const auto reject = [&](const std::vector<char>& bytes) {
            write(bytes);
            bool threw = false;
            try {
                (void)SkinPackages::Import(vpk, dir / "cache", dir / "mounted", "bounds");
            } catch (const std::runtime_error&) {
                threw = true;
            }
            REQUIRE(threw);
            REQUIRE(!fs::exists(dir / "mounted"));
        };

        // With even one byte of body data, the sentinel is out of bounds.
        WriteVpkV2(vpk, {{"txt", " ", "readme", {'a'}, {}, UINT32_MAX},
                         {"vmdl_c", "models", "hero", modelBytes, {}}});
        reject(ReadAllBytes(vpk));

        WriteVpkV2(vpk, {{"vmdl_c", "models", "hero", {}, modelBytes}});
        auto shortTree = ReadAllBytes(vpk);
        const auto missingTerminator = static_cast<uint32_t>(shortTree.size() - 28 - 1);
        std::memcpy(shortTree.data() + 8, &missingTerminator, 4);
        reject(shortTree);

        WriteVpkV2(vpk, {{"vmdl_c", "models", "hero", modelBytes, {}}});
        auto v2 = ReadAllBytes(vpk);
        auto missingSignature = v2;
        missingSignature[24] = 1;
        reject(missingSignature);
        const uint32_t shorterData = static_cast<uint32_t>(modelBytes.size() - 1);
        std::memcpy(v2.data() + 12, &shorterData, 4);
        reject(v2);

        // v1 has no extra 16-byte section header. Its inline data extends to EOF.
        v2[4] = 1;
        v2.erase(v2.begin() + 12, v2.begin() + 28);
        write(v2);
        auto variants = SkinPackages::Import(vpk, dir / "cache", dir / "mounted", "bounds");
        REQUIRE(variants.size() == 1 && variants[0].routes->size() == 1);
        REQUIRE(ReadAllBytes(dir / "mounted" / (variants[0].routes->front().replacement + "_c")) == modelBytes);
    }

    // 4. ZIP and 7Z archives extracted via bundled 7z.exe succeed; archive with "../escape.vmdl_c" throws and writes zero files outside cacheDir/mountedDir.
    {
        const fs::path caseDir = tempRoot / "case_archives";
        const fs::path stageZip = caseDir / "stage_zip";
        const fs::path stage7z = caseDir / "stage_7z";

        WriteVpkV2(stageZip / "bundle.vpk", {
            {"vmdl_c", "models/heroes_wip/haze", "haze", modelBytes, {}},
        });
        const fs::path zipPath = caseDir / "skin_zip.zip";
        Run7zCreate(sevenZip, zipPath, stageZip, "-tzip");

        // An unavailable bundled tool must never cause an unchecked extraction via tar.
        SkinPackages::SetExtractorTool(caseDir / "missing_7z.exe");
        bool missingExtractor = false;
        try {
            (void)SkinPackages::Import(zipPath, caseDir / "cache_missing", caseDir / "mounted_missing", "missing");
        } catch (const std::runtime_error& e) {
            missingExtractor = std::string(e.what()).find("7z") != std::string::npos;
        }
        SkinPackages::SetExtractorTool(sevenZip);
        REQUIRE(missingExtractor);
        REQUIRE(!fs::exists(caseDir / "cache_missing" / "archive-extract.txt"));
        REQUIRE(!fs::exists(caseDir / "mounted_missing"));

        const auto zipVariants = SkinPackages::Import(zipPath, caseDir / "cache_zip", caseDir / "mounted_zip", "mod3_zip");
        REQUIRE(zipVariants.size() == 1);
        REQUIRE(zipVariants[0].routes->size() == 1);
        REQUIRE((*zipVariants[0].routes)[0].original == "models/heroes_wip/haze/haze.vmdl");
        REQUIRE(ReadAllBytes(caseDir / "mounted_zip" / fs::path((*zipVariants[0].routes)[0].replacement + "_c")) == modelBytes);

        // Also test loose resources in a .7z archive wrapped in an outer mod folder.
        const fs::path looseTarget = stage7z / "MySkinMod" / "models" / "heroes_wip" / "haze" / "haze.vmdl_c";
        fs::create_directories(looseTarget.parent_path());
        {
            std::ofstream f(looseTarget, std::ios::binary | std::ios::trunc);
            f.write(modelBytes.data(), static_cast<std::streamsize>(modelBytes.size()));
            REQUIRE(f.good());
        }
        const fs::path sevenZPath = caseDir / "skin_7z.7z";
        Run7zCreate(sevenZip, sevenZPath, stage7z, "-t7z");

        const auto sevenZVariants = SkinPackages::Import(sevenZPath, caseDir / "cache_7z", caseDir / "mounted_7z", "mod3_7z");
        REQUIRE(sevenZVariants.size() == 1);
        REQUIRE(sevenZVariants[0].routes->size() == 1);
        REQUIRE((*sevenZVariants[0].routes)[0].original == "models/heroes_wip/haze/haze.vmdl");
        REQUIRE(ReadAllBytes(caseDir / "mounted_7z" / fs::path((*sevenZVariants[0].routes)[0].replacement + "_c")) == modelBytes);

        // Path traversal test: REAL zip containing "../escape.vmdl_c"
        const fs::path traversalZone = caseDir / "traversal_sandbox";
        const fs::path cacheSubdir = traversalZone / "nested" / "cache";
        const fs::path mountedSubdir = traversalZone / "nested" / "mounted";
        const fs::path evilZip = caseDir / "evil_traversal.zip";
        WriteRawZipSingleEntry(evilZip, "../escape.vmdl_c", modelBytes);

        bool threwTraversal = false;
        try {
            (void)SkinPackages::Import(evilZip, cacheSubdir, mountedSubdir, "mod3_evil");
        } catch (const std::runtime_error&) {
            threwTraversal = true;
        }
        REQUIRE(threwTraversal);
        REQUIRE(!fs::exists(traversalZone / "nested" / "escape.vmdl_c"));
        REQUIRE(!fs::exists(traversalZone / "escape.vmdl_c"));
        REQUIRE(!fs::exists(caseDir / "escape.vmdl_c"));
        REQUIRE(!fs::exists(mountedSubdir));

        // Symlink rejection test: Unix symlink entry in ZIP (S_IFLNK = 0120777 << 16 = 0xA1FF0000).
        const fs::path symlinkZip = caseDir / "symlink.zip";
        const std::string linkTarget = "models/target.vmdl_c";
        WriteRawZipSingleEntry(
            symlinkZip,
            "models/heroes_wip/haze/haze.vmdl_c",
            std::vector<char>(linkTarget.begin(), linkTarget.end()),
            0x0314,
            0xA1FF0000u);

        bool threwSymlink = false;
        try {
            (void)SkinPackages::Import(symlinkZip, cacheSubdir, mountedSubdir, "mod3_link");
        } catch (const std::runtime_error&) {
            threwSymlink = true;
        }
        REQUIRE(threwSymlink);
        REQUIRE(!fs::exists(mountedSubdir));

        // Windows/NTFS reparse attribute rejection (FILE_ATTRIBUTE_REPARSE_POINT = 0x0400 | FILE_ATTRIBUTE_ARCHIVE = 0x20 -> Attributes = AL).
        const fs::path ntfsLinkZip = caseDir / "ntfs_reparse.zip";
        WriteRawZipSingleEntry(
            ntfsLinkZip,
            "models/heroes_wip/haze/haze.vmdl_c",
            modelBytes,
            20,
            0x0420u);
        bool threwNtfsLink = false;
        try {
            (void)SkinPackages::Import(ntfsLinkZip, cacheSubdir, mountedSubdir, "mod3_ntfs_link");
        } catch (const std::runtime_error&) {
            threwNtfsLink = true;
        }
        REQUIRE(threwNtfsLink);
        REQUIRE(!fs::exists(mountedSubdir));

        // Absolute paths inside ZIP (/evil.vmdl_c and C:/evil.vmdl_c) rejected with zero writes.
        for (const std::string& absEntry : {"/evil.vmdl_c", "C:/evil.vmdl_c"}) {
            const fs::path absZip = caseDir / "evil_abs.zip";
            WriteRawZipSingleEntry(absZip, absEntry, modelBytes);
            bool threwAbs = false;
            try {
                (void)SkinPackages::Import(absZip, cacheSubdir, mountedSubdir, "mod3_abs");
            } catch (const std::runtime_error&) {
                threwAbs = true;
            }
            REQUIRE(threwAbs);
            REQUIRE(!fs::exists(mountedSubdir));
        }

        // Zip-bomb pre-check: 7z listing reports Size > kMaxBytes (1 GB) BEFORE 7z x runs (no archive-extract.txt written).
        const fs::path bombCache = caseDir / "bomb_cache";
        const fs::path bombMounted = caseDir / "bomb_mounted";
        const fs::path bombZip = caseDir / "bomb.zip";
        const std::vector<char> emptyDeflate = {0x01, 0x00, 0x00, static_cast<char>(0xff), static_cast<char>(0xff)};
        WriteRawZipSingleEntry(bombZip, "models/bomb.vmdl_c", emptyDeflate, 20, 0, 8, 1024u * 1024u * 1024u + 1u);
        bool threwBomb = false;
        try {
            (void)SkinPackages::Import(bombZip, bombCache, bombMounted, "mod3_bomb");
        } catch (const std::runtime_error&) {
            threwBomb = true;
        }
        REQUIRE(threwBomb);
        REQUIRE(!fs::exists(bombCache / "archive-extract.txt"));
        REQUIRE(!fs::exists(bombMounted));

        // Corrupt/malformed .rar archive rejected cleanly with std::runtime_error and zero writes.
        const fs::path corruptRar = caseDir / "corrupt.rar";
        const fs::path rarMounted = caseDir / "rar_mounted";
        {
            const std::vector<char> rarGarbage = {'R', 'a', 'r', '!', 0x1a, 0x07, 0x01, 0x00, 0x01, 0x02, 0x03, 0x04};
            std::ofstream out(corruptRar, std::ios::binary | std::ios::trunc);
            out.write(rarGarbage.data(), static_cast<std::streamsize>(rarGarbage.size()));
            REQUIRE(out.good());
        }
        bool threwRar = false;
        try {
            (void)SkinPackages::Import(corruptRar, caseDir / "rar_cache", rarMounted, "mod3_rar");
        } catch (const std::runtime_error&) {
            threwRar = true;
        }
        REQUIRE(threwRar);
        REQUIRE(!fs::exists(rarMounted));
    }

    // 5. Multi-variant grouping: 1 base model VPK + 2 conflicting material VPKs + 1 shared VFX VPK -> produces Default + 2 variants, each including shared VFX.
    {
        const fs::path caseDir = tempRoot / "case_variants";
        const fs::path stage = caseDir / "stage";
        const auto matRed = BuildResourceV12({}, {'R', 'E', 'D', '_', 'M', 'A', 'T'});
        const auto matBlue = BuildResourceV12({}, {'B', 'L', 'U', 'E', 'M', 'A', 'T'});
        const auto vfxBytes = BuildResourceV12({}, {'V', 'F', 'X', '_', 'D', 'A', 'T', 'A'});

        WriteVpkV2(stage / "01_base.vpk", {
            {"vmdl_c", "models/heroes_wip/haze", "haze", modelBytes, {}},
        });
        WriteVpkV2(stage / "02_red.vpk", {
            {"vmat_c", "materials/heroes_wip/haze", "body", matRed, {}},
        });
        WriteVpkV2(stage / "03_blue.vpk", {
            {"vmat_c", "materials/heroes_wip/haze", "body", matBlue, {}},
        });
        WriteVpkV2(stage / "04_vfx.vpk", {
            {"vpcf_c", "particles/heroes_wip/haze", "trail", vfxBytes, {}},
        });

        const fs::path zipPath = caseDir / "multi.zip";
        Run7zCreate(sevenZip, zipPath, stage, "-tzip");

        const auto variants = SkinPackages::Import(zipPath, caseDir / "cache", caseDir / "mounted", "mod4_multi");
        REQUIRE(variants.size() == 3);
        REQUIRE(variants[0].name == "Default variant");

        const auto hasOriginal = [](const SkinPackages::Variant& v, const std::string& orig) {
            for (const auto& r : *v.routes) {
                if (r.original == orig) return true;
            }
            return false;
        };

        for (const auto& v : variants) {
            REQUIRE(hasOriginal(v, "models/heroes_wip/haze/haze.vmdl"));
            REQUIRE(hasOriginal(v, "particles/heroes_wip/haze/trail.vpcf"));
        }
        REQUIRE(!hasOriginal(variants[0], "materials/heroes_wip/haze/body.vmat"));
        REQUIRE(hasOriginal(variants[1], "materials/heroes_wip/haze/body.vmat"));
        REQUIRE(hasOriginal(variants[2], "materials/heroes_wip/haze/body.vmat"));
        REQUIRE(variants[1].name != variants[2].name);

        // Recolors often ship with the same VPK name under different folders.
        const auto recolors = caseDir / "recolors";
        WriteVpkV2(recolors / "blue" / "pak01_dir.vpk", {{"vmat_c", "materials", "body", matBlue, {}}});
        WriteVpkV2(recolors / "red" / "pak01_dir.vpk", {{"vmat_c", "materials", "body", matRed, {}}});
        const auto recolorZip = caseDir / "recolors.zip";
        Run7zCreate(sevenZip, recolorZip, recolors, "-tzip");
        const auto colors = SkinPackages::Import(recolorZip, caseDir / "cache", caseDir / "mounted", "recolors");
        REQUIRE(colors.size() == 2);
        REQUIRE(colors[0].name != colors[1].name);
        REQUIRE(colors[0].routes->size() == 1 && colors[1].routes->size() == 1);
        const auto stored = [&](size_t i) {
            return ReadAllBytes(caseDir / "mounted" / (colors[i].routes->front().replacement + "_c"));
        };
        REQUIRE(stored(0) == matBlue);
        REQUIRE(stored(1) == matRed);
    }

    // 6. WritePreviewVtex converts a tiny valid 2x2 PNG into a .vtex_c file that passes ValidateResourceBytes and round-trips cleanly via ExportPNG.
    {
        const fs::path caseDir = tempRoot / "case_images";
        const fs::path inputPng = caseDir / "tiny.png";
        const fs::path outVtex = caseDir / "tiny.vtex_c";
        const fs::path roundtripPng = caseDir / "roundtrip.png";

        const std::vector<uint8_t> pixels = {
            255,   0,   0, 255,   // (0,0) red
              0, 255,   0, 255,   // (1,0) green
              0,   0, 255, 255,   // (0,1) blue
            255, 255,   0, 128    // (1,1) translucent yellow
        };
        WriteUncompressedRgbaPng(inputPng, 2, 2, pixels);

        REQUIRE(SkinImages::WritePreviewVtex(inputPng, outVtex));
        REQUIRE(fs::exists(outVtex));

        const auto vtexBytes = ReadAllBytes(outVtex);
        SkinPackages::ValidateResourceBytes("tiny.vtex_c", vtexBytes);

        REQUIRE(SkinImages::ExportPNG(vtexBytes, roundtripPng));
        REQUIRE(fs::exists(roundtripPng));

        int rw = 0, rh = 0, rcomp = 0;
        unsigned char* decoded = stbi_load(roundtripPng.string().c_str(), &rw, &rh, &rcomp, 4);
        REQUIRE(decoded != nullptr);
        REQUIRE(rw == 2 && rh == 2);
        REQUIRE(std::memcmp(decoded, pixels.data(), pixels.size()) == 0);
        stbi_image_free(decoded);

        // Also test >1024px capping: 1280x640 -> capped to 1024x512.
        const fs::path bigPng = caseDir / "big.png";
        const fs::path bigVtex = caseDir / "big.vtex_c";
        const fs::path bigRoundtrip = caseDir / "big_roundtrip.png";
        std::vector<uint8_t> bigPixels(size_t(1280) * 640 * 4, 0xCC);
        WriteUncompressedRgbaPng(bigPng, 1280, 640, bigPixels);
        REQUIRE(SkinImages::WritePreviewVtex(bigPng, bigVtex));
        const auto bigVtexBytes = ReadAllBytes(bigVtex);
        SkinPackages::ValidateResourceBytes("big.vtex_c", bigVtexBytes);
        REQUIRE(SkinImages::ExportPNG(bigVtexBytes, bigRoundtrip));
        int bw = 0, bh = 0, bcomp = 0;
        unsigned char* bigDecoded = stbi_load(bigRoundtrip.string().c_str(), &bw, &bh, &bcomp, 4);
        REQUIRE(bigDecoded != nullptr);
        REQUIRE(bw == 1024 && bh == 512);
        stbi_image_free(bigDecoded);

        // Tall >1024px capping: 500x2000 -> 256x1024, and missing/invalid inputs return false.
        const fs::path tallPng = caseDir / "tall.png";
        const fs::path tallVtex = caseDir / "tall.vtex_c";
        const fs::path tallRoundtrip = caseDir / "tall_roundtrip.png";
        WriteUncompressedRgbaPng(tallPng, 500, 2000, std::vector<uint8_t>(size_t(500) * 2000 * 4, 0x55));
        REQUIRE(SkinImages::WritePreviewVtex(tallPng, tallVtex));
        REQUIRE(SkinImages::ExportPNG(ReadAllBytes(tallVtex), tallRoundtrip));
        int tw = 0, th = 0, tcomp = 0;
        unsigned char* tallDecoded = stbi_load(tallRoundtrip.string().c_str(), &tw, &th, &tcomp, 4);
        REQUIRE(tallDecoded != nullptr);
        REQUIRE(tw == 256 && th == 1024);
        stbi_image_free(tallDecoded);

        REQUIRE(!SkinImages::WritePreviewVtex(caseDir / "does_not_exist.png", caseDir / "nope.vtex_c"));

        // Non-ASCII UTF-8 paths in Import + WritePreviewVtex + ExportPNG must never throw std::system_error.
        const fs::path unicodeDir = caseDir / fs::path(u8"тест_скины_日本語");
        const fs::path unicodePng = unicodeDir / fs::path(u8"превью_🎨.png");
        const fs::path unicodeVtex = unicodeDir / fs::path(u8"превью_🎨.vtex_c");
        const fs::path unicodeRoundtrip = unicodeDir / fs::path(u8"вывод_🎨.png");
        WriteUncompressedRgbaPng(unicodePng, 2, 2, pixels);
        REQUIRE(SkinImages::WritePreviewVtex(unicodePng, unicodeVtex));
        REQUIRE(SkinImages::ExportPNG(ReadAllBytes(unicodeVtex), unicodeRoundtrip));
        REQUIRE(fs::exists(unicodeRoundtrip));

        const fs::path unicodeVpk = unicodeDir / fs::path(u8"мод_тест.vpk");
        WriteVpkV2(unicodeVpk, {
            {"vmdl_c", "models/heroes_wip/haze", "haze", modelBytes, {}},
        });
        const auto unicodeVariants = SkinPackages::Import(unicodeVpk, unicodeDir / "cache", unicodeDir / "mounted", "mod6_unicode");
        REQUIRE(unicodeVariants.size() == 1);
    }

    fs::remove_all(tempRoot, ec);
    return 0;
} catch (const std::exception& e) {
    std::cerr << "[EXCEPTION] " << e.what() << std::endl;
    return 1;
}
