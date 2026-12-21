#pragma once

#include "runtime/route.h"

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace SkinPackages {

struct Variant {
    std::string name;
    std::shared_ptr<const std::vector<SkinRuntime::Route>> routes;
};

// Sets the path to bundled 7z.exe (empty resets to <module_dir>/tools/7z.exe).
void SetExtractorTool(const std::filesystem::path& sevenZipExe);

// Validates that path is a safe relative resource path with no traversal, root, drive, or null bytes.
bool SafeRelative(const std::string& path);

// Validates Source 2 v12 compiled resource header, block bounds, and RERL dependency names.
void ValidateResourceBytes(const std::string& name, const std::vector<char>& bytes);

// Imports a .vpk or compressed archive (.zip, .7z, .rar) into Format 3 skinmod/ routes.
// Compiled resources only; imported packages never overwrite stock game files.
std::vector<Variant> Import(const std::filesystem::path& archive,
                            const std::filesystem::path& packageCache,
                            const std::filesystem::path& mountedRoot,
                            const std::string& identity);

} // namespace SkinPackages
