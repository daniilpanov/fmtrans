#pragma once

// File-system abstraction: interface + compile-time factory.
// POSIX implementation: src/platform_unix.cpp (PosixFileManager)
// Windows implementation: src/platform_win.cpp (WinFileManager)
// The header never includes OS headers.

#include <string>

#include "fmtrans/bytes.hpp"
#include "fmtrans/platform.hpp"

namespace fmtrans::platform {

// Operations whose behaviour differs between POSIX and Windows
// (permission bits, low-level streaming). Errors are returned as a short
// description ("", "not a file", "cannot open file", ...) so callers can
// add their own context (e.g. the user-facing relative path).
class IFileManager {
 public:
  virtual ~IFileManager() = default;

  virtual bool fileExists(const std::string& path) const = 0;
  virtual bool createDirectories(const std::string& path) const = 0;
  // On Windows permission bits are not applicable: no-op, returns true.
  virtual bool setFilePermissions(const std::string& path, int mode) const = 0;

  // Streams the file at `path` through `writer`. Returns an empty string on
  // success, otherwise a short error description.
  virtual std::string readFileStream(const std::string& path,
                                     const ByteWriter& writer) const = 0;
  // Streams `reader` into `path`, creating parent directories as needed.
  virtual std::string writeFile(const std::string& path,
                                const ByteReader& reader) const = 0;
};

// Compile-time selection: getFileManager() calls getFileManagerImpl<kIsWin>()
// where kIsWin comes from FMTRANS_PLATFORM_WIN (set PUBLIC by CMake, with a
// _WIN32 fallback in platform.hpp). Both specializations are declared here
// and defined in exactly one of the platform_*.cpp files — if the constant
// does not match the compiled platform file, the mismatch is a link error,
// never a silent wrong implementation.
class FileManagerFactory {
 public:
  static IFileManager& getFileManager();

 private:
  template <bool kIsWin>
  static IFileManager& getFileManagerImpl();
};

// Explicit specializations must be declared at namespace scope — an in-class
// specialization is ill-formed C++ (GCC rejects it; MSVC only warns and then
// fails to link). They are declared before the inline getFileManager() below
// so its call binds to these declarations instead of implicitly instantiating
// the undefined primary template.
template <>
IFileManager& FileManagerFactory::getFileManagerImpl<false>();
template <>
IFileManager& FileManagerFactory::getFileManagerImpl<true>();

inline IFileManager& FileManagerFactory::getFileManager() {
  return getFileManagerImpl<FMTRANS_PLATFORM_WIN != 0>();
}

// Free facade so existing call sites (core.cpp, state.cpp) keep their form.
bool fileExists(const std::string& path);
bool createDirectories(const std::string& path);
bool setFilePermissions(const std::string& path, int mode);

}  // namespace fmtrans::platform
