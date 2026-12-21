#pragma once

#include "runtime/route.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace SkinRuntime {

struct Status {
    bool ready = false;
    bool enabled = false;
    bool refreshing = false;
    size_t routes = 0;
    uint64_t redirects = 0;
    uint64_t modelChanges = 0;
    uint64_t dataRedirects = 0;
    uint64_t textureRedirects = 0;
    std::string message;
};

class Prepared;
using PreparedPtr = std::shared_ptr<const Prepared>;

bool Initialize(const std::filesystem::path& resourceRoot);
PreparedPtr Prepare(const std::vector<Route>& routes, std::string& error);
void Activate(PreparedPtr prepared, bool enabled);
bool Publish(const std::vector<Route>& routes, bool enabled, std::string& error);
size_t UpdateModels(const std::vector<uintptr_t>& pawns);
size_t UpdateSkies(const std::vector<uintptr_t>& skies);
std::string ReplacementPath(const std::string& original);
Status GetStatus();
void Shutdown();
void MarkProcessTerminating();

} // namespace SkinRuntime
