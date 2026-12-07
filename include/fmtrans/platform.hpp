#pragma once

// Cross-platform abstraction layer.
// Linux/Android implementation: src/platform_unix.cpp — it relies on /proc
// and MSG_NOSIGNAL, so other POSIX systems are not supported.
// Windows implementation: src/platform_win.cpp (selected by CMake).
// The only OS header this file needs is <sys/types.h> for pid_t; on Windows
// pid_t is faked with a plain int typedef.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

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
// Bounds only the send side (SO_SNDTIMEO); recv timeouts stay untouched.
bool setSendTimeout(SocketHandle fd, int timeoutMs);
bool shutdown(SocketHandle fd);
bool close(SocketHandle fd);

// ---------- Process operations ----------

// What spawnDaemon observed while waiting for readiness.
struct SpawnResult {
  pid_t pid = -1;
  bool ready = false;
  std::string output;
};

// Spawns `exe` with `args` detached from the terminal (own session on
// POSIX, DETACHED_PROCESS on Windows). stdin/stderr go to /dev/null;
// stdout is a pipe that the parent reads until it sees a line containing
// `readyMarker` (then closes it) or the child exits / the timeout hits.
// An empty `readyMarker` skips the wait entirely — only valid when the
// child never writes to stdout. `ready` reports whether the marker appeared
// in time and `output` holds everything captured (for error messages).
// Returns the child pid (<= 0 on spawn failure).
SpawnResult spawnDaemon(const std::string& exe,
                        const std::vector<std::string>& args,
                        const std::string& readyMarker,
                        int readyTimeoutMs);

// Terminates the process and reaps it (POSIX: SIGTERM + waitpid).
void stop(pid_t pid);

bool processExists(pid_t pid);
std::string processCmdline(pid_t pid);

// Absolute path of `name` sitting next to the current executable
// (e.g. fmtransd next to fmtrans). Falls back to plain `name` (PATH
// lookup) when the executable location cannot be determined.
std::string siblingExecutable(const std::string& name);

bool setEnv(const std::string& key, const std::string& value);
std::string getEnv(const std::string& key);

// Creates a fresh temporary directory and returns its path.
std::string makeTempDir();

// Binds an ephemeral loopback port, closes it, returns the number.
uint16_t freePort();

// Creates a connected pair of stream sockets (POSIX: socketpair;
// Windows: loopback TCP pair). Returns false on failure.
bool createSocketPair(SocketHandle& first, SocketHandle& second);

// ---------- File operations ----------

// On Windows permission bits are not applicable: no-op, returns true.
bool setFilePermissions(const std::string& path, int mode);

// Errors are returned as a short description ("", "not a file", "cannot open
// file", ...) so callers can add their own context (e.g. the user-facing
// relative path).
// Streams the file at `path` through `writer`. Returns an empty string on
// success, otherwise a short error description.
std::string readFileStream(const std::string& path, const ByteWriter& writer);
// Streams `reader` into `path`, creating parent directories as needed.
std::string writeFile(const std::string& path, const ByteReader& reader);

}  // namespace fmtrans::platform
