#pragma once

// Cross-platform abstraction layer.
// POSIX implementation: src/platform_unix.cpp
// Windows implementation: src/platform_win.cpp (selected by CMake).
// The public header never includes OS headers.

#include <cstddef>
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

// Blocking socket syscalls (connect/listen/accept/send/recv/timeouts) live
// here; net.cpp keeps only protocol logic.

enum class AcceptResult {
  kAccepted,  // a connection was accepted; out/peer are filled
  kRetry,     // transient failure (would-block / timeout / interrupted)
  kFatal,     // listener is unusable; stop accepting
};

// Creates and connects a new socket; kInvalidSocket on failure.
SocketHandle connectTo(const std::string& host, uint16_t port, int timeoutMs);
// Creates, binds and listens on host:port (empty host = any address).
SocketHandle listen(const std::string& host, uint16_t port);
// Accepts one connection. On kAccepted fills `out` and the peer address.
AcceptResult accept(SocketHandle listenFd, SocketHandle& out,
                    std::string& peer);

// Sends the whole buffer (loops, retries on EINTR).
bool sendAll(SocketHandle fd, const Bytes& data);
// Appends up to maxBytes; false on EOF or error.
bool recvSome(SocketHandle fd, Bytes& out, size_t maxBytes);

bool setTimeouts(SocketHandle fd, int timeoutMs);
bool shutdown(SocketHandle fd);
bool close(SocketHandle fd);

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
