#include "tcp_nmea/server.hpp"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <mutex>
#include <vector>

#include <esp_log.h>
#include <fcntl.h>
#include <lwip/netdb.h>
#include <lwip/sockets.h>

namespace tcp_nmea {

namespace {
constexpr char TAG[] = "tcp_server";
constexpr std::size_t LISTENER_STACK = 4096;
constexpr UBaseType_t LISTENER_PRIO  = 7;
constexpr BaseType_t  LISTENER_CORE  = 0;

std::mutex              g_listeners_mu;
std::vector<TcpServer*> g_listeners;
bool                    g_listener_task_started = false;
}  // namespace

TcpServer::TcpServer(int port,
                     std::size_t max_clients,
                     session_manager::SessionManager* passthrough_mgr,
                     InboundLineCallback inbound_cb)
    : port_(port), max_clients_(max_clients), passthrough_mgr_(passthrough_mgr),
      inbound_cb_(std::move(inbound_cb)) {
    mutex_ = xSemaphoreCreateMutex();
    configASSERT(mutex_);
}

void TcpServer::set_inbound_line_callback(InboundLineCallback cb) {
    xSemaphoreTake(mutex_, portMAX_DELAY);
    inbound_cb_ = std::move(cb);
    xSemaphoreGive(mutex_);
}

TcpServer::~TcpServer() {
    stop();
    if (mutex_) vSemaphoreDelete(mutex_);
}

std::size_t TcpServer::connected_clients() {
    xSemaphoreTake(mutex_, portMAX_DELAY);
    reap_dead_clients_locked();  // with no NMEA flowing, nothing else reaps
    const std::size_t n = clients_.size();
    xSemaphoreGive(mutex_);
    return n;
}

void TcpServer::push_line(std::string_view line) {
    xSemaphoreTake(mutex_, portMAX_DELAY);
    reap_dead_clients_locked();
    for (auto& c : clients_) c->push_line(line);
    xSemaphoreGive(mutex_);
}

void TcpServer::reap_dead_clients_locked() {
    clients_.erase(
        std::remove_if(clients_.begin(), clients_.end(),
                       [](const std::shared_ptr<TcpClient>& c) {
                           return c->socket() < 0;
                       }),
        clients_.end());
}

void TcpServer::start() {
    if (running_.exchange(true)) return;
    if (!open_listener()) {
        running_ = false;
        return;
    }
    std::lock_guard<std::mutex> lk(g_listeners_mu);
    g_listeners.push_back(this);
    if (!g_listener_task_started) {
        g_listener_task_started = xTaskCreatePinnedToCore(&TcpServer::listener_task,
                                                          "tcp_listener",
                                                          LISTENER_STACK,
                                                          nullptr,
                                                          LISTENER_PRIO,
                                                          nullptr,
                                                          LISTENER_CORE) == pdPASS;
    }
}

void TcpServer::stop() {
    running_ = false;
    {
        std::lock_guard<std::mutex> lk(g_listeners_mu);
        g_listeners.erase(std::remove(g_listeners.begin(), g_listeners.end(), this),
                          g_listeners.end());
        if (listen_sock_ >= 0) ::close(listen_sock_);
        listen_sock_ = -1;
    }
    xSemaphoreTake(mutex_, portMAX_DELAY);
    for (auto& c : clients_) c->stop();
    clients_.clear();
    xSemaphoreGive(mutex_);
}

bool TcpServer::open_listener() {
    listen_sock_ = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listen_sock_ < 0) {
        ESP_LOGE(TAG, "socket() failed errno=%d", errno);
        return false;
    }
    int reuse = 1;
    ::setsockopt(listen_sock_, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

    sockaddr_in addr = {};
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port        = htons(static_cast<uint16_t>(port_));
    if (::bind(listen_sock_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        ESP_LOGE(TAG, "bind(:%d) failed errno=%d", port_, errno);
        ::close(listen_sock_);
        listen_sock_ = -1;
        return false;
    }
    if (::listen(listen_sock_, static_cast<int>(max_clients_)) < 0) {
        ESP_LOGE(TAG, "listen() failed errno=%d", errno);
        ::close(listen_sock_);
        listen_sock_ = -1;
        return false;
    }
    // A client can vanish between select() and accept(), which must not block
    // the other ports.
    ::fcntl(listen_sock_, F_SETFL, ::fcntl(listen_sock_, F_GETFL, 0) | O_NONBLOCK);
    ESP_LOGI(TAG, "listening on :%d (max %zu clients)", port_, max_clients_);
    return true;
}

void TcpServer::listener_task(void* /*arg*/) {
    while (true) {
        fd_set readable;
        FD_ZERO(&readable);
        int top = -1;
        {
            std::lock_guard<std::mutex> lk(g_listeners_mu);
            for (const TcpServer* s : g_listeners) {
                FD_SET(s->listen_sock_, &readable);
                top = std::max(top, s->listen_sock_);
            }
        }
        timeval wait{.tv_sec = 1, .tv_usec = 0};
        const int n = ::select(top + 1, &readable, nullptr, nullptr, &wait);
        if (n < 0) {
            ESP_LOGW(TAG, "select() failed errno=%d", errno);
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }
        if (n == 0) continue;
        std::vector<TcpServer*> ready;
        {
            std::lock_guard<std::mutex> lk(g_listeners_mu);
            for (TcpServer* s : g_listeners) {
                if (FD_ISSET(s->listen_sock_, &readable)) ready.push_back(s);
            }
        }
        for (TcpServer* s : ready) s->accept_one();
    }
}

void TcpServer::accept_one() {
    sockaddr_in peer = {};
    socklen_t   plen = sizeof(peer);
    const int   csock = ::accept(listen_sock_, reinterpret_cast<sockaddr*>(&peer), &plen);
    if (csock < 0) {
        if (errno != EAGAIN && errno != EWOULDBLOCK) {
            ESP_LOGW(TAG, "accept() failed errno=%d", errno);
        }
        return;
    }

    // With no NMEA flowing there is nothing to stall on, so a vanished peer
    // would hold its slot. Keepalive finds it in about 45 s.
    const int on = 1, idle_s = 30, interval_s = 5, probes = 3;
    ::setsockopt(csock, SOL_SOCKET, SO_KEEPALIVE, &on, sizeof(on));
    ::setsockopt(csock, IPPROTO_TCP, TCP_KEEPIDLE, &idle_s, sizeof(idle_s));
    ::setsockopt(csock, IPPROTO_TCP, TCP_KEEPINTVL, &interval_s, sizeof(interval_s));
    ::setsockopt(csock, IPPROTO_TCP, TCP_KEEPCNT, &probes, sizeof(probes));

    char ip[16] = {};
    inet_ntoa_r(peer.sin_addr, ip, sizeof(ip));

    xSemaphoreTake(mutex_, portMAX_DELAY);
    reap_dead_clients_locked();
    if (clients_.size() >= max_clients_) {
        // A client that lost WiFi keeps its slot until it stalls out, and
        // sends nothing to stall on when no NMEA flows. The app connecting
        // now is the live one, so it replaces the oldest. A flight download
        // in progress is never replaced.
        const auto oldest = std::find_if(clients_.begin(), clients_.end(),
            [](const std::shared_ptr<TcpClient>& c) { return !c->in_passthrough(); });
        if (oldest == clients_.end()) {
            ESP_LOGW(TAG, "rejecting %s: all slots in flight download", ip);
            xSemaphoreGive(mutex_);
            ::close(csock);
            return;
        }
        ESP_LOGW(TAG, "%s replaces oldest client sock=%d", ip, (*oldest)->socket());
        (*oldest)->abort();
        clients_.erase(oldest);
    }
    // 64 lines is several seconds of NMEA. They sit in internal RAM, and
    // fresher data is what a slow client wants anyway.
    auto client = std::make_shared<TcpClient>(csock, /*max_queue_lines=*/64,
                                              passthrough_mgr_, inbound_cb_);
    clients_.push_back(client);
    xSemaphoreGive(mutex_);
    if (!client->start()) {
        ESP_LOGW(TAG, "rejecting %s: no memory for client tasks", ip);
        xSemaphoreTake(mutex_, portMAX_DELAY);
        clients_.erase(std::remove(clients_.begin(), clients_.end(), client), clients_.end());
        xSemaphoreGive(mutex_);
        return;
    }
    ESP_LOGI(TAG, "accepted %s (sock=%d, %zu/%zu)", ip, csock,
             clients_.size(), max_clients_);
}

}  // namespace tcp_nmea
