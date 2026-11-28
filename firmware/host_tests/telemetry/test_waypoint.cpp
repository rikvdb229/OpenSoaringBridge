#include <gtest/gtest.h>

#include "telemetry/waypoint.hpp"

using namespace telemetry;

// ───── detect_format ─────────────────────────────────────────────────────

TEST(DetectFormat, CupHeader) {
    EXPECT_EQ(detect_format("name,code,country,lat,lon,elev,style,rwdir,rwlen,freq,desc\n"
                            "Vinon,VIN,FR,4345.40N,00548.53E,425m,2,,,,\n"),
              WpFormat::cup);
}

TEST(DetectFormat, CupNoHeaderButShape) {
    EXPECT_EQ(detect_format("Vinon,VIN,FR,4345.40N,00548.53E,425m,2,,,,\n"),
              WpFormat::cup);
}

TEST(DetectFormat, Gpx) {
    EXPECT_EQ(detect_format("<?xml version=\"1.0\"?>\n<gpx><wpt lat=\"43\" lon=\"5\"/></gpx>"),
              WpFormat::gpx);
    EXPECT_EQ(detect_format("<gpx><wpt lat=\"43\" lon=\"5\"/></gpx>"),
              WpFormat::gpx);
}

TEST(DetectFormat, GenericCsv) {
    EXPECT_EQ(detect_format("a,b,c\n1,2,3\n"), WpFormat::csv);
}

TEST(DetectFormat, Empty) {
    EXPECT_EQ(detect_format(""),                  WpFormat::unknown);
    EXPECT_EQ(detect_format("   \n  \n"),         WpFormat::unknown);
}

TEST(DetectFormat, BomStripped) {
    EXPECT_EQ(detect_format("\xEF\xBB\xBFname,code,country,lat,lon,elev,style,rwdir,rwlen,freq,desc\n"),
              WpFormat::cup);
}

// ───── parse_cup ────────────────────────────────────────────────────────

TEST(ParseCup, MinimalRow) {
    auto r = parse_cup("name,code,country,lat,lon,elev,style,rwdir,rwlen,freq,desc\n"
                       "Vinon,VIN,FR,4345.400N,00548.530E,425.0m,2,,,,Demo airfield\n");
    ASSERT_TRUE(r.has_value()) << r.error().reason;
    ASSERT_EQ(r->waypoints.size(), 1u);
    const auto& w = r->waypoints[0];
    EXPECT_EQ(w.name, "Vinon");
    EXPECT_EQ(w.code, "VIN");
    EXPECT_EQ(w.country, "FR");
    EXPECT_NEAR(w.lat_deg, 43.756667, 1e-4);
    EXPECT_NEAR(w.lon_deg,  5.808833, 1e-4);
    EXPECT_EQ(w.elev_m, 425);
    EXPECT_EQ(w.style, "2");
    EXPECT_EQ(w.desc, "Demo airfield");
    EXPECT_TRUE(r->warnings.empty());
}

TEST(ParseCup, MultipleRowsAndQuotedNames) {
    auto r = parse_cup(
        "name,code,country,lat,lon,elev,style,rwdir,rwlen,freq,desc\n"
        "\"St-Auban\",STA,FR,4403.430N,00600.500E,460m,2,,,,\n"
        "Sisteron,SIS,FR,4417.350N,00556.770E,500m,5,,,,\n");
    ASSERT_TRUE(r.has_value());
    ASSERT_EQ(r->waypoints.size(), 2u);
    EXPECT_EQ(r->waypoints[0].name, "St-Auban");
    EXPECT_EQ(r->waypoints[1].name, "Sisteron");
}

TEST(ParseCup, NoHeaderStillParses) {
    auto r = parse_cup("Vinon,VIN,FR,4345.400N,00548.530E,425m,2,,,,\n");
    ASSERT_TRUE(r.has_value());
    ASSERT_EQ(r->waypoints.size(), 1u);
}

TEST(ParseCup, MalformedLatRejected) {
    auto r = parse_cup("name,code,country,lat,lon,elev,style,rwdir,rwlen,freq,desc\n"
                       "Bad,B,FR,nope,00500.000E,0m,1,,,,\n");
    ASSERT_FALSE(r.has_value());
    EXPECT_EQ(r.error().line, 2u);
    EXPECT_NE(r.error().reason.find("lat"), std::string::npos);
}

TEST(ParseCup, MissingElevationWarns) {
    auto r = parse_cup("name,code,country,lat,lon,elev,style,rwdir,rwlen,freq,desc\n"
                       "X,X,FR,4345.400N,00548.530E,,1,,,,\n");
    ASSERT_TRUE(r.has_value());
    ASSERT_EQ(r->waypoints.size(), 1u);
    EXPECT_EQ(r->waypoints[0].elev_m, 0);
    ASSERT_EQ(r->warnings.size(), 1u);
}

TEST(ParseCup, ElevationFeet) {
    auto r = parse_cup("name,code,country,lat,lon,elev,style,rwdir,rwlen,freq,desc\n"
                       "Y,Y,US,3700.000N,12200.000W,1000ft,1,,,,\n");
    ASSERT_TRUE(r.has_value());
    EXPECT_EQ(r->waypoints[0].elev_m, 305);  // 1000 * 0.3048
}

TEST(ParseCup, TaskBlockIgnored) {
    auto r = parse_cup(
        "name,code,country,lat,lon,elev,style,rwdir,rwlen,freq,desc\n"
        "Vinon,VIN,FR,4345.400N,00548.530E,425m,2,,,,\n"
        "-----Related Tasks-----\n"
        "\"Task1\",\"Vinon\",\"Vinon\"\n");
    ASSERT_TRUE(r.has_value());
    EXPECT_EQ(r->waypoints.size(), 1u);
}

TEST(ParseCup, SouthernAndWesternHemispheres) {
    auto r = parse_cup("Tocumwal,TOC,AU,3548.500S,14513.500E,114m,2,,,,\n"
                       "Marfa,MFA,US,3018.500N,10400.500W,1456m,2,,,,\n");
    ASSERT_TRUE(r.has_value());
    ASSERT_EQ(r->waypoints.size(), 2u);
    EXPECT_LT(r->waypoints[0].lat_deg, 0);  // South
    EXPECT_GT(r->waypoints[0].lon_deg, 0);  // East
    EXPECT_GT(r->waypoints[1].lat_deg, 0);  // North
    EXPECT_LT(r->waypoints[1].lon_deg, 0);  // West
}

// ───── parse_gpx / parse_csv (stubbed in v1) ─────────────────────────────

TEST(ParseStubs, GpxReturnsUnsupported) {
    auto r = parse_gpx("<gpx/>");
    ASSERT_FALSE(r.has_value());
    EXPECT_EQ(r.error().reason, "unsupported_format");
}

TEST(ParseStubs, CsvReturnsUnsupported) {
    auto r = parse_csv("a,b\n1,2\n");
    ASSERT_FALSE(r.has_value());
    EXPECT_EQ(r.error().reason, "unsupported_format");
}

// ───── serialize_cup ────────────────────────────────────────────────────

TEST(SerializeCup, RoundTrip) {
    Waypoint w{ .name="Vinon", .code="VIN", .country="FR",
                .lat_deg=43.756667, .lon_deg=5.808833,
                .elev_m=425, .style="2", .desc="Demo" };
    auto text = serialize_cup({w});
    auto r = parse_cup(text);
    ASSERT_TRUE(r.has_value()) << r.error().reason;
    ASSERT_EQ(r->waypoints.size(), 1u);
    const auto& w2 = r->waypoints[0];
    EXPECT_EQ(w2.name, w.name);
    EXPECT_EQ(w2.code, w.code);
    EXPECT_EQ(w2.country, w.country);
    EXPECT_NEAR(w2.lat_deg, w.lat_deg, 1e-4);
    EXPECT_NEAR(w2.lon_deg, w.lon_deg, 1e-4);
    EXPECT_EQ(w2.elev_m, w.elev_m);
    EXPECT_EQ(w2.desc, w.desc);
}

TEST(SerializeCup, EmptyHasHeader) {
    auto text = serialize_cup({});
    EXPECT_NE(text.find("name,code,country"), std::string::npos);
}

TEST(SerializeCup, RoundTripMultiple) {
    std::vector<Waypoint> wps = {
        { .name="St-Auban", .code="STA", .country="FR",
          .lat_deg=44.057167, .lon_deg=6.008333, .elev_m=460, .style="2", .desc="" },
        { .name="Sisteron",  .code="SIS", .country="FR",
          .lat_deg=44.289167, .lon_deg=5.946167, .elev_m=500, .style="5", .desc="" },
    };
    auto r = parse_cup(serialize_cup(wps));
    ASSERT_TRUE(r.has_value()) << r.error().reason;
    ASSERT_EQ(r->waypoints.size(), 2u);
    EXPECT_EQ(r->waypoints[0].name, "St-Auban");
    EXPECT_EQ(r->waypoints[1].name, "Sisteron");
}

TEST(SerializeCup, QuotesNamesContainingComma) {
    Waypoint w;
    w.name    = "Foo, Bar";
    w.lat_deg = 10;
    w.lon_deg = 20;
    auto text = serialize_cup({w});
    EXPECT_NE(text.find("\"Foo, Bar\""), std::string::npos);
    auto r = parse_cup(text);
    ASSERT_TRUE(r.has_value());
    EXPECT_EQ(r->waypoints[0].name, "Foo, Bar");
}
