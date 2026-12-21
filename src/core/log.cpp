#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

#include "core/log.h"

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>

namespace {

std::mutex g_logMutex;
std::ofstream g_logFile;

std::string FormatVa(const char* fmt, va_list args) {
    if (!fmt) {
        return {};
    }

    char stackBuf[2048];
    va_list copy;
    va_copy(copy, args);
    const int needed = std::vsnprintf(stackBuf, sizeof(stackBuf), fmt, copy);
    va_end(copy);

    if (needed < 0) {
        return {};
    }
    if (static_cast<size_t>(needed) < sizeof(stackBuf)) {
        return std::string(stackBuf, static_cast<size_t>(needed));
    }

    std::string heapBuf(static_cast<size_t>(needed) + 1, '\0');
    std::vsnprintf(heapBuf.data(), heapBuf.size(), fmt, args);
    heapBuf.resize(static_cast<size_t>(needed));
    return heapBuf;
}

void WriteLine(const char* prefix, const char* fmt, va_list args) {
    const std::string body = FormatVa(fmt, args);
    if (body.empty()) {
        return;
    }

    std::string line;
    if (prefix && *prefix) {
        line.reserve(std::strlen(prefix) + body.size());
        line.append(prefix);
        line.append(body);
    } else {
        line = body;
    }

    OutputDebugStringA(line.c_str());

    std::lock_guard<std::mutex> lock(g_logMutex);
    if (g_logFile.is_open()) {
        g_logFile.write(line.data(), static_cast<std::streamsize>(line.size()));
        g_logFile.flush();
    }
}

} // namespace

namespace Log {

void Init(const std::filesystem::path& filePath) {
    std::error_code ec;
    if (filePath.has_parent_path()) {
        std::filesystem::create_directories(filePath.parent_path(), ec);
    }

    std::lock_guard<std::mutex> lock(g_logMutex);
    if (g_logFile.is_open()) {
        g_logFile.flush();
        g_logFile.close();
    }

    g_logFile.open(filePath, std::ios::binary | std::ios::trunc);
    if (!g_logFile.is_open()) {
        return;
    }

    SYSTEMTIME st{};
    GetLocalTime(&st);
    char hdr[128];
    const int len = std::snprintf(
        hdr, sizeof(hdr),
        "=== deadlock-skinmod log %04u-%02u-%02u %02u:%02u:%02u ===\n",
        st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    if (len > 0) {
        g_logFile.write(hdr, len);
        g_logFile.flush();
    }
}

void Print(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    WriteLine(nullptr, fmt, args);
    va_end(args);
}

void Warn(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    WriteLine("[WARN] ", fmt, args);
    va_end(args);
}

void Shutdown() {
    std::lock_guard<std::mutex> lock(g_logMutex);
    if (g_logFile.is_open()) {
        g_logFile.flush();
        g_logFile.close();
    }
}

} // namespace Log
