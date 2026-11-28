#include "http_api/server.hpp"

#include "internal.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <span>
#include <string>
#include <vector>

#include <cJSON.h>
#include <esp_log.h>

#include "flarm_session/coord.hpp"
#include "sd_store/sd_store.hpp"
#include "session_manager/manager.hpp"
#include "ws_server/archive_progress.hpp"

namespace http_api {

using namespace http_api::detail;

// ---- /api/flights ---------------------------------------------------------

esp_err_t HttpApi::flights_list_handler(httpd_req_t* req) {
    if (send_503_if_flarm_offline(req)) return ESP_OK;
    auto* self = api_from(req);
    self->claim_session(req);
    // Entering bincom and listing takes seconds; on the httpd task that froze
    // every other request, the /ws upgrade included (bench 2026-11-11: TCP
    // accepted, no answer for > 8 s). Run it on a worker like the downloads.
    return dispatch_async(req, "fl_list", 6144, /*prio=*/4, [self](httpd_req_t* areq) {
        std::vector<flarm_session::FlightInfo> flights;
        // hold_ms=300000: keep the bincom session open after listing so a
        // follow-up /api/flights/<idx> or /api/archive call reuses it without
        // another MSG_EXIT + reboot cycle. Mirrors XCSoar's browse-then-download
        // flow on one session.
        const bool ok = self->mgr_.run(
            [&flights](flarm_session::FlarmDevice& dev) {
                if (!dev.enter_binary_mode()) return false;
                flights = dev.list_flights();
                return true;
            },
            /*hold_ms=*/300000);
        if (!ok) {
            send_json_error(areq, "409 Conflict", "bincom busy or entry failed");
            return;
        }

        // ~96 bytes per flight (index + date + start + duration + JSON
        // overhead) plus envelope. A full FLARM holds up to ~100 flights.
        std::string out = "[";
        out.reserve(flights.size() * 96 + 8);
        for (std::size_t i = 0; i < flights.size(); ++i) {
            const auto& f = flights[i];
            if (i > 0) out.push_back(',');
            out.push_back('{');
            char idx_buf[32];
            std::snprintf(idx_buf, sizeof(idx_buf), R"("index":%d,"date":)", f.index);
            out.append(idx_buf);
            append_json_string(out, f.date);
            out.append(R"(,"start":)");
            append_json_string(out, f.start_time);
            out.append(R"(,"duration":)");
            append_json_string(out, f.duration);
            out.push_back('}');
        }
        out.push_back(']');
        httpd_resp_set_type(areq, CT_JSON);
        httpd_resp_sendstr(areq, out.c_str());
    });
}

esp_err_t HttpApi::flights_download_handler(httpd_req_t* req) {
    if (send_503_if_flarm_offline(req)) return ESP_OK;
    auto* self = api_from(req);
    self->claim_session(req);
    const char* last_slash = std::strrchr(req->uri, '/');
    if (!last_slash || !*(last_slash + 1)) {
        return send_json_error(req, "400 Bad Request", "missing flight index");
    }
    // The flight index lives between the last '/' and the first '?' (if a
    // query string follows). strtol stops at the '?' so we can pass the
    // bare uri suffix; below we extract the optional date= query separately.
    char* end = nullptr;
    const long idx = std::strtol(last_slash + 1, &end, 10);
    if (end == last_slash + 1 || idx < 0 || idx > 255) {
        return send_json_error(req, "400 Bad Request", "invalid flight index");
    }

    // Optional ?date=YYYY-MM-DD — the FLIGHT's own date, supplied by the
    // client from FlightInfo. Without it we'd fall back to today's GPS
    // date, which mis-tags any flight downloaded later than its own day.
    // Optional ?nn=<flight of the day> from the portal's flight list.
    std::string flight_date_iso = query_value(req, "date", 10);
    const int flight_of_day = std::atoi(query_value(req, "nn", 2).c_str());

    auto& prog = ws_server::archive_progress();
    if (prog.active.load()) {
        return send_json_error(req, "409 Conflict", "archive already in progress");
    }

    prog.total_files      = 1;
    prog.completed_files  = 0;
    prog.current_index    = static_cast<int>(idx);
    prog.current_percent  = 0;
    prog.active           = true;
    prog.bump();

    return dispatch_async(req, "dl_wrk", 6144, /*prio=*/4,
        [self, idx, flight_of_day, flight_date_iso = std::move(flight_date_iso)](httpd_req_t* areq) {
            auto& p = ws_server::archive_progress();
            bool headers_sent = false;
            bool send_failed  = false;
            std::size_t bytes_sent = 0;
            // SD mirror writes into a temp filename while streaming, then
            // renames to the final FAI long-form name once the IGC A-record
            // has been observed. Final form is YYYY-MM-DD-{MMM}-{NNN}-NN.igc
            // where MMM/NNN come from the file's own A-record (FLA = GFAC-
            // approved FLARM, XFL = non-cert Classic, etc.). Falls back to
            // YYYY-MM-DD-flarm-FULLSER-NN.igc when no A-record was captured.
            const bool sd_mirror = sd_store::archive_mirror_enabled();
            char sd_temp_name[64] = {0};
            if (sd_mirror) {
                build_temp_igc_filename(sd_temp_name, sizeof(sd_temp_name),
                                        static_cast<int>(idx));
            }
            std::array<char, 7> a_record{};
            std::size_t a_filled = 0;

            const bool ok = self->mgr_.run(
                [&](flarm_session::FlarmDevice& dev) {
                    if (!dev.enter_binary_mode()) return false;
                    return dev.download_flight_chunked(
                        static_cast<int>(idx),
                        [&](std::span<const std::uint8_t> bytes, std::uint8_t pct) {
                            p.current_percent = static_cast<int>(pct);
                            p.bump();
                            if (bytes.empty()) return true;
                            // Capture the IGC A-record off the head of the
                            // stream BEFORE deciding the Content-Disposition
                            // filename. The first bincom chunk is always
                            // ≥256 B in practice, so the 7-byte A-record is
                            // always complete on the first invocation here —
                            // headers go out the same tick, with the same
                            // FAI-style filename the SD mirror will use,
                            // and the browser ends up with an identically-
                            // named file. Single source of truth = build_igc_filename.
                            capture_a_record(a_record, a_filled,
                                             bytes.data(), bytes.size());
                            if (!headers_sent) {
                                std::string_view manuf, unit;
                                extract_a_record_fields(a_record, a_filled,
                                                        manuf, unit);
                                char dl_name[64] = {0};
                                build_igc_filename(dl_name, sizeof(dl_name),
                                                   static_cast<int>(idx),
                                                   self->tel_.state(),
                                                   flight_date_iso, manuf, unit,
                                                   flight_of_day);
                                httpd_resp_set_type(areq, CT_BINARY);
                                char cd[128];
                                std::snprintf(cd, sizeof(cd),
                                              "attachment; filename=\"%s\"",
                                              dl_name);
                                httpd_resp_set_hdr(areq, "Content-Disposition", cd);
                                headers_sent = true;
                            }
                            if (httpd_resp_send_chunk(areq,
                                    reinterpret_cast<const char*>(bytes.data()),
                                    bytes.size()) != ESP_OK) {
                                ESP_LOGW(TAG, "download abort at %zu B", bytes_sent);
                                send_failed = true;
                                return false;
                            }
                            bytes_sent += bytes.size();
                            if (sd_mirror) {
                                // Best-effort: SD failure doesn't fail the
                                // browser download. First failure logs and
                                // subsequent chunks no-op for this file.
                                sd_store::append_igc(sd_temp_name, bytes);
                            }
                            return true;
                        });
                },
                /*hold_ms=*/300000);

            // Finalise the SD mirror: rename .tmp → real long-form name now
            // that we've seen the A-record. On any failure, drop the partial
            // temp file rather than leave a garbage `.dl_*.tmp` on the card.
            if (sd_mirror) {
                if (ok && !send_failed && bytes_sent > 0) {
                    std::string_view manuf, unit;
                    extract_a_record_fields(a_record, a_filled, manuf, unit);
                    char sd_final[64] = {0};
                    build_igc_filename(sd_final, sizeof(sd_final),
                                       static_cast<int>(idx), self->tel_.state(),
                                       flight_date_iso, manuf, unit, flight_of_day);
                    if (!finalize_sd_igc(sd_temp_name, sd_final, sizeof(sd_final))) {
                        ESP_LOGW(TAG, "SD rename failed, keeping %s",
                                 sd_temp_name);
                    }
                } else {
                    sd_store::delete_igc(sd_temp_name);
                }
            }

            p.completed_files = (ok && !send_failed && headers_sent) ? 1 : 0;
            p.active          = false;
            p.current_percent = (ok && !send_failed) ? 100 : p.current_percent.load();
            p.bump();

            if (!headers_sent) {
                send_json_error(areq, "409 Conflict", "bincom busy or download failed");
            } else if (!send_failed) {
                httpd_resp_send_chunk(areq, nullptr, 0);
            }
        });
}

// POST /api/flights/<idx> — bincom-download flight `idx` and write only to
// the SD card. The IGC body is NOT streamed back to the client; the
// response is a tiny JSON {ok, filename, bytes}. Useful when the pilot
// wants to archive without bloating the WiFi link with the file body
// (also doesn't pop a save-as dialog in the browser). 503 if SD is not
// mounted; the endpoint deliberately bypasses CFB_SD_MIRROR_ARCHIVE
// because the action is an explicit pilot request, not a passive mirror.
esp_err_t HttpApi::flight_to_sd_handler(httpd_req_t* req) {
    if (send_503_if_flarm_offline(req)) return ESP_OK;
    auto* self = api_from(req);
    self->claim_session(req);
    if (!sd_store::status().mounted) {
        return send_json_error(req, "503 Service Unavailable", "SD not mounted");
    }
    const char* last_slash = std::strrchr(req->uri, '/');
    if (!last_slash || !*(last_slash + 1)) {
        return send_json_error(req, "400 Bad Request", "missing flight index");
    }
    char* end = nullptr;
    const long idx = std::strtol(last_slash + 1, &end, 10);
    if (end == last_slash + 1 || idx < 0 || idx > 255) {
        return send_json_error(req, "400 Bad Request", "invalid flight index");
    }

    // Optional ?date=YYYY-MM-DD — the FLIGHT's own date from FlightInfo.
    // Without it the server falls back to the legacy uptime-stamped name
    // rather than mis-tagging with today's GPS date.
    // Optional ?nn=<flight of the day> from the portal's flight list.
    std::string flight_date_iso = query_value(req, "date", 10);
    const int flight_of_day = std::atoi(query_value(req, "nn", 2).c_str());

    auto& prog = ws_server::archive_progress();
    if (prog.active.load()) {
        return send_json_error(req, "409 Conflict", "archive already in progress");
    }
    prog.total_files     = 1;
    prog.completed_files = 0;
    prog.current_index   = static_cast<int>(idx);
    prog.current_percent = 0;
    prog.active          = true;
    prog.bump();

    return dispatch_async(req, "sd_dl", 6144, /*prio=*/4,
        [self, idx, flight_of_day, flight_date_iso = std::move(flight_date_iso)](httpd_req_t* areq) {
            auto& p = ws_server::archive_progress();
            // Stream into a temp name, capture A-record, rename to final
            // form once the manuf/unit-id are known.
            char sd_temp[64] = {0};
            build_temp_igc_filename(sd_temp, sizeof(sd_temp),
                                    static_cast<int>(idx));
            std::array<char, 7> a_record{};
            std::size_t a_filled = 0;

            std::size_t bytes_written = 0;
            bool sd_failed = false;
            const bool ok = self->mgr_.run(
                [&](flarm_session::FlarmDevice& dev) {
                    if (!dev.enter_binary_mode()) return false;
                    return dev.download_flight_chunked(
                        static_cast<int>(idx),
                        [&](std::span<const std::uint8_t> bytes, std::uint8_t pct) {
                            p.current_percent = static_cast<int>(pct);
                            p.bump();
                            if (!bytes.empty()) {
                                capture_a_record(a_record, a_filled,
                                                 bytes.data(), bytes.size());
                                if (!sd_store::append_igc(sd_temp, bytes)) {
                                    sd_failed = true;
                                    return false;
                                }
                                bytes_written += bytes.size();
                            }
                            return true;
                        });
                },
                /*hold_ms=*/300000);

            const bool success = ok && !sd_failed;

            // Finalise filename. On success rename to long-form / fallback;
            // on failure drop the partial .tmp so it doesn't accumulate.
            char sd_final[64] = {0};
            if (success && bytes_written > 0) {
                std::string_view manuf, unit;
                extract_a_record_fields(a_record, a_filled, manuf, unit);
                build_igc_filename(sd_final, sizeof(sd_final),
                                   static_cast<int>(idx), self->tel_.state(),
                                   flight_date_iso, manuf, unit, flight_of_day);
                if (!finalize_sd_igc(sd_temp, sd_final, sizeof(sd_final))) {
                    ESP_LOGW(TAG, "SD rename failed, keeping %s", sd_temp);
                }
            } else {
                sd_store::delete_igc(sd_temp);
            }

            p.completed_files = success ? 1 : 0;
            p.active          = false;
            p.current_percent = success ? 100 : p.current_percent.load();
            p.bump();

            char body[192];
            httpd_resp_set_type(areq, CT_JSON);
            if (success) {
                std::snprintf(body, sizeof(body),
                    R"({"ok":true,"filename":"%s","bytes":%zu})",
                    sd_final, bytes_written);
            } else {
                httpd_resp_set_status(areq, "500 Internal Server Error");
                std::snprintf(body, sizeof(body),
                    R"({"ok":false,"error":"%s","filename":"%s","bytes":%zu})",
                    sd_failed ? "sd write failed" : "bincom session failed",
                    sd_temp, bytes_written);
            }
            httpd_resp_sendstr(areq, body);
        });
}

// ---- /api/archive: multipart multi-flight IGC download + SSE progress ----

esp_err_t HttpApi::archive_download_handler(httpd_req_t* req) {
    if (send_503_if_flarm_offline(req)) return ESP_OK;
    auto* self = api_from(req);
    self->claim_session(req);
    const std::string body = read_body(req, 4096);
    if (body.empty()) return send_json_error(req, "400 Bad Request", "empty or oversized body");

    cJSON* root = cJSON_ParseWithLength(body.data(), body.size());
    if (!root) return send_json_error(req, "400 Bad Request", "invalid JSON");

    cJSON* idx_arr = cJSON_GetObjectItemCaseSensitive(root, "indices");
    if (!idx_arr || !cJSON_IsArray(idx_arr) || cJSON_GetArraySize(idx_arr) == 0) {
        cJSON_Delete(root);
        return send_json_error(req, "400 Bad Request", "indices missing or empty");
    }
    // Optional `dates` parallel array — same length as `indices`, ISO
    // YYYY-MM-DD strings drawn from each FlightInfo.date. When present the
    // SD-mirror filenames carry the flight's own date; when absent we fall
    // back to the legacy uptime-stamped name rather than tag with today's
    // GPS date.
    cJSON* date_arr = cJSON_GetObjectItemCaseSensitive(root, "dates");
    std::vector<int> indices;
    std::vector<std::string> dates;
    indices.reserve(cJSON_GetArraySize(idx_arr));
    dates.reserve(cJSON_GetArraySize(idx_arr));
    cJSON* item = nullptr;
    cJSON_ArrayForEach(item, idx_arr) {
        if (!cJSON_IsNumber(item) || item->valueint < 0 || item->valueint > 255) {
            cJSON_Delete(root);
            return send_json_error(req, "400 Bad Request", "index out of range");
        }
        indices.push_back(item->valueint);
    }
    if (date_arr && cJSON_IsArray(date_arr) &&
        cJSON_GetArraySize(date_arr) == static_cast<int>(indices.size())) {
        cJSON* d = nullptr;
        cJSON_ArrayForEach(d, date_arr) {
            dates.emplace_back((cJSON_IsString(d) && d->valuestring) ? d->valuestring : "");
        }
    } else {
        dates.assign(indices.size(), "");
    }
    // Optional `nn` parallel array: flight of the day per file (portal).
    std::vector<int> nns(indices.size(), 0);
    if (cJSON* nn_arr = cJSON_GetObjectItemCaseSensitive(root, "nn");
            nn_arr && cJSON_IsArray(nn_arr) &&
            cJSON_GetArraySize(nn_arr) == static_cast<int>(indices.size())) {
        std::size_t k = 0;
        cJSON* v = nullptr;
        cJSON_ArrayForEach(v, nn_arr) { nns[k++] = cJSON_IsNumber(v) ? v->valueint : 0; }
    }
    cJSON_Delete(root);

    auto& prog = ws_server::archive_progress();
    if (prog.active.load()) {
        return send_json_error(req, "409 Conflict", "archive already in progress");
    }
    prog.total_files      = static_cast<int>(indices.size());
    prog.completed_files  = 0;
    prog.current_index    = -1;
    prog.current_percent  = 0;
    prog.active           = true;
    prog.bump();

    // httpd_resp_set_type() keeps the pointer, and the headers go out later
    // from the async worker, so the string must outlive this handler. A stack
    // buffer here sent garbage as Content-Type (bench 2026-11-11) and the
    // portal could not find the boundary.
    static const std::string ct_hdr =
        std::string("multipart/mixed; boundary=") + ARCHIVE_BOUNDARY;
    httpd_resp_set_type(req, ct_hdr.c_str());

    return dispatch_async(req, "arch_wrk", 6144, /*prio=*/4,
        [self, indices = std::move(indices), dates = std::move(dates), nns = std::move(nns)](httpd_req_t* areq) {
            auto& p = ws_server::archive_progress();
            bool send_failed = false;
            const bool session_ok = self->mgr_.run(
                [&](flarm_session::FlarmDevice& dev) {
                    if (!dev.enter_binary_mode()) {
                        ESP_LOGW(TAG, "archive: enter_binary_mode failed");
                        return false;
                    }
                    for (std::size_t i = 0; i < indices.size(); ++i) {
                        const int idx = indices[i];
                        if (send_failed) break;
                        p.current_index   = idx;
                        p.current_percent = 0;
                        p.bump();

                        const bool sd_mirror = sd_store::archive_mirror_enabled();
                        char sd_temp[64] = {0};
                        if (sd_mirror) {
                            build_temp_igc_filename(sd_temp, sizeof(sd_temp), idx);
                        }
                        std::array<char, 7> a_record{};
                        std::size_t a_filled = 0;
                        std::size_t flight_bytes = 0;
                        bool part_hdr_sent = false;

                        const bool ok = dev.download_flight_chunked(idx,
                            [&](std::span<const std::uint8_t> bytes, std::uint8_t pct) {
                                p.current_percent = static_cast<int>(pct);
                                p.bump();
                                if (bytes.empty()) return true;
                                // Same A-record-first pattern as the single-
                                // flight stream: emit the multipart part
                                // header (boundary + Content-Disposition with
                                // the FAI-style filename build_igc_filename
                                // produces) only after we've seen the first
                                // chunk, so each part's filename matches the
                                // SD mirror's exactly.
                                capture_a_record(a_record, a_filled,
                                                 bytes.data(), bytes.size());
                                if (!part_hdr_sent) {
                                    std::string_view manuf, unit;
                                    extract_a_record_fields(a_record, a_filled,
                                                            manuf, unit);
                                    char dl_name[64] = {0};
                                    build_igc_filename(dl_name, sizeof(dl_name),
                                                       idx, self->tel_.state(),
                                                       dates[i], manuf, unit, nns[i]);
                                    char part_hdr[256];
                                    const int hlen = std::snprintf(
                                        part_hdr, sizeof(part_hdr),
                                        "--%s\r\n"
                                        "Content-Type: application/octet-stream\r\n"
                                        "Content-Disposition: attachment; filename=\"%s\"\r\n"
                                        "X-Flarm-Index: %d\r\n\r\n",
                                        ARCHIVE_BOUNDARY, dl_name, idx);
                                    if (httpd_resp_send_chunk(areq,
                                            part_hdr, hlen) != ESP_OK) {
                                        send_failed = true;
                                        return false;
                                    }
                                    part_hdr_sent = true;
                                }
                                if (httpd_resp_send_chunk(areq,
                                        reinterpret_cast<const char*>(bytes.data()),
                                        bytes.size()) != ESP_OK) {
                                    send_failed = true;
                                    return false;
                                }
                                flight_bytes += bytes.size();
                                if (sd_mirror) {
                                    sd_store::append_igc(sd_temp, bytes);
                                }
                                return true;
                            });
                        if (sd_mirror) {
                            if (ok && !send_failed && flight_bytes > 0) {
                                std::string_view manuf, unit;
                                extract_a_record_fields(a_record, a_filled, manuf, unit);
                                char sd_final[64] = {0};
                                build_igc_filename(sd_final, sizeof(sd_final),
                                                   idx, self->tel_.state(),
                                                   dates[i], manuf, unit, nns[i]);
                                if (!finalize_sd_igc(sd_temp, sd_final, sizeof(sd_final))) {
                                    ESP_LOGW(TAG, "archive SD rename failed, keeping %s",
                                             sd_temp);
                                }
                            } else {
                                sd_store::delete_igc(sd_temp);
                            }
                        }
                        if (send_failed) break;
                        if (!ok) {
                            ESP_LOGW(TAG, "archive: download_flight_chunked(%d) failed", idx);
                        }
                        if (httpd_resp_send_chunk(areq, "\r\n", 2) != ESP_OK) {
                            send_failed = true; break;
                        }
                        p.completed_files.fetch_add(1, std::memory_order_acq_rel);
                        p.bump();
                    }
                    return true;
                },
                // Hold the session like the single download does. Without a
                // hold, run() closed it before returning: MSG_EXIT plus the
                // whole Classic reboot wait (56 s on the bench) sat between
                // the last flight and the closing boundary, and the browser
                // got the end of a finished archive a minute late, if at all
                // (bench 2026-11-11). The owner page closes the session.
                /*hold_ms=*/300000);

            if (!send_failed) {
                char tail[64];
                const int tlen = std::snprintf(tail, sizeof(tail), "--%s--\r\n", ARCHIVE_BOUNDARY);
                httpd_resp_send_chunk(areq, tail, tlen);
                httpd_resp_send_chunk(areq, nullptr, 0);
            }

            p.active = false;
            p.current_index   = -1;
            p.current_percent = 0;
            p.bump();

            if (!session_ok) {
                ESP_LOGW(TAG, "archive: session_mgr.run() returned busy");
            }
        });
}

}  // namespace http_api
