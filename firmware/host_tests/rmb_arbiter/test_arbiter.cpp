#include <gtest/gtest.h>

#include "rmb_arbiter/arbiter.hpp"

using namespace rmb_arbiter;

namespace {

constexpr std::int64_t S = 1'000'000;  // one second in microseconds

constexpr const char* BRIDGE_LINE = "$GPRMB,A,0.0,L,,WP1,0,0,0,0,A";
constexpr const char* TCP_LINE    = "$GPRMB,A,0.1,R,,WPT,,,,,,A*3F";
constexpr const char* BLE_LINE    = "$GPRMB,A,0.2,L,,BLE,,,,,,A*1C";

}  // namespace

TEST(RmbArbiter, NothingSubmittedReturnsNone) {
    Arbiter a;
    const auto p = a.pick(0);
    EXPECT_EQ(p.source, Source::None);
    EXPECT_TRUE(p.line.empty());
}

TEST(RmbArbiter, BridgeOnlyWinsIfFresh) {
    Arbiter a;
    a.submit(Source::Bridge, BRIDGE_LINE, /*has_checksum=*/false, 0);
    const auto p = a.pick(1 * S);
    EXPECT_EQ(p.source, Source::Bridge);
    EXPECT_EQ(p.line, BRIDGE_LINE);
    EXPECT_FALSE(p.has_checksum);
}

TEST(RmbArbiter, TcpOverridesBridge) {
    Arbiter a;
    a.submit(Source::Bridge, BRIDGE_LINE, false, 0);
    a.submit(Source::TcpFlarm,    TCP_LINE,    true,  1 * S);
    const auto p = a.pick(1 * S);
    EXPECT_EQ(p.source, Source::TcpFlarm);
    EXPECT_EQ(p.line, TCP_LINE);
    EXPECT_TRUE(p.has_checksum);
}

TEST(RmbArbiter, BleOverridesBridge) {
    Arbiter a;
    a.submit(Source::Bridge, BRIDGE_LINE, false, 0);
    a.submit(Source::Ble,    BLE_LINE,    true,  1 * S);
    EXPECT_EQ(a.pick(1 * S).source, Source::Ble);
}

TEST(RmbArbiter, MostRecentExternalWins) {
    Arbiter a;
    a.submit(Source::TcpFlarm, TCP_LINE, true, 1 * S);
    a.submit(Source::Ble, BLE_LINE, true, 2 * S);
    EXPECT_EQ(a.pick(2 * S).source, Source::Ble);

    a.submit(Source::TcpFlarm, TCP_LINE, true, 3 * S);
    EXPECT_EQ(a.pick(3 * S).source, Source::TcpFlarm);
}

TEST(RmbArbiter, ExternalFallbackToBridgeAfterStale) {
    Arbiter a;
    a.submit(Source::Bridge, BRIDGE_LINE, false, 0);
    a.submit(Source::TcpFlarm,    TCP_LINE,    true,  0);
    // Inside the 3 s staleness window.
    EXPECT_EQ(a.pick(2 * S).source, Source::TcpFlarm);
    // Past it — bridge takes over because it's within the (wider) bridge window.
    EXPECT_EQ(a.pick(5 * S).source, Source::Bridge);
}

TEST(RmbArbiter, AllStaleReturnsNone) {
    Arbiter a;
    a.submit(Source::Bridge, BRIDGE_LINE, false, 0);
    a.submit(Source::TcpFlarm,    TCP_LINE,    true,  0);
    a.submit(Source::Ble,    BLE_LINE,    true,  0);
    // Well beyond every window.
    EXPECT_EQ(a.pick(60 * S).source, Source::None);
}

TEST(RmbArbiter, ForceBridgePinsBridgeEvenWithExternal) {
    Arbiter a;
    a.set_force_bridge(true);
    a.submit(Source::Bridge, BRIDGE_LINE, false, 0);
    a.submit(Source::TcpFlarm,    TCP_LINE,    true,  0);
    EXPECT_EQ(a.pick(1 * S).source, Source::Bridge);

    // Once the pilot lifts the pin, external rules again.
    a.set_force_bridge(false);
    EXPECT_EQ(a.pick(1 * S).source, Source::TcpFlarm);
}

TEST(RmbArbiter, ForceBridgeFallsToNoneIfBridgeStale) {
    Arbiter a;
    a.set_force_bridge(true);
    a.submit(Source::Bridge, BRIDGE_LINE, false, 0);
    a.submit(Source::TcpFlarm,    TCP_LINE,    true,  60 * S);
    // Bridge stale (well past 10 s default), external ignored by force flag.
    EXPECT_EQ(a.pick(60 * S).source, Source::None);
}

TEST(RmbArbiter, EmptyLineIgnored) {
    Arbiter a;
    a.submit(Source::TcpFlarm, "", true, 0);
    EXPECT_EQ(a.pick(0).source, Source::None);
}

TEST(RmbArbiter, CustomStalenessRespected) {
    Arbiter a;
    a.set_external_stale_us(500 * 1000);  // 0.5 s
    a.submit(Source::TcpFlarm, TCP_LINE, true, 0);
    EXPECT_EQ(a.pick(400 * 1000).source, Source::TcpFlarm);
    EXPECT_EQ(a.pick(600 * 1000).source, Source::None);
}

TEST(RmbArbiter, SourceNameLabels) {
    EXPECT_STREQ(source_name(Source::None),     "none");
    EXPECT_STREQ(source_name(Source::Bridge),   "bridge");
    EXPECT_STREQ(source_name(Source::TcpFlarm), "tcp_flarm");
    EXPECT_STREQ(source_name(Source::TcpLx),    "tcp_lx");
    EXPECT_STREQ(source_name(Source::Ble),      "ble");
}

TEST(RmbArbiter, TcpLxOverridesBridge) {
    Arbiter a;
    a.submit(Source::Bridge, BRIDGE_LINE, false, 0);
    a.submit(Source::TcpLx,  TCP_LINE,    true,  1 * S);
    EXPECT_EQ(a.pick(1 * S).source, Source::TcpLx);
}

TEST(RmbArbiter, TcpFlarmAndTcpLxIndependentMostRecentWins) {
    Arbiter a;
    a.submit(Source::TcpFlarm, TCP_LINE, true, 1 * S);
    a.submit(Source::TcpLx,    BLE_LINE, true, 2 * S);
    EXPECT_EQ(a.pick(2 * S).source, Source::TcpLx);

    a.submit(Source::TcpFlarm, TCP_LINE, true, 3 * S);
    EXPECT_EQ(a.pick(3 * S).source, Source::TcpFlarm);
}
