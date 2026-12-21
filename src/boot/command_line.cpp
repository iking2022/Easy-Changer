#include "boot/command_line.h"

#include <TlHelp32.h>
#include <cwchar>

namespace {

constexpr wchar_t kInjectedMutexName[] = L"Local\\deadlock_skinmod_injected";
constexpr DWORD kModulePollIntervalMs = 200;

struct UniqueHandle {
    HANDLE h = nullptr;

    UniqueHandle() = default;
    explicit UniqueHandle(HANDLE handle) : h(handle) {}
    ~UniqueHandle() { reset(); }

    UniqueHandle(const UniqueHandle&) = delete;
    UniqueHandle& operator=(const UniqueHandle&) = delete;

    void reset(HANDLE next = nullptr) {
        if (h != nullptr && h != INVALID_HANDLE_VALUE) {
            CloseHandle(h);
        }
        h = next;
    }

    explicit operator bool() const {
        return h != nullptr && h != INVALID_HANDLE_VALUE;
    }
};

struct RemoteMemory {
    HANDLE process = nullptr;
    void* ptr = nullptr;

    ~RemoteMemory() { release(); }

    void release() {
        if (process != nullptr && ptr != nullptr) {
            VirtualFreeEx(process, ptr, 0, MEM_RELEASE);
            ptr = nullptr;
        }
    }
};

std::wstring FormatWinError(std::wstring_view prefix, DWORD code) {
    return std::wstring(prefix) + L" (error " + std::to_wstring(code) + L")";
}

bool IsInjectedMutexPresent() {
    UniqueHandle existing(OpenMutexW(SYNCHRONIZE, FALSE, kInjectedMutexName));
    if (existing) {
        return true;
    }
    return GetLastError() == ERROR_ACCESS_DENIED;
}

bool IsTargetArchCompatible(HANDLE process, std::wstring& errOut) {
#if defined(_M_AMD64)
    constexpr USHORT kExpectedMachine = IMAGE_FILE_MACHINE_AMD64;
#elif defined(_M_IX86)
    constexpr USHORT kExpectedMachine = IMAGE_FILE_MACHINE_I386;
#elif defined(_M_ARM64)
    constexpr USHORT kExpectedMachine = IMAGE_FILE_MACHINE_ARM64;
#else
    constexpr USHORT kExpectedMachine = IMAGE_FILE_MACHINE_UNKNOWN;
#endif

    using IsWow64Process2Fn = BOOL(WINAPI*)(HANDLE, USHORT*, USHORT*);
    const HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    const auto isWow64Process2 = k32
        ? reinterpret_cast<IsWow64Process2Fn>(GetProcAddress(k32, "IsWow64Process2"))
        : nullptr;

    if (isWow64Process2 != nullptr) {
        USHORT processMachine = IMAGE_FILE_MACHINE_UNKNOWN;
        USHORT nativeMachine = IMAGE_FILE_MACHINE_UNKNOWN;
        if (!isWow64Process2(process, &processMachine, &nativeMachine)) {
            errOut = FormatWinError(L"IsWow64Process2 failed", GetLastError());
            return false;
        }
        const USHORT actualMachine =
            (processMachine == IMAGE_FILE_MACHINE_UNKNOWN) ? nativeMachine : processMachine;
        if (kExpectedMachine != IMAGE_FILE_MACHINE_UNKNOWN && actualMachine != kExpectedMachine) {
            errOut = L"Target process architecture does not match wrapper architecture";
            return false;
        }
        return true;
    }

    BOOL isWow64 = FALSE;
    if (!IsWow64Process(process, &isWow64)) {
        errOut = FormatWinError(L"IsWow64Process failed", GetLastError());
        return false;
    }
#if defined(_M_AMD64) || defined(_M_ARM64)
    if (isWow64) {
        errOut = L"Target process is 32-bit WOW64, expected 64-bit";
        return false;
    }
#endif
    return true;
}

bool AreRequiredModulesLoaded(DWORD pid,
                              const std::vector<std::wstring>& requiredModules) {
    size_t requiredCount = 0;
    for (const auto& mod : requiredModules) {
        if (!mod.empty()) {
            ++requiredCount;
        }
    }
    if (requiredCount == 0) {
        return true;
    }

    const UniqueHandle snap(CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, pid));
    if (!snap) {
        return false;
    }

    MODULEENTRY32W me{};
    me.dwSize = sizeof(me);
    if (!Module32FirstW(snap.h, &me)) {
        return false;
    }

    std::vector<bool> found(requiredModules.size(), false);
    size_t matched = 0;
    do {
        for (size_t i = 0; i < requiredModules.size(); ++i) {
            if (!found[i] && !requiredModules[i].empty() &&
                _wcsicmp(me.szModule, requiredModules[i].c_str()) == 0) {
                found[i] = true;
                ++matched;
            }
        }
        if (matched == requiredCount) {
            return true;
        }
        me.dwSize = sizeof(me);
    } while (Module32NextW(snap.h, &me));

    return false;
}

enum class PollStatus {
    Ready,
    AlreadyInjected,
    Failed,
};

PollStatus WaitForRequiredModules(HANDLE process,
                                  DWORD pid,
                                  const std::vector<std::wstring>& requiredModules,
                                  DWORD waitTimeoutMs,
                                  std::wstring& errOut) {
    const ULONGLONG startTick = GetTickCount64();
    for (;;) {
        const DWORD alive = WaitForSingleObject(process, 0);
        if (alive == WAIT_OBJECT_0) {
            errOut = L"Target process exited before required modules loaded";
            return PollStatus::Failed;
        }
        if (alive == WAIT_FAILED) {
            errOut = FormatWinError(L"WaitForSingleObject failed", GetLastError());
            return PollStatus::Failed;
        }

        if (IsInjectedMutexPresent()) {
            return PollStatus::AlreadyInjected;
        }

        if (AreRequiredModulesLoaded(pid, requiredModules)) {
            return PollStatus::Ready;
        }

        const ULONGLONG elapsed = GetTickCount64() - startTick;
        if (elapsed >= waitTimeoutMs) {
            errOut = L"Timed out waiting for required modules";
            return PollStatus::Failed;
        }

        const ULONGLONG remaining = waitTimeoutMs - elapsed;
        const DWORD sliceMs = static_cast<DWORD>(
            remaining < kModulePollIntervalMs ? remaining : kModulePollIntervalMs);
        const DWORD waitRes = WaitForSingleObject(process, sliceMs);
        if (waitRes == WAIT_OBJECT_0) {
            errOut = L"Target process exited before required modules loaded";
            return PollStatus::Failed;
        }
        if (waitRes == WAIT_FAILED) {
            errOut = FormatWinError(L"WaitForSingleObject failed", GetLastError());
            return PollStatus::Failed;
        }
    }
}

bool InjectDll(HANDLE process, const std::filesystem::path& dllPath, std::wstring& errOut) {
    if (IsInjectedMutexPresent()) {
        return true;
    }

    std::error_code ec;
    std::filesystem::path absPath = std::filesystem::absolute(dllPath, ec);
    if (ec || absPath.empty()) {
        absPath = dllPath;
    }

    const std::wstring& pathStr = absPath.native();
    const size_t byteSize = (pathStr.size() + 1) * sizeof(wchar_t);

    const HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    const FARPROC loadLibraryAddr = k32 ? GetProcAddress(k32, "LoadLibraryW") : nullptr;
    if (loadLibraryAddr == nullptr) {
        errOut = FormatWinError(L"Failed to resolve LoadLibraryW", GetLastError());
        return false;
    }

    RemoteMemory remoteBuf{
        process,
        VirtualAllocEx(process, nullptr, byteSize, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE),
    };
    if (remoteBuf.ptr == nullptr) {
        errOut = FormatWinError(L"VirtualAllocEx failed", GetLastError());
        return false;
    }

    if (!WriteProcessMemory(process, remoteBuf.ptr, pathStr.c_str(), byteSize, nullptr)) {
        errOut = FormatWinError(L"WriteProcessMemory failed", GetLastError());
        return false;
    }

    const UniqueHandle remoteThread(CreateRemoteThread(
        process,
        nullptr,
        0,
        reinterpret_cast<LPTHREAD_START_ROUTINE>(loadLibraryAddr),
        remoteBuf.ptr,
        0,
        nullptr));
    if (!remoteThread) {
        errOut = FormatWinError(L"CreateRemoteThread failed", GetLastError());
        return false;
    }

    const DWORD waitRes = WaitForSingleObject(remoteThread.h, INFINITE);
    if (waitRes != WAIT_OBJECT_0) {
        errOut = FormatWinError(L"Waiting on remote LoadLibraryW thread failed", GetLastError());
        return false;
    }

    DWORD threadExit = 0;
    if (GetExitCodeThread(remoteThread.h, &threadExit) && threadExit == 0) {
        errOut = L"Remote LoadLibraryW returned NULL for " + pathStr;
        return false;
    }

    return true;
}

void TryInjectWhenReady(HANDLE process,
                        DWORD pid,
                        const std::filesystem::path& dllPath,
                        const std::vector<std::wstring>& requiredModules,
                        DWORD waitTimeoutMs,
                        std::wstring& errOut) {
    if (IsInjectedMutexPresent()) {
        return;
    }

    std::error_code ec;
    if (!std::filesystem::exists(dllPath, ec)) {
        errOut = L"Mod DLL not found: " + dllPath.wstring();
        return;
    }

    if (!IsTargetArchCompatible(process, errOut)) {
        return;
    }

    if (WaitForRequiredModules(process, pid, requiredModules, waitTimeoutMs, errOut) != PollStatus::Ready) {
        return;
    }

    InjectDll(process, dllPath, errOut);
}

} // namespace

namespace Boot {

std::wstring QuoteArg(std::wstring_view arg) {
    if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring_view::npos) {
        return std::wstring(arg);
    }

    std::wstring out;
    out.reserve(arg.size() + 2);
    out.push_back(L'"');

    for (auto it = arg.begin(); it != arg.end(); ++it) {
        size_t numBackslashes = 0;
        while (it != arg.end() && *it == L'\\') {
            ++numBackslashes;
            ++it;
        }

        if (it == arg.end()) {
            out.append(numBackslashes * 2, L'\\');
            break;
        }

        if (*it == L'"') {
            out.append(numBackslashes * 2 + 1, L'\\');
            out.push_back(L'"');
        } else {
            out.append(numBackslashes, L'\\');
            out.push_back(*it);
        }
    }

    out.push_back(L'"');
    return out;
}

std::wstring BuildTargetCommandLine(const std::vector<std::wstring>& args) {
    if (args.empty()) {
        return {};
    }

    std::wstring cmd;
    for (size_t i = 0; i < args.size(); ++i) {
        if (i > 0) {
            cmd.push_back(L' ');
        }
        cmd.append(QuoteArg(args[i]));
    }
    return cmd;
}

LaunchResult RunWrapped(const std::vector<std::wstring>& targetArgs,
                        const std::filesystem::path& dllPath,
                        const std::vector<std::wstring>& requiredModules,
                        DWORD waitTimeoutMs) {
    LaunchResult result;
    if (targetArgs.empty() || targetArgs[0].empty()) {
        result.error = L"Missing target executable";
        return result;
    }

    std::wstring cmdLine = BuildTargetCommandLine(targetArgs);
    std::vector<wchar_t> mutableCmd(cmdLine.begin(), cmdLine.end());
    mutableCmd.push_back(L'\0');

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};

    if (!CreateProcessW(
            nullptr,
            mutableCmd.data(),
            nullptr,
            nullptr,
            FALSE,
            0,
            nullptr,
            nullptr,
            &si,
            &pi)) {
        result.error = FormatWinError(L"CreateProcessW failed", GetLastError());
        return result;
    }

    UniqueHandle hProcess(pi.hProcess);
    UniqueHandle hThread(pi.hThread);
    hThread.reset();

    result.started = true;

    if (!dllPath.empty()) {
        TryInjectWhenReady(
            hProcess.h,
            pi.dwProcessId,
            dllPath,
            requiredModules,
            waitTimeoutMs,
            result.error);
    }

    WaitForSingleObject(hProcess.h, INFINITE);

    DWORD exitCode = 1;
    if (GetExitCodeProcess(hProcess.h, &exitCode)) {
        result.exitCode = exitCode;
    } else if (result.error.empty()) {
        result.error = FormatWinError(L"GetExitCodeProcess failed", GetLastError());
    }

    return result;
}

} // namespace Boot
