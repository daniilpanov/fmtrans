#include "fmtrans/platform.hpp"

#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <system_error>

// Only sendAll needs it (to suppress SIGPIPE); recv never raises SIGPIPE,
// and on platforms where the macro is absent it degrades to flag 0.
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

namespace fmtrans::platform {

bool setFilePermissions(const std::string& path, int mode) {
  return ::chmod(path.c_str(), mode) == 0;
}

std::string readFileStream(const std::string& path, const ByteWriter& writer) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec)) return "not a file";
  const int fd = ::open(path.c_str(), O_RDONLY);
  if (fd < 0) return "cannot open file";
  Bytes chunk;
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

std::string writeFile(const std::string& path, const ByteReader& reader) {
  std::error_code ec;
  const std::filesystem::path parent =
      std::filesystem::path(path).parent_path();
  if (!parent.empty()) std::filesystem::create_directories(parent, ec);
  const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (fd < 0) return "cannot open file";
  Bytes chunk;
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

SocketHandle connectTo(const std::string& host, uint16_t port,
                       int timeoutMs) {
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

SocketHandle listen(const std::string& host, uint16_t port) {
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
                    std::string& peer) {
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

bool sendAll(SocketHandle fd, const Bytes& data) {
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

bool recvSome(SocketHandle fd, Bytes& out, size_t maxBytes) {
  std::vector<std::uint8_t> buffer(
      std::min(maxBytes, static_cast<size_t>(65536)));
  while (true) {
    const ssize_t got =
        ::recv(static_cast<int>(fd), reinterpret_cast<char*>(buffer.data()),
               buffer.size(), 0);
    if (got > 0) {
      out.insert(out.end(), buffer.begin(), buffer.begin() + got);
      return true;
    }
    if (got < 0 && errno == EINTR) continue;
    return false;
  }
}

bool setTimeouts(SocketHandle fd, int timeoutMs) {
  if (fd == kInvalidSocket) return false;
  timeval tv{timeoutMs / 1000, (timeoutMs % 1000) * 1000};
  return ::setsockopt(static_cast<int>(fd), SOL_SOCKET, SO_RCVTIMEO, &tv,
                      sizeof(tv)) == 0 &&
         ::setsockopt(static_cast<int>(fd), SOL_SOCKET, SO_SNDTIMEO, &tv,
                      sizeof(tv)) == 0;
}

bool setSendTimeout(SocketHandle fd, int timeoutMs) {
  if (fd == kInvalidSocket) return false;
  timeval tv{timeoutMs / 1000, (timeoutMs % 1000) * 1000};
  return ::setsockopt(static_cast<int>(fd), SOL_SOCKET, SO_SNDTIMEO, &tv,
                      sizeof(tv)) == 0;
}

bool shutdown(SocketHandle fd) {
  if (fd == kInvalidSocket) return false;
  return ::shutdown(static_cast<int>(fd), SHUT_RDWR) == 0;
}

bool close(SocketHandle fd) {
  if (fd == kInvalidSocket) return true;
  return ::close(static_cast<int>(fd)) == 0;
}

SpawnResult spawnDaemon(const std::string& exe,
                        const std::vector<std::string>& args,
                        const std::string& readyMarker,
                        int readyTimeoutMs) {
  SpawnResult result;
  int pipeFd[2];
  if (::pipe(pipeFd) != 0) return result;
  // Keep both ends out of unrelated children spawned later on.
  ::fcntl(pipeFd[0], F_SETFD, FD_CLOEXEC);
  ::fcntl(pipeFd[1], F_SETFD, FD_CLOEXEC);
  const pid_t pid = ::fork();
  if (pid < 0) {
    ::close(pipeFd[0]);
    ::close(pipeFd[1]);
    return result;
  }
  if (pid == 0) {
    // Child: own session, stdin/stderr to /dev/null, stdout captured
    // by the parent until the ready marker is seen.
    ::close(pipeFd[0]);
    if (::setsid() < 0) _exit(127);
    // The parent closes the stdout pipe right after the ready line; a
    // later write would otherwise raise SIGPIPE and kill the daemon.
    ::signal(SIGPIPE, SIG_IGN);
    const int devnull = ::open("/dev/null", O_RDWR | O_CLOEXEC);
    if (devnull < 0) _exit(127);
    if (::dup2(devnull, STDIN_FILENO) < 0 ||
        ::dup2(pipeFd[1], STDOUT_FILENO) < 0 ||
        ::dup2(devnull, STDERR_FILENO) < 0) {
      _exit(127);
    }
    // A no-op dup2 leaves the source fd equal to a std descriptor, so
    // closing it would close the descriptor we just wired up.
    if (devnull != STDIN_FILENO && devnull != STDERR_FILENO) ::close(devnull);
    if (pipeFd[1] != STDOUT_FILENO) ::close(pipeFd[1]);
    std::vector<char*> argv;
    argv.push_back(const_cast<char*>(exe.c_str()));
    for (const std::string& arg : args) {
      argv.push_back(const_cast<char*>(arg.c_str()));
    }
    argv.push_back(nullptr);
    // execvp: fall back to PATH search when `exe` has no directory part.
    ::execvp(exe.c_str(), argv.data());
    _exit(127);  // exec failed
  }
  ::close(pipeFd[1]);
  result.pid = pid;
  const auto deadline =
      std::chrono::steady_clock::now() +
      std::chrono::milliseconds(readyTimeoutMs > 0 ? readyTimeoutMs : 5000);
  while (true) {
    const auto now = std::chrono::steady_clock::now();
    if (now >= deadline) break;
    const int remaining = static_cast<int>(
        std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now)
            .count());
    pollfd pfd{pipeFd[0], POLLIN, 0};
    if (::poll(&pfd, 1, remaining) <= 0) break;  // timeout / error
    char buffer[4096];
    const ssize_t got = ::read(pipeFd[0], buffer, sizeof(buffer));
    if (got <= 0) break;  // EOF: child exited before readiness
    result.output.append(buffer, static_cast<size_t>(got));
    if (result.output.find(readyMarker) != std::string::npos) {
      result.ready = true;
      break;
    }
  }
  ::close(pipeFd[0]);
  return result;
}

void stop(pid_t pid) {
  if (pid <= 0) return;
  ::kill(pid, SIGTERM);
  ::waitpid(pid, nullptr, 0);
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

std::string siblingExecutable(const std::string& name) {
  char buffer[4096];
  const ssize_t got = ::readlink("/proc/self/exe", buffer, sizeof(buffer));
  // A full buffer means readlink truncated the path (it does not
  // NUL-terminate), so it is unusable: fall back to a PATH lookup.
  if (got <= 0 || static_cast<size_t>(got) >= sizeof(buffer)) return name;
  const std::string self(buffer, static_cast<size_t>(got));
  const size_t slash = self.rfind('/');
  if (slash == std::string::npos) return name;
  return self.substr(0, slash + 1) + name;
}

bool setEnv(const std::string& key, const std::string& value) {
  return ::setenv(key.c_str(), value.c_str(), 1) == 0;
}

std::string getEnv(const std::string& key) {
  const char* value = ::getenv(key.c_str());
  return value ? std::string(value) : std::string();
}

std::string makeTempDir() {
  const char* tmp = ::getenv("TMPDIR");
  const std::string base = (tmp && *tmp) ? std::string(tmp) : "/tmp";
  std::string pattern = base + "/fmtrans-XXXXXX";
  if (::mkdtemp(pattern.data()) == nullptr) return "";
  return pattern;
}

uint16_t freePort() {
  const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) return 0;
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  address.sin_port = 0;
  uint16_t port = 0;
  if (::bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) ==
      0) {
    socklen_t len = sizeof(address);
    if (::getsockname(fd, reinterpret_cast<sockaddr*>(&address), &len) == 0) {
      port = ntohs(address.sin_port);
    }
  }
  ::close(fd);
  return port;
}

bool createSocketPair(SocketHandle& first,
                      SocketHandle& second) {
  int pair[2];
  if (::socketpair(AF_UNIX, SOCK_STREAM, 0, pair) != 0) return false;
  first = pair[0];
  second = pair[1];
  return true;
}

}  // namespace fmtrans::platform
