// Host tests for the OGN-DDB / FlarmNet JSON scanner. Targets the
// edges that historically hide bugs: substring across chunk boundaries,
// brace depth on malformed records, both id-key spellings, missing
// optional fields, and an empty/short file.

#include "ddb_scanner/ddb_scanner.hpp"

#include <cstdio>
#include <fstream>
#include <gtest/gtest.h>
#include <string>

namespace {

// Dump a string into a temporary file and return its path. RAII so
// the test fixture cleans up after itself.
class TempJsonFile {
  public:
    explicit TempJsonFile(const std::string& body) {
        char name[L_tmpnam];
        std::tmpnam(name);
        path_ = name;
        std::ofstream f(path_, std::ios::binary);
        f.write(body.data(), static_cast<std::streamsize>(body.size()));
    }
    ~TempJsonFile() { std::remove(path_.c_str()); }
    const std::string& path() const { return path_; }
  private:
    std::string path_;
};

// One realistic OGN-DDB record. Vendor format uses `device_id` and the
// usual four payload fields; whitespace is single-line.
constexpr const char* kRecJS3 =
    R"({"device_id":"3E6457","registration":"D-KDET","cn":"DET","aircraft_model":"JS-3 18M","device_type":"glider"})";

// Same record using the alternate `id` spelling that some FlarmNet
// exports use.
constexpr const char* kRecAltKey =
    R"({"id":"AABBCC","reg":"OO-XYZ","cn":"XYZ","model":"ASW-19","device_type":"glider"})";

}  // namespace

// --- find_record_in_buffer / extract_string_field --------------------------

TEST(DdbScanner, FindsRecordByDeviceIdKey) {
    const std::string body = std::string("[") + kRecJS3 + "]";
    const auto rec = ddb_scanner::find_record_in_buffer(body, "3E6457");
    ASSERT_FALSE(rec.empty());
    EXPECT_EQ(ddb_scanner::extract_string_field(rec, "registration"), "D-KDET");
    EXPECT_EQ(ddb_scanner::extract_string_field(rec, "cn"),           "DET");
    EXPECT_EQ(ddb_scanner::extract_string_field(rec, "aircraft_model"),"JS-3 18M");
    EXPECT_EQ(ddb_scanner::extract_string_field(rec, "device_type"),  "glider");
}

TEST(DdbScanner, FindsRecordByShortIdKey) {
    const std::string body = std::string("[") + kRecAltKey + "]";
    const auto rec = ddb_scanner::find_record_in_buffer(body, "AABBCC");
    ASSERT_FALSE(rec.empty());
    EXPECT_EQ(ddb_scanner::extract_string_field(rec, "reg"),   "OO-XYZ");
    EXPECT_EQ(ddb_scanner::extract_string_field(rec, "cn"),    "XYZ");
    EXPECT_EQ(ddb_scanner::extract_string_field(rec, "model"), "ASW-19");
}

TEST(DdbScanner, MissReturnsEmpty) {
    const std::string body = std::string("[") + kRecJS3 + "]";
    EXPECT_TRUE(ddb_scanner::find_record_in_buffer(body, "DEAD00").empty());
    EXPECT_TRUE(ddb_scanner::find_record_in_buffer(body, "").empty());
}

TEST(DdbScanner, RecordBoundsRespectBraces) {
    // Two records back to back; ensure we get only the matching one.
    const std::string body = std::string("[") + kRecJS3 + "," + kRecAltKey + "]";
    const auto first  = ddb_scanner::find_record_in_buffer(body, "3E6457");
    const auto second = ddb_scanner::find_record_in_buffer(body, "AABBCC");
    EXPECT_NE(first.find("D-KDET"), std::string::npos);
    EXPECT_EQ(first.find("ASW-19"), std::string::npos);   // didn't bleed into next
    EXPECT_NE(second.find("ASW-19"), std::string::npos);
    EXPECT_EQ(second.find("D-KDET"), std::string::npos);
}

TEST(DdbScanner, MissingFieldReturnsEmptyValue) {
    const std::string rec =
        R"({"device_id":"3E6457","registration":"D-KDET","aircraft_model":"JS-3 18M"})";
    EXPECT_EQ(ddb_scanner::extract_string_field(rec, "cn"), "");
    EXPECT_EQ(ddb_scanner::extract_string_field(rec, "registration"), "D-KDET");
}

TEST(DdbScanner, ExtractHandlesEmptyValue) {
    const std::string rec = R"({"device_id":"3E6457","cn":"","registration":"D-KDET"})";
    EXPECT_EQ(ddb_scanner::extract_string_field(rec, "cn"), "");
    EXPECT_EQ(ddb_scanner::extract_string_field(rec, "registration"), "D-KDET");
}

// --- scan_file_for_id ------------------------------------------------------

TEST(DdbScanner, ScanFileFindsRecordEarlyInFile) {
    const std::string body = std::string("[") + kRecJS3 + "," + kRecAltKey + "]";
    TempJsonFile tmp(body);
    const auto rec = ddb_scanner::scan_file_for_id(tmp.path(), "3E6457");
    ASSERT_FALSE(rec.empty());
    EXPECT_EQ(ddb_scanner::extract_string_field(rec, "cn"), "DET");
}

TEST(DdbScanner, ScanFileMissReturnsEmpty) {
    const std::string body = std::string("[") + kRecJS3 + "]";
    TempJsonFile tmp(body);
    EXPECT_TRUE(ddb_scanner::scan_file_for_id(tmp.path(), "DEAD00").empty());
}

TEST(DdbScanner, ScanFileEmpty) {
    TempJsonFile tmp("");
    EXPECT_TRUE(ddb_scanner::scan_file_for_id(tmp.path(), "ANYTHING").empty());
}

TEST(DdbScanner, ScanFileNonexistentPath) {
    EXPECT_TRUE(ddb_scanner::scan_file_for_id("/no/such/file.json", "3E6457").empty());
    EXPECT_TRUE(ddb_scanner::scan_file_for_id("", "3E6457").empty());
}

// The most important property: the chunked file scan reads in 4 KB
// windows with a 64-byte overlap, so a needle straddling a chunk
// boundary must still be found.
TEST(DdbScanner, ScanFileFindsRecordAcrossChunkBoundary) {
    constexpr const char* kFiller =
        R"({"device_id":"FFFFFF","registration":"X","cn":"Y","aircraft_model":"Z","device_type":"glider"},)";
    std::string body = "[";
    while (body.size() < 4000) body += kFiller;
    body += kRecJS3;
    body += "]";
    TempJsonFile tmp(body);
    const auto rec = ddb_scanner::scan_file_for_id(tmp.path(), "3E6457");
    ASSERT_FALSE(rec.empty()) << "match across chunk boundary failed";
    EXPECT_EQ(ddb_scanner::extract_string_field(rec, "registration"), "D-KDET");
}

TEST(DdbScanner, ScanFileFindsRecordDeepInFile) {
    constexpr const char* kFiller =
        R"({"device_id":"FFFFFF","registration":"X","cn":"Y","aircraft_model":"Z","device_type":"glider"},)";
    std::string body = "[";
    for (int i = 0; i < 500; ++i) body += kFiller;
    body += kRecJS3;
    body += "]";
    TempJsonFile tmp(body);
    const auto rec = ddb_scanner::scan_file_for_id(tmp.path(), "3E6457");
    ASSERT_FALSE(rec.empty());
    EXPECT_EQ(ddb_scanner::extract_string_field(rec, "cn"), "DET");
}

// --- append_json_string ---------------------------------------------------

TEST(DdbScannerJsonEscape, EscapesQuotesAndBackslashes) {
    std::string out;
    ddb_scanner::append_json_string(out, R"(He said "hi" \ done)");
    EXPECT_EQ(out, R"("He said \"hi\" \\ done")");
}

TEST(DdbScannerJsonEscape, EscapesControlBytes) {
    std::string out;
    ddb_scanner::append_json_string(out, std::string("a\nb\tc\rd", 7));
    EXPECT_EQ(out, R"("a\nb\tc\rd")");
}

// Bytes below 0x20 that aren't one of the explicit escape cases get
// the \u00xx form. \x01 and \x1f are the boundary cases.
TEST(DdbScannerJsonEscape, EscapesUnicodeBelow0x20) {
    std::string out;
    ddb_scanner::append_json_string(out, std::string("\x01\x1f", 2));
    EXPECT_EQ(out, "\"\\u0001\\u001f\"");
}

TEST(DdbScannerJsonEscape, PassesThroughPrintableAscii) {
    std::string out;
    ddb_scanner::append_json_string(out, "D-KDET / DET");
    EXPECT_EQ(out, R"("D-KDET / DET")");
}
