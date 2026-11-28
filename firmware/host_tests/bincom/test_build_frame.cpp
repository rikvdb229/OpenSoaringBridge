// 1:1 port of classic_flarm_igc/tests/test_bincom.py::TestBuildFrame
#include <cstdint>

#include <gtest/gtest.h>

#include "bincom/frame.hpp"

using namespace bincom;

TEST(BuildFrame, PingFrameStructure) {
    const bytes frame = build_frame(MSG_PING, {}, 1);
    ASSERT_GE(frame.size(), std::size_t{1} + HEADER_SIZE);
    EXPECT_EQ(frame[0], START_FRAME);
}

TEST(BuildFrame, PingFrameParseable) {
    const bytes frame = build_frame(MSG_PING, {}, 1);
    ASSERT_FALSE(frame.empty());
    EXPECT_EQ(frame[0], START_FRAME);
    const bytes body(frame.begin() + 1, frame.end());
    const bytes unescaped = unescape(body);
    const auto parsed = parse_frame(unescaped);
    ASSERT_TRUE(parsed.has_value());
    EXPECT_EQ(parsed->msg_type, MSG_PING);
    EXPECT_TRUE(parsed->payload.empty());
    EXPECT_EQ(parsed->seq, 1);
}

TEST(BuildFrame, SelectRecordWithPayload) {
    const bytes payload = {5};
    const bytes frame = build_frame(MSG_SELECTRECORD, payload, 3);
    const bytes body(frame.begin() + 1, frame.end());
    const bytes unescaped = unescape(body);
    const auto parsed = parse_frame(unescaped);
    ASSERT_TRUE(parsed.has_value());
    EXPECT_EQ(parsed->msg_type, MSG_SELECTRECORD);
    EXPECT_EQ(parsed->payload, payload);
    EXPECT_EQ(parsed->seq, 3);
}

TEST(BuildFrame, FrameLengthField) {
    // Length field should equal HEADER_SIZE + payload length.
    const bytes payload = {0x01, 0x02, 0x03};
    const bytes frame = build_frame(MSG_GETIGCDATA, payload, 10);
    const bytes body(frame.begin() + 1, frame.end());
    const bytes unescaped = unescape(body);
    ASSERT_GE(unescaped.size(), std::size_t{2});
    const std::uint16_t length =
        static_cast<std::uint16_t>(unescaped[0]) |
        static_cast<std::uint16_t>(static_cast<std::uint16_t>(unescaped[1]) << 8);
    EXPECT_EQ(length, HEADER_SIZE + payload.size());
}

TEST(BuildFrame, VersionField) {
    const bytes frame = build_frame(MSG_PING, {}, 1);
    const bytes body(frame.begin() + 1, frame.end());
    const bytes unescaped = unescape(body);
    ASSERT_GE(unescaped.size(), std::size_t{3});
    EXPECT_EQ(unescaped[2], VERSION);
}
