#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace nmea {

// One waypoint parsed out of an IGC-style C-record as emitted by FLARM
// in response to $PFLAC,R,TASK. The wire shape per FTD-014 §4.1.16 (and
// the IGC file-format specification §A3.5) is:
//
//   C<DDMMmmm><N|S><DDDMMmmm><E|W><sep><name>
//
// where DDMMmmm = degrees * 100 + minutes (decimal minutes scaled by
// 1000). The `<sep>` between the longitude letter and the name has been
// observed as either a comma (in the PFLAC,A,TASK,... reply form) or a
// space (in raw IGC C-records). Both are accepted here.
struct CRecordWp {
    std::string name;
    double      lat = 0.0;  // signed decimal degrees, +N / -S
    double      lon = 0.0;  // signed decimal degrees, +E / -W
};

// Parse one C-record waypoint line. Input is the body after the
// "$PFLAC,A,TASK," prefix (or a raw IGC C-record line). Tolerates
// leading whitespace. Returns nullopt on any malformed input — wrong
// length, missing direction letter, non-digit where digits expected.
std::optional<CRecordWp> parse_c_record(std::string_view line);

// Parse the IGC task-description C-record that PowerFLARM emits as the
// first line of a $PFLAC,A,TASK reply. Per IGC spec §A4 the format is:
//
//   C<DDMMYY decl><HHMMSS decl><DDMMYY flight><task no, 4><num TPs, 2><description>
//
// i.e. C + exactly 24 digits + free-form description. We currently only
// surface the trailing description — the date/time and counters are
// often dummy values on PowerMouse default tasks (e.g. `010170000000`
// = 1970-01-01) and not pilot-meaningful here. Returns nullopt if the
// line doesn't match the fixed 1+24-char prefix shape.
struct CTaskHeader {
    std::string description;
};
std::optional<CTaskHeader> parse_c_task_header(std::string_view line);

}  // namespace nmea
