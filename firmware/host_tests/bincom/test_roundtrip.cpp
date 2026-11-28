// 1:1 port of classic_flarm_igc/tests/test_bincom.py::TestRoundtrip
#include <cstdint>
#include <numeric>
#include <tuple>
#include <vector>

#include <gtest/gtest.h>

#include "bincom/frame.hpp"

using namespace bincom;

namespace {

struct Case {
    std::uint8_t msg_type;
    bytes payload;
    std::uint16_t seq;
};

bytes range_payload(std::size_t n) {
    bytes out(n);
    std::iota(out.begin(), out.end(), std::uint8_t{0});
    return out;
}

}  // namespace

class Roundtrip : public ::testing::TestWithParam<Case> {};

TEST_P(Roundtrip, BuildEscapeUnescapeParse) {
    const Case& c = GetParam();
    const bytes frame = build_frame(c.msg_type, c.payload, c.seq);
    ASSERT_FALSE(frame.empty());
    EXPECT_EQ(frame[0], START_FRAME);
    const bytes body(frame.begin() + 1, frame.end());
    const bytes unescaped = unescape(body);
    const auto parsed = parse_frame(unescaped);
    ASSERT_TRUE(parsed.has_value());
    EXPECT_EQ(parsed->msg_type, c.msg_type);
    EXPECT_EQ(parsed->payload, c.payload);
    EXPECT_EQ(parsed->seq, c.seq);
}

INSTANTIATE_TEST_SUITE_P(
    Cases,
    Roundtrip,
    ::testing::Values(
        Case{MSG_PING,         {},                                                    1},
        Case{MSG_ACK,          {},                                                  100},
        Case{MSG_SELECTRECORD, bytes{0},                                              2},
        Case{MSG_SELECTRECORD, bytes{255},                                            3},
        Case{MSG_GETIGCDATA,   range_payload(50),                                   999},
        // Payload containing special bytes
        Case{MSG_ACK,          bytes{START_FRAME, ESCAPE, 0x00, 0xFF},                7}
    )
);
