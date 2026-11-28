#pragma once

#include <atomic>
#include <cstddef>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include "tcp_nmea/sink.hpp"

namespace session_manager { class SessionManager; }

namespace tcp_nmea {

// Per-line callback invoked when a connected client sends NMEA-looking
// lines (prefix '$'). Raw `\r\n` stripped; leading '$' kept. Called from
// the reader task — keep work cheap, no blocking I/O.
using InboundLineCallback = std::function<void(std::string_view /*line*/)>;

// One connected TCP client. Owns its socket and a drain-thread that pushes
// queued lines out to the socket. Drops oldest lines on queue overflow so
// a slow client can't backpressure the router.
//
// Optionally also owns a reader thread that enables bincom passthrough:
// when the client sends any bytes (XCSoar / LK8000 "download flights"),
// we grab the SessionManager, yield the router, and pipe raw bytes between
// the socket and UART1 until the client disconnects or idles out.
class TcpClient : public LineSink, public std::enable_shared_from_this<TcpClient> {
public:
    TcpClient(int sock,
              std::size_t max_queue_lines = 256,
              session_manager::SessionManager* passthrough_mgr = nullptr,
              InboundLineCallback inbound_cb = {});
    ~TcpClient();

    TcpClient(const TcpClient&)            = delete;
    TcpClient& operator=(const TcpClient&) = delete;

    // LineSink — O(1) push, drops oldest on full.
    void push_line(std::string_view line) override;

    // Start the writer task. Lives until the socket closes or stop() is called.
    // False when a task could not be created: the client must be dropped.
    bool start();

    // Request teardown; closes the socket. Safe from other tasks.
    void stop();

    // Teardown for a peer that is gone: discards unsent data and frees its
    // buffers at once. The reader task notices within a second.
    void abort();

    int socket() const { return sock_; }
    bool in_passthrough() const { return passthrough_active_.load(); }
    std::size_t dropped() const { return dropped_.load(); }

private:
    static void writer_task_trampoline(void* arg);
    void writer_loop();

    static void reader_task_trampoline(void* arg);
    void reader_loop();
    // Called by reader_loop when bincom framing is detected. Blocks for the
    // duration of the bincom session.
    void run_passthrough_session(const std::uint8_t* initial, std::size_t initial_len);
    // Called by reader_loop when the client starts with '$' (NMEA). Stays in
    // line-assembly mode for this session — never MSG_EXITs the FLARM.
    void run_nmea_inbound(const std::uint8_t* initial, std::size_t initial_len);
    void drain_queue_locked();

    int                              sock_;
    std::size_t                      max_queue_;
    session_manager::SessionManager* passthrough_mgr_ = nullptr;
    InboundLineCallback              inbound_cb_;
    SemaphoreHandle_t                mutex_       = nullptr;
    SemaphoreHandle_t                wake_        = nullptr;
    std::deque<std::string>          queue_;
    std::atomic<bool>                running_     { false };
    std::atomic<bool>                abort_       { false };
    std::atomic<bool>                passthrough_active_ { false };
    std::atomic<std::size_t>         dropped_     { 0 };
    // Each task owns its own shared_ptr<TcpClient> on the heap (passed via
    // xTaskCreate's void* arg). The trampoline takes ownership in a unique_ptr
    // that destructs *before* vTaskDelete, so the strong ref is released
    // cleanly instead of leaking on the dead task's stack — vTaskDelete frees
    // the stack as raw memory and never invokes destructors of stack locals.
    TaskHandle_t                     writer_handle_ = nullptr;
    TaskHandle_t                     reader_handle_ = nullptr;
};

}  // namespace tcp_nmea
