#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <shellapi.h>

#include "boot/command_line.h"
#include "core/paths.h"

#include <filesystem>
#include <string>
#include <vector>

namespace {

constexpr DWORD kModuleWaitTimeoutMs = 90000;

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv == nullptr) {
        MessageBoxW(nullptr, L"Failed to parse command line.", L"easychanger", MB_OK | MB_ICONERROR);
        return 1;
    }

    const std::filesystem::path bootDir = Paths::ModuleDir(nullptr);
    if (argc < 2) {
        const std::filesystem::path selfExe = bootDir / L"skinmod_boot.exe";
        const std::wstring launchLine = L"\"" + selfExe.wstring() + L"\" %command%";
        const std::wstring msg =
            L"easychanger\n\n"
            L"Do not run skinmod_boot.exe directly.\n"
            L"Paste this line into Steam -> Deadlock -> Properties -> Launch Options:\n\n" +
            launchLine +
            L"\n\nTip: Run setup.bat to copy this line to your clipboard automatically.";
        LocalFree(argv);
        MessageBoxW(nullptr, msg.c_str(), L"easychanger", MB_OK | MB_ICONINFORMATION);
        return 0;
    }

    std::vector<std::wstring> targetArgs;
    targetArgs.reserve(static_cast<size_t>(argc - 1));
    for (int i = 1; i < argc; ++i) {
        targetArgs.emplace_back(argv[i]);
    }
    LocalFree(argv);

    const std::filesystem::path dllPath = bootDir / L"skinmod.dll";
    const std::vector<std::wstring> requiredModules = {
        L"panorama.dll",
        L"resourcesystem.dll",
    };

    const Boot::LaunchResult res = Boot::RunWrapped(
        targetArgs,
        dllPath,
        requiredModules,
        kModuleWaitTimeoutMs);

    if (!res.started && !res.error.empty()) {
        const std::wstring msg = L"Failed to launch Deadlock:\n" + res.error;
        MessageBoxW(nullptr, msg.c_str(), L"easychanger", MB_OK | MB_ICONERROR);
    } else if (!res.error.empty()) {
        OutputDebugStringW((L"[skinmod_boot] " + res.error + L"\n").c_str());
    }

    return static_cast<int>(res.exitCode);
}
