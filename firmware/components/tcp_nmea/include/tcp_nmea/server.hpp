#pragma once

#include <atomic>
#include <memory>
#include <mutex>
#include <vector>

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include "tcp_nmea/client.hpp"
#include "tcp_nmea/sink.hpp"

namespace session_manager { class SessionManager; }

namespace tcp_nmea {

// TCP listener that accepts up to max_clients connections on a fixed port,
// spawning a TcpClient per connection. Each accepted client is also
// registered with a `LineSink` broadcaster so the router can fan NMEA out
// without knowing about TCP at all.
//
// When a non-null SessionManager is provided, every client also gets a
// reader task that watches for inbound bytes. Any inbound data is treated
// as a bincom request: the session is taken, the router yields UART1, and
// we pipe raw bytes between the client socket and the FLARM UART until the
// client disconnects or goes idle. This is what lets XCSoar / LK8000
// "download flights" work through our bridge as if the FLARM were wired
// straight to the phone.
class TcpServer : public LineSink {
public:
    TcpServer(int port,
              std::size_t max_clients = 4,
              session_manager::SessionManager* passthrough_mgr = nullptr,
              InboundLineCallback inbound_cb = {});
    ~TcpServer();

    // Update the inbound-line callback that future-accepted clients inherit.
    // Already-connected clients keep whatever they were constructed with;
    // in practice the bridge installs a single callback before any client
    // connects, so this is rarely needed after start().
    void set_inbound_line_callback(InboundLineCallback cb);

    TcpServer(const TcpServer&)            = delete;
    TcpServer& operator=(const TcpServer&) = delete;

    // LineSink — broadcasts to every currently-connected client.
    void push_line(std::string_view line) override;

    void start();
    void stop();

    std::size_t connected_clients();

private:
    // One task serves every port: a listener task each cost 4 KB of internal RAM.
    static void listener_task(void* arg);
    bool open_listener();
    void accept_one();

    // Reap disconnected clients; called by push_line under the mutex.
    void reap_dead_clients_locked();

    int                                        port_;
    std::size_t                                max_clients_;
    session_manager::SessionManager*           passthrough_mgr_ = nullptr;
    InboundLineCallback                        inbound_cb_;
    int                                        listen_sock_  = -1;
    std::atomic<bool>                          running_      { false };
    SemaphoreHandle_t                          mutex_        = nullptr;
    std::vector<std::shared_ptr<TcpClient>>    clients_;
};

}  // namespace tcp_nmea
