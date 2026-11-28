#include "http_api/server.hpp"

#include "internal.hpp"

#include <cstring>

namespace http_api {

using namespace http_api::detail;

// ---- Captive portal -------------------------------------------------------

// Apple devices probe http://captive.apple.com/hotspot-detect.html and
// expect either a "Success" body (no portal) or anything else (popup fires).
// We want the popup, so return a tiny HTML body with a meta-refresh — works
// on both iOS and macOS.
//
// Android probes http://connectivitycheck.gstatic.com/generate_204 (and a
// handful of other gstatic.com hostnames). A 204 means "trusted internet";
// anything else fires the popup. We return 302 → /, which Android follows
// in the captive-portal browser.
//
// All of these end up here because `captive_portal::start()` runs a DNS
// hijack on UDP:53 that resolves every name to our AP IP. The phone then
// HTTP-GETs whatever path it expects from the original probe URL; the same
// catch-all handler answers each one.
esp_err_t HttpApi::captive_probe_handler(httpd_req_t* req) {
    // All known captive-portal probes (Apple, Microsoft, Android) treat a
    // 302 Found with a Location header as "captive portal — follow this
    // URL". We previously returned a meta-refresh HTML body which works
    // for Apple but Windows' captive-portal opener doesn't follow it
    // — Edge launches with msn.com (`?ocid=wispr&pc=u477`) as the
    // fallback page instead of our portal.
    //
    // 302 → http://192.168.4.1/ is the lowest-common-denominator answer
    // and is what every modern OS expects from a captive portal probe
    // when a portal is in front. Apple iOS 14+/macOS handle it via CNA,
    // Android opens it in the captive-portal browser, Windows uses it
    // for the "Sign in to network" notification target.
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "http://192.168.4.1/");
    httpd_resp_set_type(req, "text/plain");
    return httpd_resp_sendstr(req, "captive portal");
}

// Windows NCSI probes: /connecttest.txt expects body "Microsoft Connect Test",
// /ncsi.txt expects "Microsoft NCSI". Returning these makes Windows mark the
// network as "Internet" and suppress the captive-portal browser popup that
// otherwise launches Edge to msn.com?ocid=wispr&pc=u477. Apple/Android keep
// the 302 redirect path so their auto-popup to the bridge UI still works.
esp_err_t HttpApi::windows_probe_handler(httpd_req_t* req) {
    const char* body = "Microsoft Connect Test";
    if (std::strcmp(req->uri, "/ncsi.txt") == 0) {
        body = "Microsoft NCSI";
    }
    httpd_resp_set_status(req, "200 OK");
    httpd_resp_set_type(req, "text/plain");
    return httpd_resp_sendstr(req, body);
}

esp_err_t HttpApi::captive_redirect_handler(httpd_req_t* req) {
    // Catch-all: any URI that didn't match a real route. We get here for
    // /generate_204, /gen_204, every gstatic.com path, plus any random URI
    // a confused client might try. Cheap 302 → /. The browser follows
    // it inside the captive-portal frame and lands on our portal.
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "http://192.168.4.1/");
    httpd_resp_set_type(req, "text/plain");
    return httpd_resp_sendstr(req, "redirect");
}

}  // namespace http_api
