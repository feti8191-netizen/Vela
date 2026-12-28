#pragma once
// ---------------------------------------------------------------------------
// platform.hpp — the one guarded home for OS differences.
//
// Everything Windows-specific that is *generic* (sockets startup,
// LoadLibrary, path spelling, process limits) lives here behind
// #ifdef _WIN32, with a POSIX spelling of the same call beside it,
// so call sites read as one program instead of two. Feature code
// that is already platform-shaped stays where it is: the FFI
// loader/dispatcher in src/ffi.hpp (LoadLibraryA/GetProcAddress +
// the Windows x64 assembly dispatcher) and the OpenCL loader in
// src/tensor.hpp (dlopen today; a Windows build answers honestly
// that the GPU backend is not there yet rather than faking it).
//
// Honesty rules for this header:
//   * No silent emulation. fork() has no Windows equivalent, so
//     forkProcess() on Windows fails with a named error saying so
//     and pointing at run()/CreateProcess-style process APIs or
//     WSL — it never pretends a child exists.
//   * Errors carry the OS message (FormatMessageA on Windows,
//     strerror/dlerror on POSIX), never a bare code alone.
//   * Path helpers understand drive letters, UNC prefixes and
//     both separators on Windows; on POSIX a backslash is an
//     ordinary filename character and is left alone.
//
// This header is self-contained (it includes what it uses) and
// every function is inline, so including it from src/common.hpp
// costs nothing on either platform. It is compile-guarded, not
// compile-proven: native Windows remains ROADMAP item 11 until
// the mingw CI job (.github/workflows/ci.yml) runs green.
// ---------------------------------------------------------------------------

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601 // Windows 7: inet_pton, GetFinalPathNameByHandle
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <direct.h>
#include <io.h>
#include <process.h>
#else
#include <cerrno>
#include <cstdio>
#include <dlfcn.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif
#endif

namespace vela_platform {

// --- compile-time facts -----------------------------------------------------
#if defined(_WIN32)
inline constexpr bool kIsWindows = true;
inline constexpr bool kForkSupported = false; // no fork on native Windows
inline constexpr bool kSocketsNeedInit = true; // WSAStartup before socket()
inline constexpr char kPathSeparator = '\\';
inline constexpr char kPathListSeparator = ';';
inline constexpr const char* kExeSuffix = ".exe";
#else
inline constexpr bool kIsWindows = false;
inline constexpr bool kForkSupported = true;
inline constexpr bool kSocketsNeedInit = false;
inline constexpr char kPathSeparator = '/';
inline constexpr char kPathListSeparator = ':';
inline constexpr const char* kExeSuffix = "";
#endif
inline constexpr bool kDynamicLoadingSupported = true; // dlopen / LoadLibrary

// --- OS error text ----------------------------------------------------------
// One spelling for "what did the OS just say": FormatMessageA for
// Win32/Winsock codes, strerror for errno. Trailing CRLF is trimmed.
inline std::string osErrorText(long long code) {
#if defined(_WIN32)
    char* buf = nullptr;
    DWORD n = FormatMessageA(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
            FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, static_cast<DWORD>(code),
        MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
        reinterpret_cast<char*>(&buf), 0, nullptr);
    std::string out = (n && buf) ? std::string(buf, n)
                                 : "Windows error " + std::to_string(code);
    if (buf) LocalFree(buf);
    while (!out.empty() &&
           (out.back() == '\n' || out.back() == '\r' || out.back() == ' '))
        out.pop_back();
    return out + " (Windows error " + std::to_string(code) + ")";
#else
    const char* text = std::strerror(static_cast<int>(code));
    return std::string(text ? text : "unknown error") + " (errno " +
           std::to_string(code) + ")";
#endif
}
inline std::string lastOsErrorText() {
#if defined(_WIN32)
    return osErrorText(static_cast<long long>(GetLastError()));
#else
    return osErrorText(static_cast<long long>(errno));
#endif
}

// --- paths ------------------------------------------------------------------
// Windows accepts '/' and '\\' interchangeably and has drive/UNC
// roots; POSIX has one separator and one root. These helpers are
// pure string work (no filesystem access) except canonicalPath /
// absolutePath / tempDir, which report failure instead of guessing.
inline bool isPathSeparator(char c) {
#if defined(_WIN32)
    return c == '/' || c == '\\';
#else
    return c == '/';
#endif
}
inline bool isAbsolutePath(const std::string& path) {
    if (path.empty()) return false;
#if defined(_WIN32)
    if (isPathSeparator(path[0])) return true; // \foo, /foo, \\server\share
    // Drive-absolute is C:\ or C:/ ; bare C:foo is drive-relative
    // (relative to that drive's current directory), not absolute.
    return path.size() >= 3 &&
           ((path[0] >= 'A' && path[0] <= 'Z') ||
            (path[0] >= 'a' && path[0] <= 'z')) &&
           path[1] == ':' && isPathSeparator(path[2]);
#else
    return path[0] == '/';
#endif
}
// Rewrite separators to the native spelling (Windows: '/' -> '\\').
// POSIX paths pass through untouched: '\\' is a legal name byte.
inline std::string nativeSeparators(std::string path) {
#if defined(_WIN32)
    for (char& c : path)
        if (c == '/') c = '\\';
#endif
    return path;
}
// Join without doubling or dropping the separator. An absolute
// right side replaces the left, matching std::filesystem.
inline std::string joinPath(const std::string& left,
                            const std::string& right) {
    if (right.empty()) return left;
    if (left.empty() || isAbsolutePath(right)) return right;
    if (isPathSeparator(left.back())) return left + right;
    return left + kPathSeparator + right;
}
// Parent directory as written, or "" when there is none. The root
// of "C:\\file" is "C:\\" and of "/file" is "/", never "".
inline std::string parentPath(const std::string& path) {
    size_t end = path.size();
    while (end > 1 && isPathSeparator(path[end - 1])) end--; // trailing seps
    size_t at = std::string::npos;
    for (size_t i = 0; i < end; i++)
        if (isPathSeparator(path[i])) at = i;
    if (at == std::string::npos) {
#if defined(_WIN32)
        if (end >= 2 && path[1] == ':') return path.substr(0, 2); // C:file
#endif
        return "";
    }
    if (at == 0) return path.substr(0, 1); // "/file" -> "/"
#if defined(_WIN32)
    if (at == 2 && path[1] == ':') return path.substr(0, 3); // C:\file
#endif
    return path.substr(0, at);
}
inline std::string fileName(const std::string& path) {
    size_t end = path.size();
    while (end > 1 && isPathSeparator(path[end - 1])) end--;
    size_t at = std::string::npos;
    for (size_t i = 0; i < end; i++)
        if (isPathSeparator(path[i])) at = i;
    if (at == std::string::npos) return path.substr(0, end);
    return path.substr(at + 1, end - at - 1);
}
// Split a PATH-style list. Empty entries are dropped: on POSIX an
// empty entry means "current directory", which is a footgun to
// inherit silently, so callers that want it must add "." themselves.
inline std::vector<std::string> splitPathList(const std::string& list) {
    std::vector<std::string> out;
    size_t start = 0;
    while (start <= list.size()) {
        size_t at = list.find(kPathListSeparator, start);
        std::string part = list.substr(
            start, at == std::string::npos ? std::string::npos : at - start);
        if (!part.empty()) out.push_back(part);
        if (at == std::string::npos) break;
        start = at + 1;
    }
    return out;
}
// "vela" -> "vela.exe" on Windows, unchanged elsewhere; a name
// that already carries the suffix is left alone.
inline std::string exeName(const std::string& name) {
#if defined(_WIN32)
    if (name.size() >= 4 &&
        (name.compare(name.size() - 4, 4, ".exe") == 0 ||
         name.compare(name.size() - 4, 4, ".EXE") == 0))
        return name;
    return name + kExeSuffix;
#else
    return name;
#endif
}
// Bare library name -> the file the loader looks for. A name that
// already looks like a path or carries a suffix passes through.
// (src/ffi.hpp keeps its own candidate list for borrow, including
// the ucrtbase/msvcrt spelling of the C library on Windows.)
inline std::string libraryFileName(const std::string& base) {
    if (base.find('/') != std::string::npos ||
        base.find('\\') != std::string::npos ||
        base.find(".so") != std::string::npos ||
        base.find(".dylib") != std::string::npos ||
        base.find(".dll") != std::string::npos)
        return base;
#if defined(_WIN32)
    return base + ".dll";
#elif defined(__APPLE__)
    return (base.rfind("lib", 0) == 0 ? base : "lib" + base) + ".dylib";
#else
    return (base.rfind("lib", 0) == 0 ? base : "lib" + base) + ".so";
#endif
}
// Resolve "."/".."/symlinks. Fails (returns false, sets error)
// when the path does not exist — std::filesystem::canonical has
// the same contract on both platforms, unlike realpath spellings.
inline bool canonicalPath(const std::string& path, std::string& out,
                          std::string& error) {
    std::error_code ec;
    std::filesystem::path resolved = std::filesystem::canonical(path, ec);
    if (ec) {
        error = "cannot resolve '" + path + "': " + ec.message();
        return false;
    }
    out = resolved.string();
    return true;
}
inline bool absolutePath(const std::string& path, std::string& out,
                         std::string& error) {
    std::error_code ec;
    std::filesystem::path resolved = std::filesystem::absolute(path, ec);
    if (ec) {
        error = "cannot make '" + path + "' absolute: " + ec.message();
        return false;
    }
    out = resolved.string();
    return true;
}
inline bool tempDir(std::string& out, std::string& error) {
    std::error_code ec;
    std::filesystem::path dir = std::filesystem::temp_directory_path(ec);
    if (ec) {
        error = "cannot find a temporary directory: " + ec.message();
        return false;
    }
    out = dir.string();
    return true;
}

// --- environment ------------------------------------------------------------
inline bool getEnv(const std::string& name, std::string& out) {
    const char* value = std::getenv(name.c_str());
    if (!value) return false;
    out = value;
    return true;
}
inline std::string homeDir() {
    std::string home;
#if defined(_WIN32)
    if (getEnv("USERPROFILE", home) && !home.empty()) return home;
    std::string drive, rest;
    if (getEnv("HOMEDRIVE", drive) && getEnv("HOMEPATH", rest))
        return drive + rest;
    return "";
#else
    return getEnv("HOME", home) ? home : "";
#endif
}
inline bool setEnv(const std::string& name, const std::string& value) {
#if defined(_WIN32)
    return _putenv_s(name.c_str(), value.c_str()) == 0;
#else
    return ::setenv(name.c_str(), value.c_str(), 1) == 0;
#endif
}
inline bool unsetEnv(const std::string& name) {
#if defined(_WIN32)
    return _putenv_s(name.c_str(), "") == 0; // empty value removes it
#else
    return ::unsetenv(name.c_str()) == 0;
#endif
}

// --- process identity / terminal / time -------------------------------------
inline long long currentPid() {
#if defined(_WIN32)
    return static_cast<long long>(_getpid());
#else
    return static_cast<long long>(::getpid());
#endif
}
inline bool isTerminal(int fd) {
#if defined(_WIN32)
    return _isatty(fd) != 0;
#else
    return ::isatty(fd) != 0;
#endif
}
inline void sleepMs(long long ms) {
    if (ms <= 0) return;
#if defined(_WIN32)
    Sleep(static_cast<DWORD>(ms));
#else
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
#endif
}
// Quote one argument for the platform shell: POSIX single quotes,
// Windows CommandLineToArgvW rules (backslash runs double before
// a quote or the closing quote). For building a command line to
// hand to run()/CreateProcess, not a security boundary by itself.
inline std::string quoteForShell(const std::string& arg) {
#if defined(_WIN32)
    if (!arg.empty() &&
        arg.find_first_of(" \t\n\v\"") == std::string::npos)
        return arg;
    std::string out = "\"";
    size_t backslashes = 0;
    for (char c : arg) {
        if (c == '\\') {
            backslashes++;
            continue;
        }
        if (c == '"') {
            out.append(backslashes * 2 + 1, '\\');
            out += '"';
        } else {
            out.append(backslashes, '\\');
            out += c;
        }
        backslashes = 0;
    }
    out.append(backslashes * 2, '\\');
    out += '"';
    return out;
#else
    std::string out = "'";
    for (char c : arg) {
        if (c == '\'')
            out += "'\\''";
        else
            out += c;
    }
    return out + "'";
#endif
}
// The running executable's own path, for finding std/ beside it.
// Windows: GetModuleFileNameA. Linux: /proc/self/exe. macOS:
// _NSGetExecutablePath. Anywhere else: an honest false.
inline bool executablePath(std::string& out, std::string& error) {
#if defined(_WIN32)
    std::vector<char> buf(1024);
    for (;;) {
        DWORD n = GetModuleFileNameA(nullptr, buf.data(),
                                     static_cast<DWORD>(buf.size()));
        if (n == 0) {
            error = "cannot find the executable path: " + lastOsErrorText();
            return false;
        }
        if (n < buf.size()) {
            out.assign(buf.data(), n);
            return true;
        }
        buf.resize(buf.size() * 2); // ERROR_INSUFFICIENT_BUFFER: grow
    }
#elif defined(__linux__)
    std::vector<char> buf(1024);
    for (;;) {
        ssize_t n = ::readlink("/proc/self/exe", buf.data(), buf.size());
        if (n < 0) {
            error = "cannot find the executable path: " + lastOsErrorText();
            return false;
        }
        if (static_cast<size_t>(n) < buf.size()) {
            out.assign(buf.data(), static_cast<size_t>(n));
            return true;
        }
        buf.resize(buf.size() * 2);
    }
#elif defined(__APPLE__)
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::vector<char> buf(size ? size : 1024);
    if (_NSGetExecutablePath(buf.data(), &size) != 0) {
        error = "cannot find the executable path on this macOS";
        return false;
    }
    out = buf.data();
    return true;
#else
    error = "finding the executable path is not supported on this platform";
    return false;
#endif
}

// --- fork / wait: POSIX only, honest refusal on Windows ---------------------
struct ForkResult {
    bool ok = false;
    bool isChild = false;
    long long pid = -1; // child pid in the parent, 0 in the child
    std::string error;
};
inline ForkResult forkProcess() {
    ForkResult result;
#if defined(_WIN32)
    result.error =
        "fork() is not available on native Windows — there is no "
        "copy of this process to continue from; start a new process "
        "instead (run(...) / CreateProcess) or use WSL for POSIX "
        "process behaviour";
    return result;
#else
    pid_t pid = ::fork();
    if (pid < 0) {
        result.error = "fork failed: " + lastOsErrorText();
        return result;
    }
    result.ok = true;
    result.isChild = pid == 0;
    result.pid = static_cast<long long>(pid);
    return result;
#endif
}
struct WaitResult {
    bool ok = false;
    int exitCode = -1;   // valid when ok and not signalled
    bool signalled = false;
    int signalNumber = 0;
    std::string error;
};
// Reap one forked child. On Windows there are no fork children to
// reap — a started process is waited on through its HANDLE, which
// is a different API and a different type, so this refuses by name
// instead of accepting a pid it cannot honour.
inline WaitResult waitChild(long long pid) {
    WaitResult result;
#if defined(_WIN32)
    (void)pid;
    result.error =
        "waiting on a forked child is not available on native "
        "Windows — processes there are waited on through their "
        "process handle (WaitForSingleObject), not a pid; use "
        "run(...) for a child whose output and status you need, "
        "or WSL for POSIX process behaviour";
    return result;
#else
    int status = 0;
    pid_t got;
    do {
        got = ::waitpid(static_cast<pid_t>(pid), &status, 0);
    } while (got < 0 && errno == EINTR);
    if (got < 0) {
        result.error = "waitpid failed: " + lastOsErrorText();
        return result;
    }
    result.ok = true;
    if (WIFEXITED(status)) {
        result.exitCode = WEXITSTATUS(status);
    } else if (WIFSIGNALED(status)) {
        result.signalled = true;
        result.signalNumber = WTERMSIG(status);
        result.exitCode = 128 + result.signalNumber; // shell convention
    }
    return result;
#endif
}

// --- dynamic loading: dlopen <-> LoadLibrary --------------------------------
// One spelling for both loaders. The caller owns the handle;
// closeLibrary unloads it (borrowed FFI functions in src/ffi.hpp
// deliberately never unload — see the note there).
using Library = void*;
inline Library loadLibrary(const std::string& name, std::string& error) {
#if defined(_WIN32)
    HMODULE lib = LoadLibraryA(name.c_str());
    if (!lib) {
        error = "cannot load library '" + name + "': " + lastOsErrorText();
        return nullptr;
    }
    return reinterpret_cast<Library>(lib);
#else
    dlerror(); // clear any stale error
    void* lib = dlopen(name.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!lib) {
        const char* text = dlerror();
        error = "cannot load library '" + name + "': " +
                (text ? text : "unknown dlopen error");
        return nullptr;
    }
    return lib;
#endif
}
inline void* findSymbol(Library lib, const std::string& name,
                        std::string& error) {
    if (!lib) {
        error = "cannot look up '" + name + "' in a library that did not load";
        return nullptr;
    }
#if defined(_WIN32)
    FARPROC sym = GetProcAddress(reinterpret_cast<HMODULE>(lib), name.c_str());
    if (!sym) {
        error = "library has no symbol '" + name + "': " + lastOsErrorText();
        return nullptr;
    }
    return reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(sym));
#else
    dlerror(); // a symbol may legitimately be null; the error decides
    void* sym = dlsym(lib, name.c_str());
    const char* text = dlerror();
    if (text) {
        error = "library has no symbol '" + name + "': " + text;
        return nullptr;
    }
    return sym;
#endif
}
inline void closeLibrary(Library lib) {
    if (!lib) return;
#if defined(_WIN32)
    FreeLibrary(reinterpret_cast<HMODULE>(lib));
#else
    dlclose(lib);
#endif
}

// --- sockets ----------------------------------------------------------------
// Winsock needs WSAStartup before the first socket and its handles
// are not file descriptors; POSIX needs neither. ensureSockets-
// Started() is idempotent and thread-safe; on POSIX it is a no-op
// that always succeeds, so call sites need no #ifdef.
#if defined(_WIN32)
using Socket = SOCKET;
inline constexpr Socket kInvalidSocket = INVALID_SOCKET;
#else
using Socket = int;
inline constexpr Socket kInvalidSocket = -1;
#endif
inline bool ensureSocketsStarted(std::string& error) {
#if defined(_WIN32)
    static std::once_flag once;
    static std::string startupError;
    std::call_once(once, [] {
        WSADATA data;
        int rc = WSAStartup(MAKEWORD(2, 2), &data);
        if (rc != 0)
            startupError = "Winsock startup failed: " + osErrorText(rc);
        else if (LOBYTE(data.wVersion) != 2 || HIBYTE(data.wVersion) != 2)
            startupError = "Winsock 2.2 is not available on this Windows";
    });
    error = startupError;
    return startupError.empty();
#else
    error.clear();
    return true;
#endif
}
inline long long socketErrorCode() {
#if defined(_WIN32)
    return static_cast<long long>(WSAGetLastError());
#else
    return static_cast<long long>(errno);
#endif
}
inline std::string socketErrorText() { return osErrorText(socketErrorCode()); }
// "Try again" spellings differ; EINPROGRESS is the connect-in-
// progress case on both, under different names.
inline bool socketWouldBlock(long long code) {
#if defined(_WIN32)
    return code == WSAEWOULDBLOCK || code == WSAEINPROGRESS;
#else
    return code == EAGAIN || code == EWOULDBLOCK || code == EINPROGRESS;
#endif
}
inline bool closeSocket(Socket sock) {
    if (sock == kInvalidSocket) return true;
#if defined(_WIN32)
    return closesocket(sock) == 0;
#else
    return ::close(sock) == 0;
#endif
}
inline bool shutdownSocket(Socket sock) {
    if (sock == kInvalidSocket) return true;
#if defined(_WIN32)
    return ::shutdown(sock, SD_BOTH) == 0;
#else
    return ::shutdown(sock, SHUT_RDWR) == 0;
#endif
}
inline bool setSocketNonBlocking(Socket sock, bool nonBlocking,
                                 std::string& error) {
#if defined(_WIN32)
    u_long mode = nonBlocking ? 1 : 0;
    if (ioctlsocket(sock, FIONBIO, &mode) != 0) {
        error = "cannot set socket blocking mode: " + socketErrorText();
        return false;
    }
    return true;
#else
    int flags = ::fcntl(sock, F_GETFL, 0);
    if (flags < 0) {
        error = "cannot read socket flags: " + lastOsErrorText();
        return false;
    }
    int wanted = nonBlocking ? (flags | O_NONBLOCK) : (flags & ~O_NONBLOCK);
    if (wanted != flags && ::fcntl(sock, F_SETFL, wanted) < 0) {
        error = "cannot set socket blocking mode: " + lastOsErrorText();
        return false;
    }
    return true;
#endif
}

} // namespace vela_platform
