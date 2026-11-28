// 1:1 port of classic_flarm_igc/tests/test_bincom.py::TestEscaping
#include <cstdint>
#include <vector>

#include <gtest/gtest.h>

#include "bincom/frame.hpp"

using namespace bincom;

TEST(Escaping, NoSpecialBytes) {
    const bytes data = {0x01, 0x02, 0x03, 0x04};
    EXPECT_EQ(escape(data), data);
}

TEST(Escaping, EscapeStartFrame) {
    const bytes data = {START_FRAME};
    const bytes expected = {ESCAPE, ESC_START};
    EXPECT_EQ(escape(data), expected);
}

TEST(Escaping, EscapeEscapeByte) {
    const bytes data = {ESCAPE};
    const bytes expected = {ESCAPE, ESC_ESC};
    EXPECT_EQ(escape(data), expected);
}

TEST(Escaping, Mixed) {
    const bytes data = {0x01, START_FRAME, 0x02, ESCAPE, 0x03};
    const bytes expected = {0x01, ESCAPE, ESC_START, 0x02, ESCAPE, ESC_ESC, 0x03};
    EXPECT_EQ(escape(data), expected);
}

TEST(Escaping, Roundtrip) {
    // Escape then unescape returns original data.
    const bytes data = {START_FRAME, ESCAPE, 0x00, 0xFF, START_FRAME, ESCAPE};
    EXPECT_EQ(unescape(escape(data)), data);
}

TEST(Escaping, UnescapeNoSpecials) {
    const bytes data = {0x01, 0x02, 0x03};
    EXPECT_EQ(unescape(data), data);
}

TEST(Escaping, UnescapeStartFrame) {
    const bytes data = {ESCAPE, ESC_START};
    const bytes expected = {START_FRAME};
    EXPECT_EQ(unescape(data), expected);
}

TEST(Escaping, UnescapeEscape) {
    const bytes data = {ESCAPE, ESC_ESC};
    const bytes expected = {ESCAPE};
    EXPECT_EQ(unescape(data), expected);
}
