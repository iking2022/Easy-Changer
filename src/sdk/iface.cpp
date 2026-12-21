#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

#include "sdk/iface.h"

namespace {

void* CallCreateInterface(void* (__cdecl* fn)(const char*, int*), const char* interfaceName) {
    __try {
        return fn(interfaceName, nullptr);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

} // namespace

namespace Iface {

void* Create(const char* moduleName, const char* interfaceName) {
    if (!moduleName || !*moduleName || !interfaceName || !*interfaceName) {
        return nullptr;
    }

    HMODULE m = GetModuleHandleA(moduleName);
    if (!m) {
        return nullptr;
    }

    auto createInterface = reinterpret_cast<void* (__cdecl*)(const char*, int*)>(
        GetProcAddress(m, "CreateInterface"));
    if (!createInterface) {
        return nullptr;
    }

    return CallCreateInterface(createInterface, interfaceName);
}

} // namespace Iface
