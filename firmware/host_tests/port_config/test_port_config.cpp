#include "port_config/port_config.hpp"
#include "port_config/tx_budget.hpp"
#include <gtest/gtest.h>
#include <cstring>
using namespace port_config;

TEST(PortCfgBlob, RoundTrips) {
    PortArray in{};
    in[1].baud_rate = 4800; in[1].role = (std::uint8_t)Role::InstrumentIn;
    in[1].filter_mode = (std::uint8_t)Filter::GpsOnly; in[1].forward_waypoint = true;
    std::uint8_t buf[kPortCfgBlobSize];
    ASSERT_EQ(serialize(in, buf, sizeof buf), kPortCfgBlobSize);
    PortArray out{};
    ASSERT_TRUE(deserialize(buf, kPortCfgBlobSize, out));
    EXPECT_EQ(out[1].baud_rate, 4800u);
    EXPECT_EQ(out[1].role, (std::uint8_t)Role::InstrumentIn);
    EXPECT_TRUE(out[1].forward_waypoint);
}

TEST(PortCfgBlob, RejectsShortBuffer) {
    PortArray out{}; std::uint8_t buf[4]{};
    EXPECT_FALSE(deserialize(buf, sizeof buf, out));
}

TEST(PortCfgBlob, AllFieldsRoundTrip) {
    PortArray in{};
    for (std::size_t i = 0; i < in.size(); ++i) {
        in[i].baud_rate          = 9600u + static_cast<std::uint32_t>(i) * 100u;
        in[i].filter_mode        = static_cast<std::uint8_t>(i + 1);
        in[i].role               = static_cast<std::uint8_t>(i + 2);
        in[i].detected_family    = static_cast<std::uint8_t>(Family::Lx);
        in[i].auto_detect_enabled = (i % 2 == 0);
        in[i].forward_waypoint   = (i % 2 == 1);
        in[i].tcp_port           = static_cast<std::uint16_t>(8880u + i);
        std::snprintf(in[i].detected_id, sizeof(in[i].detected_id), "ID-port-%zu", i);
    }
    std::uint8_t buf[kPortCfgBlobSize];
    ASSERT_EQ(serialize(in, buf, sizeof buf), kPortCfgBlobSize);
    PortArray out{};
    ASSERT_TRUE(deserialize(buf, kPortCfgBlobSize, out));
    for (std::size_t i = 0; i < in.size(); ++i) {
        EXPECT_EQ(out[i].baud_rate, in[i].baud_rate) << "port " << i;
        EXPECT_EQ(out[i].filter_mode, in[i].filter_mode) << "port " << i;
        EXPECT_EQ(out[i].role, in[i].role) << "port " << i;
        EXPECT_EQ(out[i].detected_family, in[i].detected_family) << "port " << i;
        EXPECT_EQ(out[i].auto_detect_enabled, in[i].auto_detect_enabled) << "port " << i;
        EXPECT_EQ(out[i].forward_waypoint, in[i].forward_waypoint) << "port " << i;
        EXPECT_EQ(out[i].tcp_port, in[i].tcp_port) << "port " << i;
        EXPECT_STREQ(out[i].detected_id, in[i].detected_id) << "port " << i;
    }
}

TEST(PortCfgBlob, RejectsBadVersion) {
    PortArray in{};
    std::uint8_t buf[kPortCfgBlobSize];
    ASSERT_EQ(serialize(in, buf, sizeof buf), kPortCfgBlobSize);
    buf[0] = 0xFF;  // corrupt version byte
    PortArray out{};
    EXPECT_FALSE(deserialize(buf, kPortCfgBlobSize, out));
}

// detected_id discipline: a long id (>= 31 chars) must round-trip truncated
// and stay NUL-terminated; a non-terminated on-flash 32 bytes must still
// yield a NUL-terminated out[i].detected_id.
TEST(PortCfgBlob, DetectedIdStaysNulTerminated) {
    PortArray in{};
    // 40-char source id — longer than the 32-byte field.
    const char* long_id = "0123456789ABCDEF0123456789ABCDEF01234567";
    std::memcpy(in[0].detected_id, long_id, sizeof(in[0].detected_id));  // no NUL written

    std::uint8_t buf[kPortCfgBlobSize];
    ASSERT_EQ(serialize(in, buf, sizeof buf), kPortCfgBlobSize);
    PortArray out{};
    ASSERT_TRUE(deserialize(buf, kPortCfgBlobSize, out));

    // Must be NUL-terminated within the 32-byte field.
    EXPECT_EQ(out[0].detected_id[sizeof(out[0].detected_id) - 1], '\0');
    EXPECT_EQ(std::strlen(out[0].detected_id), 31u);
    EXPECT_EQ(std::memcmp(out[0].detected_id, long_id, 31u), 0);
}

// Format-pinning: assert the concrete on-wire bytes so a symmetric
// serialize/deserialize bug (both sides flipping endianness or shifting an
// offset) cannot pass silently. Task 5 makes this blob a persistence
// contract — these exact offsets must not drift.
TEST(PortCfgBlob, ByteLayoutIsStable) {
    PortArray in{};
    in[0].baud_rate           = 0x12345678u;
    in[0].filter_mode         = 0x11;
    in[0].role                = 0x22;
    in[0].detected_family     = 0x33;
    in[0].auto_detect_enabled = true;
    in[0].forward_waypoint    = true;
    std::snprintf(in[0].detected_id, sizeof(in[0].detected_id), "AB");

    std::uint8_t buf[kPortCfgBlobSize];
    ASSERT_EQ(serialize(in, buf, sizeof buf), kPortCfgBlobSize);

    // buf[0] = version prefix; port-0 block starts at offset 1.
    EXPECT_EQ(buf[0], kPortCfgBlobVersion);
    // baud_rate u32 little-endian at the port-0 block start.
    EXPECT_EQ(buf[1], 0x78);
    EXPECT_EQ(buf[2], 0x56);
    EXPECT_EQ(buf[3], 0x34);
    EXPECT_EQ(buf[4], 0x12);
    EXPECT_EQ(buf[5], 0x11);  // filter_mode
    EXPECT_EQ(buf[6], 0x22);  // role
    EXPECT_EQ(buf[7], 0x33);  // detected_family
    EXPECT_EQ(buf[8], 1);     // auto_detect_enabled
    EXPECT_EQ(buf[9], 1);     // forward_waypoint
    // detected_id char[32] starts at offset 10, NUL-padded.
    EXPECT_EQ(buf[10], 'A');
    EXPECT_EQ(buf[11], 'B');
    EXPECT_EQ(buf[12], '\0');
}

// A blob whose stored 32 bytes have no NUL terminator must still deserialize
// into a NUL-terminated field.
TEST(PortCfgBlob, DeserializeForcesNulOnUnterminatedFlash) {
    std::uint8_t buf[kPortCfgBlobSize];
    PortArray seed{};
    ASSERT_EQ(serialize(seed, buf, sizeof buf), kPortCfgBlobSize);
    // Fill port 2's detected_id region (32 bytes) with non-NUL data directly.
    // Per-port layout: baud(4)+filter(1)+role(1)+family(1)+auto(1)+fwd(1)=9,
    // then detected_id[32] at offset 9 within the port block.
    const std::size_t port_off = 1 + 2 * kPortCfgBlobPortSize;
    for (std::size_t i = 0; i < 32; ++i) buf[port_off + 9 + i] = 'A';

    PortArray out{};
    ASSERT_TRUE(deserialize(buf, kPortCfgBlobSize, out));
    EXPECT_EQ(out[2].detected_id[sizeof(out[2].detected_id) - 1], '\0');
    EXPECT_EQ(std::strlen(out[2].detected_id), 31u);
}

// ---- Task 3: migration transform + role defaults ----

TEST(Migrate, V1InstrFiltMapsToPort1) {
    auto p = migrate_from_v1(/*instr_filt=*/2, /*baud=*/4800);
    EXPECT_EQ(p[1].role, (std::uint8_t)Role::InstrumentIn);
    EXPECT_EQ(p[1].filter_mode, 2);
    EXPECT_EQ(p[1].baud_rate, 4800u);
    EXPECT_TRUE(p[1].forward_waypoint);
    EXPECT_EQ(p[2].role, (std::uint8_t)Role::Disabled);
    EXPECT_FALSE(p[0].forward_waypoint);            // FLARM never forwards
}

TEST(Defaults, AdsbOutDoesNotForward) {
    EXPECT_TRUE(default_forward_waypoint(Role::InstrumentIn));
    EXPECT_FALSE(default_forward_waypoint(Role::AdsbOut));
    EXPECT_FALSE(default_forward_waypoint(Role::Disabled));
}

// A transponder port is sent the position and nothing an app supplies.
TEST(Roles, AdsbOutGetsNoWaypointAndNoAppInput) {
    PortConfig p;
    p.filter_mode = static_cast<std::uint8_t>(Filter::GpsOnly);
    p.role = static_cast<std::uint8_t>(Role::AdsbOut);
    EXPECT_EQ(pass_mask_for_port(p), kPassGga | kPassRmc);
    p.filter_mode = static_cast<std::uint8_t>(Filter::Custom);
    p.pass_mask = kPassGga | kPassGsa;
    EXPECT_EQ(pass_mask_for_port(p), kPassGga | kPassGsa);
    p.filter_mode = static_cast<std::uint8_t>(Filter::Raw);
    EXPECT_EQ(pass_mask_for_port(p) & kPassRmb, 0);
    EXPECT_FALSE(accepts_app_input(Role::AdsbOut));
    EXPECT_FALSE(accepts_app_input(Role::Logger));
    EXPECT_FALSE(accepts_app_input(Role::Disabled));
}

TEST(Roles, InstrumentKeepsWaypointAndAppInput) {
    PortConfig p;
    p.filter_mode = static_cast<std::uint8_t>(Filter::GpsOnly);
    p.role = static_cast<std::uint8_t>(Role::InstrumentIn);
    EXPECT_EQ(pass_mask_for_port(p), kPassGga | kPassRmc | kPassRmb);
    EXPECT_TRUE(accepts_app_input(Role::InstrumentIn));
}

// Every non-InstrumentIn role must not forward (covers Logger + Auto too).
TEST(Defaults, OnlyInstrumentInForwards) {
    EXPECT_TRUE(default_forward_waypoint(Role::InstrumentIn));
    EXPECT_FALSE(default_forward_waypoint(Role::Disabled));
    EXPECT_FALSE(default_forward_waypoint(Role::AdsbOut));
    EXPECT_FALSE(default_forward_waypoint(Role::Logger));
    EXPECT_FALSE(default_forward_waypoint(Role::Auto));
}

// port[1].forward_waypoint must equal default_forward_waypoint(its role).
TEST(Migrate, Port1ForwardMatchesRoleDefault) {
    auto p = migrate_from_v1(/*instr_filt=*/1, /*baud=*/9600);
    EXPECT_EQ(p[1].forward_waypoint,
              default_forward_waypoint(static_cast<Role>(p[1].role)));
}

// FLARM port[0]: not InstrumentIn, FLARM-default baud, never forwards.
TEST(Migrate, FlarmPortDefaults) {
    auto p = migrate_from_v1(/*instr_filt=*/0, /*baud=*/4800);
    EXPECT_NE(p[0].role, (std::uint8_t)Role::InstrumentIn);
    EXPECT_EQ(p[0].role, (std::uint8_t)Role::Disabled);  // default/0
    EXPECT_EQ(p[0].baud_rate, 19200u);                   // FLARM default baud
    EXPECT_FALSE(p[0].forward_waypoint);
}

// detected_* fields are runtime-only; migration must leave them zeroed.
TEST(Migrate, DetectedFieldsStayZero) {
    auto p = migrate_from_v1(/*instr_filt=*/3, /*baud=*/19200);
    for (std::size_t i = 0; i < p.size(); ++i) {
        EXPECT_EQ(p[i].detected_family, 0u) << "port " << i;
        EXPECT_EQ(p[i].detected_id[0], '\0') << "port " << i;
        EXPECT_FALSE(p[i].auto_detect_enabled) << "port " << i;
    }
}

// port[2] (INSTR2/P3) is fully default/zero after a v1 migration.
TEST(Migrate, Port2IsDisabledAndZero) {
    auto p = migrate_from_v1(/*instr_filt=*/2, /*baud=*/4800);
    EXPECT_EQ(p[2].role, (std::uint8_t)Role::Disabled);
    EXPECT_EQ(p[2].baud_rate, 0u);
    EXPECT_EQ(p[2].filter_mode, 0u);
    EXPECT_FALSE(p[2].forward_waypoint);
}

// ---- 2026-06-18: per-port tcp_port + helpers ----

TEST(TcpPort, RoundTrips) {
    PortArray in{};
    in[0].tcp_port = 2000;
    in[1].tcp_port = 8880;
    in[2].tcp_port = 8881;
    std::uint8_t buf[kPortCfgBlobSize];
    ASSERT_EQ(serialize(in, buf, sizeof buf), kPortCfgBlobSize);
    PortArray out{};
    ASSERT_TRUE(deserialize(buf, kPortCfgBlobSize, out));
    EXPECT_EQ(out[0].tcp_port, 2000u);
    EXPECT_EQ(out[1].tcp_port, 8880u);
    EXPECT_EQ(out[2].tcp_port, 8881u);
}

// tcp_port is little-endian at offset 41..42 of each port block (formerly
// reserved). Pin the bytes so the on-flash map can't silently drift.
TEST(TcpPort, ByteLayoutAtReservedOffset) {
    PortArray in{};
    in[0].tcp_port = 0x8880;  // LE -> 0x80 0x88
    std::uint8_t buf[kPortCfgBlobSize];
    ASSERT_EQ(serialize(in, buf, sizeof buf), kPortCfgBlobSize);
    const std::size_t port0 = 1;  // port-0 block starts after the version byte
    EXPECT_EQ(buf[port0 + 41], 0x80);
    EXPECT_EQ(buf[port0 + 42], 0x88);
}

// A pre-2026-06-18 blob had the reserved bytes zeroed → tcp_port reads back 0
// ("use role default"). Simulate by clobbering offsets 41..42 after serialize.
TEST(TcpPort, LegacyBlobReadsZero) {
    PortArray in{};
    in[1].tcp_port = 8880;  // will be clobbered to mimic an old blob
    std::uint8_t buf[kPortCfgBlobSize];
    ASSERT_EQ(serialize(in, buf, sizeof buf), kPortCfgBlobSize);
    const std::size_t port1 = 1 + 1 * kPortCfgBlobPortSize;
    buf[port1 + 41] = 0; buf[port1 + 42] = 0;
    PortArray out{};
    ASSERT_TRUE(deserialize(buf, kPortCfgBlobSize, out));
    EXPECT_EQ(out[1].tcp_port, 0u);
}

TEST(TcpPort, DefaultsByIndex) {
    EXPECT_EQ(default_tcp_port(0), 2000u);
    EXPECT_EQ(default_tcp_port(1), 8880u);
    EXPECT_EQ(default_tcp_port(2), 8881u);
    EXPECT_EQ(default_tcp_port(3), 0u);
}

TEST(TcpPort, ValidityMatchesXcsoarPresets) {
    for (int p : {23, 2000, 4000, 4352, 4353, 8880, 8881, 8882, 10110})
        EXPECT_TRUE(is_valid_tcp_port(static_cast<std::uint16_t>(p))) << p;
    for (int p : {0, 1, 80, 2001, 8883, 9999})
        EXPECT_FALSE(is_valid_tcp_port(static_cast<std::uint16_t>(p))) << p;
}

// ---- Task 4: GET /api/ports JSON builder ----

TEST(ApiJson, ContainsRolesAndNames) {
    PortArray p = migrate_from_v1(2, 4800);
    auto j = to_api_json(p, {true,false,false});
    EXPECT_NE(j.find("\"name\":\"FLARM\""), std::string::npos);
    EXPECT_NE(j.find("\"name\":\"INSTR1\""), std::string::npos);
    EXPECT_NE(j.find("\"name\":\"INSTR2\""), std::string::npos);
    EXPECT_NE(j.find("\"link_live\":true"), std::string::npos);
    EXPECT_NE(j.find("\"forward_waypoint\":true"), std::string::npos);
}

// detected_id with a quote and backslash must be JSON-escaped so the
// output stays parseable. We reuse ddb_scanner's escaper, but pin the
// behaviour here so a regression in the wiring is caught.
TEST(ApiJson, EscapesDetectedId) {
    PortArray p{};
    std::snprintf(p[0].detected_id, sizeof(p[0].detected_id), "a\"b\\c");
    auto j = to_api_json(p, {false,false,false});
    // The raw bytes a"b\c must appear escaped as a\"b\\c inside a string.
    EXPECT_NE(j.find("\"detected_id\":\"a\\\"b\\\\c\""), std::string::npos);
    // The raw unescaped sequence must NOT leak through.
    EXPECT_EQ(j.find("a\"b\\c"), std::string::npos);
}

// link_live is per-index: {false,true,false} -> the INSTR1 object (index 1)
// has link_live:true while FLARM (index 0) and INSTR2 (index 2) are false.
TEST(ApiJson, LinkLiveIsPerIndex) {
    PortArray p = migrate_from_v1(1, 9600);
    auto j = to_api_json(p, {false,true,false});

    // Slice each port object by its name marker so we assert on the right one.
    auto obj_for = [&](const char* name) -> std::string {
        auto npos = j.find(std::string("\"name\":\"") + name + "\"");
        EXPECT_NE(npos, std::string::npos) << name;
        // object spans from the preceding '{' to the next '}'.
        auto start = j.rfind('{', npos);
        auto end   = j.find('}', npos);
        return j.substr(start, end - start);
    };

    EXPECT_NE(obj_for("INSTR1").find("\"link_live\":true"), std::string::npos);
    EXPECT_NE(obj_for("FLARM").find("\"link_live\":false"), std::string::npos);
    EXPECT_NE(obj_for("INSTR2").find("\"link_live\":false"), std::string::npos);
}

// Sanity: exactly 3 objects, no trailing comma between the array elements,
// and the numeric fields are emitted as numbers (not quoted).
TEST(ApiJson, WellFormedNumericFields) {
    PortArray p = migrate_from_v1(2, 4800);
    auto j = to_api_json(p, {true,false,false});
    EXPECT_EQ(j.front(), '[');
    EXPECT_EQ(j.back(), ']');
    EXPECT_EQ(j.find(",]"), std::string::npos);  // no trailing comma before ]
    EXPECT_EQ(j.find("}}"), std::string::npos);  // objects are comma-separated
    // numeric, unquoted: role/filter/baud emitted as bare numbers.
    EXPECT_NE(j.find("\"baud\":4800"), std::string::npos);
    EXPECT_NE(j.find("\"filter\":2"), std::string::npos);
}

// ---- Task 7: thread-safe live config (snapshot / update) ----

// update() then snapshot() must round-trip a modified array: a snapshot taken
// after update() reflects the new values. (The mutex guarantee itself can't be
// proven by a single-threaded test, but this pins the read-back contract that
// the nav_emitter relies on.)
TEST(LiveCfg, UpdateThenSnapshotRoundTrips) {
    PortArray in{};
    in[2].role             = static_cast<std::uint8_t>(Role::InstrumentIn);
    in[2].forward_waypoint = true;
    in[2].baud_rate        = 9600u;
    in[2].filter_mode      = static_cast<std::uint8_t>(Filter::GpsOnly);

    update(in);
    PortArray out = snapshot();

    EXPECT_EQ(out[2].role, static_cast<std::uint8_t>(Role::InstrumentIn));
    EXPECT_TRUE(out[2].forward_waypoint);
    EXPECT_EQ(out[2].baud_rate, 9600u);
    EXPECT_EQ(out[2].filter_mode, static_cast<std::uint8_t>(Filter::GpsOnly));

    // snapshot() returns an independent COPY: mutating it must not leak back
    // into the live array a subsequent snapshot() observes.
    out[2].forward_waypoint = false;
    PortArray again = snapshot();
    EXPECT_TRUE(again[2].forward_waypoint);
}

TEST(ResolveTcpPort, StoredValueWins) {
    EXPECT_EQ(resolve_tcp_port(1, 8882, 4000), 8882);
}

TEST(ResolveTcpPort, LegacyKeyBeatsRoleDefault) {
    // A board whose INSTR1 was saved on the old Device form: the listener is
    // on 4000, so 4000 is what the portal must show.
    EXPECT_EQ(resolve_tcp_port(1, 0, 4000), 4000);
}

TEST(ResolveTcpPort, FallsBackToRoleDefault) {
    EXPECT_EQ(resolve_tcp_port(0, 0, 0), 2000);
    EXPECT_EQ(resolve_tcp_port(1, 0, 0), 8880);
    EXPECT_EQ(resolve_tcp_port(2, 0, 0), 8881);
}

TEST(ResolveTcpPort, IgnoresOutOfRangeLegacyValue) {
    EXPECT_EQ(resolve_tcp_port(1, 0, -1), 8880);
    EXPECT_EQ(resolve_tcp_port(1, 0, 65536), 8880);
}

// ---- what a port sends to its instrument (2026-11-22) ----------------------

TEST(SentenceClass, KnownSentencesWithAnyTalker) {
    EXPECT_EQ(sentence_class("$GPGGA,120000,5100.00,N,00400.00,E,1,08,1.0,100,M,,,,*00"), kPassGga);
    EXPECT_EQ(sentence_class("$GNGGA,120000"), kPassGga);
    EXPECT_EQ(sentence_class("$GPRMC,120000,A"), kPassRmc);
    EXPECT_EQ(sentence_class("$GPGSA,A,3"), kPassGsa);
    EXPECT_EQ(sentence_class("$GPRMB,A,0.0"), kPassRmb);
    EXPECT_EQ(sentence_class("$PGRMZ,37,F,2*0E"), kPassPgrmz);
    EXPECT_EQ(sentence_class("$PFLAU,0,1,1,1,0,,0,,*63"), kPassPflau);
    EXPECT_EQ(sentence_class("$PFLAA,0,100,200,10,2,DD0001,180,,0,0.0,1*00"), kPassPflaa);
}

TEST(SentenceClass, EverythingElseIsOther) {
    EXPECT_EQ(sentence_class("$PFLAE,A,0,0*33"), kPassOther);
    EXPECT_EQ(sentence_class("$PFLAV,A,2.00,7.00,*00"), kPassOther);
    EXPECT_EQ(sentence_class("$GPGSV,3,1,12"), kPassOther);
    EXPECT_EQ(sentence_class("$LXWP0,Y,,100"), kPassOther);
    // A longer proprietary tag must not be taken for the short one.
    EXPECT_EQ(sentence_class("$PFLAUX,1"), kPassOther);
    EXPECT_EQ(sentence_class("$PFLAAB,1"), kPassOther);
}

TEST(SentenceClass, NotASentence) {
    EXPECT_EQ(sentence_class(""), 0);
    EXPECT_EQ(sentence_class("$GP"), 0);
    EXPECT_EQ(sentence_class("GPGGA,1"), 0);
}

TEST(PassMask, GpsOnlyAndTrafficOnlyAreUnchanged) {
    const auto gps = pass_mask_for((std::uint8_t)Filter::GpsOnly, 0);
    EXPECT_TRUE(passes(gps, "$GPGGA,1"));
    EXPECT_TRUE(passes(gps, "$GPRMC,1"));
    EXPECT_TRUE(passes(gps, "$GPRMB,1"));
    EXPECT_FALSE(passes(gps, "$GPGSA,1"));
    EXPECT_FALSE(passes(gps, "$PGRMZ,1"));
    EXPECT_FALSE(passes(gps, "$PFLAU,1"));
    EXPECT_FALSE(passes(gps, "$PFLAA,1"));

    const auto tr = pass_mask_for((std::uint8_t)Filter::TrafficOnly, 0);
    EXPECT_TRUE(passes(tr, "$PFLAU,1"));
    EXPECT_TRUE(passes(tr, "$PFLAA,1"));
    EXPECT_FALSE(passes(tr, "$GPGGA,1"));
    EXPECT_FALSE(passes(tr, "$GPRMB,1"));
}

TEST(PassMask, TrafficAndGpsDoesNotPassOtherSentences) {
    // Before 2026-11-22 this preset passed everything, the same as Raw.
    const auto m = pass_mask_for((std::uint8_t)Filter::AllTrafficGps, 0);
    for (const char* s : {"$GPGGA,1", "$GPRMC,1", "$GPGSA,1", "$GPRMB,1",
                          "$PGRMZ,1", "$PFLAU,1", "$PFLAA,1"})
        EXPECT_TRUE(passes(m, s)) << s;
    EXPECT_FALSE(passes(m, "$PFLAE,A,0,0"));
    EXPECT_FALSE(passes(m, "$GPGSV,1"));
}

TEST(PassMask, RawPassesEverythingAndOffNothing) {
    const auto raw = pass_mask_for((std::uint8_t)Filter::Raw, 0);
    const auto off = pass_mask_for((std::uint8_t)Filter::Off, 0xFFFF);
    for (const char* s : {"$GPGGA,1", "$PFLAA,1", "$PFLAE,A", "$GPGSV,1", "$LXWP0,Y"}) {
        EXPECT_TRUE(passes(raw, s)) << s;
        EXPECT_FALSE(passes(off, s)) << s;
    }
    EXPECT_FALSE(passes(raw, "not a sentence"));
}

TEST(PassMask, CustomUsesTheStoredListAndAlwaysAllowsTheWaypoint) {
    const auto m = pass_mask_for((std::uint8_t)Filter::Custom, kPassRmc | kPassPflaa);
    EXPECT_TRUE(passes(m, "$GPRMC,1"));
    EXPECT_TRUE(passes(m, "$PFLAA,1"));
    EXPECT_TRUE(passes(m, "$GPRMB,1"));   // the Goto has its own switch
    EXPECT_FALSE(passes(m, "$GPGGA,1"));
    EXPECT_FALSE(passes(m, "$PFLAU,1"));
    EXPECT_FALSE(passes(m, "$PGRMZ,1"));
    // An empty list sends nothing but the waypoint.
    const auto none = pass_mask_for((std::uint8_t)Filter::Custom, 0);
    EXPECT_FALSE(passes(none, "$GPGGA,1"));
    EXPECT_TRUE(passes(none, "$GPRMB,1"));
    // Bits outside the user list are ignored.
    EXPECT_EQ(pass_mask_for((std::uint8_t)Filter::Custom, 0xFF00), kPassRmb);
}

TEST(PassMask, UnknownFilterValueFallsBackToGpsOnly) {
    EXPECT_EQ(pass_mask_for(99, 0xFFFF), pass_mask_for((std::uint8_t)Filter::GpsOnly, 0));
}

TEST(PortCfgBlob, PassMaskRoundTripsAndOldBlobsReadAsZero) {
    PortArray in{};
    in[1].filter_mode = (std::uint8_t)Filter::Custom;
    in[1].pass_mask   = kPassGga | kPassPflau | kPassOther;
    in[1].tcp_port    = 8880;
    std::uint8_t buf[kPortCfgBlobSize];
    ASSERT_EQ(serialize(in, buf, sizeof buf), kPortCfgBlobSize);
    PortArray out{};
    ASSERT_TRUE(deserialize(buf, kPortCfgBlobSize, out));
    EXPECT_EQ(out[1].pass_mask, in[1].pass_mask);
    EXPECT_EQ(out[1].tcp_port, 8880);          // the neighbouring field is intact
    EXPECT_EQ(out[0].pass_mask, 0);
    // A blob written before the field existed has zeros there.
    buf[1 + 1 * kPortCfgBlobPortSize + 43] = 0;
    buf[1 + 1 * kPortCfgBlobPortSize + 44] = 0;
    ASSERT_TRUE(deserialize(buf, kPortCfgBlobSize, out));
    EXPECT_EQ(out[1].pass_mask, 0);
}

TEST(PortsApiJson, ReportsThePassList) {
    PortArray p{};
    p[1].filter_mode = (std::uint8_t)Filter::Custom;
    p[1].pass_mask   = kPassRmc | kPassPflaa;
    const std::string j = to_api_json(p, {false, false, false});
    EXPECT_NE(j.find("\"filter\":5,\"pass\":34,"), std::string::npos) << j;
}

// --- TxBudget: what may wait on an instrument port --------------------------

TEST(TxBudget, LimitIsOneAndAHalfSecondsOfWireWithinBounds) {
    EXPECT_EQ(TxBudget(4800).limit(), 720u);
    EXPECT_EQ(TxBudget(9600).limit(), 1440u);
    EXPECT_EQ(TxBudget(19200).limit(), TxBudget::kMaxLimit);   // capped
    EXPECT_EQ(TxBudget(115200).limit(), TxBudget::kMaxLimit);
    EXPECT_EQ(TxBudget(1200).limit(), TxBudget::kMinLimit);    // floor
}

TEST(TxBudget, AdmitsUntilFullThenDropsWholeLines) {
    TxBudget b(4800);                       // limit 720, reserve 200 for others
    std::int64_t t = 1'000'000;
    int sent = 0;
    while (b.admit(50, /*essential=*/false, t)) ++sent;
    EXPECT_EQ(sent, 10);                    // 10 * 50 = 500, +50 +200 > 720
    EXPECT_EQ(b.backlog(t), 500u);
    EXPECT_EQ(b.dropped(), 1u);
}

TEST(TxBudget, PositionLinesUseTheRoomTrafficMustLeaveFree) {
    TxBudget b(4800);
    std::int64_t t = 1'000'000;
    while (b.admit(50, false, t)) {}        // traffic fills its share
    EXPECT_TRUE(b.admit(75, /*essential=*/true, t));    // GGA still goes
    EXPECT_TRUE(b.admit(75, /*essential=*/true, t));    // RMC still goes
    EXPECT_TRUE(b.admit(40, /*essential=*/true, t));    // PFLAU still goes
    EXPECT_FALSE(b.admit(50, false, t));
    EXPECT_FALSE(b.admit(75, true, t));     // 690 + 75 > 720: now really full
}

TEST(TxBudget, DrainsAtWireSpeed) {
    TxBudget b(4800);                       // 480 bytes per second
    std::int64_t t = 1'000'000;
    while (b.admit(50, false, t)) {}
    EXPECT_EQ(b.backlog(t), 500u);
    t += 500'000;                           // half a second: 240 bytes gone
    EXPECT_EQ(b.backlog(t), 260u);
    EXPECT_TRUE(b.admit(50, false, t));
    t += 10'000'000;                        // long idle: empty, not negative
    EXPECT_EQ(b.backlog(t), 0u);
}

TEST(TxBudget, SteadyOverloadKeepsEveryPositionLine) {
    // 25 aircraft into a 4800 baud port: 1500 bytes offered each second, 480
    // can leave. Position lines arrive after the traffic in each burst.
    TxBudget b(4800);
    std::int64_t t = 1'000'000;
    int gps_ok = 0, gps_all = 0, traffic_ok = 0;
    for (int s = 0; s < 60; ++s, t += 1'000'000) {
        for (int i = 0; i < 25; ++i) if (b.admit(54, false, t)) ++traffic_ok;
        for (int i = 0; i < 2; ++i) { ++gps_all; if (b.admit(75, true, t)) ++gps_ok; }
    }
    EXPECT_EQ(gps_ok, gps_all);
    // What the wire can carry beside the position lines, within one burst.
    EXPECT_GT(traffic_ok, 60 * 5);
    EXPECT_LT(traffic_ok, 60 * 8);
}

TEST(TxBudget, LoadThatFitsIsNeverDropped) {
    // 5 aircraft into 4800 baud: about 480 bytes per second, arriving as one
    // burst. It fits on average, so nothing may be lost.
    TxBudget b(4800);
    std::int64_t t = 1'000'000;
    for (int s = 0; s < 120; ++s, t += 1'000'000) {
        EXPECT_TRUE(b.admit(75, true, t));
        EXPECT_TRUE(b.admit(75, true, t));
        for (int i = 0; i < 6; ++i) EXPECT_TRUE(b.admit(54, false, t)) << "second " << s;
    }
    EXPECT_EQ(b.dropped(), 0u);
}

// ---- BaudHunt: finding the FLARM's rate again at run time ----
#include <vector>
#include "port_config/baud_hunt.hpp"

namespace {
constexpr std::int64_t S = 1'000'000;
}

TEST(BaudHunt, SilentLineIsLeftAlone) {
    port_config::BaudHunt h(19200);
    for (int s = 0; s < 600; ++s) EXPECT_EQ(h.feed(s * S, 0, 0), 0);
    EXPECT_FALSE(h.hunting());
}

TEST(BaudHunt, HealthyLinkNeverHunts) {
    port_config::BaudHunt h(19200);
    for (int s = 0; s < 600; ++s) EXPECT_EQ(h.feed(s * S, 300, 4), 0);
}

TEST(BaudHunt, NoiseWithoutSentencesStartsASearchAndLocks) {
    port_config::BaudHunt h(19200);
    int asked = 0;
    std::int64_t t = 0;
    for (; t < 30 * S && !asked; t += S / 10) asked = h.feed(t, 20, 0);
    EXPECT_EQ(asked, 4800);                 // first candidate that is not 19200
    EXPECT_GE(t, 10 * S);                   // not before the quiet time
    EXPECT_EQ(h.feed(t += S, 80, 1), 0);
    EXPECT_EQ(h.feed(t += S / 2, 80, 1), 0);  // second valid line: locked
    int b = 0;
    EXPECT_TRUE(h.take_locked(b));
    EXPECT_EQ(b, 4800);
    EXPECT_FALSE(h.take_locked(b));
    EXPECT_FALSE(h.hunting());
}

TEST(BaudHunt, WalksEveryRateThenReturnsHome) {
    port_config::BaudHunt h(19200);
    std::vector<int> seen;
    for (std::int64_t t = 0; t < 40 * S; t += S / 10) {
        if (int b = h.feed(t, 20, 0)) seen.push_back(b);
        if (seen.size() == 6) break;
    }
    EXPECT_EQ(seen, (std::vector<int>{4800, 9600, 38400, 57600, 115200, 19200}));
    int b = 0;
    EXPECT_FALSE(h.take_locked(b));
    EXPECT_FALSE(h.hunting());
}

TEST(BaudHunt, ResetAfterASessionReturnsToTheKnownRate) {
    port_config::BaudHunt h(19200);
    std::int64_t t = 0;
    int asked = 0;
    for (; !asked; t += S / 10) asked = h.feed(t, 20, 0);
    EXPECT_EQ(h.reset(t), 19200);
    EXPECT_EQ(h.feed(t + S, 20, 0), 0);
}
