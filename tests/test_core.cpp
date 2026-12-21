#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

#include "core/log.h"
#include "core/memory.h"
#include "core/paths.h"
#include "sdk/iface.h"
#include "sdk/schema.h"

namespace {

std::string ReadAllText(const std::filesystem::path& p) {
    std::ifstream ifs(p, std::ios::binary);
    assert(ifs.is_open());
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return oss.str();
}

} // namespace

int main() {
    namespace fs = std::filesystem;

    // 1. Pattern scan matches exact bytes and '?' wildcards, returns 0 on miss.
    {
        const uint8_t buf[] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x20};
        assert(Mem::FindPatternInBuffer(buf, sizeof(buf), "48 89 5C ? 10 57") == reinterpret_cast<uintptr_t>(buf));
        assert(Mem::FindPatternInBuffer(buf, sizeof(buf), "5c ?? 10 57") == reinterpret_cast<uintptr_t>(buf + 2));
        assert(Mem::FindPatternInBuffer(buf, sizeof(buf), "DE AD BE EF") == 0);
        assert(Mem::FindPatternInBuffer(nullptr, 10, "48 89") == 0);
        assert(Mem::FindPatternInBuffer(buf, sizeof(buf), "") == 0);
        assert(Mem::FindPattern("nonexistent_module_xyz.dll", "48 89") == 0);
        assert(Mem::GetModuleBase("kernel32.dll") != 0);
        assert(Mem::GetModuleBase("nonexistent_module_xyz.dll") == 0);

        // Scan across a VirtualAlloc'd multi-page buffer with PAGE_NOACCESS and PAGE_GUARD middle page.
        SYSTEM_INFO si{};
        GetSystemInfo(&si);
        const size_t pageSize = si.dwPageSize;
        uint8_t* pages = static_cast<uint8_t*>(
            VirtualAlloc(nullptr, pageSize * 3, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
        assert(pages != nullptr);

        const uint8_t needle[] = {0xDE, 0xAD, 0xC0, 0xDE, 0x13, 0x37};
        uint8_t* targetPtr = pages + pageSize * 2 + 64;
        std::memcpy(targetPtr, needle, sizeof(needle));

        DWORD oldProt = 0;
        assert(VirtualProtect(pages + pageSize, pageSize, PAGE_NOACCESS, &oldProt));
        assert(Mem::FindPatternInBuffer(pages, pageSize * 3, "DE AD ? DE 13 37") ==
               reinterpret_cast<uintptr_t>(targetPtr));
        assert(Mem::FindPatternInBuffer(pages + pageSize, pageSize, "DE AD ? DE 13 37") == 0);

        assert(VirtualProtect(pages + pageSize, pageSize, PAGE_READWRITE | PAGE_GUARD, &oldProt));
        assert(Mem::FindPatternInBuffer(pages, pageSize * 3, "DE AD ? DE 13 37") ==
               reinterpret_cast<uintptr_t>(targetPtr));
        MEMORY_BASIC_INFORMATION guardMbi{};
        assert(VirtualQuery(pages + pageSize, &guardMbi, sizeof(guardMbi)) != 0);
        assert((guardMbi.Protect & PAGE_GUARD) != 0);

        VirtualFree(pages, 0, MEM_RELEASE);

        // Scan the current executable module across its full SizeOfImage.
        char exePath[MAX_PATH]{};
        assert(GetModuleFileNameA(nullptr, exePath, MAX_PATH) > 0);
        const std::string exeName = fs::path(exePath).filename().string();
        const uintptr_t exeBase = Mem::GetModuleBase(exeName.c_str());
        assert(exeBase != 0);
        assert(Mem::FindPattern(exeName.c_str(), "4D 5A") == exeBase);
        const std::string missingPat = std::string("F0 0D ") + "CA FE " + "BA BE " + "77 66 55 44 33 22 11 00";
        assert(Mem::FindPattern(exeName.c_str(), missingPat.c_str()) == 0);
        assert(Mem::g_guardDepth == 0);
    }

    // 2. SEH-guarded Mem::Read / Mem::Write / Mem::ReadChain / Mem::ReadString.
    {
        assert(Mem::Read<uint64_t>(0) == 0);
        assert(Mem::Read<uint64_t>(0x1000) == 0);
        assert(!Mem::Write<uint64_t>(0, 0x1234));
        assert(!Mem::Write<uint64_t>(0x1000, 0x1234));
        assert(Mem::ReadString(0, 32).empty());
        assert(Mem::ReadString(0x1000, 32).empty());

        uint64_t val = 0;
        assert(Mem::Write<uint64_t>(reinterpret_cast<uintptr_t>(&val), 0xCAFEBABEDEADBEEFULL));
        assert(Mem::Read<uint64_t>(reinterpret_cast<uintptr_t>(&val)) == 0xCAFEBABEDEADBEEFULL);

        struct Node {
            uintptr_t pad = 0;
            uintptr_t next = 0;
        };
        Node leaf{};
        Node mid{};
        mid.next = reinterpret_cast<uintptr_t>(&leaf);
        uintptr_t root = reinterpret_cast<uintptr_t>(&mid);
        const int offsets[] = {static_cast<int>(offsetof(Node, next)), 0};
        assert(Mem::ReadChain(reinterpret_cast<uintptr_t>(&root), offsets, 2) == reinterpret_cast<uintptr_t>(&leaf));
        assert(Mem::ReadChain(0, offsets, 2) == 0);

        const char sample[] = "deadlock_skinmod";
        assert(Mem::ReadString(reinterpret_cast<uintptr_t>(sample), 32) == "deadlock_skinmod");
        assert(Mem::g_guardDepth == 0);
    }

    const fs::path tempRoot = fs::temp_directory_path() / "deadlock_skinmod_test_core";
    std::error_code ec;
    fs::remove_all(tempRoot, ec);
    fs::create_directories(tempRoot, ec);
    assert(fs::exists(tempRoot));

    // 3. Log::Init truncates prior session log and writes formatted lines (including >2KB messages).
    {
        const fs::path tmpLog = tempRoot / "session.log";
        {
            std::ofstream seed(tmpLog, std::ios::binary | std::ios::trunc);
            seed << "stale prior line\n";
        }

        const std::string longPayload(2500, 'A');
        Log::Init(tmpLog);
        Log::Print("[test] value=%d\n", 42);
        Log::Warn("[warn] code=%d\n", 7);
        Log::Print("[long] %s\n", longPayload.c_str());
        Log::Shutdown();

        const std::string content = ReadAllText(tmpLog);
        assert(content.find("stale prior line") == std::string::npos);
        assert(content.find("[test] value=42") != std::string::npos);
        assert(content.find("[WARN] [warn] code=7") != std::string::npos);
        assert(content.find(longPayload) != std::string::npos);
    }

    // 4. Paths::ModuleDir and Paths::ResolveDataDir writable vs non-writable fallback.
    {
        const fs::path modDir = Paths::ModuleDir(nullptr);
        assert(!modDir.empty());
        assert(fs::is_directory(modDir));

        const fs::path writableDir = tempRoot / "writable_data";
        const fs::path fallbackDir = tempRoot / "fallback_data";
        const fs::path regularFilePath = tempRoot / "not_a_dir.txt";
        {
            std::ofstream f(regularFilePath, std::ios::binary | std::ios::trunc);
            f << "occupied";
        }

        assert(Paths::ResolveDataDir(writableDir, fallbackDir) == writableDir);
        assert(fs::is_directory(writableDir));
        assert(!fs::exists(writableDir / ".write_probe"));
        // A pre-existing file is never a disposable writability probe.
        std::ofstream(writableDir / ".write_probe") << "keep me";
        assert(Paths::ResolveDataDir(writableDir, fallbackDir) == writableDir);
        assert(ReadAllText(writableDir / ".write_probe") == "keep me");
        assert(std::distance(fs::directory_iterator(writableDir), fs::directory_iterator{}) == 1);
        assert(Paths::ResolveDataDir(regularFilePath, fallbackDir) == fallbackDir);
        assert(fs::is_empty(fallbackDir));
        assert(Paths::ResolveDataDir(regularFilePath, regularFilePath).empty());
        assert(Paths::ResolveDataDir({}, {}).empty());
    }

    // 5. SDK primitives fail safely offline when game DLLs are not loaded.
    {
        assert(Iface::Create("nonexistent_engine_123.dll", "GameResourceServiceClientV001") == nullptr);
        assert(Iface::Create("kernel32.dll", "NonexistentInterface001") == nullptr);
        assert(!Schema::Init());
        assert(!Schema::Ready());
        assert(Schema::FieldOffset("client.dll", "C_BaseEntity", "m_pGameSceneNode") == -1);
    }

    fs::remove_all(tempRoot, ec);
    return 0;
}
