#pragma once

// Test-only helpers that the platform implementation provides but the
// shipped binaries never call. They live here so platform.hpp stays a
// product header.

#include <cstdint>
#include <string>

#include "fmtrans/platform.hpp"  // SocketHandle

namespace fmtrans::platform {

// Creates a fresh temporary directory and returns its path.
std::string makeTempDir();

std::string getEnv(const std::string& key);
bool setEnv(const std::string& key, const std::string& value);

// Binds an ephemeral loopback port, closes it, returns the number.
uint16_t freePort();

// Creates a connected pair of stream sockets (POSIX: socketpair;
// Windows: loopback TCP pair). Returns false on failure.
bool createSocketPair(SocketHandle& first, SocketHandle& second);

}  // namespace fmtrans::platform
