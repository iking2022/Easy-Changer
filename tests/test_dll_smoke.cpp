#ifdef NDEBUG
#undef NDEBUG
#endif

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <cassert>
#include <cstdio>
#include <crtdbg.h>
#include <cstdlib>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

namespace {

namespace fs = std::filesystem;

struct ScopedDirCleanup {
    fs::path dir;
    ~ScopedDirCleanup() {
        if (!dir.empty()) {
            std::error_code ec;
            fs::remove_all(dir, ec);
        }
    }
};

std::string ReadText(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    assert(in.is_open());
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

void AssertPeX64(const fs::path& pePath) {
    std::ifstream in(pePath, std::ios::binary);
    assert(in.is_open());

    IMAGE_DOS_HEADER dos{};
    in.read(reinterpret_cast<char*>(&dos), sizeof(dos));
    assert(in.good());
    assert(dos.e_magic == IMAGE_DOS_SIGNATURE);
    assert(dos.e_lfanew >= static_cast<LONG>(sizeof(IMAGE_DOS_HEADER)));

    in.seekg(dos.e_lfanew, std::ios::beg);
    DWORD ntSig = 0;
    in.read(reinterpret_cast<char*>(&ntSig), sizeof(ntSig));
    assert(in.good());
    assert(ntSig == IMAGE_NT_SIGNATURE);

    IMAGE_FILE_HEADER fileHdr{};
    in.read(reinterpret_cast<char*>(&fileHdr), sizeof(fileHdr));
    assert(in.good());
    assert(fileHdr.Machine == IMAGE_FILE_MACHINE_AMD64);
}

bool WaitForLogReady(const fs::path& logPath, ULONGLONG timeoutMs) {
    const ULONGLONG pollStart = GetTickCount64();
    while (GetTickCount64() - pollStart < timeoutMs) {
        std::error_code pollEc;
        if (fs::exists(logPath, pollEc) && !pollEc) {
            const auto sz = fs::file_size(logPath, pollEc);
            if (!pollEc && sz > 0) {
                return true;
            }
        }
        Sleep(10);
    }
    return false;
}

fs::path CurrentExePath() {
    std::wstring buf(MAX_PATH, L'\0');
    for (;;) {
        const DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        assert(len > 0);
        if (len < buf.size()) {
            buf.resize(len);
            return fs::path(buf);
        }
        assert(buf.size() < 32768);
        buf.resize(buf.size() * 2, L'\0');
    }
}

} // namespace

int wmain(int argc, wchar_t* argv[]) {
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);

    if (argc >= 3 && argv[1] != nullptr && std::wcscmp(argv[1], L"--exit-child") == 0) {
        const fs::path childDll(argv[2]);
        assert(fs::exists(childDll));
        HMODULE mod = LoadLibraryW(childDll.c_str());
        assert(mod != nullptr);
        const fs::path logPath = childDll.parent_path() / L"data" / L"skinmod.log";
        assert(WaitForLogReady(logPath, 2000));
        Sleep(50);
        ExitProcess(0);
    }

    assert(argc >= 2 && argv[1] != nullptr && argv[1][0] != L'\0');
    const fs::path stagedDll(argv[1]);
    assert(fs::exists(stagedDll));

    // Verify staged release files and validate PE x64 headers for binaries.
    const fs::path distDir = stagedDll.parent_path();
    assert(fs::exists(distDir / L"skinmod.dll"));
    assert(fs::exists(distDir / L"skinmod_boot.exe"));
    assert(fs::exists(distDir / L"setup.bat") && fs::file_size(distDir / L"setup.bat") > 0);
    assert(fs::exists(distDir / L"assets" / L"heroes.json") && fs::file_size(distDir / L"assets" / L"heroes.json") > 0);
    assert(fs::exists(distDir / L"assets" / L"portraits.json") && fs::file_size(distDir / L"assets" / L"portraits.json") > 0);
    for (const auto* name : {L"easychanger.png", L"Phosphor-LICENSE.txt"}) {
        const auto asset = distDir / L"assets" / name;
        assert(fs::is_regular_file(asset) && fs::file_size(asset) > 0);
    }
    assert(fs::exists(distDir / L"tools" / L"7z.exe"));
    assert(fs::exists(distDir / L"tools" / L"7z.dll"));

    AssertPeX64(distDir / L"skinmod.dll");
    AssertPeX64(distDir / L"skinmod_boot.exe");
    AssertPeX64(distDir / L"tools" / L"7z.exe");
    AssertPeX64(distDir / L"tools" / L"7z.dll");

    std::error_code preEc;
    const bool hadDistDataBefore = fs::exists(distDir / L"data", preEc);

    // 1. Load copied skinmod.dll from a non-ASCII temp folder (leaving dist/ pristine),
    //    sleep 150 ms, unload cleanly in < 2 seconds, and verify skinmod.log & mutex release.
    {
        const fs::path tempDir = fs::temp_directory_path() / L"deadlock_skinmod_dll_smoke_\u0442\u0435\u0441\u0442";
        std::error_code ec;
        fs::remove_all(tempDir, ec);
        assert(fs::create_directories(tempDir, ec));
        ScopedDirCleanup cleanup{tempDir};

        const fs::path tempDll = tempDir / L"skinmod.dll";
        assert(fs::copy_file(stagedDll, tempDll, fs::copy_options::overwrite_existing, ec));

        HMODULE mod = LoadLibraryW(tempDll.c_str());
        assert(mod != nullptr);

        // Bounded poll for skinmod.log creation (eliminates timing flakiness under load),
        // then let MainWorkCallback enter the module wait loop before unloading.
        const fs::path logPath = tempDir / L"data" / L"skinmod.log";
        assert(WaitForLogReady(logPath, 2000));
        assert(fs::exists(logPath));
        Sleep(50);

        const ULONGLONG t0 = GetTickCount64();
        const BOOL freed = FreeLibrary(mod);
        const ULONGLONG elapsedMs = GetTickCount64() - t0;
        assert(freed != FALSE);
        assert(elapsedMs < 2000);

        const std::string logText = ReadText(logPath);
        assert(logText.find("=== deadlock-skinmod log") != std::string::npos);
        assert(logText.find("[dll] Clean unload complete") != std::string::npos);

        // Verify Local\deadlock_skinmod_injected mutex was released cleanly on detach.
        HANDLE probe = OpenMutexW(SYNCHRONIZE, FALSE, L"Local\\deadlock_skinmod_injected");
        assert(probe == nullptr);
    }

    // 2. Verify duplicate-instance mutex guard exits silently on attach without spawning
    //    MainThread or creating skinmod.log, and still unloads cleanly in < 2 seconds.
    {
        const fs::path tempDir = fs::temp_directory_path() / L"deadlock_skinmod_dll_smoke_mutex";
        std::error_code ec;
        fs::remove_all(tempDir, ec);
        assert(fs::create_directories(tempDir, ec));
        ScopedDirCleanup cleanup{tempDir};

        const fs::path tempDll = tempDir / L"skinmod.dll";
        assert(fs::copy_file(stagedDll, tempDll, fs::copy_options::overwrite_existing, ec));

        HANDLE existingMutex = CreateMutexW(nullptr, FALSE, L"Local\\deadlock_skinmod_injected");
        assert(existingMutex != nullptr);

        HMODULE mod = LoadLibraryW(tempDll.c_str());
        assert(mod != nullptr);
        Sleep(50);

        const ULONGLONG t0 = GetTickCount64();
        const BOOL freed = FreeLibrary(mod);
        const ULONGLONG elapsedMs = GetTickCount64() - t0;
        assert(freed != FALSE);
        assert(elapsedMs < 2000);
        assert(!fs::exists(tempDir / L"data" / L"skinmod.log"));

        CloseHandle(existingMutex);
    }

    // 3. Verify ExitProcess(0) without FreeLibrary terminates cleanly within 3 seconds
    //    (zero hang during DLL_PROCESS_DETACH + CRT static destructors).
    {
        const fs::path tempDir = fs::temp_directory_path() / L"deadlock_skinmod_dll_smoke_exit";
        std::error_code ec;
        fs::remove_all(tempDir, ec);
        assert(fs::create_directories(tempDir, ec));
        ScopedDirCleanup cleanup{tempDir};

        const fs::path tempDll = tempDir / L"skinmod.dll";
        assert(fs::copy_file(stagedDll, tempDll, fs::copy_options::overwrite_existing, ec));

        const fs::path exePath = CurrentExePath();
        std::wstring cmdLine = L"\"" + exePath.wstring() + L"\" --exit-child \"" + tempDll.wstring() + L"\"";

        STARTUPINFOW si{sizeof(si)};
        PROCESS_INFORMATION pi{};
        assert(CreateProcessW(
                   exePath.c_str(), cmdLine.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi) != FALSE);
        CloseHandle(pi.hThread);

        const DWORD waitRes = WaitForSingleObject(pi.hProcess, 3000);
        if (waitRes != WAIT_OBJECT_0) {
            TerminateProcess(pi.hProcess, 1);
            CloseHandle(pi.hProcess);
            assert(waitRes == WAIT_OBJECT_0);
        }
        DWORD exitCode = 1;
        assert(GetExitCodeProcess(pi.hProcess, &exitCode) != FALSE);
        CloseHandle(pi.hProcess);
        assert(exitCode == 0);

        const fs::path logPath = tempDir / L"data" / L"skinmod.log";
        assert(fs::exists(logPath));
        const std::string logText = ReadText(logPath);
        assert(logText.find("=== deadlock-skinmod log") != std::string::npos);

        HANDLE probe = OpenMutexW(SYNCHRONIZE, FALSE, L"Local\\deadlock_skinmod_injected");
        assert(probe == nullptr);
    }

    // Verify the smoke test did not create dist/data/.
    std::error_code postEc;
    assert(fs::exists(distDir / L"data", postEc) == hadDistDataBefore);

    std::printf("PASS: skinmod.dll load/unload smoke test (clean detach + mutex guard + staged release files)\n");
    return 0;
}
