#pragma once

// Cross-platform abstraction layer.
// POSIX implementation: src/platform_unix.cpp
// Windows implementation: src/platform_win.cpp (selected by CMake, see
// FMTRANS_PLATFORM_WIN). The public header never includes OS headers.

#include <cstdint>
#include <filesystem>
#include <string>
#include <system_error>

// CMake sets this PUBLIC on the platform object target; fall back to the
// compiler-provided _WIN32 for IDE builds outside CMake.
#ifndef FMTRANS_PLATFORM_WIN
#  if defined(_WIN32)
#    define FMTRANS_PLATFORM_WIN 1
#  else
#    define FMTRANS_PLATFORM_WIN 0
#  endif
#endif

#ifdef _WIN32
using pid_t = int;
#else
#include <sys/types.h>
#endif

namespace fmtrans::platform {

// Socket type. On POSIX this is an int fd; on Windows a SOCKET handle
// (64-bit UINT_PTR on Win64) — hence intptr_t, never int.
using SocketHandle = intptr_t;
constexpr SocketHandle kInvalidSocket = -1;

// ---------- Socket operations ----------

int lastSocketError();
int wouldBlockError();
SocketHandle createSocket();
bool closeSocket(SocketHandle fd);
bool setSocketTimeouts(SocketHandle fd, int timeoutMs);
bool setSocketNonBlocking(SocketHandle fd, bool nonBlocking);
std::string socketErrorString(int err);

// ---------- Process operations ----------

bool processExists(pid_t pid);
std::string processCmdline(pid_t pid);

// ---------- File operations ----------

bool fileExists(const std::string& path);
bool createDirectories(const std::string& path);
bool setFilePermissions(const std::string& path, int mode);

}  // namespace fmtrans::platform
