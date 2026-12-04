#pragma once

// Process/test-facility abstraction: interface + compile-time factory.
// POSIX implementation: src/platform_unix.cpp (PosixProcessManager)
// Windows implementation: src/platform_win.cpp (WinProcessManager)
// The header never includes OS headers.

#include <cstdint>
#include <string>
#include <vector>

#include "fmtrans/bytes.hpp"
#include "fmtrans/platform.hpp"

namespace fmtrans::platform {

// Everything that needs OS process/socket-facility calls: spawning the
// background daemon, signalling it, inspecting it, plus helpers used by
// the CLI and the test suites (temp dirs, free ports, socket pairs).
class IProcessManager {
 public:
  virtual ~IProcessManager() = default;

  // Spawns `exe` with `args` detached from the terminal (own session on
  // POSIX, DETACHED_PROCESS on Windows). stdin/stderr go to /dev/null;
  // stdout is a pipe that the parent reads until it sees a line containing
  // `readyMarker` (then closes it) or the child exits / the timeout hits.
  // An empty `readyMarker` skips the wait entirely — only valid when the
  // child never writes to stdout. Returns the child pid (<= 0 on spawn
  // failure); `ready` reports whether the marker appeared in time and
  // `output` holds everything captured (for error messages).
  struct SpawnResult {
    pid_t pid = -1;
    bool ready = false;
    std::string output;
  };
  virtual SpawnResult spawnDaemon(const std::string& exe,
                                  const std::vector<std::string>& args,
                                  const std::string& readyMarker,
                                  int readyTimeoutMs) = 0;

  // Terminates the process and reaps it (POSIX: SIGTERM + waitpid).
  virtual void stop(pid_t pid) = 0;

  virtual bool processExists(pid_t pid) = 0;
  virtual std::string processCmdline(pid_t pid) = 0;

  // Absolute path of `name` sitting next to the current executable
  // (e.g. fmtransd next to fmtrans). Falls back to plain `name` (PATH
  // lookup) when the executable location cannot be determined.
  virtual std::string siblingExecutable(const std::string& name) = 0;

  virtual bool setEnv(const std::string& key, const std::string& value) = 0;
  virtual std::string getEnv(const std::string& key) = 0;

  // Creates a fresh temporary directory and returns its path.
  virtual std::string makeTempDir() = 0;

  // Binds an ephemeral loopback port, closes it, returns the number.
  virtual uint16_t freePort() = 0;

  // Creates a connected pair of stream sockets (POSIX: socketpair;
  // Windows: loopback TCP pair). Returns false on failure.
  virtual bool createSocketPair(SocketHandle& first,
                                SocketHandle& second) = 0;
};

// Compile-time selection with the same link-guard pattern as
// FileManagerFactory/SocketManagerFactory: mismatch between
// FMTRANS_PLATFORM_WIN and the compiled platform_*.cpp is a link error.
class ProcessManagerFactory {
 public:
  static IProcessManager& getProcessManager();

 private:
  template <bool kIsWin>
  static IProcessManager& getProcessManagerImpl();
};

// Namespace-scope explicit specializations (in-class ones are ill-formed
// C++); declared before the inline getProcessManager() for the same reason
// as in file_manager.hpp.
template <>
IProcessManager& ProcessManagerFactory::getProcessManagerImpl<false>();
template <>
IProcessManager& ProcessManagerFactory::getProcessManagerImpl<true>();

inline IProcessManager& ProcessManagerFactory::getProcessManager() {
  return getProcessManagerImpl<FMTRANS_PLATFORM_WIN != 0>();
}

// Free facade so call sites that only inspect processes (main_cli.cpp)
// keep their form.
bool processExists(pid_t pid);
std::string processCmdline(pid_t pid);

}  // namespace fmtrans::platform
