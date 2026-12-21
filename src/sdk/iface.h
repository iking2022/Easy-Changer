#pragma once

// Resolves Source 2 engine interfaces via each module's exported CreateInterface.
namespace Iface {

// Returns the interface pointer, or nullptr if the module/export/interface is unavailable.
void* Create(const char* moduleName, const char* interfaceName);

} // namespace Iface
