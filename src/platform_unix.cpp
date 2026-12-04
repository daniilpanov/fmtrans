#include "fmtrans/platform.hpp"

#include "fmtrans/file_manager.hpp"
#include "fmtrans/socket_manager.hpp"

#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <csignal>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <system_error>

namespace fmtrans::platform {
namespace {

class PosixFileManager final : public IFileManager {
 public:
  bool fileExists(const std::string& path) const override {
    std::error_code ec;
    return std::filesystem::exists(path, ec);
  }

  bool createDirectories(const std::string& path) const override {
    std::error_code ec;
    return std::filesystem::create_directories(path, ec);
  }

  bool setFilePermissions(const std::string& path, int mode) const override {
    return ::chmod(path.c_str(), mode) == 0;
  }

  std::string readFileStream(const std::string& path,
                             const ByteWriter& writer) const override {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) return "not a file";
    const int fd = ::open(path.c_str(), O_RDONLY);
    if (fd < 0) return "cannot open file";
    Bytes chunk;
    chunk.resize(65536);
    while (true) {
      chunk.resize(65536);
      const ssize_t got = ::read(fd, chunk.data(), 65536);
      if (got < 0) {
        ::close(fd);
        return "read error";
      }
      if (got == 0) break;
      chunk.resize(static_cast<size_t>(got));
      if (!writer(chunk)) {
        ::close(fd);
        return "stream write failed";
      }
    }
    ::close(fd);
    return "";
  }

  std::string writeFile(const std::string& path,
                        const ByteReader& reader) const override {
    std::error_code ec;
    const std::filesystem::path parent =
        std::filesystem::path(path).parent_path();
    if (!parent.empty()) std::filesystem::create_directories(parent, ec);
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return "cannot open file";
    Bytes chunk;
    chunk.resize(65536);
    while (true) {
      chunk.clear();
      const size_t got = reader(chunk, 65536);
      if (got == 0) break;
      chunk.resize(got);
      const ssize_t written = ::write(fd, chunk.data(), chunk.size());
      if (written < 0 || static_cast<size_t>(written) < chunk.size()) {
        ::close(fd);
        return "write failed";
      }
    }
    ::close(fd);
    return "";
  }
};

class PosixSocketManager final : public ISocketManager {
 public:
  SocketHandle connectTo(const std::string& host, uint16_t port,
                         int timeoutMs) override {
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* result = nullptr;
    const std::string portStr = std::to_string(port);
    if (::getaddrinfo(host.c_str(), portStr.c_str(), &hints, &result) != 0) {
      return kInvalidSocket;
    }
    SocketHandle connected = kInvalidSocket;
    for (addrinfo* it = result; it != nullptr; it = it->ai_next) {
      const int fd = ::socket(it->ai_family, it->ai_socktype, it->ai_protocol);
      if (fd < 0) continue;
      const int flags = ::fcntl(fd, F_GETFL, 0);
      ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
      bool ok = false;
      const int rc = ::connect(fd, it->ai_addr, it->ai_addrlen);
      if (rc == 0) {
        ok = true;
      } else if (errno == EINPROGRESS) {
        pollfd pfd{fd, POLLOUT, 0};
        if (::poll(&pfd, 1, timeoutMs) > 0) {
          int error = 0;
          socklen_t len = sizeof(error);
          ::getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &len);
          ok = error == 0;
        }
      }
      if (ok) {
        ::fcntl(fd, F_SETFL, flags);
        connected = fd;
        setTimeouts(connected, timeoutMs);
        break;
      }
      ::close(fd);
    }
    ::freeaddrinfo(result);
    return connected;
  }

  SocketHandle listen(const std::string& host, uint16_t port) override {
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_PASSIVE;
    addrinfo* result = nullptr;
    const std::string service = std::to_string(port);
    if (::getaddrinfo(host.empty() ? nullptr : host.c_str(), service.c_str(),
                      &hints, &result) != 0) {
      return kInvalidSocket;
    }
    SocketHandle listenFd = kInvalidSocket;
    for (addrinfo* it = result; it != nullptr; it = it->ai_next) {
      const int fd = ::socket(it->ai_family, it->ai_socktype, it->ai_protocol);
      if (fd < 0) continue;
      int yes = 1;
      ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
      if (::bind(fd, it->ai_addr, it->ai_addrlen) == 0 &&
          ::listen(fd, 128) == 0) {
        listenFd = fd;
        break;
      }
      ::close(fd);
    }
    ::freeaddrinfo(result);
    if (listenFd == kInvalidSocket) return kInvalidSocket;
    // Accept timeout: lets the serve loop periodically re-check stop_.
    setTimeouts(listenFd, 200);
    return listenFd;
  }

  AcceptResult accept(SocketHandle listenFd, SocketHandle& out,
                      std::string& peer) override {
    sockaddr_in address{};
    socklen_t len = sizeof(address);
    const int fd = ::accept(static_cast<int>(listenFd),
                            reinterpret_cast<sockaddr*>(&address), &len);
    if (fd < 0) {
      const int err = errno;
      if (err == EAGAIN || err == EWOULDBLOCK || err == EINTR) {
        return AcceptResult::kRetry;
      }
      return AcceptResult::kFatal;
    }
    char buffer[INET_ADDRSTRLEN] = {0};
    ::inet_ntop(AF_INET, &address.sin_addr, buffer, sizeof(buffer));
    out = fd;
    peer = buffer;
    return AcceptResult::kAccepted;
  }

  bool sendAll(SocketHandle fd, const Bytes& data) override {
    size_t done = 0;
    while (done < data.size()) {
      const ssize_t sent =
          ::send(static_cast<int>(fd),
                 reinterpret_cast<const char*>(data.data()) + done,
                 data.size() - done, MSG_NOSIGNAL);
      if (sent > 0) {
        done += static_cast<size_t>(sent);
      } else if (sent == 0 || errno != EINTR) {
        return false;
      }
    }
    return true;
  }

  bool recvSome(SocketHandle fd, Bytes& out, size_t maxBytes) override {
    std::vector<std::uint8_t> buffer(
        std::min(maxBytes, static_cast<size_t>(65536)));
    while (true) {
      const ssize_t got =
          ::recv(static_cast<int>(fd), reinterpret_cast<char*>(buffer.data()),
                 buffer.size(), MSG_NOSIGNAL);
      if (got > 0) {
        out.insert(out.end(), buffer.begin(), buffer.begin() + got);
        return true;
      }
      if (got < 0 && errno == EINTR) continue;
      return false;
    }
  }

  bool setTimeouts(SocketHandle fd, int timeoutMs) override {
    if (fd == kInvalidSocket) return false;
    timeval tv{timeoutMs / 1000, (timeoutMs % 1000) * 1000};
    return ::setsockopt(static_cast<int>(fd), SOL_SOCKET, SO_RCVTIMEO, &tv,
                        sizeof(tv)) == 0 &&
           ::setsockopt(static_cast<int>(fd), SOL_SOCKET, SO_SNDTIMEO, &tv,
                        sizeof(tv)) == 0;
  }

  bool shutdown(SocketHandle fd) override {
    if (fd == kInvalidSocket) return false;
    return ::shutdown(static_cast<int>(fd), SHUT_RDWR) == 0;
  }

  bool close(SocketHandle fd) override {
    if (fd == kInvalidSocket) return true;
    return ::close(static_cast<int>(fd)) == 0;
  }
};

}  // namespace

template <>
IFileManager& FileManagerFactory::getFileManagerImpl<false>() {
  static PosixFileManager instance;
  return instance;
}

template <>
ISocketManager& SocketManagerFactory::getSocketManagerImpl<false>() {
  static PosixSocketManager instance;
  return instance;
}

bool fileExists(const std::string& path) {
  return FileManagerFactory::getFileManager().fileExists(path);
}

bool createDirectories(const std::string& path) {
  return FileManagerFactory::getFileManager().createDirectories(path);
}

bool setFilePermissions(const std::string& path, int mode) {
  return FileManagerFactory::getFileManager().setFilePermissions(path, mode);
}

bool processExists(pid_t pid) {
  if (pid <= 0) return false;
  return ::kill(pid, 0) == 0;
}

std::string processCmdline(pid_t pid) {
  std::ifstream input("/proc/" + std::to_string(pid) + "/cmdline",
                      std::ios::binary);
  if (!input) return "";
  return std::string((std::istreambuf_iterator<char>(input)),
                     std::istreambuf_iterator<char>());
}

}  // namespace fmtrans::platform
