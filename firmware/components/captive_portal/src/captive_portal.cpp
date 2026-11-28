#include "captive_portal/captive_portal.hpp"

#include <atomic>
#include <cstdint>
#include <cstring>

#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <lwip/sockets.h>
#include <lwip/netdb.h>

namespace captive_portal {

namespace {

constexpr char TAG[] = "captive_portal";
constexpr int  DNS_PORT = 53;

// Default AP IP per ESP-IDF DHCP server config: 192.168.4.1.
// (lwip stores in network byte order; 0xC0A80401 = 192.168.4.1 host order →
//  htonl yields network order. Storing host order constant for readability.)
constexpr std::uint32_t DEFAULT_AP_IP_HOST = 0xC0A80401U;

// DNS message header (RFC 1035 §4.1.1). Stored in network byte order on the
// wire; our parsing/building uses htons/ntohs explicitly so this struct is
// only a layout reference.
struct DnsHeader {
    std::uint16_t id;
    std::uint16_t flags;
    std::uint16_t qdcount;
    std::uint16_t ancount;
    std::uint16_t nscount;
    std::uint16_t arcount;
} __attribute__((packed));

constexpr std::uint16_t DNS_FLAG_RESPONSE = 0x8000;
constexpr std::uint16_t DNS_FLAG_AA       = 0x0400;  // authoritative
constexpr std::uint16_t DNS_FLAG_RA       = 0x0080;  // recursion available

constexpr std::uint16_t DNS_TYPE_A   = 1;
constexpr std::uint16_t DNS_CLASS_IN = 1;

std::atomic<bool>       g_started{false};
std::uint32_t           g_ap_ip_net = 0;  // network byte order

// Walk the question-section name to find the byte just after the trailing
// 0x00 length byte. Returns -1 if the buffer is malformed.
int skip_qname(const std::uint8_t* buf, int buf_len, int offset) {
    while (offset < buf_len) {
        const std::uint8_t b = buf[offset];
        if (b == 0) return offset + 1;
        // 0xC0xx is a pointer; we don't follow it for parsing. Real clients
        // never use compression in the question section, so this branch is
        // only a safety net.
        if ((b & 0xC0) == 0xC0) return offset + 2;
        offset += 1 + b;
    }
    return -1;
}

void dns_task(void* /*arg*/) {
    const int sock = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) {
        ESP_LOGE(TAG, "socket() failed errno=%d", errno);
        vTaskDelete(nullptr);
        return;
    }
    sockaddr_in addr{};
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port        = htons(DNS_PORT);
    if (::bind(sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        ESP_LOGE(TAG, "bind(:%d) failed errno=%d (DHCP server may already own it?)",
                 DNS_PORT, errno);
        ::close(sock);
        vTaskDelete(nullptr);
        return;
    }
    ESP_LOGI(TAG, "DNS hijack listening on UDP:%d → returning %u.%u.%u.%u for all queries",
             DNS_PORT,
             (g_ap_ip_net      ) & 0xFFu,
             (g_ap_ip_net >>  8) & 0xFFu,
             (g_ap_ip_net >> 16) & 0xFFu,
             (g_ap_ip_net >> 24) & 0xFFu);

    std::uint8_t buf[512];
    while (true) {
        sockaddr_in peer{};
        socklen_t   plen = sizeof(peer);
        const int   n    = ::recvfrom(sock, buf, sizeof(buf), 0,
                                       reinterpret_cast<sockaddr*>(&peer), &plen);
        if (n < static_cast<int>(sizeof(DnsHeader))) continue;

        // Only respond to single-question A-record queries; phones doing
        // captive-portal probes never send anything else, and answering
        // arbitrary types could leak info to scanners.
        DnsHeader hdr{};
        std::memcpy(&hdr, buf, sizeof(hdr));
        const std::uint16_t qdcount = ntohs(hdr.qdcount);
        if (qdcount != 1) continue;

        const int qname_end = skip_qname(buf, n, sizeof(DnsHeader));
        if (qname_end < 0 || qname_end + 4 > n) continue;
        std::uint16_t qtype = 0;
        std::memcpy(&qtype, buf + qname_end, 2);
        qtype = ntohs(qtype);

        // Build response: copy the request, flip flags, append one A answer.
        std::uint8_t resp[512];
        const int question_len = qname_end - sizeof(DnsHeader) + 4;  // qname + qtype + qclass
        const int header_len   = sizeof(DnsHeader);
        std::memcpy(resp, buf, header_len + question_len);

        DnsHeader* rhdr = reinterpret_cast<DnsHeader*>(resp);
        std::uint16_t flags = ntohs(hdr.flags);
        flags |= DNS_FLAG_RESPONSE | DNS_FLAG_AA | DNS_FLAG_RA;
        rhdr->flags   = htons(flags);
        rhdr->qdcount = htons(1);
        rhdr->ancount = htons(qtype == DNS_TYPE_A ? 1 : 0);
        rhdr->nscount = 0;
        rhdr->arcount = 0;

        int out_len = header_len + question_len;

        if (qtype == DNS_TYPE_A) {
            // Answer section: pointer to qname (0xC00C points at the start
            // of the question), type=A, class=IN, ttl=300, rdlength=4, rdata=AP IP.
            const std::uint8_t answer[] = {
                0xC0, 0x0C,                    // pointer to qname at offset 12
                0x00, 0x01,                    // TYPE  = A
                0x00, 0x01,                    // CLASS = IN
                0x00, 0x00, 0x01, 0x2C,        // TTL   = 300 s
                0x00, 0x04,                    // RDLENGTH = 4
                static_cast<std::uint8_t>((g_ap_ip_net      ) & 0xFFu),
                static_cast<std::uint8_t>((g_ap_ip_net >>  8) & 0xFFu),
                static_cast<std::uint8_t>((g_ap_ip_net >> 16) & 0xFFu),
                static_cast<std::uint8_t>((g_ap_ip_net >> 24) & 0xFFu),
            };
            std::memcpy(resp + out_len, answer, sizeof(answer));
            out_len += sizeof(answer);
        }

        ::sendto(sock, resp, out_len, 0,
                 reinterpret_cast<sockaddr*>(&peer), plen);
    }
    // Unreachable; sock leaks if we ever break the loop.
}

}  // namespace

void start(std::uint32_t ap_ipv4_addr) {
    bool expected = false;
    if (!g_started.compare_exchange_strong(expected, true)) {
        ESP_LOGW(TAG, "start called twice — ignoring");
        return;
    }
    if (ap_ipv4_addr == 0) {
        g_ap_ip_net = htonl(DEFAULT_AP_IP_HOST);
    } else {
        g_ap_ip_net = ap_ipv4_addr;
    }
    xTaskCreate(&dns_task, "dns_hijack", 4096, nullptr, 4, nullptr);
}

}  // namespace captive_portal
