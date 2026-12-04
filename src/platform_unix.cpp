#include "fmtrans/platform.hpp"

#include "fmtrans/file_manager.hpp"

#include <cerrno>
#include <fcntl.h>
#include <csignal>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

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

}  // namespace

template <>
IFileManager& FileManagerFactory::getFileManagerImpl<false>() {
  static PosixFileManager instance;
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

int lastSocketError() { return errno; }

int wouldBlockError() { return EWOULDBLOCK; }

SocketHandle createSocket() {
  return ::socket(AF_INET, SOCK_STREAM, 0);
}

bool closeSocket(SocketHandle fd) {
  if (fd < 0) return true;
  return ::close(static_cast<int>(fd)) == 0;
}

bool setSocketTimeouts(SocketHandle fd, int timeoutMs) {
  if (fd < 0) return false;
  timeval tv{timeoutMs / 1000, (timeoutMs % 1000) * 1000};
  return ::setsockopt(static_cast<int>(fd), SOL_SOCKET, SO_RCVTIMEO, &tv,
                      sizeof(tv)) == 0 &&
         ::setsockopt(static_cast<int>(fd), SOL_SOCKET, SO_SNDTIMEO, &tv,
                      sizeof(tv)) == 0;
}

bool setSocketNonBlocking(SocketHandle fd, bool nonBlocking) {
  if (fd < 0) return false;
  const int flags = ::fcntl(static_cast<int>(fd), F_GETFL, 0);
  if (flags < 0) return false;
  const int newFlags =
      nonBlocking ? (flags | O_NONBLOCK) : (flags & ~O_NONBLOCK);
  return ::fcntl(static_cast<int>(fd), F_SETFL, newFlags) == 0;
}

std::string socketErrorString(int err) {
  return std::strerror(err);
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
