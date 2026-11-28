#include "flarm_session/session.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "bincom/constants.hpp"
#include "bincom/frame.hpp"
#include "nmea/checksum.hpp"

namespace flarm_session {

namespace {

LogFn g_log = nullptr;

void log(const char* level, const char* msg) {
    if (g_log) g_log(level, msg);
}

void logf(const char* level, const char* fmt, auto... args) {
    if (!g_log) return;
    char buf[256];
    std::snprintf(buf, sizeof(buf), fmt, args...);
    g_log(level, buf);
}

std::string strip_ascii(std::string s) {
    // Trim leading/trailing whitespace and NUL bytes, mirroring Python:
    // payload.decode("ascii", errors="replace").strip("\x00").strip()
    auto is_trim = [](unsigned char c) {
        return c == 0 || c == ' ' || c == '\t' || c == '\r' || c == '\n';
    };
    while (!s.empty() && is_trim(static_cast<unsigned char>(s.back()))) s.pop_back();
    std::size_t start = 0;
    while (start < s.size() && is_trim(static_cast<unsigned char>(s[start]))) ++start;
    return s.substr(start);
}

}  // namespace

void set_log_sink(LogFn fn) { g_log = fn; }

void send_nmea(Transport& t, std::string_view body) {
    // Strip any leading '$' (matches transport.py:lstrip("$")).
    while (!body.empty() && body.front() == '$') body.remove_prefix(1);
    const std::uint8_t cs = nmea::checksum(body);
    char line[512];
    const int n = std::snprintf(line, sizeof(line), "$%.*s*%02X\r\n",
                                static_cast<int>(body.size()), body.data(), cs);
    if (n > 0 && static_cast<std::size_t>(n) < sizeof(line)) {
        t.write(std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t*>(line), static_cast<std::size_t>(n)));
    }
}

std::optional<std::string> read_nmea(Transport& t, int timeout_ms) {
    // Accumulate bytes until \n, then validate the shape $...*XX.
    std::string line;
    const int per_byte_budget = std::max(timeout_ms, 1);
    int remaining = timeout_ms;
    while (remaining > 0) {
        auto b = t.read_byte(per_byte_budget);
        if (!b) return std::nullopt;
        const char c = static_cast<char>(*b);
        if (c == '\n') {
            // Strip trailing \r if present.
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (!line.empty() && line.front() == '$') return line;
            line.clear();
            continue;
        }
        // Guard against runaway lines — NMEA spec max is 82, FLARM goes longer.
        if (line.size() < 512) line.push_back(c);
        remaining -= 1;  // coarse budget tracking; real deadline is enforced per-byte by transport
    }
    return std::nullopt;
}

std::uint16_t send_frame(Transport& t, std::uint16_t& seq_counter,
                         std::uint8_t msg_type,
                         std::span<const std::uint8_t> payload) {
    seq_counter = static_cast<std::uint16_t>(seq_counter + 1);
    const bincom::bytes frame = bincom::build_frame(msg_type, payload, seq_counter);
    t.write(frame);
    return seq_counter;
}

std::optional<bincom::ParsedFrame> recv_frame(Transport& t, int timeout_ms) {
    // Wait for START_FRAME within the deadline. We approximate a deadline by
    // passing the full remaining budget to each read_byte call — on timeout
    // we bail. A dedicated deadline clock isn't needed in this loop because
    // the transport's read_byte already enforces the per-call timeout and
    // most FLARM messages arrive promptly once the start byte is seen.
    auto start = t.read_byte(timeout_ms);
    while (start && *start != bincom::START_FRAME) {
        start = t.read_byte(timeout_ms);
    }
    if (!start) return std::nullopt;

    bincom::bytes unescaped;
    unescaped.reserve(64);
    while (true) {
        auto b = t.read_byte(timeout_ms);
        if (!b) return std::nullopt;

        if (*b == bincom::START_FRAME) {
            // Unexpected start of next frame — current one is malformed; bail.
            return std::nullopt;
        }

        if (*b == bincom::ESCAPE) {
            auto b2 = t.read_byte(timeout_ms);
            if (!b2) return std::nullopt;
            if (*b2 == bincom::ESC_ESC) {
                unescaped.push_back(bincom::ESCAPE);
            } else if (*b2 == bincom::ESC_START) {
                unescaped.push_back(bincom::START_FRAME);
            } else {
                // Edge case mirrored from bincom.py unescape: emit both raw.
                unescaped.push_back(*b);
                unescaped.push_back(*b2);
            }
        } else {
            unescaped.push_back(*b);
        }

        if (unescaped.size() >= bincom::HEADER_SIZE) {
            const std::uint16_t frame_length =
                static_cast<std::uint16_t>(unescaped[0]) |
                static_cast<std::uint16_t>(static_cast<std::uint16_t>(unescaped[1]) << 8);
            // Reject obviously-bogus length fields rather than reading until
            // timeout (length<HEADER_SIZE: shorter than the header itself;
            // length>kMaxFrameBytes: well past anything FLARM emits — IGC
            // chunks top out around 1 KB). Treat both as corrupt.
            constexpr std::uint16_t kMaxFrameBytes = 4096;
            if (frame_length < bincom::HEADER_SIZE ||
                frame_length > kMaxFrameBytes) {
                return std::nullopt;
            }
            if (unescaped.size() >= frame_length) break;
        }
    }
    return bincom::parse_frame(unescaped);
}

bool wait_for_ack(Transport& t, std::uint16_t expected_seq, int timeout_ms) {
    auto frame = recv_frame(t, timeout_ms);
    if (!frame) return false;
    if (frame->msg_type != bincom::MSG_ACK) return false;
    if (frame->payload.size() >= 2) {
        const std::uint16_t acked =
            static_cast<std::uint16_t>(frame->payload[0]) |
            static_cast<std::uint16_t>(static_cast<std::uint16_t>(frame->payload[1]) << 8);
        return acked == expected_seq;
    }
    return true;  // ACK with no payload — Python transport accepts this.
}

bool FlarmDevice::enter_binary_mode() {
    // Idempotent: a persistent bincom session reuses the same FlarmDevice
    // across multiple SessionManager::run() calls, so subsequent
    // enter_binary_mode() calls must no-op rather than re-send $PFLAX (which
    // is undefined behaviour once FLARM is already in bincom).
    if (in_binary_mode_) {
        log("debug", "enter_binary_mode: already in bincom — no-op");
        return true;
    }
    log("info", "Switching to binary mode ($PFLAX)");
    transport_.flush_input();
    send_nmea(transport_, "PFLAX");

    auto response = read_nmea(transport_, PFLAX_TIMEOUT_MS);
    if (response && response->find("PFLAX,A") != std::string::npos &&
        response->find("ERROR") == std::string::npos) {
        logf("info", "PFLAX acknowledged: %s", response->c_str());
    } else {
        logf("warn", "PFLAX response missing or unexpected: %s",
             response ? response->c_str() : "<timeout>");
    }

    // Classic FLARM ignores the first ping — retry up to PING_RETRIES.
    for (int attempt = 1; attempt <= PING_RETRIES; ++attempt) {
        logf("debug", "Binary ping attempt %d/%d", attempt, PING_RETRIES);
        const std::uint16_t seq = send_frame(transport_, seq_counter_, bincom::MSG_PING);
        if (wait_for_ack(transport_, seq, PING_TIMEOUT_MS)) {
            logf("info", "Binary ping ACK received (attempt %d)", attempt);
            in_binary_mode_ = true;
            return true;
        }
    }
    logf("error", "Failed to enter binary mode after %d ping attempts", PING_RETRIES);
    return false;
}

void FlarmDevice::exit_binary_mode() {
    if (!in_binary_mode_) return;
    log("info", "Sending EXIT to return to NMEA mode");
    send_frame(transport_, seq_counter_, bincom::MSG_EXIT);
    in_binary_mode_ = false;
}

std::vector<FlightInfo> FlarmDevice::list_flights() {
    std::vector<FlightInfo> flights;
    for (int i = 0; i < 256; ++i) {
        const std::uint8_t idx_byte = static_cast<std::uint8_t>(i);
        send_frame(transport_, seq_counter_, bincom::MSG_SELECTRECORD,
                   std::span<const std::uint8_t>(&idx_byte, 1));
        auto sel = recv_frame(transport_, FRAME_TIMEOUT_MS);
        if (!sel) {
            logf("warn", "Timeout selecting record %d", i);
            break;
        }
        if (sel->msg_type == bincom::MSG_NACK) {
            logf("debug", "NACK at record %d — end of flight list", i);
            break;
        }
        if (sel->msg_type != bincom::MSG_ACK) {
            logf("warn", "Unexpected response 0x%02X for SELECTRECORD", sel->msg_type);
            break;
        }

        send_frame(transport_, seq_counter_, bincom::MSG_GETRECORDINFO);
        auto info = recv_frame(transport_, FRAME_TIMEOUT_MS);
        if (!info) {
            logf("warn", "Timeout getting record info for flight %d", i);
            break;
        }
        if (info->msg_type == bincom::MSG_NACK) break;

        if (auto flight = parse_record_info(i, info->payload)) {
            flights.push_back(std::move(*flight));
            logf("info", "Flight %d: %s %s (%s)", i,
                 flights.back().date.c_str(),
                 flights.back().start_time.c_str(),
                 flights.back().duration.c_str());
        }
    }
    return flights;
}

bool FlarmDevice::download_flight_chunked(int index,
                                          const DownloadChunkCb& on_chunk) {
    logf("info", "Selecting flight %d for download", index);
    const std::uint8_t idx_byte = static_cast<std::uint8_t>(index);
    send_frame(transport_, seq_counter_, bincom::MSG_SELECTRECORD,
               std::span<const std::uint8_t>(&idx_byte, 1));
    auto sel = recv_frame(transport_, FRAME_TIMEOUT_MS);
    if (!sel || sel->msg_type == bincom::MSG_NACK) {
        logf("error", "Failed to select flight %d", index);
        return false;
    }

    int chunk_count = 0;
    std::size_t total_bytes = 0;
    while (true) {
        send_frame(transport_, seq_counter_, bincom::MSG_GETIGCDATA);
        auto frame = recv_frame(transport_, FRAME_TIMEOUT_MS);
        if (!frame) {
            logf("error", "Timeout receiving IGC chunk %d", chunk_count);
            return false;
        }
        if (frame->msg_type == bincom::MSG_NACK) break;
        if (frame->msg_type != bincom::MSG_ACK || frame->payload.size() < 3) {
            logf("warn", "Unexpected response: type=0x%02X len=%zu",
                 frame->msg_type, frame->payload.size());
            continue;
        }

        // payload[0:2] = flags, payload[2] = progress percent, payload[3:] = IGC data.
        const std::uint8_t progress = frame->payload[2];
        const auto data_begin = frame->payload.begin() + 3;
        const auto data_end   = frame->payload.end();

        const auto eof_it = std::find(data_begin, data_end, bincom::IGC_EOF);
        const bool is_last = eof_it != data_end;
        const auto emit_end = is_last ? eof_it : data_end;
        const std::size_t n = static_cast<std::size_t>(emit_end - data_begin);

        if (n > 0) {
            std::span<const std::uint8_t> bytes(&*data_begin, n);
            if (!on_chunk(bytes, progress)) {
                logf("warn", "Download aborted by callback at chunk %d", chunk_count);
                return false;
            }
            total_bytes += n;
        }

        if (is_last) {
            // Emit a final 100% tick so the client's progress bar completes.
            if (progress < 100) {
                std::span<const std::uint8_t> empty;
                on_chunk(empty, 100);
            }
            logf("info", "IGC download complete (%d chunks, %zu bytes)",
                 chunk_count + 1, total_bytes);
            return true;
        }

        ++chunk_count;
        if (chunk_count % 50 == 0) {
            logf("info", "Download progress: %u%% (%zu bytes)",
                 static_cast<unsigned>(progress), total_bytes);
        }
    }

    return total_bytes > 0;
}

std::optional<std::vector<std::uint8_t>> FlarmDevice::download_flight(int index) {
    std::vector<std::uint8_t> out;
    const bool ok = download_flight_chunked(
        index,
        [&out](std::span<const std::uint8_t> bytes, std::uint8_t /*pct*/) {
            out.insert(out.end(), bytes.begin(), bytes.end());
            return true;
        });
    if (!ok || out.empty()) return std::nullopt;
    return out;
}

std::optional<FlightInfo> FlarmDevice::parse_record_info(int index,
                                                         std::span<const std::uint8_t> payload) {
    if (payload.empty()) return std::nullopt;
    std::string text(reinterpret_cast<const char*>(payload.data()), payload.size());
    text = strip_ascii(std::move(text));
    if (text.empty()) return std::nullopt;

    // Split on '|'.
    std::vector<std::string> parts;
    std::string cur;
    for (char ch : text) {
        if (ch == '|') {
            parts.push_back(std::move(cur));
            cur.clear();
        } else {
            cur.push_back(ch);
        }
    }
    parts.push_back(std::move(cur));

    auto strip = [](std::string s) { return strip_ascii(std::move(s)); };

    if (parts.size() >= 3) {
        FlightInfo fi;
        fi.index = index;
        if (parts.size() >= 4) {
            fi.date       = strip(parts[1]);
            fi.start_time = strip(parts[2]);
            fi.duration   = strip(parts[3]);
        } else {
            fi.date       = strip(parts[0]);
            fi.start_time = strip(parts[1]);
            fi.duration   = strip(parts[2]);
        }
        fi.raw = text;
        return fi;
    }

    FlightInfo fi;
    fi.index = index;
    fi.date  = text;
    fi.raw   = text;
    return fi;
}

}  // namespace flarm_session
