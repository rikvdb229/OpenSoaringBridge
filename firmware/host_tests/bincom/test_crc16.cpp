// 1:1 port of classic_flarm_igc/tests/test_bincom.py::TestCRC16
#include <array>
#include <cstdint>

#include <gtest/gtest.h>

#include "bincom/crc16.hpp"

using namespace bincom;

TEST(CRC16, Empty) {
    EXPECT_EQ(crc16_ccitt({}), 0x0000);
}

TEST(CRC16, KnownValue) {
    // CRC-16-CCITT of "123456789" with init=0x0000 is 0x31C3.
    static constexpr std::array<std::uint8_t, 9> kInput = {
        '1', '2', '3', '4', '5', '6', '7', '8', '9'
    };
    EXPECT_EQ(crc16_ccitt(kInput), 0x31C3);
}

TEST(CRC16, Incremental) {
    // CRC can be computed incrementally.
    static constexpr std::array<std::uint8_t, 11> kData = {
        'H', 'e', 'l', 'l', 'o', ' ', 'W', 'o', 'r', 'l', 'd'
    };
    const std::uint16_t full = crc16_ccitt(kData);
    const std::uint16_t partial = crc16_ccitt(std::span(kData).first(5));
    const std::uint16_t incremental = crc16_ccitt(std::span(kData).subspan(5), partial);
    EXPECT_EQ(full, incremental);
}
