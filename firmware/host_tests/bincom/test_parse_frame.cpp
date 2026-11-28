// 1:1 port of classic_flarm_igc/tests/test_bincom.py::TestParseFrame
#include <cstdint>

#include <gtest/gtest.h>

#include "bincom/crc16.hpp"
#include "bincom/frame.hpp"

using namespace bincom;

namespace {

// Build a header in the same byte layout used by classic_flarm_igc/bincom.py,
// returning a vector that can be fed directly to parse_frame.
bytes make_header(std::uint16_t length,
                  std::uint16_t seq,
                  std::uint8_t msg_type,
                  std::uint16_t crc) {
    bytes out;
    out.reserve(HEADER_SIZE);
    out.push_back(static_cast<std::uint8_t>(length & 0xFF));
    out.push_back(static_cast<std::uint8_t>((length >> 8) & 0xFF));
    out.push_back(VERSION);
    out.push_back(static_cast<std::uint8_t>(seq & 0xFF));
    out.push_back(static_cast<std::uint8_t>((seq >> 8) & 0xFF));
    out.push_back(msg_type);
    out.push_back(static_cast<std::uint8_t>(crc & 0xFF));
    out.push_back(static_cast<std::uint8_t>((crc >> 8) & 0xFF));
    return out;
}

}  // namespace

TEST(ParseFrame, ValidFrame) {
    const bytes payload = {'t', 'e', 's', 't'};
    const std::uint8_t msg_type = MSG_ACK;
    const std::uint16_t seq = 42;
    const std::uint16_t length = static_cast<std::uint16_t>(HEADER_SIZE + payload.size());

    bytes crc_input;
    crc_input.push_back(static_cast<std::uint8_t>(length & 0xFF));
    crc_input.push_back(static_cast<std::uint8_t>((length >> 8) & 0xFF));
    crc_input.push_back(VERSION);
    crc_input.push_back(static_cast<std::uint8_t>(seq & 0xFF));
    crc_input.push_back(static_cast<std::uint8_t>((seq >> 8) & 0xFF));
    crc_input.push_back(msg_type);
    crc_input.insert(crc_input.end(), payload.begin(), payload.end());
    const std::uint16_t crc = crc16_ccitt(crc_input);

    bytes frame = make_header(length, seq, msg_type, crc);
    frame.insert(frame.end(), payload.begin(), payload.end());

    const auto parsed = parse_frame(frame);
    ASSERT_TRUE(parsed.has_value());
    EXPECT_EQ(parsed->msg_type, msg_type);
    EXPECT_EQ(parsed->payload, payload);
    EXPECT_EQ(parsed->seq, seq);
}

TEST(ParseFrame, TooShort) {
    const bytes data = {0x00, 0x01, 0x02};
    EXPECT_FALSE(parse_frame(data).has_value());
}

TEST(ParseFrame, WrongCRC) {
    const std::uint16_t length = HEADER_SIZE;
    const bytes frame = make_header(length, 1, MSG_PING, 0xDEAD);
    EXPECT_FALSE(parse_frame(frame).has_value());
}

TEST(ParseFrame, WrongLength) {
    const bytes payload = {'d', 'a', 't', 'a'};
    const std::uint16_t wrong_length = 99;

    bytes crc_input;
    crc_input.push_back(static_cast<std::uint8_t>(wrong_length & 0xFF));
    crc_input.push_back(static_cast<std::uint8_t>((wrong_length >> 8) & 0xFF));
    crc_input.push_back(VERSION);
    crc_input.push_back(0x01);
    crc_input.push_back(0x00);
    crc_input.push_back(MSG_ACK);
    crc_input.insert(crc_input.end(), payload.begin(), payload.end());
    const std::uint16_t crc = crc16_ccitt(crc_input);

    bytes frame = make_header(wrong_length, 1, MSG_ACK, crc);
    frame.insert(frame.end(), payload.begin(), payload.end());

    EXPECT_FALSE(parse_frame(frame).has_value());
}

TEST(ParseFrame, NackFrame) {
    const bytes frame = build_frame(MSG_NACK, {}, 5);
    const bytes body(frame.begin() + 1, frame.end());
    const bytes unescaped = unescape(body);
    const auto parsed = parse_frame(unescaped);
    ASSERT_TRUE(parsed.has_value());
    EXPECT_EQ(parsed->msg_type, MSG_NACK);
}
