#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include "tcp_nmea/sink.hpp"
#include "uart_bus/bus.hpp"

namespace session_manager {
class SessionManager;  // forward-decl to avoid a circular include
}

namespace router {

// Result of a $PFLAC round-trip. Ok/Error come from the device; Timeout
// means no ack arrived within the deadline; Busy means the bincom session
// manager is holding UART1 so the write was refused outright.
struct PflacResult {
    enum class Status { Ok, Error, Timeout, Busy };

    Status      status = Status::Timeout;
    std::string value;   // device-reported value on Ok
    std::string error;   // device-reported error tail on Error
};

// Multi-line variant. Some PowerFLARM keys (notably TASK, which enumerates
// every waypoint of the currently-loaded flight plan) emit N `$PFLAC,A,KEY,i,...`
// lines over the course of a few hundred ms. Single-line send_and_wait_pflac
// loses all but the first response. This struct collects them all.
struct PflacResultMulti {
    enum class Status {
        Ok,           // ≥ 1 PFLAC,A,KEY ack collected within the window
        Error,        // device replied PFLAC,A,ERROR,KEY,... — `error` carries the tail
        Timeout,      // window elapsed with no acks (often: key not on this device)
        Busy,         // bincom session is holding UART1 — try again later
        Empty,        // TX succeeded, no acks at all (key unsupported or quiet device)
        SendFailed,   // we couldn't even put the request on the wire
    };
    Status                   status = Status::Timeout;
    std::vector<std::string> values;  // one entry per $PFLAC,A,KEY,... line
    std::string              error;   // populated on Error (first ERROR line's tail)
};

// Phase 3+4 router: NMEA line-assembly on the FLARM side, fan-out to the
// instrument UART and a pluggable sink (typically the TCP server). The
// flarm_rx task checks the optional SessionManager for yield requests on
// each iteration so on-demand bincom can take UART1. The instrument→FLARM
// direction remains byte-copy for Phase 3.
//
// Phase 4b: NMEA-mode request/response helper. send_and_wait_pflac() writes
// a $PFLAC,R,KEY or $PFLAC,S,KEY,VALUE on UART1 and waits for a matching
// $PFLAC,A,... line on the live NMEA stream. Concurrent callers are
// serialised. Matched ack lines are NOT fanned out to TCP or the instrument
// UART — they are private to the requester.

// Instrument-port (UART2) forwarder mode. Vocabulary mirrors FLARM's own
// $PFLAC,NMEAOUT (FTD-014) so users see the same words on the FLARM
// settings card and the instrument card. Default GpsOnly preserves the
// LX160-class vario use case at 4800 baud — a strict whitelist that stops
// the full FLARM stream (and any double-GPS from clients) from saturating
// the line and interrupting the LX160's 1-second MC edit window.
// Diagnostic UART1 byte trace. When enabled, every line read from / written
// to UART1 (FLARM data port) is logged at INFO level on the router TAG —
// used to debug XCSoar/SeeYou/LX160 round-trips by comparing what the
// bridge sees on the wire against an external sniffer. Was a compile-time
// `kUart1ByteTrace` constant; runtime-toggleable as of phase 5 so a flight-
// time issue can be captured without reflashing. Default off; persisted in
// NVS (cfb_cfg:uart1_trace) and applied at boot. The hot path costs one
// std::memory_order_relaxed atomic load per UART1 line (≪ µs).
void set_uart1_byte_trace(bool enabled) noexcept;
bool uart1_byte_trace_enabled() noexcept;

// What reaches an instrument port is a pass mask of sentence classes, the
// port_config::kPass* bits. app_main builds it from the port's filter setting
// with port_config::pass_mask_for(); the router only tests lines against it.
inline constexpr std::uint16_t kInstrPassGpsOnly = 0x0043;  // GGA | RMC | RMB

class Router {
public:
    // Two-port architecture (2026-04-26):
    //   flarm_sink → fan-out for FLARM-origin NMEA (UART1 → TCP :2000).
    //   lx_sink    → fan-out for LX-origin NMEA   (UART2 → TCP :4000).
    // Either sink may be nullptr (e.g. during incremental rollout); a null
    // sink simply skips the TCP fan-out for that origin, leaving BLE/WS
    // delivery via line_observer_ intact.
    Router(uart_bus::UartBus& flarm,
           uart_bus::UartBus& instr,
           tcp_nmea::LineSink* flarm_sink = nullptr,
           tcp_nmea::LineSink* lx_sink    = nullptr,
           session_manager::SessionManager* session_mgr = nullptr,
           int instr_baud = 0,
           std::uint16_t instr_pass_mask = kInstrPassGpsOnly);
    ~Router();

    // FLARM-as-GPS-source dedup window. When a FLARM-emitted $GPGGA / $GPRMC
    // arrives within this window, an inbound $GPGGA / $GPRMC from a TCP/BLE
    // client (e.g. XCSoar's LX160 driver with "Emit GPGGA/GPRMC" enabled) is
    // dropped — FLARM is the authoritative source. After the window the
    // client is promoted to fallback so the LX160 keeps a fix.
    static constexpr std::int64_t kFlarmGpsFreshUs = 5'000'000;

    Router(const Router&)            = delete;
    Router& operator=(const Router&) = delete;

    void start();
    void stop();

    // Passive observer hook. The callback runs on the flarm_rx task for every
    // complete NMEA line assembled from UART1 — called AFTER the $PFLAC,A ack
    // matcher has had a chance to consume the line, so PFLAC-ack responses
    // matched by a pending send_and_wait_pflac caller are not delivered here.
    // Fan-out to TCP and the instrument UART is unchanged. Callback must be
    // fast (no blocking I/O); the flarm_rx task is on the UART read path.
    using LineObserver = std::function<void(std::string_view line)>;
    void set_line_observer(LineObserver observer);

    // Same as set_line_observer but for LX-side lines (UART2 / instr_rx_task).
    // Runs on the instr_rx task, after the echo filter has dropped loopback
    // copies of our own GPGGA/RMC/RMB. Used to optionally fan LX160 NMEA out
    // to BLE — see app_main wiring keyed off the ble_include_lx config flag.
    // Callback must be non-blocking; the BLE push is already non-blocking
    // (drops on full queue) so this is safe.
    void set_lx_line_observer(LineObserver observer);

    // Per-port live NMEA monitor (V3β.2). Set before start(). Invoked for every
    // line in either direction with the port index (0=FLARM, 1=INSTR1,
    // 2=INSTR2) and a tx flag (true = bridge → port, false = port → bridge).
    // RX lines are reported AFTER the echo filter drops same-wire loopback, so
    // the monitor never shows a TX line bounced back as a phantom RX. The
    // callback runs on the originating task and must be non-blocking (the
    // ws_server enqueue it drives is drop-on-full).
    using NmeaMonitor = std::function<void(std::uint8_t port, bool tx,
                                           std::string_view line)>;
    void set_nmea_monitor(NmeaMonitor cb);

    // Record a bridge→instrument TX line for the echo filter AND the monitor.
    // port 1=INSTR1 / 2=INSTR2 marks that port's echo slot; any port value
    // emits a monitor TX event. Used by the nav emitter's $GPRMB tap fan-out.
    void note_instr_tx(std::uint8_t port, std::string_view line);

    // Microsecond timestamp of the most recent RX byte(s) on an instrument
    // port (1=INSTR1, 2=INSTR2); 0 = nothing received yet. Drives the Ports-tab
    // link-live dot. Returns 0 for any other port value.
    std::int64_t last_instr_rx_us(std::uint8_t port) const noexcept;

    // Send a $PFLAC request on UART1 and wait up to timeout_ms for the
    // matching $PFLAC,A,KEY,... line on the incoming stream. If set_value
    // is empty, emits $PFLAC,R,KEY (read); otherwise $PFLAC,S,KEY,VALUE.
    // Thread-safe. Callers are serialised behind an internal mutex so only
    // one pending request exists at a time.
    PflacResult send_and_wait_pflac(std::string_view key,
                                    std::string_view set_value,
                                    int timeout_ms = 1500);

    // Multi-line variant: sends $PFLAC,R,KEY and collects every matching
    // $PFLAC,A,KEY,... line that arrives within `collect_ms`. Does NOT stop
    // on the first ack — the whole window must elapse. Meant for queries
    // that return a sequence (PowerFLARM TASK / LS readback). Single-line
    // send_and_wait_pflac is more efficient when you know the device only
    // answers once.
    PflacResultMulti send_and_wait_pflac_multi(std::string_view key,
                                               int collect_ms = 1500);

    // Record a $GPGGA / $GPRMC / $GPRMB line we just transmitted on the
    // instrument UART. Used by instr_rx_task to suppress LX160 echoes —
    // the LX160 (and similar instruments) loop our position fix back on
    // the same wire, which would otherwise double-count on TCP/BLE/WS.
    // Lines that aren't one of the three echoable types are ignored.
    // Safe to call from any task (FLARM RX or nav emitter).
    void mark_instr_tx(std::string_view line);

    // Write an externally-sourced NMEA line to UART1 (the FLARM data port).
    // Used by the TCP/BLE inbound dispatcher when an external client (XCSoar,
    // SeeYou, etc.) sends a write-through sentence (e.g. $PFLAC) destined for
    // the FLARM. Re-appends \r\n. Serialised with the same tx_mutex_ that
    // guards send_and_wait_pflac() so concurrent passthrough doesn't corrupt
    // a pending PFLAC round-trip. No-op while a bincom session holds UART1.
    void forward_to_flarm(std::string_view line);

    // Write an externally-sourced NMEA line to UART2 (the instrument data
    // port — LX160 today). Used by the LX-port TCP inbound dispatcher when an
    // external client sends a write-through sentence (e.g. $PFLX2 MC, $PLXV0
    // variable write) destined for the instrument. Re-appends \r\n. Calls
    // mark_instr_tx so the loopback echo is suppressed by the existing
    // echo filter. No bincom check — UART2 has no SessionManager;
    // there's no exclusive-mode protocol on the instrument port.
    // Called from the flarm_rx task when the run-time search found the FLARM on
    // another baud rate. Set before start(). Keep it short: 4 KB stack.
    void set_baud_found_handler(std::function<void(int)> fn) { baud_found_ = std::move(fn); }

    void forward_to_instr(std::string_view line);

    // V3β.2: write an external NMEA line to INSTR2 (P3 / UART2) — the inbound
    // counterpart of the instr2_rx surfacing, used by the INSTR2 TCP server's
    // inbound dispatcher. No-op if INSTR2 isn't configured. Re-appends \r\n and
    // calls note_instr_tx(2) (echo slot + monitor). No arbiter involvement
    // (scope A: INSTR2 is surface/passthrough, not a nav source).
    void forward_to_instr2(std::string_view line);

    // Lines an instrument port could not send because its wire was full.
    // `port` is 1 (INSTR1) or 2 (INSTR2). last_drop_us is esp_timer time, 0
    // when nothing was dropped since boot. Portal: "this port is overloaded".
    struct InstrTxStats {
        std::uint32_t dropped      = 0;
        std::int64_t  last_drop_us = 0;
    };
    InstrTxStats instr_tx_stats(int port) const;

    // V3 second instrument port (INSTR2). When set, every FLARM-origin line is
    // ALSO forwarded to `bus` under `pass_mask` — independent of the primary
    // instrument's filter. V3β.2 (2026-06-18): if `rx_sink` is non-null the
    // router also READS INSTR2's RX (its own instr2_rx task + echo slots) and
    // fans surviving lines to `rx_sink` — symmetric with INSTR1's lx_sink.
    // Call before start(); not thread-safe against a running flarm_rx task.
    // Filter changes from the portal apply via the post-save reboot, same as
    // every other port_cfg setting.
    void set_secondary_instr_sink(uart_bus::UartBus* bus, std::uint16_t pass_mask,
                                  tcp_nmea::LineSink* rx_sink = nullptr);

private:
    static void flarm_rx_task(void* arg);
    static void instr_rx_task(void* arg);
    static void instr2_rx_task(void* arg);   // V3β.2: INSTR2 RX surfacing

    // Called from flarm_rx_task on every complete NMEA line. Returns true
    // if the line was consumed by a pending send_and_wait_pflac() waiter
    // (and therefore must NOT be fanned out).
    bool try_match_pending(std::string_view line);

    // Returns true if `rx_line` byte-matches a recently-marked TX of the
    // same sentence type, within ECHO_WINDOW_US. Caller-side check used
    // by instr_rx_task to drop LX160 echoes.
    bool is_recent_echo(std::string_view rx_line);

    // Decide whether `line` is allowed to reach UART2 under the current
    // pass mask and (for client-origin lines) the FLARM-as-GPS-source
    // dedup. `from_external=true` enables the dedup; FLARM-origin forwards
    // skip it (FLARM is itself the source we'd be deduping against).
    bool should_forward_to_instr(std::string_view line,
                                 bool from_external) const noexcept;
    // The same decision for any instrument port, given that port's pass mask.
    bool should_forward(std::uint16_t mask, std::string_view line,
                        bool from_external) const noexcept;

    uart_bus::UartBus&                  flarm_;
    uart_bus::UartBus&                  instr_;
    tcp_nmea::LineSink*                 flarm_sink_;
    tcp_nmea::LineSink*                 lx_sink_;
    session_manager::SessionManager*    session_mgr_;
    int                                 instr_baud_;
    std::uint16_t                       instr_pass_mask_;
    std::function<void(int)>            baud_found_;

    // Optional V3 second instrument port — see set_secondary_instr_sink().
    // Written once before start(); read by flarm_rx_task only.
    uart_bus::UartBus*                  instr2_bus_    = nullptr;
    std::uint16_t                       instr2_pass_mask_ = 0;

    // FLARM-as-GPS-source liveness — set by flarm_rx_loop on every $GPGGA /
    // $GPRMC arriving from UART1 (regardless of forward decision). Read by
    // forward_to_instr to decide whether a client-origin GPS sentence is
    // redundant. Atomic int64 is enough — single writer (flarm_rx task),
    // single reader (LX-port inbound dispatcher).
    std::atomic<std::int64_t>           last_flarm_gga_us_{0};
    std::atomic<std::int64_t>           last_flarm_rmc_us_{0};
    // Per-instrument-port last-RX-activity for the link-live dot. 0 = never.
    std::atomic<std::int64_t>           last_instr1_rx_us_{0};
    std::atomic<std::int64_t>           last_instr2_rx_us_{0};
    TaskHandle_t                        flarm_rx_handle_ = nullptr;
    TaskHandle_t                        instr_rx_handle_ = nullptr;
    std::atomic<bool>                   running_{false};

    // Phase 4b plumbing. The pending request state is owned by the Router
    // (not the caller's stack) so the RX task can safely dereference it
    // without worrying about caller-thread unwind races.
    //
    // armed_ is the RX task's fast-path gate: on every line it loads this
    // atomic; zero on the hot path when nobody's waiting.
    SemaphoreHandle_t                   req_mutex_  = nullptr;  // serialise callers
    SemaphoreHandle_t                   req_sem_    = nullptr;  // RX → caller wakeup
    SemaphoreHandle_t                   tx_mutex_   = nullptr;  // serialise UART1 writes
    SemaphoreHandle_t                   multi_guard_ = nullptr; // guards pending_multi_values_
                                                                // between RX task and caller
    LineObserver                        line_observer_{};
    LineObserver                        lx_line_observer_{};
    std::atomic<bool>                   armed_      {false};
    std::atomic<bool>                   pending_done_ {false};
    std::atomic<bool>                   pending_multi_{false};
    std::string                         pending_key_;           // set under req_mutex_
    PflacResult                         pending_result_{};      // set under req_mutex_
    std::vector<std::string>            pending_multi_values_;  // set under req_mutex_ (multi mode)

    // Echo filter state. Three slots — GGA / RMC / RMB — record the most
    // recent TX line body + microsecond timestamp. instr_rx_task consults
    // them to drop LX160 echoes. Mutex-guarded because mark_instr_tx is
    // called from flarm_rx_task and the nav emitter while is_recent_echo
    // runs on instr_rx_task.
    // Recent sentences of one type sent to an instrument. An LX160 at 4800 Bd
    // echoes about one sentence-second late (bench 2026-11-10: 1.0–1.2 s), by
    // which time the next sentence of the same type has gone out, so a single
    // "latest" slot never matches. Keep the last few and match any of them.
    struct EchoSlot {
        static constexpr std::size_t kDepth = 4;
        struct Entry {
            std::string  body;
            std::int64_t when_us = 0;
        };
        std::array<Entry, kDepth> entries{};
        std::size_t               next = 0;
    };
    // Shared echo-slot helpers, used by both the INSTR1 (echo_*) and INSTR2
    // (echo2_*) slot sets. Declared here so EchoSlot is in scope.
    void mark_tx_echo(EchoSlot& gga, EchoSlot& rmc, EchoSlot& rmb,
                      std::string_view line);
    bool match_echo(const EchoSlot& gga, const EchoSlot& rmc,
                    const EchoSlot& rmb, std::string_view rx_line);
    void mark_instr2_tx(std::string_view line);   // marks the echo2_* set
    bool is_recent_echo2(std::string_view rx_line);
    // Fire the per-port monitor callback (no-op if unset). Strips CRLF.
    void emit_monitor(std::uint8_t port, bool tx, std::string_view line);

    EchoSlot                            echo_gga_{};
    EchoSlot                            echo_rmc_{};
    EchoSlot                            echo_rmb_{};
    // INSTR2 (P3) echo slots — INSTR2 is fed a different filtered copy than
    // INSTR1, so it needs its own slots; sharing INSTR1's could falsely drop a
    // genuine INSTR2 RX line. Same echo_mutex_ guards both sets.
    EchoSlot                            echo2_gga_{};
    EchoSlot                            echo2_rmc_{};
    EchoSlot                            echo2_rmb_{};
    SemaphoreHandle_t                   echo_mutex_ = nullptr;

    // V3β.2 INSTR2 RX surfacing + per-port monitor.
    tcp_nmea::LineSink*                 instr2_sink_      = nullptr;
    TaskHandle_t                        instr2_rx_handle_ = nullptr;
    NmeaMonitor                         monitor_observer_{};
};

}  // namespace router
