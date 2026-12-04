#pragma once

// Cross-platform abstraction layer: shared types and the platform constant.
// The three interfaces live in their own headers:
//   file_manager.hpp / socket_manager.hpp / process_manager.hpp
// POSIX implementations: src/platform_unix.cpp
// Windows implementations: src/platform_win.cpp (selected by CMake via
// FMTRANS_PLATFORM_WIN). Public headers never include OS headers.

#include <cstdint>

// CMake sets this PUBLIC on the platform object target; fall back to the
// compiler-provided _WIN32 for IDE builds outside CMake.
#ifndef FMTRANS_PLATFORM_WIN
#  if defined(_WIN32)
#    define FMTRANS_PLATFORM_WIN 1
#  else
#    define FMTRANS_PLATFORM_WIN 0
#  endif
#endif

#ifdef _WIN32
#  if defined(__MINGW32__)
// MinGW already declares pid_t (typedef _pid_t) in its POSIX headers —
// declaring our own here would be a conflicting typedef.
#    include <sys/types.h>
#  else
// MSVC has no pid_t at all; the process API only passes PIDs around.
using pid_t = int;
#  endif
#else
#include <sys/types.h>
#endif

namespace fmtrans::platform {

// Socket type. On POSIX this is an int fd; on Windows a SOCKET handle
// (64-bit UINT_PTR on Win64) — hence intptr_t, never int.
using SocketHandle = intptr_t;
constexpr SocketHandle kInvalidSocket = -1;

}  // namespace fmtrans::platform
