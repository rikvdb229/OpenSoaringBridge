#include "nmea/pflac_ack.hpp"

#include <cctype>

namespace nmea {

namespace {

// Strip the "*XX" trailer and any CR/LF. Returns the body without leading '$'.
// Returns empty view if the line doesn't start with '$'.
std::string_view strip_frame(std::string_view line) {
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
        line.remove_suffix(1);
    }
    if (line.empty() || line.front() != '$') return {};
    line.remove_prefix(1);
    const auto star = line.rfind('*');
    if (star != std::string_view::npos) line = line.substr(0, star);
    return line;
}

}  // namespace

PflacAck parse_pflac_ack(std::string_view line) {
    PflacAck out;
    const auto body = strip_frame(line);
    if (body.size() < 4) return out;

    // Split on ','. We only need up to four fields (talker, 'A', key/ERROR,
    // value-or-key-tail). Any further commas are part of the value payload.
    std::string_view f0, f1, f2, rest;
    auto c1 = body.find(',');
    if (c1 == std::string_view::npos) return out;
    f0 = body.substr(0, c1);
    if (f0 != "PFLAC") return out;

    auto c2 = body.find(',', c1 + 1);
    if (c2 == std::string_view::npos) {
        // "$PFLAC,ERROR": FTD-014's ADDWP example, an error without the 'A'.
        if (body.substr(c1 + 1) == "ERROR") out.kind = PflacAck::Kind::Error;
        return out;
    }
    f1 = body.substr(c1 + 1, c2 - c1 - 1);
    if (f1 != "A") return out;

    auto c3 = body.find(',', c2 + 1);
    if (c3 == std::string_view::npos) {
        // "$PFLAC,A,KEY" — ACK with empty value. Legal (empty-string readback).
        f2   = body.substr(c2 + 1);
        rest = {};
    } else {
        f2   = body.substr(c2 + 1, c3 - c2 - 1);
        rest = body.substr(c3 + 1);
    }

    if (f2.empty()) return out;

    if (f2 == "ERROR") {
        // $PFLAC,A,ERROR,KEY[,REASON...]
        // Split `rest` at the first comma: KEY, then REASON (may contain commas).
        out.kind  = PflacAck::Kind::Error;
        // A Classic FLARM answers a refused request with a bare
        // "$PFLAC,A,ERROR" (bench 2026-12-01, software 7.43; also FTD-014's
        // examples). The key stays empty; the caller matches it to the one
        // request it has outstanding.
        if (rest.empty()) return out;
        const auto c4 = rest.find(',');
        if (c4 == std::string_view::npos) {
            out.key   = std::string(rest);
            out.value = {};
        } else {
            out.key   = std::string(rest.substr(0, c4));
            out.value = std::string(rest.substr(c4 + 1));
        }
    } else {
        out.kind  = PflacAck::Kind::Ok;
        out.key   = std::string(f2);
        out.value = std::string(rest);  // may be empty, may contain commas
    }

    // Upper-case the key so caller comparisons are insensitive to device quirks.
    for (char& c : out.key) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return out;
}

}  // namespace nmea
