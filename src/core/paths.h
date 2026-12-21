#pragma once

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

#include <filesystem>

namespace Paths {

// Returns the directory containing the given module (or the current executable if mod == nullptr).
std::filesystem::path ModuleDir(HMODULE mod);

// Returns the first writable directory, or an empty path if both probes fail.
std::filesystem::path ResolveDataDir(const std::filesystem::path& preferredDir,
                                     const std::filesystem::path& fallbackDir);

} // namespace Paths
