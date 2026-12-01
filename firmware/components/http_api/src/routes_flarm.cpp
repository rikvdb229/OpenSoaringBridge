#include "http_api/server.hpp"

#include "internal.hpp"

#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>

#include <cJSON.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

#include "flarm_session/declaration.hpp"
#include "flarm_session/pflac.hpp"
#include "nmea/c_record.hpp"
#include "router/router.hpp"
#include "telemetry/live_state.hpp"

namespace http_api {

using namespace http_api::detail;

esp_err_t HttpApi::capabilities_handler(httpd_req_t* req) {
    auto* self = api_from(req);

    // ?force=1 bypasses the cache and triggers a full PFLAC re-probe (~10 s
    // on Classic). Wired to the FLARM-view "↻ Refresh" button so a pilot
    // who has hot-swapped the FLARM (or otherwise wants fresh truth) can
    // pull current values without rebooting the bridge.
    bool force = false;
    const size_t qlen = httpd_req_get_url_query_len(req) + 1;
    if (qlen > 1 && qlen < 128) {
        char qbuf[128];
        if (httpd_req_get_url_query_str(req, qbuf, qlen) == ESP_OK) {
            char val[8];
            if (httpd_query_key_value(qbuf, "force", val, sizeof(val)) == ESP_OK
                && (val[0] == '1' || val[0] == 't' || val[0] == 'T')) {
                force = true;
            }
        }
    }

    // Fast path: cache hit — answer synchronously without ever parking the
    // httpd worker. Cache miss (or force=1) is 10 s of PFLAC probing on
    // Classic; that MUST be async or the WS upgrade + status polls stall
    // for the duration.
    // While a bincom session (flight download) holds UART1, a probe cannot
    // reach the FLARM: every key times out (~10 s) and the result is all
    // "unsupported". Serve whatever is cached, even if stale or forced, and
    // probe again after the session. Bench 2026-11-10: the portal re-probed
    // about every 10 s through a whole download.
    const bool bincom = self->mgr_.session_in_progress();
    std::string fresh_body;
    // Never wait for caps_mutex_ on the httpd task: a probe holds it for the
    // whole sweep (34 s on a Classic), and waiting here froze every other
    // request for that long (bench 2026-11-11: /api/config, /api/ports,
    // /api/sd/status all took 34 s). If it is busy, a probe is running; the
    // async path below waits for it on a worker instead.
    bool probe_running = false;
    if (xSemaphoreTake(self->caps_mutex_, 0) == pdTRUE) {
        const bool fresh = !self->caps_json_.empty() &&
                           (bincom ||
                            (!force && esp_timer_get_time() < self->caps_expires_us_));
        if (fresh) fresh_body = self->caps_json_;
        xSemaphoreGive(self->caps_mutex_);
    } else {
        probe_running = true;
    }
    if (!fresh_body.empty()) {
        httpd_resp_set_type(req, CT_JSON);
        return httpd_resp_send(req, fresh_body.data(), static_cast<ssize_t>(fresh_body.size()));
    }
    if (bincom && !probe_running) {
        return send_json_error(req, "503 Service Unavailable",
                               "FLARM busy (flight download in progress)");
    }
    // Cache miss → fall through to the async worker even when the FLARM
    // is silent. The worker's NVS hydration path can still serve
    // last-known values from a previous run (SER+SWVER match) so the
    // Device + Privacy cards aren't blank during the FLARM's UART1
    // warm-up window (~2 s after bridge boot before first NMEA). The
    // existing blanket-failed cooldown (30 s) bounds the cost of a
    // doomed probe; the portal also auto-refetches with ?force=1 when
    // the link transitions OFFLINE → NMEA, so a hot-plug picks up live
    // values within ~3 s of first NMEA arriving.

    ESP_LOGI(TAG, "capabilities %s — probing FLARM (async)",
             probe_running ? "probe running, waiting" : force ? "force re-probe" : "cache miss");
    return dispatch_async(req, "caps_wrk", 6144, /*prio=*/4,
        [self, force](httpd_req_t* areq) {
            std::string body;
            {
                SemaphoreGuard g(self->caps_mutex_);
                // Re-check under the lock: a concurrent caller may have just
                // refreshed the cache while we were waiting. Cheap and avoids
                // a redundant 10 s probe. force=1 always re-probes — the pilot
                // explicitly asked for fresh truth.
                const bool was_empty = self->caps_json_.empty();
                const bool still_stale = force || was_empty ||
                                         esp_timer_get_time() >= self->caps_expires_us_;
                if (still_stale) {
                    // Cold boot path (caps_json_ empty): try the NVS hydration
                    // shortcut so we don't burn ~10 s probing a known device.
                    // Post-invalidation path (caps_json_ kept but expires_us=0):
                    // skip hydration so the caller sees the new values their
                    // settings POST just wrote.
                    // Forced re-probe path: also skip hydration — pilot asked
                    // for live FLARM truth, possibly because they hot-swapped.
                    bool hydrated = false;
                    if (!force && was_empty) hydrated = self->try_hydrate_caps_from_nvs_locked();
                    if (!hydrated) self->refresh_capabilities_locked();
                }
                body = self->caps_json_;
            }
            httpd_resp_set_type(areq, CT_JSON);
            httpd_resp_send(areq, body.data(), static_cast<ssize_t>(body.size()));
        });
}

// GET /api/flarm/backup — full dump of every known key with metadata. Keys
// that don't answer are included with `"supported":false` so restore on a
// different device can see which ones were skipped on the source. Writable
// keys carry their live values; read-only keys carry their values too, as
// diagnostic context. Only writable keys are re-applied on restore.
//
// Response shape:
//   {
//     "version": 1,
//     "timestamp_us": <esp_timer>,
//     "hw": "3.0", "sw": "7.4.3",
//     "keys": { "ID": {"group":"Radio","rw":true,"value":"..."}, ... }
//   }
//
// Cost matches capabilities probe (~10 s on Classic). We hold
// flarm_write_mutex_ for the duration to avoid racing a concurrent settings
// POST.
esp_err_t HttpApi::flarm_backup_handler(httpd_req_t* req) {
    // Intentionally NOT gated by send_503_if_flarm_offline(): a snapshot
    // before troubleshooting may be the most useful thing the operator can
    // do, and PFLAC,R reads still work on a FLARM whose NMEA stream is
    // silent (e.g. cold boot before GPS lock, USB-only device class, or
    // misconfigured DP2 NMEAOUT). Worst case the per-key reads time out
    // and the backup envelope reports the absent keys honestly.
    auto* self = api_from(req);
    // ~10 s probe — must be async so concurrent WS / status requests keep
    // flowing while the PFLAC sweep runs.
    return dispatch_async(req, "bkup_wrk", 6144, /*prio=*/4,
        [self](httpd_req_t* areq) {
            const auto keys = flarm_session::pflac_known_keys();

            std::string out;
            {
                SemaphoreGuard g(self->flarm_write_mutex_);
                out.reserve(2048);
                char preamble[96];
                std::snprintf(preamble, sizeof(preamble),
                              R"({"version":1,"timestamp_us":%lld,)",
                              static_cast<long long>(esp_timer_get_time()));
                out.append(preamble);

                std::string hw, sw;
                {
                    const auto r = self->router_.send_and_wait_pflac("HWVER", {}, CAPS_PROBE_TIMEOUT_MS);
                    if (r.status == router::PflacResult::Status::Ok) hw = r.value;
                }
                {
                    const auto r = self->router_.send_and_wait_pflac("SWVER", {}, CAPS_PROBE_TIMEOUT_MS);
                    if (r.status == router::PflacResult::Status::Ok) sw = r.value;
                }
                out.append(R"("hw":)");
                append_json_string(out, hw);
                out.append(R"(,"sw":)");
                append_json_string(out, sw);
                out.append(R"(,"keys":{)");

                bool first = true;
                for (const auto& kk : keys) {
                    const auto r = self->router_.send_and_wait_pflac(kk.key, {}, CAPS_PROBE_TIMEOUT_MS);
                    const bool supported = (r.status == router::PflacResult::Status::Ok);
                    if (!first) out.push_back(',');
                    first = false;
                    append_json_string(out, kk.key);
                    out.append(R"(:{"group":)");
                    append_json_string(out, kk.group);
                    out.append(R"(,"rw":)");
                    out.append(kk.writable ? "true" : "false");
                    out.append(R"(,"supported":)");
                    out.append(supported ? "true" : "false");
                    if (supported) {
                        out.append(R"(,"value":)");
                        append_json_string(out, r.value);
                    }
                    out.push_back('}');
                }
                out.append("}}");
            }

            httpd_resp_set_type(areq, CT_JSON);
            httpd_resp_set_hdr(areq, "Content-Disposition",
                               "attachment; filename=\"flarm_backup.json\"");
            httpd_resp_send(areq, out.data(), static_cast<ssize_t>(out.size()));
        });
}

// POST /api/flarm/restore — replay a backup's writable keys onto the FLARM.
// Accepts either the full backup envelope (`{"keys":{KEY:{...,"value":...}}}`)
// or a flat map (`{KEY:VALUE, ...}`) for manual edits. Read-only and unknown
// keys are silently skipped; the response enumerates every applied key with
// its ack/error. Does NOT touch keys that the FLARM didn't support on backup,
// to avoid spurious errors when moving between firmware versions.
esp_err_t HttpApi::flarm_restore_handler(httpd_req_t* req) {
    // Intentionally NOT gated by send_503_if_flarm_offline(): the inverse of
    // backup — a restore is most needed when the FLARM is in a confused state
    // (just-flashed, settings-corrupted, NMEA-silent for unrelated reasons).
    // PFLAC,S writes don't require a healthy NMEA stream. Per-key acks/errors
    // surface in the response, so a truly dead device produces a clean,
    // honest "all keys errored" report rather than a 503.
    auto* self = api_from(req);
    // Read the body on the httpd worker while the req is still valid;
    // then hand off the parsed string to the async task for the slow
    // PFLAC sweep. Worst case restore re-applies ~20 keys, ~3-5 s on
    // Classic — not ideal to hold the worker for.
    std::string body = read_body(req, 16 * 1024);
    if (body.empty()) return send_json_error(req, "400 Bad Request", "empty or oversized body");

    return dispatch_async(req, "rstr_wrk", 6144, /*prio=*/4,
        [self, body = std::move(body)](httpd_req_t* areq) {
            cJSON* root = cJSON_ParseWithLength(body.data(), body.size());
            if (!root) {
                send_json_error(areq, "400 Bad Request", "invalid JSON");
                return;
            }

            cJSON* keys_obj = cJSON_GetObjectItemCaseSensitive(root, "keys");
            bool envelope = keys_obj && cJSON_IsObject(keys_obj);
            if (!envelope) keys_obj = root;

            std::string out;
            {
                SemaphoreGuard g(self->flarm_write_mutex_);
                out.reserve(1024);
                out.append(R"({"applied":[)");
                bool first = true;

                cJSON* entry = nullptr;
                cJSON_ArrayForEach(entry, keys_obj) {
                    const char* key = entry->string;
                    if (!key) continue;
                    if (!flarm_session::is_writable_key(key)) continue;
                    // Never replay write-only commands from a backup file —
                    // an empty value would re-fire CLEARLOGS / CLEAROBST /
                    // CLEARMEM and wipe the device on every restore.
                    if (flarm_session::is_command_key(key)) continue;

                    const char* value = nullptr;
                    if (envelope && cJSON_IsObject(entry)) {
                        cJSON* val_j = cJSON_GetObjectItemCaseSensitive(entry, "value");
                        cJSON* sup_j = cJSON_GetObjectItemCaseSensitive(entry, "supported");
                        if (sup_j && cJSON_IsBool(sup_j) && !cJSON_IsTrue(sup_j)) continue;
                        if (val_j && cJSON_IsString(val_j)) value = val_j->valuestring;
                    } else if (cJSON_IsString(entry)) {
                        value = entry->valuestring;
                    }
                    if (!value) continue;

                    const auto r = self->router_.send_and_wait_pflac(key, value, SETTINGS_TIMEOUT_MS);
                    if (!first) out.push_back(',');
                    first = false;
                    out.push_back('{');
                    out.append(R"("key":)");
                    append_json_string(out, key);
                    out.append(R"(,"ok":)");
                    out.append(r.status == router::PflacResult::Status::Ok ? "true" : "false");
                    if (r.status != router::PflacResult::Status::Ok) {
                        out.append(R"(,"error":)");
                        const char* e =
                            r.status == router::PflacResult::Status::Timeout ? "timeout" :
                            r.status == router::PflacResult::Status::Busy    ? "busy"    :
                            r.status == router::PflacResult::Status::Error   ? "flarm_error" :
                                                                                "unknown";
                        append_json_string(out, r.value.empty() ? e : r.value);
                    }
                    out.push_back('}');
                }
                out.append("]}");
            }
            cJSON_Delete(root);

            httpd_resp_set_type(areq, CT_JSON);
            httpd_resp_send(areq, out.data(), static_cast<ssize_t>(out.size()));
        });
}

// POST /api/flarm/wipe  body: {"target":"logs"|"obst"|"all"}
//   logs  → $PFLAC,S,CLEARLOGS  (PowerFLARM only) — IGC logs only
//   obst  → $PFLAC,S,CLEAROBST  (PowerFLARM only) — obstacle DB only
//   all   → $PFLAC,S,CLEARMEM   (Classic FLARM)   — combined wipe + reboot
//
// Per FTD-014 §3.1.24/.25/.26 these emit progress sentences while the device
// is busy, then ack. CLEARMEM additionally reboots — handler returns as soon
// as the ack arrives; the router will pick up NMEA again when the FLARM
// finishes booting (~25-40 s). Caller (portal) is responsible for the
// double-confirm before posting here.
esp_err_t HttpApi::flarm_wipe_handler(httpd_req_t* req) {
    if (send_503_if_flarm_offline(req)) return ESP_OK;
    auto* self = api_from(req);
    const auto body = read_body(req);
    if (body.empty()) return send_json_error(req, "400 Bad Request", "empty or oversized body");

    cJSON* root = cJSON_ParseWithLength(body.data(), body.size());
    if (!root || !cJSON_IsObject(root)) {
        if (root) cJSON_Delete(root);
        return send_json_error(req, "400 Bad Request", "body must be a JSON object");
    }
    cJSON* tgt_j = cJSON_GetObjectItemCaseSensitive(root, "target");
    std::string target = (tgt_j && cJSON_IsString(tgt_j) && tgt_j->valuestring)
                             ? tgt_j->valuestring : "";
    cJSON_Delete(root);

    const char* key = nullptr;
    bool reboots = false;
    if      (target == "logs") { key = "CLEARLOGS"; }
    else if (target == "obst") { key = "CLEAROBST"; }
    else if (target == "all")  { key = "CLEARMEM"; reboots = true; }
    else return send_json_error(req, "400 Bad Request", "target must be logs|obst|all");

    // Stack-capture by value — the worker runs after the request stack frame
    // is gone. `key` is a string literal, safe to capture as a pointer.
    return dispatch_async(req, "wipe_wrk", 5120, /*prio=*/4,
        [self, key, reboots](httpd_req_t* areq) {
            // 30 s ack budget covers the spec-documented progress-sentence run
            // for CLEARMEM on a fully-loaded Classic. CLEARLOGS / CLEAROBST
            // are usually faster but share the same envelope for simplicity.
            constexpr int WIPE_TIMEOUT_MS = 30000;
            router::PflacResult r;
            {
                SemaphoreGuard g(self->flarm_write_mutex_);
                r = self->router_.send_and_wait_pflac(key, {}, WIPE_TIMEOUT_MS);
                // After any wipe the device's reported state may change
                // (LIC keys, OBSTDB, IGC log presence). Drop the capability
                // cache so the next /api/flarm/capabilities re-probes.
                if (r.status == router::PflacResult::Status::Ok) {
                    SemaphoreGuard cg(self->caps_mutex_);
                    self->caps_expires_us_ = 0;
                }
            }

            std::string out;
            out.reserve(128);
            out.push_back('{');
            out.append(R"("ok":)");
            const bool ok = (r.status == router::PflacResult::Status::Ok);
            out.append(ok ? "true" : "false");
            out.append(R"(,"key":)");
            append_json_string(out, key);
            out.append(R"(,"reboots":)");
            out.append(reboots ? "true" : "false");
            if (!ok) {
                out.append(R"(,"error":)");
                const char* reason = "unknown";
                switch (r.status) {
                    case router::PflacResult::Status::Error:   reason = r.error.empty() ? "device error" : r.error.c_str(); break;
                    case router::PflacResult::Status::Timeout: reason = "timeout"; break;
                    case router::PflacResult::Status::Busy:    reason = "bincom busy"; break;
                    default: break;
                }
                append_json_string(out, reason);
            }
            out.push_back('}');

            httpd_resp_set_type(areq, CT_JSON);
            httpd_resp_send(areq, out.data(), static_cast<ssize_t>(out.size()));
        });
}

// GET /api/flarm/settings — probe every writable key and return a flat
// {KEY: VALUE} map for fields that responded. Unsupported keys are omitted.
// Tighter timeout than settings POST because this is UI-driven on page load.
esp_err_t HttpApi::flarm_settings_get_handler(httpd_req_t* req) {
    if (send_503_if_flarm_offline(req)) return ESP_OK;
    auto* self = api_from(req);
    // Probes every writable key — on Classic that's ~10 PFLACs @ up to 500 ms.
    // Async so WS + status polls keep flowing.
    return dispatch_async(req, "set_wrk", 5120, /*prio=*/4,
        [self](httpd_req_t* areq) {
            const auto keys = flarm_session::pflac_known_keys();
            std::string out;
            {
                SemaphoreGuard g(self->flarm_write_mutex_);
                out.reserve(512);
                out.push_back('{');
                bool first = true;
                for (const auto& kk : keys) {
                    if (!kk.writable) continue;
                    if (kk.command) continue;   // write-only; no value to read
                    const auto r = self->router_.send_and_wait_pflac(kk.key, {}, CAPS_PROBE_TIMEOUT_MS);
                    if (r.status != router::PflacResult::Status::Ok) continue;
                    if (!first) out.push_back(',');
                    first = false;
                    append_json_string(out, kk.key);
                    out.push_back(':');
                    append_json_string(out, r.value);
                }
                out.push_back('}');
            }

            httpd_resp_set_type(areq, CT_JSON);
            httpd_resp_send(areq, out.data(), static_cast<ssize_t>(out.size()));
        });
}

// POST /api/flarm/settings  body: {KEY:VALUE, ...}
// Writes each key for which is_writable_key() is true. Unknown or read-only
// keys are rejected with HTTP 400. Response shape:
//   {"ok":<all succeeded>, "fields":{KEY:{"ok":bool,"error":string?}}}
//
// Synthetic field `competition` (bool) maps to CFLAGS bit 1 via read-modify-
// write — FTD-014 §3.1.17 explicitly says "Make sure to read this setting
// before modifying it" because the byte is a bitmask shared with other flags.
// Write-only command keys (CLEARMEM/CLEARLOGS/CLEAROBST) are rejected here;
// they have their own endpoint at /api/flarm/wipe.
esp_err_t HttpApi::flarm_settings_post_handler(httpd_req_t* req) {
    if (send_503_if_flarm_offline(req)) return ESP_OK;
    auto* self = api_from(req);
    const auto body = read_body(req);
    if (body.empty()) return send_json_error(req, "400 Bad Request", "empty or oversized body");

    cJSON* root = cJSON_ParseWithLength(body.data(), body.size());
    if (!root || !cJSON_IsObject(root)) {
        if (root) cJSON_Delete(root);
        return send_json_error(req, "400 Bad Request", "body must be a JSON object");
    }

    // Pre-validate: every key must be writable (or the synthetic `competition`
    // field) and every value must be a JSON scalar.
    for (cJSON* item = root->child; item; item = item->next) {
        if (!item->string) continue;
        const bool is_competition = (std::string_view{item->string} == "competition");
        const bool is_writable = flarm_session::is_writable_key(item->string);
        const bool is_command = flarm_session::is_command_key(item->string);
        if (!is_competition && (!is_writable || is_command)) {
            cJSON_Delete(root);
            return send_json_error(req, "400 Bad Request", "non-writable key in body");
        }
        if (is_competition && !cJSON_IsBool(item)) {
            cJSON_Delete(root);
            return send_json_error(req, "400 Bad Request", "competition must be bool");
        }
        if (!cJSON_IsString(item) && !cJSON_IsNumber(item) && !cJSON_IsBool(item) && !cJSON_IsNull(item)) {
            cJSON_Delete(root);
            return send_json_error(req, "400 Bad Request", "values must be string|number|bool");
        }
    }

    cJSON_Delete(root);

    // Each key is a $PFLAC round trip of up to SETTINGS_TIMEOUT_MS, and the
    // write mutex / capability lock can be held by a running probe for
    // tens of seconds. That ran on the httpd task and froze the portal while
    // FLARM settings were saved (found 2026-11-11). Do it on a worker.
    return dispatch_async(req, "setp_wrk", 6144, /*prio=*/4,
        [self, body](httpd_req_t* areq) {
            cJSON* root = cJSON_ParseWithLength(body.data(), body.size());
            if (!root) {
                send_json_error(areq, "400 Bad Request", "invalid JSON");
                return;
            }
            std::string out;
            {
                SemaphoreGuard g(self->flarm_write_mutex_);
                out.reserve(512);
                out.append(R"({"fields":{)");
                bool all_ok = true;
                bool first  = true;

                // An answer is only a success when it carries the value sent:
                // a FLARM could answer and keep its old value. Answers are
                // matched by key, so this also catches a late answer to an
                // earlier write of the same key.
                const auto check_answer = [](router::PflacResult& r, std::string_view sent) {
                    if (r.status != router::PflacResult::Status::Ok) return;
                    if (flarm_session::pflac_answer_matches(sent, r.value)) return;
                    r.status = router::PflacResult::Status::Error;
                    r.error  = "kept " + (r.value.empty() ? std::string("an empty value") : r.value);
                };

                // Helper: emit one {"ok":bool[,"error":...]} entry under `name`.
                const auto emit_result = [&](const char* name, const router::PflacResult& r) {
                    if (!first) out.push_back(',');
                    first = false;
                    append_json_string(out, name);
                    out.append(R"(:{"ok":)");
                    const bool ok = (r.status == router::PflacResult::Status::Ok);
                    out.append(ok ? "true" : "false");
                    if (!ok) {
                        all_ok = false;
                        out.append(R"(,"error":)");
                        const char* reason = "unknown";
                        switch (r.status) {
                            case router::PflacResult::Status::Error:   reason = r.error.empty() ? "device error" : r.error.c_str(); break;
                            case router::PflacResult::Status::Timeout: reason = "timeout"; break;
                            case router::PflacResult::Status::Busy:    reason = "bincom busy"; break;
                            default: break;
                        }
                        append_json_string(out, reason);
                    }
                    out.push_back('}');
                };

                for (cJSON* item = root->child; item; item = item->next) {
                    if (!item->string) continue;

                    // Synthetic `competition` → read-modify-write of CFLAGS bit 1.
                    // Per FTD-014 §3.1.17: "Make sure to read this setting before
                    // modifying it, as otherwise previously set configuration flags
                    // could be overwritten."
                    if (std::string_view{item->string} == "competition") {
                        const bool want = cJSON_IsTrue(item);
                        const auto rd = self->router_.send_and_wait_pflac(
                            "CFLAGS", {}, SETTINGS_TIMEOUT_MS);
                        if (rd.status != router::PflacResult::Status::Ok) {
                            emit_result("competition", rd);
                            continue;
                        }
                        unsigned cur = 0;
                        std::sscanf(rd.value.c_str(), "%u", &cur);
                        const unsigned next = want ? (cur | 0x2u) : (cur & ~0x2u);
                        if (next == cur) {
                            // No-op: report success without a redundant write so the
                            // bench tests don't see a spurious round-trip.
                            router::PflacResult ok;
                            ok.status = router::PflacResult::Status::Ok;
                            emit_result("competition", ok);
                            continue;
                        }
                        char nbuf[8];
                        std::snprintf(nbuf, sizeof(nbuf), "%u", next);
                        auto wr = self->router_.send_and_wait_pflac(
                            "CFLAGS", nbuf, SETTINGS_TIMEOUT_MS);
                        check_answer(wr, nbuf);
                        emit_result("competition", wr);
                        continue;
                    }

                    // Coerce the JSON value to a string body for the $PFLAC,S line.
                    // Numbers are formatted as integers when the JSON value is whole
                    // (which all FLARM-config numeric keys are: BAUD, ACFT, RANGE,
                    // VRANGE, THRE, LOGINT, etc.). Non-integer floats use fixed-point
                    // with trailing-zero trim rather than `%g` so we never emit
                    // scientific notation (`1e+10`) into a $PFLAC,S body the device
                    // would reject.
                    std::string val;
                    if (cJSON_IsString(item)) {
                        val = item->valuestring ? item->valuestring : "";
                    } else if (cJSON_IsNumber(item)) {
                        const double d = item->valuedouble;
                        char b[32];
                        const bool whole = d == static_cast<double>(static_cast<long long>(d))
                                        && d >= -1e15 && d <= 1e15;
                        if (whole) {
                            std::snprintf(b, sizeof(b), "%lld", static_cast<long long>(d));
                            val = b;
                        } else {
                            std::snprintf(b, sizeof(b), "%.6f", d);
                            val = b;
                            if (val.find('.') != std::string::npos) {
                                while (!val.empty() && val.back() == '0') val.pop_back();
                                if (!val.empty() && val.back() == '.') val.pop_back();
                            }
                        }
                    } else if (cJSON_IsBool(item)) {
                        val = cJSON_IsTrue(item) ? "1" : "0";
                    }
                    // nulls map to empty string — clears the field.

                    auto r = self->router_.send_and_wait_pflac(item->string, val, SETTINGS_TIMEOUT_MS);
                    check_answer(r, val);
                    emit_result(item->string, r);
                }
                out.append(R"(},"ok":)");
                out.append(all_ok ? "true" : "false");
                out.push_back('}');

                // Invalidate the capability cache — any of these writes might have
                // changed what the device reports. Hold flarm_write_mutex_ for the
                // duration so a concurrent /api/flarm/capabilities can't observe
                // half-applied state.
                {
                    SemaphoreGuard cg(self->caps_mutex_);
                    self->caps_expires_us_ = 0;
                }
            }
            cJSON_Delete(root);
            httpd_resp_set_type(areq, CT_JSON);
            httpd_resp_send(areq, out.data(), static_cast<ssize_t>(out.size()));
        });
}

// POST /api/declaration
// Body: {pilot, copilot?, glider_type, glider_id, comp_id?, comp_class?,
//        task_name, waypoints:[{name, lat, lon}, ...]}
// Writes the full identity + NEWTASK + ADDWP sequence in one atomic run
// (held flarm_write_mutex_). Returns per-step results so the UI can show
// exactly which line failed if any.
esp_err_t HttpApi::declaration_handler(httpd_req_t* req) {
    if (send_503_if_flarm_offline(req)) return ESP_OK;
    auto* self = api_from(req);
    const auto body = read_body(req);
    if (body.empty()) return send_json_error(req, "400 Bad Request", "empty or oversized body");

    cJSON* root = cJSON_ParseWithLength(body.data(), body.size());
    if (!root || !cJSON_IsObject(root)) {
        if (root) cJSON_Delete(root);
        return send_json_error(req, "400 Bad Request", "body must be a JSON object");
    }

    auto get_str = [&](const char* key) -> std::string {
        cJSON* v = cJSON_GetObjectItemCaseSensitive(root, key);
        return (v && cJSON_IsString(v) && v->valuestring) ? std::string(v->valuestring) : std::string{};
    };

    flarm_session::Declaration decl;
    decl.pilot       = get_str("pilot");
    decl.copilot     = get_str("copilot");
    decl.glider_type = get_str("glider_type");
    decl.glider_id   = get_str("glider_id");
    decl.comp_id     = get_str("comp_id");
    decl.comp_class  = get_str("comp_class");
    decl.task_name   = get_str("task_name");

    cJSON* wps = cJSON_GetObjectItemCaseSensitive(root, "waypoints");
    if (!wps || !cJSON_IsArray(wps) || cJSON_GetArraySize(wps) == 0) {
        cJSON_Delete(root);
        return send_json_error(req, "400 Bad Request", "waypoints missing or empty");
    }
    cJSON* wp_item = nullptr;
    cJSON_ArrayForEach(wp_item, wps) {
        if (!cJSON_IsObject(wp_item)) {
            cJSON_Delete(root);
            return send_json_error(req, "400 Bad Request", "waypoint must be object");
        }
        cJSON* n   = cJSON_GetObjectItemCaseSensitive(wp_item, "name");
        cJSON* la  = cJSON_GetObjectItemCaseSensitive(wp_item, "lat");
        cJSON* lo  = cJSON_GetObjectItemCaseSensitive(wp_item, "lon");
        if (!n  || !cJSON_IsString(n) || !n->valuestring ||
            !la || !cJSON_IsNumber(la) ||
            !lo || !cJSON_IsNumber(lo)) {
            cJSON_Delete(root);
            return send_json_error(req, "400 Bad Request", "waypoint needs name/lat/lon");
        }
        decl.waypoints.push_back({std::string(n->valuestring), la->valuedouble, lo->valuedouble});
    }
    cJSON_Delete(root);

    auto bodies = flarm_session::build_declaration_nmea(decl);
    if (bodies.empty()) {
        return send_json_error(req, "400 Bad Request", "coordinate out of range");
    }

    // A 5-waypoint task emits ~12-15 PFLAC,S lines; at 1.5 s settings timeout
    // each a worst-case run can exceed 20 s, which would freeze /ws. Push
    // the wire work onto a background task like the other slow handlers.
    return dispatch_async(req, "decl_wrk", 6144, /*prio=*/4,
        [self, bodies = std::move(bodies)](httpd_req_t* areq) {
            std::string out;
            SemaphoreGuard g(self->flarm_write_mutex_);
            out.reserve(1024);
            out.append(R"({"steps":[)");
            bool all_ok = true;
            for (std::size_t i = 0; i < bodies.size(); ++i) {
                const std::string& b = bodies[i];
                const auto k1 = b.find(',');
                const auto k2 = b.find(',', k1 + 1);
                const auto k3 = b.find(',', k2 + 1);
                if (k3 == std::string::npos) continue;
                const std::string key(b.begin() + static_cast<long>(k2) + 1,
                                      b.begin() + static_cast<long>(k3));
                const std::string val(b.begin() + static_cast<long>(k3) + 1, b.end());
                // 5 s, not the 1.5 s of a settings write: at 4800 baud the
                // FLARM's answer queues behind its own NMEA output. Bench
                // 2026-11-23, Classic at 4800: the first ADDWP timed out at
                // 1.5 s. A late answer would then be taken for the next
                // ADDWP's (answers are matched by key), so the echoed value
                // is checked too.
                constexpr int kDeclStepTimeoutMs = 5000;
                auto r = self->router_.send_and_wait_pflac(key, val, kDeclStepTimeoutMs);
                if (r.status == router::PflacResult::Status::Ok
                        && (key == "ADDWP" || key == "NEWTASK") && r.value != val) {
                    r.status = router::PflacResult::Status::Error;
                    r.error  = "answer does not match what was sent";
                }

                if (i > 0) out.push_back(',');
                out.append(R"({"key":)");
                append_json_string(out, key);
                out.append(R"(,"ok":)");
                const bool step_ok = (r.status == router::PflacResult::Status::Ok);
                out.append(step_ok ? "true" : "false");
                if (!step_ok) {
                    all_ok = false;
                    out.append(R"(,"error":)");
                    const char* reason =
                        r.status == router::PflacResult::Status::Error   ? (r.error.empty() ? "device error" : r.error.c_str()) :
                        r.status == router::PflacResult::Status::Timeout ? "timeout" :
                        r.status == router::PflacResult::Status::Busy    ? "bincom busy" : "unknown";
                    append_json_string(out, reason);
                }
                out.push_back('}');
            }
            out.append(R"(],"ok":)");
            out.append(all_ok ? "true" : "false");
            // A FLARM only uses a new declaration after a restart (FTD-014,
            // NEWTASK: "the device must be power-cycled"). Apps restart it
            // themselves; so do we, or the task would wait for the next
            // power-on while the pilot believes it is declared.
            if (all_ok) {
                self->router_.forward_to_flarm("$PFLAR,0*55");
                out.append(R"(,"restarted":true)");
            }
            out.push_back('}');

            // Lock auto-released here when `g` goes out of scope at lambda end.
            httpd_resp_set_type(areq, CT_JSON);
            httpd_resp_send(areq, out.data(), static_cast<ssize_t>(out.size()));
        });
}

// GET /api/declaration — multi-line $PFLAC,R,TASK readback. Used by the
// Declaration card's "Read back from FLARM" button on IGC-capable devices
// (Classic-IGC + PowerFLARM). The reply per FTD-014 §4.1.16 is one
// PFLAC,A,TASK,<task name> line followed by N PFLAC,A,TASK,<C-record>
// waypoint lines and an empty terminator. We collect for 2 s — enough
// for PowerMouse to emit the full burst even on largish tasks — then
// parse into structured JSON. Async because the collect window blocks.
esp_err_t HttpApi::declaration_get_handler(httpd_req_t* req) {
    if (send_503_if_flarm_offline(req)) return ESP_OK;
    auto* self = api_from(req);
    return dispatch_async(req, "decl_get", 4096, /*prio=*/4,
        [self](httpd_req_t* areq) {
            constexpr int kCollectMs = 2000;
            const auto r = self->router_.send_and_wait_pflac_multi("TASK", kCollectMs);

            std::string out;
            out.reserve(512);
            const auto fail = [&](const char* status) {
                out.append(R"({"ok":false,"status":)");
                append_json_string(out, status);
                if (!r.error.empty()) {
                    out.append(R"(,"error":)");
                    append_json_string(out, r.error);
                }
                out.push_back('}');
            };

            using S = router::PflacResultMulti::Status;
            switch (r.status) {
                case S::Ok: break;  // fall through to value rendering below
                case S::Empty:      fail("empty");       break;
                case S::Timeout:    fail("timeout");     break;
                case S::Busy:       fail("busy");        break;
                case S::Error:      fail("error");       break;
                case S::SendFailed: fail("send_failed"); break;
            }

            if (r.status == S::Ok) {
                // values[0] = IGC task-description C-record (per IGC §A4:
                // "C" + 24 digits + free-form description). PowerMouse
                // emits this as the first multi-line $PFLAC,A,TASK,...
                // ack — the trailing description is the human-meaningful
                // task name. If the line doesn't parse as a header (e.g.
                // some other FLARM emits a plain name there), fall back
                // to the raw string so we still surface something.
                std::string name;
                if (!r.values.empty()) {
                    if (auto hdr = nmea::parse_c_task_header(r.values[0])) {
                        name = std::move(hdr->description);
                    } else {
                        name = r.values[0];
                    }
                }
                out.append(R"({"ok":true,"name":)");
                append_json_string(out, name);
                out.append(R"(,"waypoints":[)");
                bool first = true;
                for (std::size_t i = 1; i < r.values.size(); ++i) {
                    const auto wp = nmea::parse_c_record(r.values[i]);
                    if (!wp) {
                        ESP_LOGW("decl_get", "skipping malformed C-record: %s",
                                 r.values[i].c_str());
                        continue;
                    }
                    if (!first) out.push_back(',');
                    first = false;
                    out.append(R"({"name":)");
                    append_json_string(out, wp->name);
                    char num[64];
                    std::snprintf(num, sizeof(num), R"(,"lat":%.6f,"lon":%.6f})",
                                  wp->lat, wp->lon);
                    out.append(num);
                }
                out.append("]}");
            }

            httpd_resp_set_type(areq, CT_JSON);
            httpd_resp_send(areq, out.data(), static_cast<ssize_t>(out.size()));
        });
}

}  // namespace http_api
