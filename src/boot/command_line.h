#pragma once

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace Boot {

// Quotes a single command-line argument using Microsoft C-runtime escaping rules.
std::wstring QuoteArg(std::wstring_view arg);

// Builds a full Windows command line where args[0] is the target executable and args[1..] are forwarded flags.
std::wstring BuildTargetCommandLine(const std::vector<std::wstring>& args);

struct LaunchResult {
    bool started = false;
    DWORD exitCode = 1;
    std::wstring error;
};

// Launches targetArgs[0] with forwarded arguments, optionally waits for requiredModules and injects dllPath,
// then waits for child termination and returns the process exit code.
LaunchResult RunWrapped(const std::vector<std::wstring>& targetArgs,
                        const std::filesystem::path& dllPath,
                        const std::vector<std::wstring>& requiredModules,
                        DWORD waitTimeoutMs);

} // namespace Boot
