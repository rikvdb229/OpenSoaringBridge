#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <gtest/gtest.h>

#include "bincom/constants.hpp"
#include "bincom/frame.hpp"
#include "fake_transport.hpp"
#include "flarm_session/session.hpp"

using namespace flarm_session;

namespace {

std::string to_string(const std::vector<std::uint8_t>& bytes) {
    return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

}  // namespace

TEST(SendNmea, PFLAXProducesExactBytes) {
    FakeTransport t;
    send_nmea(t, "PFLAX");
    EXPECT_EQ(to_string(t.written()), "$PFLAX*43\r\n");
}

TEST(SendNmea, LeadingDollarIsStripped) {
    FakeTransport t;
    send_nmea(t, "$PFLAX");
    EXPECT_EQ(to_string(t.written()), "$PFLAX*43\r\n");
}

TEST(ReadNmea, CompleteLineReturnsContents) {
    FakeTransport t;
    t.push_rx_str("$PFLAX,A*2B\r\n");  // any checksum — read_nmea does not verify; validation is caller's job
    auto line = read_nmea(t, 100);
    ASSERT_TRUE(line.has_value());
    EXPECT_TRUE(line->find("PFLAX,A") != std::string::npos);
}

TEST(ReadNmea, TimeoutReturnsNullopt) {
    FakeTransport t;
    auto line = read_nmea(t, 10);
    EXPECT_FALSE(line.has_value());
}

TEST(SendFrame, BuildsExpectedBincomBytesAndIncrementsSeq) {
    FakeTransport t;
    std::uint16_t seq = 0;
    const std::uint16_t used = send_frame(t, seq, bincom::MSG_PING);
    EXPECT_EQ(used, 1);
    EXPECT_EQ(seq, 1);
    ASSERT_FALSE(t.written().empty());
    EXPECT_EQ(t.written()[0], bincom::START_FRAME);

    // Parse what we wrote back.
    const std::vector<std::uint8_t> body(t.written().begin() + 1, t.written().end());
    const auto unescaped = bincom::unescape(body);
    const auto parsed = bincom::parse_frame(unescaped);
    ASSERT_TRUE(parsed.has_value());
    EXPECT_EQ(parsed->msg_type, bincom::MSG_PING);
    EXPECT_EQ(parsed->seq, 1);
}

TEST(RecvFrame, RoundtripThroughFakeTransport) {
    FakeTransport t;
    // Simulate FLARM sending an ACK with payload echoing seq=42.
    const std::vector<std::uint8_t> ack_payload = {42, 0};  // LE 42
    const auto frame = bincom::build_frame(bincom::MSG_ACK, ack_payload, 7);
    t.push_rx(frame);

    auto parsed = recv_frame(t, 1000);
    ASSERT_TRUE(parsed.has_value());
    EXPECT_EQ(parsed->msg_type, bincom::MSG_ACK);
    EXPECT_EQ(parsed->seq, 7);
    EXPECT_EQ(parsed->payload, ack_payload);
}

TEST(RecvFrame, ResyncsPastGarbage) {
    FakeTransport t;
    t.push_rx_str("garbagegarbage");
    const auto frame = bincom::build_frame(bincom::MSG_NACK, {}, 3);
    t.push_rx(frame);

    auto parsed = recv_frame(t, 1000);
    ASSERT_TRUE(parsed.has_value());
    EXPECT_EQ(parsed->msg_type, bincom::MSG_NACK);
}

TEST(WaitForAck, MatchingSeqReturnsTrue) {
    FakeTransport t;
    const std::vector<std::uint8_t> payload = {0x2A, 0x00};  // seq=42 LE
    const auto frame = bincom::build_frame(bincom::MSG_ACK, payload, 99);
    t.push_rx(frame);
    EXPECT_TRUE(wait_for_ack(t, 42, 1000));
}

TEST(WaitForAck, MismatchedSeqReturnsFalse) {
    FakeTransport t;
    const std::vector<std::uint8_t> payload = {0x01, 0x00};
    const auto frame = bincom::build_frame(bincom::MSG_ACK, payload, 99);
    t.push_rx(frame);
    EXPECT_FALSE(wait_for_ack(t, 42, 1000));
}

TEST(WaitForAck, EmptyPayloadIsAccepted) {
    // Matches transport.py:160 — ACK without seq echo is accepted.
    FakeTransport t;
    const auto frame = bincom::build_frame(bincom::MSG_ACK, {}, 1);
    t.push_rx(frame);
    EXPECT_TRUE(wait_for_ack(t, 42, 1000));
}

TEST(WaitForAck, NackReturnsFalse) {
    FakeTransport t;
    const auto frame = bincom::build_frame(bincom::MSG_NACK, {}, 1);
    t.push_rx(frame);
    EXPECT_FALSE(wait_for_ack(t, 1, 1000));
}

TEST(ParseRecordInfo, FourPartFormatUsesDatePartOne) {
    // Format: "filename|date|start|duration" → use parts[1..3]
    const std::string text = "flight001.igc|2024-03-15|10:23:45|02:15:30";
    const std::span<const std::uint8_t> payload(
        reinterpret_cast<const std::uint8_t*>(text.data()), text.size());
    auto fi = FlarmDevice::parse_record_info(5, payload);
    ASSERT_TRUE(fi.has_value());
    EXPECT_EQ(fi->index, 5);
    EXPECT_EQ(fi->date, "2024-03-15");
    EXPECT_EQ(fi->start_time, "10:23:45");
    EXPECT_EQ(fi->duration, "02:15:30");
}

TEST(ParseRecordInfo, ThreePartFormatUsesDatePartZero) {
    const std::string text = "2024-03-15|10:23:45|02:15:30";
    const std::span<const std::uint8_t> payload(
        reinterpret_cast<const std::uint8_t*>(text.data()), text.size());
    auto fi = FlarmDevice::parse_record_info(3, payload);
    ASSERT_TRUE(fi.has_value());
    EXPECT_EQ(fi->index, 3);
    EXPECT_EQ(fi->date, "2024-03-15");
    EXPECT_EQ(fi->start_time, "10:23:45");
    EXPECT_EQ(fi->duration, "02:15:30");
}

TEST(ParseRecordInfo, FallbackOnUnrecognizedPayload) {
    const std::string text = "strange_no_pipes";
    const std::span<const std::uint8_t> payload(
        reinterpret_cast<const std::uint8_t*>(text.data()), text.size());
    auto fi = FlarmDevice::parse_record_info(1, payload);
    ASSERT_TRUE(fi.has_value());
    EXPECT_EQ(fi->index, 1);
    EXPECT_EQ(fi->date, "strange_no_pipes");
    EXPECT_EQ(fi->start_time, "");
    EXPECT_EQ(fi->duration, "");
}

TEST(ParseRecordInfo, EmptyPayloadReturnsNullopt) {
    auto fi = FlarmDevice::parse_record_info(0, {});
    EXPECT_FALSE(fi.has_value());
}
