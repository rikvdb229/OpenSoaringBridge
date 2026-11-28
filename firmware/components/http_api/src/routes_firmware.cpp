#include "http_api/server.hpp"

#include "internal.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include <esp_app_desc.h>
#include <esp_log.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>

#include "board_ui/board_ui.hpp"
#include "firmware_ota/firmware_ota.hpp"
#include "sd_store/sd_store.hpp"

namespace http_api {

using namespace http_api::detail;

// ---- OTA ------------------------------------------------------------------

// GET /api/firmware/info → {running:{label, addr, size, state}, boot:{label}, next:{label, size}}
esp_err_t HttpApi::firmware_info_handler(httpd_req_t* req) {
    const esp_partition_t* running = esp_ota_get_running_partition();
    const esp_partition_t* boot    = esp_ota_get_boot_partition();
    const esp_partition_t* next    = esp_ota_get_next_update_partition(nullptr);

    esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
    if (running) esp_ota_get_state_partition(running, &state);

    const esp_app_desc_t* desc = esp_app_get_description();
    std::string body;
    body.reserve(384);
    body.append("{\"running\":{");
    body.append(R"("label":)");
    append_json_string(body, running ? std::string_view(running->label) : std::string_view());
    char buf[128];
    std::snprintf(buf, sizeof(buf),
                  R"(,"addr":%lu,"size":%lu,"state":%d,"version":)",
                  running ? static_cast<unsigned long>(running->address) : 0UL,
                  running ? static_cast<unsigned long>(running->size)    : 0UL,
                  static_cast<int>(state));
    body.append(buf);
    append_json_string(body, desc ? std::string_view(desc->version) : std::string_view());
    body.append("},\"boot\":{");
    body.append(R"("label":)");
    append_json_string(body, boot ? std::string_view(boot->label) : std::string_view());
    body.append("},\"next\":{");
    body.append(R"("label":)");
    append_json_string(body, next ? std::string_view(next->label) : std::string_view());
    std::snprintf(buf, sizeof(buf), R"(,"size":%lu}})",
                  next ? static_cast<unsigned long>(next->size) : 0UL);
    body.append(buf);
    httpd_resp_set_type(req, CT_JSON);
    return httpd_resp_send(req, body.data(), static_cast<ssize_t>(body.size()));
}

// POST /api/firmware/upload (raw-body, Content-Type: application/octet-stream)
// Streams the bin into ota_next_update_partition via esp_ota_begin / _write /
// _end / _set_boot_partition, then reboots. 1.2 MB binary → ~12 s @ 100 kB/s.
esp_err_t HttpApi::firmware_upload_handler(httpd_req_t* req) {
    const esp_partition_t* update = esp_ota_get_next_update_partition(nullptr);
    if (!update) {
        return send_json_error(req, "500 Internal Server Error", "no OTA partition");
    }
    const int content_len = req->content_len;
    if (content_len <= 0) {
        return send_json_error(req, "400 Bad Request", "empty body");
    }
    if (static_cast<uint32_t>(content_len) > update->size) {
        return send_json_error(req, "413 Payload Too Large", "image exceeds OTA slot");
    }

    return dispatch_async(req, "ota_wrk", 8192, /*prio=*/4,
        [update, content_len](httpd_req_t* areq) {
            board_ui::BusyGuard busy;   // green flickers: do not switch off
            esp_ota_handle_t handle = 0;
            esp_err_t err = esp_ota_begin(update, OTA_WITH_SEQUENTIAL_WRITES, &handle);
            if (err != ESP_OK) {
                char msg[96];
                std::snprintf(msg, sizeof(msg), "ota_begin err=0x%x", err);
                send_json_error(areq, "500 Internal Server Error", msg);
                return;
            }

            constexpr std::size_t CHUNK            = 4096;
            constexpr std::uint8_t IMAGE_MAGIC     = 0xE9;
            constexpr std::uint32_t APP_DESC_MAGIC = 0xABCD5432;
            // app_desc lives at offset (image_header=24) + (segment_header=8) = 32.
            constexpr std::size_t APP_DESC_OFFSET  = 32;
            constexpr std::size_t PROBE_NEEDED     = APP_DESC_OFFSET + sizeof(esp_app_desc_t);

            std::vector<std::uint8_t> buf(CHUNK);
            std::vector<std::uint8_t> probe;
            probe.reserve(PROBE_NEEDED);
            int  received  = 0;
            bool ok        = true;
            bool validated = false;

            // Front-load the first chunks until we have enough to inspect the
            // app description. Reject early on wrong-image upload (saves the
            // ~12 s flash cycle on a 1.2 MB bin).
            while (!validated && received < content_len) {
                const int want = (content_len - received) < static_cast<int>(CHUNK)
                                 ? (content_len - received)
                                 : static_cast<int>(CHUNK);
                const int n = httpd_req_recv(areq,
                                             reinterpret_cast<char*>(buf.data()), want);
                if (n <= 0) { ok = false; break; }
                received += n;
                probe.insert(probe.end(), buf.begin(), buf.begin() + n);
                if (probe.size() < PROBE_NEEDED) continue;

                if (probe[0] != IMAGE_MAGIC) {
                    esp_ota_abort(handle);
                    send_json_error(areq, "400 Bad Request",
                                    "not an ESP image (magic byte mismatch)");
                    return;
                }
                const esp_app_desc_t* d =
                    reinterpret_cast<const esp_app_desc_t*>(probe.data() + APP_DESC_OFFSET);
                if (d->magic_word != APP_DESC_MAGIC) {
                    esp_ota_abort(handle);
                    send_json_error(areq, "400 Bad Request",
                                    "no app descriptor in image");
                    return;
                }
                const esp_app_desc_t* mine = esp_app_get_description();
                if (!mine || std::strncmp(d->project_name, mine->project_name,
                                          sizeof(d->project_name)) != 0) {
                    char msg[160];
                    std::snprintf(msg, sizeof(msg),
                                  "image is for project '%.*s', this is '%s'",
                                  static_cast<int>(sizeof(d->project_name)),
                                  d->project_name,
                                  mine ? mine->project_name : "?");
                    esp_ota_abort(handle);
                    send_json_error(areq, "400 Bad Request", msg);
                    return;
                }
                ESP_LOGI(TAG, "OTA image valid: project='%s' version='%s' size=%d",
                         d->project_name, d->version, content_len);

                err = esp_ota_write(handle, probe.data(), probe.size());
                if (err != ESP_OK) {
                    ESP_LOGW(TAG, "ota_write (probe) err=0x%x", err);
                    ok = false;
                    break;
                }
                probe.clear();
                probe.shrink_to_fit();
                validated = true;
            }

            // Stream the rest now that the image is confirmed for this device.
            while (validated && ok && received < content_len) {
                const int want = (content_len - received) < static_cast<int>(CHUNK)
                                 ? (content_len - received)
                                 : static_cast<int>(CHUNK);
                const int n = httpd_req_recv(areq,
                                             reinterpret_cast<char*>(buf.data()), want);
                if (n <= 0) {
                    ESP_LOGW(TAG, "ota recv failed at %d/%d err=%d",
                             received, content_len, n);
                    ok = false;
                    break;
                }
                err = esp_ota_write(handle, buf.data(), static_cast<std::size_t>(n));
                if (err != ESP_OK) {
                    ESP_LOGW(TAG, "ota_write err=0x%x at %d/%d",
                             err, received, content_len);
                    ok = false;
                    break;
                }
                received += n;
            }

            if (!ok) {
                esp_ota_abort(handle);
                send_json_error(areq, "500 Internal Server Error",
                                "ota_write failed mid-stream");
                return;
            }

            err = esp_ota_end(handle);
            if (err != ESP_OK) {
                // ESP_ERR_OTA_VALIDATE_FAILED: a damaged file, or (since signed
                // updates, sdkconfig.defaults) one not signed with the key of
                // the running firmware. Bench 2026-11-28: unsigned and
                // wrongly signed files both end here.
                char msg[128];
                std::snprintf(msg, sizeof(msg), "%s (ota_end err=0x%x)",
                              err == ESP_ERR_OTA_VALIDATE_FAILED
                                  ? "File refused: damaged, or not signed with this unit's release key"
                                  : "File refused: not a valid firmware image", err);
                send_json_error(areq, "400 Bad Request", msg);
                return;
            }
            err = esp_ota_set_boot_partition(update);
            if (err != ESP_OK) {
                char msg[96];
                std::snprintf(msg, sizeof(msg),
                              "set_boot_partition err=0x%x", err);
                send_json_error(areq, "500 Internal Server Error", msg);
                return;
            }

            char body[160];
            std::snprintf(body, sizeof(body),
                          R"({"ok":true,"slot":"%s","size_bytes":%d,"reboot_in_s":3})",
                          update->label, received);
            httpd_resp_set_type(areq, CT_JSON);
            httpd_resp_sendstr(areq, body);

            ESP_LOGW(TAG, "OTA complete: wrote %d B to %s — rebooting in 3 s",
                     received, update->label);
            schedule_reboot(3000, "ota_reboot");
        });
}

// ---- OTA from the SD card ---------------------------------------------------

// GET /api/firmware/sd → ["firmware/osb.bin", "osb.bin", ...]: .bin files in
// /sdcard/firmware and the card's root, as paths relative to /sdcard.
esp_err_t HttpApi::firmware_sd_list_handler(httpd_req_t* req) {
    if (!sd_store::status().mounted) {
        return send_json_error(req, "503 Service Unavailable", "sd_not_present");
    }
    std::string body = "[";
    for (const auto& f : firmware_ota::list_sd_images()) {
        if (body.size() > 1) body += ',';
        append_json_string(body, f);
    }
    body += ']';
    httpd_resp_set_type(req, CT_JSON);
    return httpd_resp_send(req, body.data(), static_cast<ssize_t>(body.size()));
}

// POST /api/firmware/sd-flash?file=<name> — flash one of the images
// GET /api/firmware/sd lists. Only an exact name from that list is accepted,
// so no path from the client reaches the file system. Goes through
// firmware_ota::apply_sd_file, like the boot scan: same sha cache, same
// rename. Refused while a FLARM session is held, like /api/restart: a reboot
// then would leave a Classic FLARM silent in binary mode.
esp_err_t HttpApi::firmware_sd_flash_handler(httpd_req_t* req) {
    auto* self = api_from(req);
    if (!sd_store::status().mounted) {
        return send_json_error(req, "503 Service Unavailable", "sd_not_present");
    }
    if (self->mgr_.session_in_progress()) {
        return send_json_error(req, "409 Conflict", "flarm_session");
    }
    // ?file= is URL-encoded by the portal ("firmware%2Fosb.bin").
    std::string file;
    {
        char q[256] = {}, raw[200] = {};
        if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK &&
            httpd_query_key_value(q, "file", raw, sizeof(raw)) == ESP_OK) {
            for (const char* c = raw; *c; ++c) {
                if (*c == '%' && std::isxdigit(static_cast<unsigned char>(c[1])) &&
                    std::isxdigit(static_cast<unsigned char>(c[2]))) {
                    const char hex[3] = {c[1], c[2], 0};
                    file += static_cast<char>(std::strtol(hex, nullptr, 16));
                    c += 2;
                } else {
                    file += *c == '+' ? ' ' : *c;
                }
            }
        }
    }
    const auto images = firmware_ota::list_sd_images();
    if (file.empty() || std::find(images.begin(), images.end(), file) == images.end()) {
        return send_json_error(req, "400 Bad Request", "no such firmware file on the card");
    }

    return dispatch_async(req, "ota_sd_wrk", 8192, /*prio=*/4,
        [file = std::move(file)](httpd_req_t* areq) {
            auto r = firmware_ota::apply_sd_file(std::string("/sdcard/") + file);
            if (!r.ok) {
                send_json_error(areq, "400 Bad Request", r.error.c_str());
                return;
            }
            httpd_resp_set_type(areq, CT_JSON);
            if (r.bytes_written == 0) {   // already running this image
                std::string body = R"({"ok":true,"noop":true,"reason":)";
                append_json_string(body, r.error.empty() ? std::string("already up to date") : r.error);
                body += '}';
                httpd_resp_send(areq, body.data(), static_cast<ssize_t>(body.size()));
                return;
            }
            char body[128];
            std::snprintf(body, sizeof(body),
                          R"({"ok":true,"size_bytes":%d,"sha8":"%s","reboot_in_s":3})",
                          r.bytes_written, firmware_ota::short_sha_tag(r.sha256).c_str());
            httpd_resp_sendstr(areq, body);
            ESP_LOGW(TAG, "OTA from SD '%s' complete — rebooting in 3 s", file.c_str());
            schedule_reboot(3000, "ota_sd_reboot");
        });
}

}  // namespace http_api
