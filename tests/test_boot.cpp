#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <shellapi.h>

#include "boot/command_line.h"
#include "core/paths.h"

namespace {

std::string WideToUtf8(std::wstring_view ws) {
    if (ws.empty()) {
        return {};
    }
    const int needed = WideCharToMultiByte(
        CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()), nullptr, 0, nullptr, nullptr);
    assert(needed > 0);
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(
        CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

std::vector<std::string> ReadLines(const std::filesystem::path& p) {
    std::ifstream ifs(p, std::ios::binary);
    assert(ifs.is_open());
    std::vector<std::string> lines;
    std::string line;
    while (std::getline(ifs, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        lines.push_back(line);
    }
    return lines;
}

struct TempFileCleanup {
    std::filesystem::path path;
    ~TempFileCleanup() {
        std::error_code ec;
        std::filesystem::remove(path, ec);
    }
};

} // namespace

int wmain(int argc, wchar_t* argv[]) {
    namespace fs = std::filesystem;

    const fs::path targetExePath = (argc >= 2)
        ? fs::path(argv[1])
        : (Paths::ModuleDir(nullptr) / L"test_boot_target.exe");
    assert(fs::exists(targetExePath));

    // 1. Quoting preserves spaces, embedded quotes, and trailing backslashes round-tripped via CommandLineToArgvW.
    {
        const std::vector<std::wstring> args = {
            L"C:\\Program Files (x86)\\Steam\\steamapps\\common\\Deadlock\\game\\bin\\win64\\deadlock.exe",
            L"-vulkan",
            L"+exec",
            L"my \"custom\" cfg.cfg",
            L"C:\\path with space\\"
        };
        const std::wstring cmd = Boot::BuildTargetCommandLine(args);
        int parsedArgc = 0;
        LPWSTR* parsed = CommandLineToArgvW(cmd.c_str(), &parsedArgc);
        assert(parsed != nullptr);
        assert(parsedArgc == static_cast<int>(args.size()));
        for (int i = 0; i < parsedArgc; ++i) {
            assert(args[i] == parsed[i]);
        }
        LocalFree(parsed);

        // Edge cases: empty arg, tabs, backslashes immediately before quotes, clean flag unquoted.
        assert(Boot::BuildTargetCommandLine({}).empty());
        assert(Boot::QuoteArg(L"-novid") == L"-novid");
        assert(Boot::QuoteArg(L"") == L"\"\"");

        const std::vector<std::wstring> edgeArgs = {
            L"C:\\app\\target.exe",
            L"",
            L"tab\tsep",
            L"a\\\"b",
            L"trail\\\\"
        };
        const std::wstring edgeCmd = Boot::BuildTargetCommandLine(edgeArgs);
        int edgeArgc = 0;
        LPWSTR* edgeParsed = CommandLineToArgvW(edgeCmd.c_str(), &edgeArgc);
        assert(edgeParsed != nullptr);
        assert(edgeArgc == static_cast<int>(edgeArgs.size()));
        for (int i = 0; i < edgeArgc; ++i) {
            assert(edgeArgs[i] == edgeParsed[i]);
        }
        LocalFree(edgeParsed);
    }

    // 2. Live RunWrapped against test_boot_target.exe (empty dllPath = no-inject mode for test):
    //    - forwards args containing spaces & quotes verbatim
    //    - inherits SKINMOD_TEST_ENV="steam_ok"
    //    - waits until target exits and returns exit code 42
    {
        const fs::path outFile = fs::temp_directory_path() / L"deadlock_skinmod_test_boot_out.txt";
        std::error_code ec;
        fs::remove(outFile, ec);
        TempFileCleanup cleanup{outFile};

        assert(SetEnvironmentVariableW(L"SKINMOD_TEST_ENV", L"steam_ok"));
        const auto res = Boot::RunWrapped(
            {targetExePath.wstring(), outFile.wstring(), L"-vulkan", L"arg with spaces", L"a\"b"},
            {},
            {},
            5000);
        assert(res.started && res.exitCode == 42 && res.error.empty());

        const auto lines = ReadLines(outFile);
        assert(lines.size() == 5);
        assert(lines[0] == WideToUtf8(outFile.wstring()));
        assert(lines[1] == "-vulkan");
        assert(lines[2] == "arg with spaces");
        assert(lines[3] == "a\"b");
        assert(lines[4] == "steam_ok");
    }

    // 3. Empty targetArgs (or missing target exe) returns started == false cleanly without launching anything.
    {
        assert(!Boot::RunWrapped({}, {}, {}, 1000).started);
        assert(!Boot::RunWrapped({L""}, {}, {}, 1000).started);
        assert(!Boot::RunWrapped({L"C:\\nonexistent_deadlock_boot_test\\missing_target.exe"}, {}, {}, 1000).started);
    }

    // 4. Existing Local\deadlock_skinmod_injected mutex skips injection and still waits for child exit.
    {
        HANDLE mutex = CreateMutexW(nullptr, FALSE, L"Local\\deadlock_skinmod_injected");
        const DWORD mutexErr = GetLastError();
        if (mutex != nullptr && mutexErr != ERROR_ALREADY_EXISTS) {
            const fs::path outFile = fs::temp_directory_path() / L"deadlock_skinmod_test_boot_mutex.txt";
            std::error_code ec;
            fs::remove(outFile, ec);
            TempFileCleanup cleanup{outFile};

            const auto res = Boot::RunWrapped(
                {targetExePath.wstring(), outFile.wstring(), L"-mutex-skip"},
                targetExePath,
                {L"nonexistent_required_module_xyz.dll"},
                2000);
            assert(res.started && res.exitCode == 42 && res.error.empty());

            const auto lines = ReadLines(outFile);
            assert(lines.size() == 3);
            assert(lines[0] == WideToUtf8(outFile.wstring()));
            assert(lines[1] == "-mutex-skip");
            assert(lines[2] == "steam_ok");
        }
        if (mutex != nullptr) {
            CloseHandle(mutex);
        }
    }

    // 5. Missing DLL or early child exit records error but still blocks for child exit code.
    {
        const fs::path outMissing = fs::temp_directory_path() / L"deadlock_skinmod_test_boot_missing_dll.txt";
        std::error_code ec;
        fs::remove(outMissing, ec);
        TempFileCleanup cleanupMissing{outMissing};

        const auto missingDllRes = Boot::RunWrapped(
            {targetExePath.wstring(), outMissing.wstring(), L"-missing-dll"},
            fs::temp_directory_path() / L"nonexistent_skinmod_test.dll",
            {L"kernel32.dll"},
            2000);
        assert(missingDllRes.started && missingDllRes.exitCode == 42 && !missingDllRes.error.empty());

        const fs::path outEarly = fs::temp_directory_path() / L"deadlock_skinmod_test_boot_early_exit.txt";
        fs::remove(outEarly, ec);
        TempFileCleanup cleanupEarly{outEarly};

        const ULONGLONG t0 = GetTickCount64();
        const auto earlyRes = Boot::RunWrapped(
            {targetExePath.wstring(), outEarly.wstring(), L"-early-exit"},
            targetExePath,
            {L"nonexistent_required_module_xyz.dll"},
            5000);
        const ULONGLONG elapsed = GetTickCount64() - t0;
        assert(earlyRes.started && earlyRes.exitCode == 42 && !earlyRes.error.empty());
        assert(elapsed < 3000);
    }

    SetEnvironmentVariableW(L"SKINMOD_TEST_ENV", nullptr);
    return 0;
}
