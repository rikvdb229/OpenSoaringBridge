#pragma once

#include <cstdint>

// Captive-portal helper for the AP. Responsible for the DNS-hijack half of
// the captive-portal flow (every DNS query resolves to the AP's IP), so that
// when a phone connects, its OS-level captive-portal probe to e.g.
// http://connectivitycheck.gstatic.com/generate_204 lands on our HTTP
// server. The HTTP-side handlers (probe path matchers + a catch-all redirect
// to /) live in the http_api component because they need access to the same
// httpd handle as the rest of the API.
//
// Flow on Android (similar for iOS):
//   1. Phone associates to the AP.
//   2. Android queries DNS for `connectivitycheck.gstatic.com` → DNS server
//      here returns our AP IP (192.168.4.1).
//   3. Android opens HTTP GET http://connectivitycheck.gstatic.com/generate_204
//      → resolves to our IP → hits the http_api catch-all → 302 to /.
//   4. Android sees a non-204 response and pops the captive-portal browser
//      with our portal page.
//
// The DNS server runs on UDP:53 forever — there's no stop API because the
// AP outlives the bridge; if the WiFi stack ever needs to be torn down,
// reboot is cheaper than a clean shutdown.

namespace captive_portal {

// Start the DNS hijack task on UDP:53. Idempotent — second call is a no-op.
// `ap_ipv4_addr` is in network byte order (htonl). When omitted, defaults
// to 192.168.4.1, the ESP-IDF AP default.
void start(std::uint32_t ap_ipv4_addr = 0);

}  // namespace captive_portal
