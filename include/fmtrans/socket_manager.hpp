#pragma once

// Socket abstraction: interface + compile-time factory.
// POSIX implementation: src/platform_unix.cpp (PosixSocketManager)
// Windows implementation: src/platform_win.cpp (WinSocketManager)
// The header never includes OS headers (winsock2.h etc.).

#include <cstddef>
#include <cstdint>
#include <string>

#include "fmtrans/bytes.hpp"
#include "fmtrans/platform.hpp"

namespace fmtrans::platform {

// All blocking socket syscalls (connect/listen/accept/send/recv/timeouts)
// live behind this interface; net.cpp keeps only protocol logic.
class ISocketManager {
 public:
  enum class AcceptResult {
    kAccepted,  // a connection was accepted; out/peer are filled
    kRetry,     // transient failure (would-block / timeout / interrupted)
    kFatal,     // listener is unusable; stop accepting
  };

  virtual ~ISocketManager() = default;

  // Creates and connects a new socket; kInvalidSocket on failure.
  virtual SocketHandle connectTo(const std::string& host, uint16_t port,
                                 int timeoutMs) = 0;
  // Creates, binds and listens on host:port (empty host = any address).
  virtual SocketHandle listen(const std::string& host, uint16_t port) = 0;
  // Accepts one connection. On kAccepted fills `out` and the peer address.
  virtual AcceptResult accept(SocketHandle listenFd, SocketHandle& out,
                              std::string& peer) = 0;

  // Sends the whole buffer (loops, retries on EINTR).
  virtual bool sendAll(SocketHandle fd, const Bytes& data) = 0;
  // Appends up to maxBytes; false on EOF or error.
  virtual bool recvSome(SocketHandle fd, Bytes& out, size_t maxBytes) = 0;

  virtual bool setTimeouts(SocketHandle fd, int timeoutMs) = 0;
  virtual bool shutdown(SocketHandle fd) = 0;
  virtual bool close(SocketHandle fd) = 0;
};

// Compile-time selection: getSocketManager() calls
// getSocketManagerImpl<kIsWin>() where kIsWin comes from FMTRANS_PLATFORM_WIN
// (CMake PUBLIC definition with a _WIN32 fallback in platform.hpp). Both
// specializations are declared here and defined in exactly one of the
// platform_*.cpp files — a constant/file mismatch is a link error, never a
// silent wrong implementation.
class SocketManagerFactory {
 public:
  static ISocketManager& getSocketManager();

 private:
  template <bool kIsWin>
  static ISocketManager& getSocketManagerImpl();
};

// Namespace-scope explicit specializations (in-class ones are ill-formed
// C++); declared before the inline getSocketManager() for the same reason
// as in file_manager.hpp.
template <>
ISocketManager& SocketManagerFactory::getSocketManagerImpl<false>();
template <>
ISocketManager& SocketManagerFactory::getSocketManagerImpl<true>();

inline ISocketManager& SocketManagerFactory::getSocketManager() {
  return getSocketManagerImpl<FMTRANS_PLATFORM_WIN != 0>();
}

}  // namespace fmtrans::platform
