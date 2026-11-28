#include "bincom/crc16.hpp"

namespace bincom {

std::uint16_t crc16_ccitt(std::span<const std::uint8_t> data, std::uint16_t seed) {
    std::uint16_t crc = seed;
    for (std::uint8_t byte : data) {
        crc = static_cast<std::uint16_t>(crc ^ (static_cast<std::uint16_t>(byte) << 8));
        for (int i = 0; i < 8; ++i) {
            if (crc & 0x8000) {
                crc = static_cast<std::uint16_t>((crc << 1) ^ CRC_POLY);
            } else {
                crc = static_cast<std::uint16_t>(crc << 1);
            }
        }
    }
    return crc;
}

}  // namespace bincom
