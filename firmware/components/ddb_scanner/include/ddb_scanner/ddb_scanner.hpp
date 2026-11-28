#pragma once

#include <string>
#include <string_view>
#include <vector>

// Pure-C++ helpers for scanning OGN-DDB / FlarmNet JSON files. Lives in
// its own component (instead of inside ws_server) so a host-side gtest
// suite can link it without dragging in FreeRTOS / esp_http_server.
//
// The file-scan + record-extraction logic in here is what historically
// hides bugs (substring sliding across chunk boundaries, brace-depth
// off-by-one on malformed records, both common DDB id-key spellings,
// missing-field fallbacks). Hence: test it on the host, not just on
// the bridge.

namespace ddb_scanner {

// Find a JSON record by its 6-hex aircraft id within a UTF-8 string.
// Returns the {...} record body containing either `"device_id":"<id>"`
// or `"id":"<id>"`, or an empty string on miss. Caller can then pass
// the result to extract_string_field() for individual fields.
//
// Linear scan; intended for one-shot in-memory lookups (host tests
// and any future "stream the whole file into RAM" callers). The
// chunked file-scan in scan_file_for_id() does the same find under
// the hood but reads in 4 KB windows with a small overlap so the
// match can't fall between reads.
std::string find_record_in_buffer(std::string_view haystack,
                                  std::string_view id);

// Pull a JSON-string field value out of a `{...}` record body. Looks
// for `"<key>":"<value>"` and returns the unescaped value, or empty
// view if not found. Doesn't unescape backslash sequences — DDB
// values are pure ASCII (registrations, comp ids, model names) and
// even if a vendor file slips them in the worst case is a slightly
// wrong display, not a crash.
std::string extract_string_field(std::string_view record_body,
                                 std::string_view key);

// File-scan variant: stream a possibly-multi-MB JSON file from disk
// in 4 KB windows with a 64-byte overlap (worst-case needle is ~30
// bytes), returning the matching record body or empty on miss.
// Used by the runtime ddb_lookup worker; testable on host with a
// std::tmpfile-backed input.
std::string scan_file_for_id(const std::string& path,
                             std::string_view id);

// JSON-string-escape `s` and append the quoted result to `out`.
// Only the seven RFC-8259 mandatory escapes plus the \u00xx form
// for control bytes; vendor DDBs don't legitimately ship anything
// outside printable ASCII so we can keep the escape table tiny.
void append_json_string(std::string& out, std::string_view s);

}  // namespace ddb_scanner
