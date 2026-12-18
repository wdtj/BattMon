#pragma once

#include <stdint.h>
#include <stddef.h>

namespace alertProtocol {
// Read and write use the same layout. An acknowledgement echoes only the
// event IDs received by this phone. The active bits are always server-owned.
constexpr size_t frameSize = 14;
constexpr uint8_t version = 1;

inline uint8_t mask(bool lowCharge, uint8_t voltage) {
    return (lowCharge ? 1 : 0) | (voltage == 1 ? 2 : voltage == 2 ? 4 : 0);
}

inline void encode(uint8_t* bytes, uint8_t active, const uint32_t (&ids)[3]) {
    bytes[0] = version;
    bytes[1] = active;
    for (unsigned i = 0; i < 3; ++i) {
        for (unsigned b = 0; b < 4; ++b) {
            bytes[2 + i * 4 + b] = static_cast<uint8_t>(ids[i] >> (8 * b));
        }
    }
}

inline bool decodeAck(const uint8_t* bytes, size_t length, uint32_t (&ids)[3]) {
    if (length != frameSize || bytes[0] != version || bytes[1] > 7) return false;
    for (unsigned i = 0; i < 3; ++i) {
        ids[i] = 0;
        for (unsigned b = 0; b < 4; ++b) {
            ids[i] |= static_cast<uint32_t>(bytes[2 + i * 4 + b]) << (8 * b);
        }
    }
    return true;
}
}  // namespace alertProtocol
