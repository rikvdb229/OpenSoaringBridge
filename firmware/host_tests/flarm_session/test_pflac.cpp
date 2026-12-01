#include <gtest/gtest.h>

#include <string>

#include "fake_transport.hpp"
#include "flarm_session/declaration.hpp"
#include "flarm_session/pflac.hpp"

using namespace flarm_session;

namespace {

std::string written_as_string(const FakeTransport& t) {
    const auto& v = t.written();
    return std::string(v.begin(), v.end());
}

}  // namespace

TEST(PflacAnswer, IdComesBackWithHexPrefix) {
    // Classic FLARM 7.43, bench 2026-12-01.
    EXPECT_TRUE(pflac_answer_matches("3E3E3E", "0x3E3E3E"));
    EXPECT_TRUE(pflac_answer_matches("FFFFFF", "0xFFFFFF"));
    EXPECT_TRUE(pflac_answer_matches("3e3e3e", "0x3E3E3E"));
}

TEST(PflacAnswer, KeptValueIsAMismatch) {
    EXPECT_FALSE(pflac_answer_matches("3E3E3E", "0xFFFFFF"));
    EXPECT_FALSE(pflac_answer_matches("1", "0"));
    EXPECT_FALSE(pflac_answer_matches("Jan Peeters", "Jan Peet"));
}

TEST(PflacAnswer, NumbersIgnoreLeadingZeros) {
    EXPECT_TRUE(pflac_answer_matches("2", "02"));
    EXPECT_TRUE(pflac_answer_matches("0", "0x000000"));
    EXPECT_TRUE(pflac_answer_matches("0", "0"));
    EXPECT_TRUE(pflac_answer_matches("25500", "25500"));
}

TEST(PflacAnswer, TextIgnoresCaseAndOuterBlanks) {
    EXPECT_TRUE(pflac_answer_matches("ab", "AB "));
    EXPECT_TRUE(pflac_answer_matches("", ""));
    EXPECT_FALSE(pflac_answer_matches("", "X"));
}

TEST(PflacGet, SuccessReturnsValue) {
    FakeTransport t;
    t.push_rx_str("$PFLAC,A,PILOT,Rik*7B\r\n");
    std::string err;
    auto val = pflac_get(t, "PILOT", 500, &err);
    ASSERT_TRUE(val.has_value());
    EXPECT_EQ(*val, "Rik");
    EXPECT_TRUE(err.empty());
    // TX: $PFLAC,R,PILOT*<cs>\r\n — sanity check the first few chars.
    const auto tx = written_as_string(t);
    EXPECT_NE(tx.find("$PFLAC,R,PILOT*"), std::string::npos);
    EXPECT_EQ(tx.back(), '\n');
}

TEST(PflacGet, ErrorAckReturnsNulloptWithReason) {
    FakeTransport t;
    t.push_rx_str("$PFLAC,A,ERROR,CFLAGS,not supported*00\r\n");
    std::string err;
    auto val = pflac_get(t, "CFLAGS", 500, &err);
    EXPECT_FALSE(val.has_value());
    EXPECT_EQ(err, "not supported");
}

TEST(PflacGet, TimeoutReturnsNulloptWithTimeoutReason) {
    FakeTransport t;  // no RX scripted
    std::string err;
    auto val = pflac_get(t, "PILOT", 5, &err);
    EXPECT_FALSE(val.has_value());
    EXPECT_EQ(err, "timeout");
}

TEST(PflacGet, IgnoresUnrelatedNmeaLines) {
    FakeTransport t;
    t.push_rx_str("$GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M*47\r\n");
    t.push_rx_str("$PFLAU,0,1,1,1,0*4F\r\n");
    t.push_rx_str("$PFLAC,A,PILOT,Rik*7B\r\n");
    auto val = pflac_get(t, "PILOT", 500);
    ASSERT_TRUE(val.has_value());
    EXPECT_EQ(*val, "Rik");
}

TEST(PflacGet, IgnoresAckForDifferentKey) {
    FakeTransport t;
    t.push_rx_str("$PFLAC,A,COPIL,Jane*00\r\n");   // stale ack for a different key
    t.push_rx_str("$PFLAC,A,PILOT,Rik*7B\r\n");
    auto val = pflac_get(t, "PILOT", 500);
    ASSERT_TRUE(val.has_value());
    EXPECT_EQ(*val, "Rik");
}

TEST(PflacSet, SuccessReturnsTrue) {
    FakeTransport t;
    t.push_rx_str("$PFLAC,A,PILOT,Rik*7B\r\n");
    std::string err;
    EXPECT_TRUE(pflac_set(t, "PILOT", "Rik", 500, &err));
    EXPECT_TRUE(err.empty());
    const auto tx = written_as_string(t);
    EXPECT_NE(tx.find("$PFLAC,S,PILOT,Rik*"), std::string::npos);
}

TEST(PflacSet, ErrorReturnsFalseWithReason) {
    FakeTransport t;
    t.push_rx_str("$PFLAC,A,ERROR,PRIV,invalid*00\r\n");
    std::string err;
    EXPECT_FALSE(pflac_set(t, "PRIV", "7", 500, &err));
    EXPECT_EQ(err, "invalid");
}

TEST(Probe, SupportedAndUnsupportedKeysRecorded) {
    // We only need a deterministic response for the first two keys to
    // assert the report encoding; the rest will time out with the FakeTransport.
    FakeTransport t;
    t.push_rx_str("$PFLAC,A,PILOT,Rik*7B\r\n");
    t.push_rx_str("$PFLAC,A,ERROR,COPIL,not-set*00\r\n");

    // timeout must be > longest queued ack in bytes, since read_nmea decrements
    // its budget per byte when the transport is non-blocking (FakeTransport).
    PflacProbeReport report;
    pflac_probe(t, report, 200);

    ASSERT_GE(report.entries.size(), 2u);
    EXPECT_EQ(report.entries[0].key, "PILOT");
    EXPECT_TRUE(report.entries[0].supported);
    EXPECT_EQ(report.entries[0].value, "Rik");

    EXPECT_EQ(report.entries[1].key, "COPIL");
    EXPECT_FALSE(report.entries[1].supported);
    EXPECT_EQ(report.entries[1].error, "not-set");

    // Third entry+ onward should be timeouts.
    EXPECT_FALSE(report.entries[2].supported);
    EXPECT_EQ(report.entries[2].error, "timeout");

    const auto md = format_probe_markdown(report, "FakeTransport test");
    EXPECT_NE(md.find("PILOT"), std::string::npos);
    EXPECT_NE(md.find("Rik"),   std::string::npos);
    EXPECT_NE(md.find("not-set"), std::string::npos);
}

TEST(Declaration, BuildsExpectedSequence) {
    Declaration d;
    d.pilot       = "Rik";
    d.glider_type = "LS-4";
    d.glider_id   = "OO-XYZ";
    d.task_name   = "Local";
    d.waypoints.push_back({"KORTR", 50.8410, 3.2710});
    d.waypoints.push_back({"TP1",   51.2000, 4.2000});
    d.waypoints.push_back({"KORTR", 50.8410, 3.2710});

    const auto lines = build_declaration_nmea(d);
    // The FLARM takes the first and last ADDWP as take-off and landing
    // (FTD-014), so the pilot's points sit between two "not given" lines.
    ASSERT_EQ(lines.size(), 9u);
    EXPECT_EQ(lines[0], "PFLAC,S,PILOT,Rik");
    EXPECT_EQ(lines[1], "PFLAC,S,GLIDERTYPE,LS-4");
    EXPECT_EQ(lines[2], "PFLAC,S,GLIDERID,OO-XYZ");
    EXPECT_EQ(lines[3], "PFLAC,S,NEWTASK,Local");
    EXPECT_EQ(lines[4], "PFLAC,S,ADDWP,0000000N,00000000E,TAKEOFF");
    EXPECT_EQ(lines[5], "PFLAC,S,ADDWP,5050460N,00316260E,KORTR");
    EXPECT_EQ(lines[6], "PFLAC,S,ADDWP,5112000N,00412000E,TP1");
    EXPECT_EQ(lines[7], "PFLAC,S,ADDWP,5050460N,00316260E,KORTR");
    EXPECT_EQ(lines[8], "PFLAC,S,ADDWP,0000000N,00000000E,LANDING");
}

TEST(Declaration, OmitsOptionalFieldsWhenEmpty) {
    Declaration d;
    d.pilot       = "Rik";
    d.glider_type = "LS-4";
    d.glider_id   = "OO-XYZ";
    d.task_name   = "x";
    const auto lines = build_declaration_nmea(d);
    for (const auto& l : lines) {
        EXPECT_EQ(l.find("COPIL"), std::string::npos);
        EXPECT_EQ(l.find("COMPID"), std::string::npos);
        EXPECT_EQ(l.find("COMPCLASS"), std::string::npos);
    }
}

TEST(Declaration, IncludesOptionalFieldsWhenPresent) {
    Declaration d;
    d.pilot       = "Rik";
    d.copilot     = "Jane";
    d.glider_type = "DG-300";
    d.glider_id   = "OO-ABC";
    d.comp_id     = "AB";
    d.comp_class  = "Club";
    d.task_name   = "x";
    const auto lines = build_declaration_nmea(d);
    ASSERT_GE(lines.size(), 7u);
    EXPECT_EQ(lines[0], "PFLAC,S,PILOT,Rik");
    EXPECT_EQ(lines[1], "PFLAC,S,COPIL,Jane");
    EXPECT_EQ(lines[2], "PFLAC,S,GLIDERTYPE,DG-300");
    EXPECT_EQ(lines[3], "PFLAC,S,GLIDERID,OO-ABC");
    EXPECT_EQ(lines[4], "PFLAC,S,COMPID,AB");
    EXPECT_EQ(lines[5], "PFLAC,S,COMPCLASS,Club");
}

TEST(Declaration, RejectsMalformedCoordinates) {
    Declaration d;
    d.pilot = "Rik";
    d.glider_type = "LS-4";
    d.glider_id = "OO-XYZ";
    d.task_name = "x";
    d.waypoints.push_back({"BAD", 95.0, 0.0});  // latitude out of range
    const auto lines = build_declaration_nmea(d);
    EXPECT_TRUE(lines.empty());
}
