#include "rf_test/logic.hpp"

#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "nmea/checksum.hpp"

using namespace rf_test;

namespace {

const Mac kPhone  = {0xAA, 0xBB, 0xCC, 0x00, 0x00, 0x01};
const Mac kLaptop = {0xAA, 0xBB, 0xCC, 0x00, 0x00, 0x02};

Mac mac_n(std::uint8_t n) { return {0x02, 0, 0, 0, 0, n}; }

const WifiTable::Client* row(const WifiTable& t, const Mac& mac) {
    for (const auto& c : t.clients()) {
        if (c.used && c.mac == mac) return &c;
    }
    return nullptr;
}

std::size_t rows(const WifiTable& t) {
    std::size_t n = 0;
    for (const auto& c : t.clients()) n += c.used ? 1 : 0;
    return n;
}

void poll(WifiTable& t, const std::vector<StaReading>& stations, std::uint32_t now_s = 1) {
    t.on_poll(stations, now_s);
}

}  // namespace

TEST(RssiValid, RejectsTheDriversNoReadingValues) {
    EXPECT_FALSE(rssi_valid(0));
    EXPECT_FALSE(rssi_valid(127));
    EXPECT_FALSE(rssi_valid(-128));
    EXPECT_TRUE(rssi_valid(-127));
    EXPECT_TRUE(rssi_valid(-1));
    EXPECT_TRUE(rssi_valid(3));  // IDF: "can be slightly positive" at very close range
}

TEST(RecordRssi, TracksLatestWorstAndAverage) {
    LinkStats l;
    record_rssi(l, -60);
    record_rssi(l, -80);
    record_rssi(l, -70);
    EXPECT_EQ(l.rssi, -70);
    EXPECT_EQ(l.worst, -80);
    EXPECT_EQ(l.samples, 3u);
    EXPECT_EQ(l.rssi_sum, -210);
}

TEST(RecordRssi, FirstReadingSetsWorstRatherThanComparingWithTheZeroDefault) {
    LinkStats l;
    record_rssi(l, 3);
    EXPECT_EQ(l.worst, 3);
    record_rssi(l, -55);
    EXPECT_EQ(l.worst, -55);
}

TEST(RecordRssi, NoReadingValuesAreIgnored) {
    LinkStats l;
    record_rssi(l, -60);
    record_rssi(l, 0);
    record_rssi(l, 127);
    EXPECT_EQ(l.rssi, -60);
    EXPECT_EQ(l.worst, -60);
    EXPECT_EQ(l.samples, 1u);
}

TEST(RecordBleRssi, FloorIsInclusive) {
    LinkStats l;
    record_ble_rssi(l, -101);
    EXPECT_EQ(l.samples, 0u);
    record_ble_rssi(l, -100);
    EXPECT_EQ(l.samples, 1u);
    EXPECT_EQ(l.worst, -100);
}

TEST(RecordBleRssi, KeepsTheLastGoodReadingWhenOneIsRejected) {
    LinkStats l;
    record_ble_rssi(l, -58);
    record_ble_rssi(l, -113);
    EXPECT_EQ(l.rssi, -58);
}

TEST(RecordBleRssi, CapturedBenchSeriesGivesAnHonestWorstAndAverage) {
    // 31 one-second readings, phone still on the bench, 2026-11-05.
    const std::vector<int> series = {
        -57, -57, -56, -58, -58, -57, -56, -107, -113, -54, -57, -58, -112, -108, -62, -58,
        -55, -59, -53, -77, -60, -61, -66, -54, -75, -63, -63, -63, -56, -105, -58};
    LinkStats l;
    for (const int r : series) record_ble_rssi(l, r);
    EXPECT_EQ(l.samples, 26u);
    EXPECT_EQ(l.worst, -77);
    EXPECT_EQ(l.rssi_sum / static_cast<std::int64_t>(l.samples), -59);  // median is -58
}

TEST(WifiTable, LeaveCountsOneDropoutAndKeepsTheRow) {
    WifiTable t;
    t.on_join(kPhone, 1);
    poll(t, {{kPhone, -62}});
    t.on_leave(kPhone, 8, 2);

    const auto* c = row(t, kPhone);
    ASSERT_NE(c, nullptr);
    EXPECT_FALSE(c->link.connected);
    EXPECT_EQ(c->link.disconnects, 1u);
    EXPECT_EQ(c->link.last_reason, 8);
    EXPECT_EQ(c->link.worst, -62);
}

TEST(WifiTable, CountersSurviveReconnection) {
    WifiTable t;
    t.on_join(kPhone, 1);
    poll(t, {{kPhone, -75}});
    t.on_leave(kPhone, 4, 2);
    t.on_join(kPhone, 3);
    poll(t, {{kPhone, -55}});

    const auto* c = row(t, kPhone);
    ASSERT_NE(c, nullptr);
    EXPECT_TRUE(c->link.connected);
    EXPECT_EQ(c->link.disconnects, 1u);
    EXPECT_EQ(c->link.worst, -75);
    EXPECT_EQ(rows(t), 1u);
}

TEST(WifiTable, PollDoesNotCountADropoutWhenAStationDisappears) {
    WifiTable t;
    t.on_join(kPhone, 1);
    poll(t, {{kPhone, -62}});
    poll(t, {});  // gone from the list; the leave event has not arrived yet

    const auto* c = row(t, kPhone);
    ASSERT_NE(c, nullptr);
    EXPECT_FALSE(c->link.connected);
    EXPECT_EQ(c->link.disconnects, 0u);

    t.on_leave(kPhone, 2, 2);
    EXPECT_EQ(row(t, kPhone)->link.disconnects, 1u);
}

TEST(WifiTable, RejoinWithoutLeaveCountsAsADropout) {
    WifiTable t;
    t.on_join(kPhone, 1);
    t.on_join(kPhone, 2);

    const auto* c = row(t, kPhone);
    ASSERT_NE(c, nullptr);
    EXPECT_EQ(c->link.disconnects, 1u);
    EXPECT_EQ(c->link.last_reason, kReasonSilentRejoin);
    EXPECT_TRUE(c->link.connected);
}

TEST(WifiTable, PollBeforeTheJoinEventIsNotARejoin) {
    WifiTable t;
    poll(t, {{kPhone, -62}});  // the driver lists the station before the event lands
    t.on_join(kPhone, 2);
    EXPECT_EQ(row(t, kPhone)->link.disconnects, 0u);
}

TEST(WifiTable, LeaveFromAnUnknownStationStillCounts) {
    WifiTable t;
    t.on_leave(kPhone, 8, 1);
    ASSERT_NE(row(t, kPhone), nullptr);
    EXPECT_EQ(row(t, kPhone)->link.disconnects, 1u);
}

TEST(WifiTable, FullTableEvictsTheOldestDisconnectedRow) {
    WifiTable t;
    for (std::uint8_t i = 0; i < WifiTable::kMaxClients; ++i) {
        t.on_join(mac_n(i), 10u + i);
        t.on_leave(mac_n(i), 8, 10u + i);
    }
    t.on_join(kPhone, 100);

    EXPECT_EQ(rows(t), WifiTable::kMaxClients);
    EXPECT_EQ(row(t, mac_n(0)), nullptr);
    EXPECT_NE(row(t, mac_n(1)), nullptr);
    EXPECT_NE(row(t, kPhone), nullptr);
}

TEST(WifiTable, ConnectedClientsAreNeverEvicted) {
    WifiTable t;
    for (std::uint8_t i = 0; i < WifiTable::kMaxClients; ++i) t.on_join(mac_n(i), 1);
    t.on_join(kPhone, 2);

    EXPECT_EQ(row(t, kPhone), nullptr);
    EXPECT_EQ(rows(t), WifiTable::kMaxClients);
}

TEST(WifiTable, ResetKeepsConnectedClientsAndDropsTheRest) {
    WifiTable t;
    t.on_join(kPhone, 1);
    t.on_join(kLaptop, 1);
    poll(t, {{kPhone, -80}, {kLaptop, -70}});
    t.on_leave(kLaptop, 8, 2);
    t.on_leave(kPhone, 4, 2);
    t.on_join(kPhone, 3);
    poll(t, {{kPhone, -80}});

    t.reset();

    EXPECT_EQ(row(t, kLaptop), nullptr);
    const auto* c = row(t, kPhone);
    ASSERT_NE(c, nullptr);
    EXPECT_TRUE(c->link.connected);
    EXPECT_EQ(c->link.disconnects, 0u);
    EXPECT_EQ(c->link.last_reason, 0);
    EXPECT_EQ(c->link.samples, 0u);

    // Measuring restarts from the next reading, not from the old worst.
    poll(t, {{kPhone, -50}});
    EXPECT_EQ(row(t, kPhone)->link.worst, -50);
}

TEST(WifiTable, ResetKeepsTheJoinStateSoTheNextLeaveCountsOnce) {
    WifiTable t;
    t.on_join(kPhone, 1);
    poll(t, {{kPhone, -60}});
    t.reset();
    t.on_leave(kPhone, 8, 2);
    t.on_join(kPhone, 3);
    EXPECT_EQ(row(t, kPhone)->link.disconnects, 1u);
}

TEST(TestStream, OffByDefault) {
    TestStream s;
    EXPECT_FALSE(s.enabled);
    EXPECT_FALSE(s.should_send(false));
}

TEST(TestStream, RefusesToStartWhileRealNmeaFlows) {
    TestStream s;
    EXPECT_FALSE(s.set(true, /*real_nmea=*/true));
    EXPECT_FALSE(s.enabled);
    EXPECT_TRUE(s.stopped_by_nmea);
}

TEST(TestStream, StopsItselfWhenRealNmeaAppears) {
    TestStream s;
    ASSERT_TRUE(s.set(true, false));
    EXPECT_TRUE(s.should_send(false));
    EXPECT_FALSE(s.should_send(true));
    EXPECT_FALSE(s.enabled);
    EXPECT_TRUE(s.stopped_by_nmea);
    EXPECT_FALSE(s.should_send(false));  // stays off once real NMEA has gone again
}

TEST(TestStream, TurningOffAlwaysWorksAndClearsTheStopFlag) {
    TestStream s;
    s.set(true, true);
    EXPECT_TRUE(s.set(false, true));
    EXPECT_FALSE(s.stopped_by_nmea);
}

TEST(DummySentences, AllCarryAValidChecksumAndNoLineEnding) {
    for (const std::uint32_t tick : {0u, 1u, 59u, 3599u, 86399u, 86400u, 4000000000u}) {
        for (const auto& s : dummy_sentences(tick)) {
            EXPECT_EQ(s.front(), '$') << s;
            EXPECT_TRUE(nmea::verify(s)) << s;
            EXPECT_EQ(s[s.size() - 3], '*') << s;  // ble_nmea then adds no second checksum
            EXPECT_EQ(s.find_first_of("\r\n"), std::string::npos) << s;
            EXPECT_LE(s.size(), 82u) << s;  // NMEA 0183 sentence limit
        }
    }
}

TEST(DummySentences, ClockAdvancesAndWrapsAtMidnight) {
    EXPECT_EQ(dummy_sentences(0)[0].substr(0, 16), "$GPGGA,000000.00");
    EXPECT_EQ(dummy_sentences(3661)[0].substr(0, 16), "$GPGGA,010101.00");
    EXPECT_EQ(dummy_sentences(3661)[1].substr(0, 16), "$GPRMC,010101.00");
    EXPECT_EQ(dummy_sentences(86400)[0].substr(0, 16), "$GPGGA,000000.00");
}

TEST(DummySentences, ReportNoTrafficAndNoMovement) {
    const auto s = dummy_sentences(5);
    EXPECT_NE(s[1].find(",0.0,0.0,"), std::string::npos) << s[1];
    EXPECT_EQ(s[2].rfind("$PFLAU,0,", 0), 0u) << s[2];
}

TEST(Reset, ClearsCountersButLeavesTheStreamRunning) {
    State st;
    st.stream.set(true, false);
    st.ble.connected = true;
    record_rssi(st.ble, -80);
    st.ble.disconnects = 3;

    reset(st, 42);

    EXPECT_TRUE(st.stream.enabled);
    EXPECT_TRUE(st.ble.connected);
    EXPECT_EQ(st.ble.samples, 0u);
    EXPECT_EQ(st.ble.disconnects, 0u);
    EXPECT_EQ(st.reset_at_s, 42u);
}

TEST(ToJson, EmptyState) {
    State st;
    EXPECT_EQ(to_json(st, 7),
              R"({"uptime_s":7,"since_reset_s":7,"wifi":[],)"
              R"("ble":{"enabled":false,"subscribed":false,"notifies":0,)"
              R"("connected":false,"rssi":null,"worst":null,)"
              R"("avg":null,"samples":0,"disconnects":0,"last_reason":0},)"
              R"("stream":{"enabled":false,"stopped_by_nmea":false,"lines":0}})");
}

TEST(ToJson, ConnectedClientAndBleLink) {
    State st;
    st.ble_enabled = true;
    st.ble_subscribed = true;
    st.ble_notifies = 12;
    st.ble.connected = true;
    record_rssi(st.ble, -71);
    st.wifi.on_join(kPhone, 1);
    st.wifi.on_poll(std::vector<StaReading>{{kPhone, -60}}, 1);
    st.wifi.on_poll(std::vector<StaReading>{{kPhone, -70}}, 2);
    st.reset_at_s = 10;

    const std::string j = to_json(st, 30);
    EXPECT_NE(j.find(R"("since_reset_s":20)"), std::string::npos) << j;
    EXPECT_NE(j.find(R"("wifi":[{"mac":"aa:bb:cc:00:00:01","connected":true,"rssi":-70,)"
                     R"("worst":-70,"avg":-65,"samples":2,"disconnects":0,"last_reason":0}])"),
              std::string::npos) << j;
    EXPECT_NE(j.find(R"("ble":{"enabled":true,"subscribed":true,"notifies":12,)"
                     R"("connected":true,"rssi":-71,"worst":-71,)"),
              std::string::npos) << j;
}

TEST(ToJson, DisconnectedClientShowsNoLiveRssiButKeepsItsWorst) {
    State st;
    st.wifi.on_join(kPhone, 1);
    st.wifi.on_poll(std::vector<StaReading>{{kPhone, -77}}, 1);
    st.wifi.on_leave(kPhone, 2, 2);

    const std::string j = to_json(st, 3);
    EXPECT_NE(j.find(R"("connected":false,"rssi":null,"worst":-77,)"), std::string::npos) << j;
    EXPECT_NE(j.find(R"("disconnects":1,"last_reason":2)"), std::string::npos) << j;
}

TEST(ToJson, FitsAFullTableWithLargeCounters) {
    State st;
    for (std::uint8_t i = 0; i < WifiTable::kMaxClients; ++i) st.wifi.on_join(mac_n(i), 1);
    st.ble.disconnects = 4294967295u;
    st.ble.last_reason = kReasonSilentRejoin;
    const std::string j = to_json(st, 4294967295u);
    EXPECT_EQ(j.back(), '}');
    EXPECT_NE(j.find(R"("disconnects":4294967295,"last_reason":65535)"), std::string::npos) << j;
}
