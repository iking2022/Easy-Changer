#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

namespace {

std::string WideToUtf8(std::wstring_view ws) {
    if (ws.empty()) {
        return {};
    }
    const int needed = WideCharToMultiByte(
        CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) {
        return {};
    }
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(
        CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

std::wstring ReadEnvVar(const wchar_t* name) {
    const DWORD len = GetEnvironmentVariableW(name, nullptr, 0);
    if (len == 0) {
        return {};
    }
    std::wstring val(len, L'\0');
    const DWORD written = GetEnvironmentVariableW(name, val.data(), len);
    if (written == 0 || written >= len) {
        return {};
    }
    val.resize(written);
    return val;
}

} // namespace

int wmain(int argc, wchar_t* argv[]) {
    if (argc < 2) {
        return 1;
    }

    const std::filesystem::path outPath(argv[1]);
    std::ofstream ofs(outPath, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) {
        return 2;
    }

    for (int i = 1; i < argc; ++i) {
        ofs << WideToUtf8(argv[i]) << '\n';
    }
    ofs << WideToUtf8(ReadEnvVar(L"SKINMOD_TEST_ENV")) << '\n';
    ofs.flush();
    return ofs.good() ? 42 : 3;
}
