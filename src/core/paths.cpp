#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

#include "core/paths.h"

#include <string>

namespace {

bool IsWritableDirectory(const std::filesystem::path& dir) {
    if (dir.empty()) {
        return false;
    }

    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec || !std::filesystem::is_directory(dir, ec)) {
        return false;
    }

    // Never truncate an existing file or delete a different file by name after close.
    const auto probe = dir / (L".write_probe." + std::to_wstring(GetCurrentProcessId()) +
                              L"." + std::to_wstring(GetCurrentThreadId()));
    HANDLE h = CreateFileW(
        probe.c_str(),
        GENERIC_WRITE | DELETE,
        0,
        nullptr,
        CREATE_NEW,
        FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE,
        nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    CloseHandle(h);
    return true;
}

} // namespace

namespace Paths {

std::filesystem::path ModuleDir(HMODULE mod) {
    std::wstring buf(MAX_PATH, L'\0');
    for (;;) {
        const DWORD len = GetModuleFileNameW(mod, buf.data(), static_cast<DWORD>(buf.size()));
        if (len == 0) {
            return {};
        }
        if (len < buf.size() - 1) {
            buf.resize(len);
            return std::filesystem::path(buf).parent_path();
        }
        if (buf.size() >= 32768) {
            return {};
        }
        buf.resize(buf.size() * 2, L'\0');
    }
}

std::filesystem::path ResolveDataDir(const std::filesystem::path& preferredDir,
                                     const std::filesystem::path& fallbackDir) {
    if (IsWritableDirectory(preferredDir)) {
        return preferredDir;
    }

    return IsWritableDirectory(fallbackDir) ? fallbackDir : std::filesystem::path{};
}

} // namespace Paths
