#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

// RF test mode, pure logic (no WiFi / BLE / FreeRTOS, host-tested). Keeps the
// per-link signal and dropout counters and builds the dummy NMEA stream. The
// esp glue in rf_test.hpp feeds it and takes the locks; nothing here is
// thread-safe on its own.

namespace rf_test {

// Stored in last_reason when a station joined again with no leave event since
// its last join. Outside the 802.11 reason range.
inline constexpr std::uint16_t kReasonSilentRejoin = 0xFFFF;

// Counters for one radio link. All of it clears on reset except `connected`.
struct LinkStats {
    bool          connected   = false;
    std::int8_t   rssi        = 0;  // latest reading; meaningful once samples > 0
    std::int8_t   worst       = 0;  // lowest reading; meaningful once samples > 0
    std::int64_t  rssi_sum    = 0;
    std::uint32_t samples     = 0;
    std::uint32_t disconnects = 0;
    std::uint16_t last_reason = 0;  // WiFi: 802.11 reason. BLE: NimBLE reason.
};

// False for the driver's "no reading" values: 0 before the first frame of a
// new WiFi station, 127 from the BLE controller (HCI "RSSI not available").
// Recording them would poison the worst and average figures.
bool rssi_valid(int rssi);

void record_rssi(LinkStats& link, int rssi);

// The BLE controller reports readings of -105 to -113 dBm on a link that
// otherwise sits near -58, about one sample in six on the bench. A packet that
// weak could not have been decoded, so they are artefacts; a link that really
// fades ends in a disconnect, which is counted separately. WiFi readings do
// not show this, so the floor applies to BLE only.
inline constexpr int kBleRssiFloor = -100;

void record_ble_rssi(LinkStats& link, int rssi);

// Counts one dropout and marks the link down.
void note_disconnect(LinkStats& link, std::uint16_t reason);

// Clears the measurements. The link stays up if it was up.
void clear_measurements(LinkStats& link);

using Mac = std::array<std::uint8_t, 6>;

struct StaReading {
    Mac         mac{};
    std::int8_t rssi = 0;
};

// WiFi clients keyed by MAC. A row outlives its connection, otherwise a phone
// that dropped would take its dropout count with it. Twice the AP's client cap
// so a phone and a laptop can both come and go during a test; when full, the
// oldest disconnected row goes.
class WifiTable {
public:
    static constexpr std::size_t kMaxClients = 8;

    struct Client {
        bool          used = false;
        Mac           mac{};
        LinkStats     link;
        bool          joined = false;  // set by join events only, see on_join()
        std::uint32_t last_seen_s = 0;
    };

    // A station that re-associates without a leave event in between lost the
    // link all the same, so it counts as a dropout. Only join events set
    // `joined`: on_poll() can see a new station before its join event is
    // delivered, and that must not look like a re-join.
    void on_join(const Mac& mac, std::uint32_t now_s);
    void on_leave(const Mac& mac, std::uint16_t reason, std::uint32_t now_s);

    // One read of the AP station list. Records each station's RSSI and marks
    // every other row disconnected without counting a dropout: the leave event
    // does the counting, exactly once.
    void on_poll(std::span<const StaReading> stations, std::uint32_t now_s);

    // Clears every row, and drops the rows of clients that are gone.
    void reset();

    const std::array<Client, kMaxClients>& clients() const { return clients_; }

private:
    Client* find(const Mac& mac);
    // nullptr only if all rows belong to connected clients, which the AP's
    // client cap rules out.
    Client* find_or_add(const Mac& mac, std::uint32_t now_s);

    std::array<Client, kMaxClients> clients_{};
};

// The dummy stream's on/off state. It must never mix with a real FLARM stream
// (apps would see a made-up position alongside real traffic), so it refuses to
// start while real NMEA is flowing and stops itself if real NMEA appears.
struct TestStream {
    bool          enabled         = false;
    bool          stopped_by_nmea = false;
    std::uint32_t ticks           = 0;  // batches sent; also drives the fake clock
    std::uint32_t lines           = 0;

    // Returns false when `on` was refused.
    bool set(bool on, bool real_nmea);
    // Call once per tick. True means send one batch now.
    bool should_send(bool real_nmea);
};

inline constexpr std::size_t kDummySentencesPerTick = 3;

// One tick's sentences as `$...*CS`, no CRLF, which is the form both
// TcpServer::push_line and ble_nmea::push_nmea_line take. A stationary fix
// with no traffic. The UTC field is `tick` seconds past midnight, so a client
// can spot a gap by reading the timestamps.
std::array<std::string, kDummySentencesPerTick> dummy_sentences(std::uint32_t tick);

struct State {
    WifiTable     wifi;
    LinkStats     ble;
    bool          ble_enabled = false;
    bool          ble_subscribed = false;
    std::uint32_t ble_notifies = 0;  // BLE notifications sent since boot
    TestStream    stream;
    std::uint32_t reset_at_s = 0;
};

// The reset button: signal and dropout counters only. The stream keeps running.
void reset(State& state, std::uint32_t now_s);

// The body of GET /api/rf and of the `rf` WebSocket topic. ASCII only (iOS
// Safari closes a WebSocket on invalid UTF-8).
std::string to_json(const State& state, std::uint32_t now_s);

}  // namespace rf_test
