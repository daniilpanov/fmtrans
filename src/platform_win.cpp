#ifndef _WIN32
#error "platform_win.cpp is the Windows implementation; compile platform_unix.cpp on POSIX"
#endif

#include "fmtrans/platform.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
// Vista+ APIs (QueryFullProcessImageNameW): set before any Windows header
// so toolchain defaults do not win.
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif
// winsock2.h must precede windows.h — windows.h would otherwise pull in the
// legacy winsock.h and the two conflict.
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

namespace fmtrans::platform {
namespace {

// Winsock is process-wide: initialise exactly once, clean up at exit.
class WinsockLifetime {
 public:
  WinsockLifetime() { ok_ = WSAStartup(MAKEWORD(2, 2), &data_) == 0; }
  ~WinsockLifetime() {
    if (ok_) WSACleanup();
  }
  bool ok() const { return ok_; }

 private:
  WSADATA data_{};
  bool ok_ = false;
};

WinsockLifetime& winsock() {
  static WinsockLifetime instance;
  return instance;
}

SOCKET asSocket(SocketHandle handle) { return static_cast<SOCKET>(handle); }

SocketHandle asHandle(SOCKET socket) { return static_cast<SocketHandle>(socket); }

// fmtrans passes UTF-8 std::strings everywhere; the *W APIs want UTF-16.
// An empty result means conversion failed (invalid UTF-8 or out of memory).
std::wstring toWide(const std::string& text) {
  if (text.empty()) return std::wstring();
  const int needed = ::MultiByteToWideChar(CP_UTF8, 0, text.data(),
                                           static_cast<int>(text.size()),
                                           nullptr, 0);
  if (needed <= 0) return std::wstring();
  std::wstring wide(static_cast<size_t>(needed), L'\0');
  if (::MultiByteToWideChar(CP_UTF8, 0, text.data(),
                            static_cast<int>(text.size()), wide.data(),
                            needed) != needed) {
    return std::wstring();
  }
  return wide;
}

std::string fromWide(const std::wstring& wide) {
  if (wide.empty()) return std::string();
  const int needed = ::WideCharToMultiByte(CP_UTF8, 0, wide.data(),
                                           static_cast<int>(wide.size()),
                                           nullptr, 0, nullptr, nullptr);
  if (needed <= 0) return std::string();
  std::string text(static_cast<size_t>(needed), '\0');
  if (::WideCharToMultiByte(CP_UTF8, 0, wide.data(),
                            static_cast<int>(wide.size()), text.data(), needed,
                            nullptr, nullptr) != needed) {
    return std::string();
  }
  return text;
}

// Windows takes a single command-line string: quote so paths with spaces
// survive CommandLineToArgvW parsing (backslashes only escape quotes).
std::string quoteArg(const std::string& arg) {
  if (arg.empty()) return "\"\"";
  if (arg.find_first_of(" \t\n\v\"") == std::string::npos) return arg;
  std::string quoted = "\"";
  size_t backslashes = 0;
  for (const char c : arg) {
    if (c == '\\') {
      ++backslashes;
      continue;
    }
    if (c == '"') {
      quoted.append(backslashes * 2 + 1, '\\');
      quoted.push_back('"');
    } else {
      quoted.append(backslashes, '\\');
      quoted.push_back(c);
    }
    backslashes = 0;
  }
  quoted.append(backslashes * 2, '\\');
  quoted.push_back('"');
  return quoted;
}

}  // namespace

bool fileExists(const std::string& path) {
  std::error_code ec;
  return std::filesystem::exists(path, ec);
}

bool createDirectories(const std::string& path) {
  std::error_code ec;
  return std::filesystem::create_directories(path, ec);
}

bool setFilePermissions(const std::string& path, int mode) {
  // Windows has no POSIX permission bits: no-op, reported as success.
  (void)path;
  (void)mode;
  return true;
}

std::string readFileStream(const std::string& path,
                           const ByteWriter& writer) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec)) return "not a file";
  std::ifstream input(path, std::ios::binary);
  if (!input) return "cannot open file";
  Bytes chunk(65536);
  while (true) {
    input.read(reinterpret_cast<char*>(chunk.data()), 65536);
    const std::streamsize got = input.gcount();
    if (got <= 0) break;
    chunk.resize(static_cast<size_t>(got));
    if (!writer(chunk)) return "stream write failed";
    chunk.resize(65536);
  }
  if (input.bad()) return "read error";
  return "";
}

std::string writeFile(const std::string& path,
                      const ByteReader& reader) {
  std::error_code ec;
  const std::filesystem::path parent =
      std::filesystem::path(path).parent_path();
  if (!parent.empty()) std::filesystem::create_directories(parent, ec);
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  if (!output) return "cannot open file";
  Bytes chunk;
  while (true) {
    chunk.clear();
    const size_t got = reader(chunk, 65536);
    if (got == 0) break;
    chunk.resize(got);
    output.write(reinterpret_cast<const char*>(chunk.data()),
                 static_cast<std::streamsize>(chunk.size()));
    if (!output) return "write failed";
  }
  output.close();
  if (!output) return "write failed";  // flush error on close
  return "";
}

SocketHandle connectTo(const std::string& host, uint16_t port,
                       int timeoutMs) {
  if (!winsock().ok()) return kInvalidSocket;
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
    const SOCKET sock =
        ::socket(it->ai_family, it->ai_socktype, it->ai_protocol);
    if (sock == INVALID_SOCKET) continue;
    // Non-blocking connect with a select() deadline; blocking mode is
    // restored below before any real traffic.
    u_long nonblock = 1;
    ::ioctlsocket(sock, FIONBIO, &nonblock);
    bool ok = false;
    const int rc =
        ::connect(sock, it->ai_addr, static_cast<int>(it->ai_addrlen));
    if (rc == 0) {
      ok = true;
    } else {
      const int error = WSAGetLastError();
      if (error == WSAEWOULDBLOCK || error == WSAEINPROGRESS) {
        fd_set writeSet;
        FD_ZERO(&writeSet);
        FD_SET(sock, &writeSet);
        timeval deadline{timeoutMs / 1000, (timeoutMs % 1000) * 1000};
        if (::select(0, nullptr, &writeSet, nullptr, &deadline) > 0) {
          int pending = 0;
          int len = static_cast<int>(sizeof(pending));
          ::getsockopt(sock, SOL_SOCKET, SO_ERROR,
                       reinterpret_cast<char*>(&pending), &len);
          ok = pending == 0;
        }
      }
    }
    if (ok) {
      nonblock = 0;
      ::ioctlsocket(sock, FIONBIO, &nonblock);
      connected = asHandle(sock);
      setTimeouts(connected, timeoutMs);
      break;
    }
    ::closesocket(sock);
  }
  ::freeaddrinfo(result);
  return connected;
}

SocketHandle listen(const std::string& host, uint16_t port) {
  if (!winsock().ok()) return kInvalidSocket;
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
  SocketHandle listener = kInvalidSocket;
  for (addrinfo* it = result; it != nullptr; it = it->ai_next) {
    const SOCKET sock =
        ::socket(it->ai_family, it->ai_socktype, it->ai_protocol);
    if (sock == INVALID_SOCKET) continue;
    int yes = 1;
    // SO_EXCLUSIVEADDRUSE: on Windows SO_REUSEADDR would let any other
    // socket bind over this listener and silently steal the port.
    ::setsockopt(sock, SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
                 reinterpret_cast<const char*>(&yes), sizeof(yes));
    // The same flag refuses the port while connections accepted by a
    // previous listener linger in TIME_WAIT, which is exactly the state a
    // daemon restart lands in; retry briefly instead of failing outright.
    bool bound = false;
    for (int attempt = 0; attempt < 5; ++attempt) {
      if (::bind(sock, it->ai_addr, static_cast<int>(it->ai_addrlen)) == 0) {
        bound = true;
        break;
      }
      if (WSAGetLastError() != WSAEADDRINUSE || attempt == 4) break;
      ::Sleep(200);
    }
    if (bound && ::listen(sock, 128) == 0) {
      listener = asHandle(sock);
      break;
    }
    ::closesocket(sock);
  }
  ::freeaddrinfo(result);
  // No SO_RCVTIMEO here: on Windows it does not govern accept(); the
  // accept() implementation below polls with select() instead.
  return listener;
}

AcceptResult accept(SocketHandle listenFd, SocketHandle& out,
                    std::string& peer) {
  // Fixed 200 ms select() deadline: keeps the serve loop returning
  // periodically to re-check its stop flag — the same cadence the POSIX
  // build gets from SO_RCVTIMEO on the listening socket.
  fd_set readSet;
  FD_ZERO(&readSet);
  FD_SET(asSocket(listenFd), &readSet);
  timeval deadline{0, 200000};
  const int ready = ::select(0, &readSet, nullptr, nullptr, &deadline);
  if (ready == SOCKET_ERROR) return AcceptResult::kFatal;
  if (ready == 0) return AcceptResult::kRetry;
  sockaddr_in address{};
  int len = static_cast<int>(sizeof(address));
  const SOCKET client =
      ::accept(asSocket(listenFd), reinterpret_cast<sockaddr*>(&address),
               &len);
  if (client == INVALID_SOCKET) {
    const int error = WSAGetLastError();
    if (error == WSAEWOULDBLOCK || error == WSAEINTR ||
        error == WSAETIMEDOUT) {
      return AcceptResult::kRetry;
    }
    return AcceptResult::kFatal;
  }
  char buffer[INET_ADDRSTRLEN] = {0};
  ::inet_ntop(AF_INET, &address.sin_addr, buffer, sizeof(buffer));
  out = asHandle(client);
  peer = buffer;
  return AcceptResult::kAccepted;
}

bool sendAll(SocketHandle fd, const Bytes& data) {
  size_t done = 0;
  while (done < data.size()) {
    const size_t remaining = data.size() - done;
    const int chunk =
        static_cast<int>(std::min(remaining, static_cast<size_t>(0x7FFFFFFF)));
    // No MSG_NOSIGNAL on Windows: a broken peer makes send() fail itself.
    const int sent = ::send(asSocket(fd),
                            reinterpret_cast<const char*>(data.data()) + done,
                            chunk, 0);
    if (sent > 0) {
      done += static_cast<size_t>(sent);
    } else if (sent == 0 || WSAGetLastError() != WSAEINTR) {
      return false;
    }
  }
  return true;
}

bool recvSome(SocketHandle fd, Bytes& out, size_t maxBytes) {
  std::vector<std::uint8_t> buffer(
      std::min(maxBytes, static_cast<size_t>(65536)));
  while (true) {
    const int got = ::recv(asSocket(fd),
                           reinterpret_cast<char*>(buffer.data()),
                           static_cast<int>(buffer.size()), 0);
    if (got > 0) {
      out.insert(out.end(), buffer.begin(), buffer.begin() + got);
      return true;
    }
    if (got == SOCKET_ERROR && WSAGetLastError() == WSAEINTR) continue;
    return false;
  }
}

bool setTimeouts(SocketHandle fd, int timeoutMs) {
  if (fd == kInvalidSocket) return false;
  const DWORD ms = static_cast<DWORD>(timeoutMs);
  return ::setsockopt(asSocket(fd), SOL_SOCKET, SO_RCVTIMEO,
                      reinterpret_cast<const char*>(&ms), sizeof(ms)) == 0 &&
         ::setsockopt(asSocket(fd), SOL_SOCKET, SO_SNDTIMEO,
                      reinterpret_cast<const char*>(&ms), sizeof(ms)) == 0;
}

bool setSendTimeout(SocketHandle fd, int timeoutMs) {
  if (fd == kInvalidSocket) return false;
  const DWORD ms = static_cast<DWORD>(timeoutMs);
  return ::setsockopt(asSocket(fd), SOL_SOCKET, SO_SNDTIMEO,
                      reinterpret_cast<const char*>(&ms), sizeof(ms)) == 0;
}

bool shutdown(SocketHandle fd) {
  if (fd == kInvalidSocket) return false;
  return ::shutdown(asSocket(fd), SD_BOTH) == 0;
}

bool close(SocketHandle fd) {
  if (fd == kInvalidSocket) return true;
  return ::closesocket(asSocket(fd)) == 0;
}

SpawnResult spawnDaemon(const std::string& exe,
                        const std::vector<std::string>& args,
                        const std::string& readyMarker,
                        int readyTimeoutMs) {
  SpawnResult result;
  // stdout is a pipe the parent reads for the ready line; stdin/stderr
  // go to NUL (the /dev/null equivalent).
  SECURITY_ATTRIBUTES inherit{};
  inherit.nLength = sizeof(inherit);
  inherit.bInheritHandle = TRUE;
  HANDLE pipeRead = nullptr;
  HANDLE pipeWrite = nullptr;
  if (!::CreatePipe(&pipeRead, &pipeWrite, &inherit, 0)) return result;
  // The read end stays parent-only: it must not leak into the child.
  ::SetHandleInformation(pipeRead, HANDLE_FLAG_INHERIT, 0);
  HANDLE nullHandle = ::CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE,
                                    &inherit, OPEN_EXISTING, 0, nullptr);
  if (nullHandle == INVALID_HANDLE_VALUE) {
    ::CloseHandle(pipeRead);
    ::CloseHandle(pipeWrite);
    return result;
  }

  // Single command-line string; quoteArg keeps paths with spaces intact.
  std::string commandLine = quoteArg(exe);
  for (const std::string& arg : args) commandLine += " " + quoteArg(arg);
  const std::wstring wideCmd = toWide(commandLine);
  if (wideCmd.empty()) {  // conversion failed: abort like a pipe failure
    ::CloseHandle(pipeRead);
    ::CloseHandle(pipeWrite);
    ::CloseHandle(nullHandle);
    return result;
  }
  std::vector<wchar_t> mutableCmd(wideCmd.begin(), wideCmd.end());
  mutableCmd.push_back(L'\0');

  // Restrict handle inheritance to exactly the two handles the child
  // needs. bInheritHandles=TRUE alone would copy EVERY inheritable handle
  // of this process into the daemon — including the caller's own stdout/
  // stderr pipes. STARTF_USESTDHANDLES only re-points std slots 0/1/2, so
  // the old stdout handle would still be held by the long-lived daemon:
  // any caller that waits for its command's output stream to reach EOF
  // (e.g. PowerShell's `$out = & fmtrans daemon start`) would then hang
  // forever even though the CLI has already exited. POSIX is immune: the
  // child's dup2 REPLACES fd 1 instead of keeping an extra handle.
  SIZE_T attrSize = 0;
  ::InitializeProcThreadAttributeList(nullptr, 1, 0, &attrSize);
  std::vector<char> attrStorage(attrSize);
  auto* attrList =
      reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrStorage.data());
  const bool listInitialized =
      attrSize != 0 &&
      ::InitializeProcThreadAttributeList(attrList, 1, 0, &attrSize) != 0;
  // Function scope on purpose: the value must stay valid until
  // CreateProcess returns, whether the list copies it or references it.
  HANDLE inheritable[2] = {pipeWrite, nullHandle};
  bool inheritListOk = listInitialized;
  if (inheritListOk) {
    inheritListOk = ::UpdateProcThreadAttribute(
                        attrList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                        inheritable, sizeof(inheritable), nullptr,
                        nullptr) != 0;
  }

  STARTUPINFOEXW startup{};
  startup.StartupInfo.cb = sizeof(startup);
  startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
  startup.StartupInfo.hStdInput = nullHandle;
  startup.StartupInfo.hStdOutput = pipeWrite;
  startup.StartupInfo.hStdError = nullHandle;
  startup.lpAttributeList = attrList;
  PROCESS_INFORMATION process{};
  // DETACHED_PROCESS: no console window of its own, no Ctrl+C shared
  // with the CLI that started it. EXTENDED_STARTUPINFO_PRESENT carries
  // the handle-inheritance list; a failed list means a hard spawn error
  // (never a silent fall-back to inherit-everything).
  const BOOL created =
      inheritListOk &&
      ::CreateProcessW(nullptr, mutableCmd.data(), nullptr, nullptr, TRUE,
                       EXTENDED_STARTUPINFO_PRESENT | DETACHED_PROCESS,
                       nullptr, nullptr, &startup.StartupInfo, &process);
  if (listInitialized) ::DeleteProcThreadAttributeList(attrList);
  // The child owns its handle copies; the parent is done with its side.
  ::CloseHandle(pipeWrite);
  ::CloseHandle(nullHandle);
  if (!created) {
    ::CloseHandle(pipeRead);
    return result;
  }
  ::CloseHandle(process.hThread);
  result.pid = static_cast<pid_t>(process.dwProcessId);
  if (readyMarker.empty()) {
    // No readiness contract: the caller decides what to do next.
    ::CloseHandle(pipeRead);
    result.ready = true;
    return result;
  }
  // Read until the marker appears, the child closes the pipe (exits) or
  // the deadline passes. PeekNamedPipe gives poll()-like readiness so a
  // silent child never blocks past the timeout.
  const auto deadline =
      std::chrono::steady_clock::now() +
      std::chrono::milliseconds(readyTimeoutMs > 0 ? readyTimeoutMs : 5000);
  while (true) {
    if (std::chrono::steady_clock::now() >= deadline) break;
    DWORD available = 0;
    if (!::PeekNamedPipe(pipeRead, nullptr, 0, nullptr, &available, nullptr)) {
      break;  // broken pipe: child exited before readiness
    }
    if (available == 0) {
      ::Sleep(10);
      continue;
    }
    char buffer[4096];
    DWORD got = 0;
    if (!::ReadFile(pipeRead, buffer, static_cast<DWORD>(sizeof(buffer)),
                    &got, nullptr) ||
        got == 0) {
      break;
    }
    result.output.append(buffer, got);
    if (result.output.find(readyMarker) != std::string::npos) {
      result.ready = true;
      break;
    }
  }
  ::CloseHandle(pipeRead);
  return result;
}

void stop(pid_t pid) {
  if (pid <= 0) return;
  // TerminateProcess ≈ SIGKILL; SYNCHRONIZE lets us reap below like
  // waitpid. The daemon installs no signal handlers, so nothing graceful
  // is lost.
  HANDLE process =
      ::OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE,
                    static_cast<DWORD>(pid));
  if (!process) return;
  ::TerminateProcess(process, 0);
  ::WaitForSingleObject(process, 5000);
  ::CloseHandle(process);
}

bool processExists(pid_t pid) {
  if (pid <= 0) return false;
  HANDLE process = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE,
                                 static_cast<DWORD>(pid));
  if (!process) return false;
  DWORD code = 0;
  const bool alive =
      ::GetExitCodeProcess(process, &code) && code == STILL_ACTIVE;
  ::CloseHandle(process);
  return alive;
}

std::string processCmdline(pid_t pid) {
  if (pid <= 0) return "";
  HANDLE process = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE,
                                 static_cast<DWORD>(pid));
  if (!process) return "";
  // Windows exposes no /proc cmdline; the image path identifies the
  // binary, which is all callers check for ("fmtransd").
  wchar_t buffer[4096];
  DWORD size = static_cast<DWORD>(sizeof(buffer) / sizeof(buffer[0]));
  std::string path;
  if (::QueryFullProcessImageNameW(process, 0, buffer, &size)) {
    path = fromWide(std::wstring(buffer, size));
  }
  ::CloseHandle(process);
  return path;
}

std::string siblingExecutable(const std::string& name) {
  wchar_t buffer[4096];
  const DWORD got = ::GetModuleFileNameW(
      nullptr, buffer, static_cast<DWORD>(sizeof(buffer) / sizeof(buffer[0])));
  if (got == 0 || got >= sizeof(buffer) / sizeof(buffer[0])) return name;
  const std::string self = fromWide(std::wstring(buffer, got));
  const size_t slash = self.rfind('\\');
  const std::string directory =
      slash == std::string::npos ? std::string() : self.substr(0, slash + 1);
  const std::string candidate = directory + name;
  // Real Windows binaries carry .exe: point at it when it exists so the
  // caller does not depend on CreateProcess's extension guessing.
  std::error_code ec;
  if (!std::filesystem::exists(candidate, ec) &&
      std::filesystem::exists(candidate + ".exe", ec)) {
    return candidate + ".exe";
  }
  return candidate;
}

bool setEnv(const std::string& key, const std::string& value) {
  const std::wstring wideKey = toWide(key);
  const std::wstring wideValue = toWide(value);
  if (wideKey.empty() || (wideValue.empty() && !value.empty())) return false;
  return ::SetEnvironmentVariableW(wideKey.c_str(), wideValue.c_str()) != 0;
}

std::string getEnv(const std::string& key) {
  const std::wstring wideKey = toWide(key);
  if (wideKey.empty()) return "";
  const DWORD needed = ::GetEnvironmentVariableW(wideKey.c_str(), nullptr, 0);
  if (needed == 0) return "";  // unset
  std::wstring value(needed, L'\0');
  const DWORD written =
      ::GetEnvironmentVariableW(wideKey.c_str(), value.data(), needed);
  if (written == 0 || written >= needed) return "";
  value.resize(written);
  return fromWide(value);
}

std::string makeTempDir() {
  constexpr DWORD kCapacity = MAX_PATH + 1;
  wchar_t base[kCapacity] = {};
  const DWORD got = ::GetTempPathW(kCapacity, base);
  if (got == 0 || got >= kCapacity) return "";
  wchar_t name[kCapacity] = {};
  // Creates a unique 0-byte file; steal its name for the directory.
  if (::GetTempFileNameW(base, L"fm", 0, name) == 0) return "";
  ::DeleteFileW(name);
  std::error_code ec;
  if (!std::filesystem::create_directory(name, ec)) return "";
  return fromWide(std::wstring(name));
}

uint16_t freePort() {
  if (!winsock().ok()) return 0;
  const SOCKET sock = ::socket(AF_INET, SOCK_STREAM, 0);
  if (sock == INVALID_SOCKET) return 0;
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  address.sin_port = 0;
  uint16_t port = 0;
  if (::bind(sock, reinterpret_cast<sockaddr*>(&address),
             static_cast<int>(sizeof(address))) == 0) {
    sockaddr_in bound{};
    int len = static_cast<int>(sizeof(bound));
    if (::getsockname(sock, reinterpret_cast<sockaddr*>(&bound), &len) == 0) {
      port = ntohs(bound.sin_port);
    }
  }
  ::closesocket(sock);
  return port;
}

bool createSocketPair(SocketHandle& first, SocketHandle& second) {
  first = kInvalidSocket;
  second = kInvalidSocket;
  if (!winsock().ok()) return false;
  const SOCKET listener = ::socket(AF_INET, SOCK_STREAM, 0);
  if (listener == INVALID_SOCKET) return false;
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  address.sin_port = 0;
  if (::bind(listener, reinterpret_cast<sockaddr*>(&address),
             static_cast<int>(sizeof(address))) != 0 ||
      ::listen(listener, 1) != 0) {
    ::closesocket(listener);
    return false;
  }
  sockaddr_in bound{};
  int len = static_cast<int>(sizeof(bound));
  if (::getsockname(listener, reinterpret_cast<sockaddr*>(&bound), &len) !=
      0) {
    ::closesocket(listener);
    return false;
  }
  const SOCKET client = ::socket(AF_INET, SOCK_STREAM, 0);
  if (client == INVALID_SOCKET) {
    ::closesocket(listener);
    return false;
  }
  // The listener already has the connection queued, so this blocking
  // connect cannot hang.
  if (::connect(client, reinterpret_cast<sockaddr*>(&bound),
                static_cast<int>(sizeof(bound))) != 0) {
    ::closesocket(client);
    ::closesocket(listener);
    return false;
  }
  const SOCKET server = ::accept(listener, nullptr, nullptr);
  ::closesocket(listener);
  if (server == INVALID_SOCKET) {
    ::closesocket(client);
    return false;
  }
  first = asHandle(client);
  second = asHandle(server);
  return true;
}

}  // namespace fmtrans::platform
