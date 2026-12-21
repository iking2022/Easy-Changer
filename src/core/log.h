#pragma once

#include <filesystem>

namespace Log {

// Opens (or creates) the session log file, truncating any prior contents.
void Init(const std::filesystem::path& filePath);

// Appends a printf-formatted message to the session log and flushes immediately.
void Print(const char* fmt, ...);

// Appends a printf-formatted warning prefixed with "[WARN] " and flushes immediately.
void Warn(const char* fmt, ...);

// Flushes and closes the active log file.
void Shutdown();

} // namespace Log
