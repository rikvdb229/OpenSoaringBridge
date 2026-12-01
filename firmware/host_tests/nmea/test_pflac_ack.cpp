#include <gtest/gtest.h>

#include "nmea/pflac_ack.hpp"

using namespace nmea;
using Kind = PflacAck::Kind;

TEST(PflacAck, OkSimpleValue) {
    const auto r = parse_pflac_ack("$PFLAC,A,PILOT,Rik*7B");
    EXPECT_EQ(r.kind, Kind::Ok);
    EXPECT_EQ(r.key, "PILOT");
    EXPECT_EQ(r.value, "Rik");
}

TEST(PflacAck, OkValueWithCommas) {
    // TASK / multi-field payloads: everything after the key comma is value.
    const auto r = parse_pflac_ack("$PFLAC,A,TASK,KORTR,TP1,KORTR*12");
    EXPECT_EQ(r.kind, Kind::Ok);
    EXPECT_EQ(r.key, "TASK");
    EXPECT_EQ(r.value, "KORTR,TP1,KORTR");
}

TEST(PflacAck, OkEmptyValueWithTrailingComma) {
    const auto r = parse_pflac_ack("$PFLAC,A,COPIL,*00");
    EXPECT_EQ(r.kind, Kind::Ok);
    EXPECT_EQ(r.key, "COPIL");
    EXPECT_EQ(r.value, "");
}

TEST(PflacAck, OkEmptyValueNoTrailingComma) {
    // Some devices omit the trailing comma when value is empty.
    const auto r = parse_pflac_ack("$PFLAC,A,COPIL*00");
    EXPECT_EQ(r.kind, Kind::Ok);
    EXPECT_EQ(r.key, "COPIL");
    EXPECT_EQ(r.value, "");
}

TEST(PflacAck, OkAcceptsNoChecksum) {
    // Matcher must work regardless of whether the LineReader strips the '*XX'.
    const auto r = parse_pflac_ack("$PFLAC,A,PILOT,Rik");
    EXPECT_EQ(r.kind, Kind::Ok);
    EXPECT_EQ(r.key, "PILOT");
    EXPECT_EQ(r.value, "Rik");
}

TEST(PflacAck, OkToleratesCRLF) {
    const auto r = parse_pflac_ack("$PFLAC,A,PILOT,Rik*7B\r\n");
    EXPECT_EQ(r.kind, Kind::Ok);
    EXPECT_EQ(r.key, "PILOT");
}

TEST(PflacAck, ErrorWithReason) {
    const auto r = parse_pflac_ack("$PFLAC,A,ERROR,PRIV,invalid value*11");
    EXPECT_EQ(r.kind, Kind::Error);
    EXPECT_EQ(r.key, "PRIV");
    EXPECT_EQ(r.value, "invalid value");
}

TEST(PflacAck, ErrorWithoutReason) {
    const auto r = parse_pflac_ack("$PFLAC,A,ERROR,CFLAGS*2A");
    EXPECT_EQ(r.kind, Kind::Error);
    EXPECT_EQ(r.key, "CFLAGS");
    EXPECT_EQ(r.value, "");
}

TEST(PflacAck, ErrorWithMultiFieldReason) {
    const auto r = parse_pflac_ack("$PFLAC,A,ERROR,NMEAOUT2,out of range,see spec*00");
    EXPECT_EQ(r.kind, Kind::Error);
    EXPECT_EQ(r.key, "NMEAOUT2");
    EXPECT_EQ(r.value, "out of range,see spec");
}

TEST(PflacAck, KeyUpperCasedForSafety) {
    const auto r = parse_pflac_ack("$PFLAC,A,pilot,Rik*7B");
    EXPECT_EQ(r.kind, Kind::Ok);
    EXPECT_EQ(r.key, "PILOT");
}

TEST(PflacAck, NotAckOnReadRequest) {
    // $PFLAC,R,... is the request side; never an ack.
    EXPECT_EQ(parse_pflac_ack("$PFLAC,R,PILOT*59").kind, Kind::NotAck);
}

TEST(PflacAck, NotAckOnSetRequest) {
    EXPECT_EQ(parse_pflac_ack("$PFLAC,S,PILOT,Rik*34").kind, Kind::NotAck);
}

TEST(PflacAck, NotAckOnGga) {
    EXPECT_EQ(parse_pflac_ack("$GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M*47").kind,
              Kind::NotAck);
}

TEST(PflacAck, NotAckOnPflau) {
    EXPECT_EQ(parse_pflac_ack("$PFLAU,0,1,1,1,0*4F").kind, Kind::NotAck);
}

TEST(PflacAck, NotAckOnEmpty) {
    EXPECT_EQ(parse_pflac_ack("").kind, Kind::NotAck);
}

TEST(PflacAck, NotAckOnNoDollar) {
    EXPECT_EQ(parse_pflac_ack("PFLAC,A,PILOT,Rik*7B").kind, Kind::NotAck);
}

TEST(PflacAck, NotAckOnTruncated) {
    EXPECT_EQ(parse_pflac_ack("$PFLAC,A").kind, Kind::NotAck);
    EXPECT_EQ(parse_pflac_ack("$PFLAC,A,").kind, Kind::NotAck);
}

TEST(PflacAck, BareErrorFromClassic) {
    // Classic FLARM 7.43 answers a refused request like this (bench 2026-12-01).
    const auto r = parse_pflac_ack("$PFLAC,A,ERROR*41");
    EXPECT_EQ(r.kind, Kind::Error);
    EXPECT_EQ(r.key, "");
    EXPECT_EQ(r.value, "");
}

TEST(PflacAck, ErrorWithoutAFromSpecExample) {
    // FTD-014's ADDWP example.
    const auto r = parse_pflac_ack("$PFLAC,ERROR*00");
    EXPECT_EQ(r.kind, Kind::Error);
    EXPECT_EQ(r.key, "");
}

TEST(PflacAck, OtherTwoFieldLinesAreNotAcks) {
    EXPECT_EQ(parse_pflac_ack("$PFLAC,A*00").kind, Kind::NotAck);
    EXPECT_EQ(parse_pflac_ack("$PFLAC,X*00").kind, Kind::NotAck);
}
