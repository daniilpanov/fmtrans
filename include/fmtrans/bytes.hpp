#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace fmtrans {

// The single payload type used on the wire and for file content.
using Bytes = std::vector<std::uint8_t>;

inline Bytes toBytes(const std::string& text) {
  return Bytes(text.begin(), text.end());
}

// Only for text payloads (JSON, HTTP headers); never for binary file data.
inline std::string toString(const Bytes& bytes) {
  return std::string(bytes.begin(), bytes.end());
}

// Streaming source: fills `out` with up to `maxBytes`, returns bytes read (0 = EOF).
using ByteReader = std::function<size_t(Bytes& out, size_t maxBytes)>;

// Streaming sink: writes `data`, returns false on error.
using ByteWriter = std::function<bool(const Bytes& data)>;

}  // namespace fmtrans
