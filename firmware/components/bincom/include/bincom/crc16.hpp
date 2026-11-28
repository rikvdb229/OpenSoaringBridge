#pragma once

#include <cstdint>
#include <span>

#include "bincom/constants.hpp"

namespace bincom {

std::uint16_t crc16_ccitt(std::span<const std::uint8_t> data,
                          std::uint16_t seed = CRC_INIT);

}  // namespace bincom
