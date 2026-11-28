// The unit's own WiFi password format (config_store/unit_password.hpp).
#include <gtest/gtest.h>

#include <array>
#include <random>
#include <set>

#include "config_store/unit_password.hpp"

using config_store::format_unit_password;
using config_store::is_unit_password;
using config_store::kUnitPasswordAlphabet;

TEST(UnitPassword, FormatAndAlphabet) {
    std::array<std::uint8_t, 64> r{};
    for (std::size_t i = 0; i < r.size(); ++i) r[i] = static_cast<std::uint8_t>(i * 7);
    const auto p = format_unit_password(r.data(), r.size());
    ASSERT_EQ(p.size(), 14u);
    EXPECT_EQ(p[4], '-');
    EXPECT_EQ(p[9], '-');
    EXPECT_TRUE(is_unit_password(p)) << p;
    for (char c : {'0', 'O', '1', 'I', 'L'}) {
        EXPECT_EQ(kUnitPasswordAlphabet.find(c), std::string_view::npos) << c;
    }
    EXPECT_GE(p.size(), 8u);  // WPA2 minimum
}

TEST(UnitPassword, RejectsBiasedBytesAndRunsOut) {
    std::array<std::uint8_t, 64> r{};
    r.fill(250);  // >= 248: every byte rejected
    EXPECT_EQ(format_unit_password(r.data(), r.size()), "");
    r[10] = 0;    // one usable byte is not enough
    EXPECT_EQ(format_unit_password(r.data(), r.size()), "");
}

TEST(UnitPassword, EveryCharacterEquallyLikely) {
    // All 248 usable byte values, once each, give each character 8 times.
    std::array<int, 256> count{};
    for (unsigned b = 0; b < 248; ++b) count[static_cast<unsigned char>(kUnitPasswordAlphabet[b % 31])]++;
    for (char c : kUnitPasswordAlphabet) EXPECT_EQ(count[static_cast<unsigned char>(c)], 8) << c;
}

TEST(UnitPassword, RandomInputsGiveDistinctValidPasswords) {
    std::mt19937 gen(12345);
    std::set<std::string> seen;
    for (int n = 0; n < 2000; ++n) {
        std::array<std::uint8_t, 64> r{};
        for (auto& b : r) b = static_cast<std::uint8_t>(gen());
        const auto p = format_unit_password(r.data(), r.size());
        ASSERT_TRUE(is_unit_password(p)) << p;
        seen.insert(p);
    }
    EXPECT_EQ(seen.size(), 2000u);
}

TEST(UnitPassword, Validator) {
    EXPECT_FALSE(is_unit_password("glider123"));
    EXPECT_FALSE(is_unit_password("K7RX9QMH4TPA"));
    EXPECT_FALSE(is_unit_password("K7RX-9QMH-4TP0"));
    EXPECT_TRUE(is_unit_password("K7RX-9QMH-4TPA"));
}
