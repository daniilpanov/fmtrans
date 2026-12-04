#pragma once

// Cross-platform abstraction layer.
// POSIX implementation: src/platform_unix.cpp
// Windows implementation: src/platform_win.cpp (selected by CMake).
// The public header never includes OS headers.

#include <cstdint>
#include <filesystem>
#include <string>
#include <system_error>

#include "fmtrans/bytes.hpp"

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

// Errors are returned as a short description ("", "not a file", "cannot open
// file", ...) so callers can add their own context (e.g. the user-facing
// relative path).
// On Windows permission bits are not applicable: no-op, returns true.
bool setFilePermissions(const std::string& path, int mode);

// Streams the file at `path` through `writer`. Returns an empty string on
// success, otherwise a short error description.
std::string readFileStream(const std::string& path, const ByteWriter& writer);
// Streams `reader` into `path`, creating parent directories as needed.
std::string writeFile(const std::string& path, const ByteReader& reader);

}  // namespace fmtrans::platform
