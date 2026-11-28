#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "bincom/frame.hpp"
#include "flarm_session/transport.hpp"

namespace flarm_session {

// Timing constants — match classic_flarm_igc/flarm.py:19-22 exactly.
inline constexpr int PING_TIMEOUT_MS  = 2000;   // Classic FLARM ignores first ping
inline constexpr int PING_RETRIES     = 5;
inline constexpr int FRAME_TIMEOUT_MS = 10000;  // Data frames (SELECTRECORD, GETIGCDATA)
inline constexpr int PFLAX_TIMEOUT_MS = 3000;   // $PFLAX,A response

// Metadata for one recorded flight — parallels classic_flarm_igc/flarm.py::FlightInfo.
struct FlightInfo {
    int         index;
    std::string date;        // e.g. "2024-03-15"
    std::string start_time;  // e.g. "10:23:45"
    std::string duration;    // e.g. "02:15:30"
    std::string raw;         // raw info string from FLARM
};

// Optional logging sink — set at program startup; defaults to a no-op.
using LogFn = void (*)(const char* level, const char* message);
void set_log_sink(LogFn fn);

// Send an NMEA sentence: transport writes "$<body>*XX\r\n" with checksum auto-computed.
void send_nmea(Transport& t, std::string_view body);

// Read one NMEA sentence (checksum-validated) or nullopt on timeout.
// Returns the line INCLUDING the leading '$' and trailing "*XX", no CR/LF.
std::optional<std::string> read_nmea(Transport& t, int timeout_ms);

// Send a bincom frame and return the sequence number used.
std::uint16_t send_frame(Transport& t, std::uint16_t& seq_counter,
                         std::uint8_t msg_type,
                         std::span<const std::uint8_t> payload = {});

// Receive one bincom frame with on-the-fly unescape (mirrors transport.py recv_frame).
// Returns nullopt on timeout or validation error.
std::optional<bincom::ParsedFrame> recv_frame(Transport& t, int timeout_ms);

// Wait for a specific ACK. Matches transport.py:wait_for_ack — if payload >= 2 bytes,
// it must carry the expected seq as LE u16; shorter ACKs are accepted.
bool wait_for_ack(Transport& t, std::uint16_t expected_seq, int timeout_ms);

// High-level FLARM device interface — the C++ counterpart of Python's FlarmDevice.
class FlarmDevice {
public:
    explicit FlarmDevice(Transport& t) : transport_(t) {}

    // Switch FLARM from NMEA to binary mode. Returns true on success.
    bool enter_binary_mode();

    // Send MSG_EXIT; FLARM reboots, ~25-40 s until NMEA resumes.
    void exit_binary_mode();

    // Enumerate flights (SELECTRECORD(i) + GETRECORDINFO until NACK).
    std::vector<FlightInfo> list_flights();

    // Download IGC bytes for flight at index. Returns nullopt on failure.
    std::optional<std::vector<std::uint8_t>> download_flight(int index);

    // Streams IGC bytes for a flight incrementally. The callback receives each
    // chunk of raw IGC text (with the 0x1A EOF marker already stripped) and
    // the FLARM-reported progress percentage (0-100 in the last byte of
    // payload[2]). Returning false from the callback aborts the download.
    // Returns true if the whole file was delivered (ended on IGC_EOF sentinel).
    using DownloadChunkCb =
        std::function<bool(std::span<const std::uint8_t> igc_bytes,
                           std::uint8_t progress_percent)>;
    bool download_flight_chunked(int index, const DownloadChunkCb& on_chunk);

    bool in_binary_mode() const { return in_binary_mode_; }

    // Direct access to the underlying transport. Used by the TCP bincom
    // passthrough in tcp_nmea::TcpClient to pipe raw bytes between a remote
    // XCSoar / LK8000 client and the FLARM UART. Regular callers should
    // prefer the higher-level enter_binary_mode / list_flights / download_flight.
    Transport& transport() { return transport_; }

    // Exposed for tests and the stress harness.
    static std::optional<FlightInfo> parse_record_info(int index,
                                                       std::span<const std::uint8_t> payload);

private:
    Transport&     transport_;
    bool           in_binary_mode_ = false;
    std::uint16_t  seq_counter_   = 0;
};

}  // namespace flarm_session
