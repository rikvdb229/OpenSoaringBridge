#include "http_api/server.hpp"

#include "internal.hpp"

#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <string>
#include <sys/stat.h>
#include <sys/types.h>
#include <vector>

#include <esp_log.h>
#include <esp_http_server.h>

#include "sd_store/sd_store.hpp"
#include "ws_server/ddb_lookup.hpp"

namespace {
// OGN-DDB / FlarmNet-style registry. ~2 MB of JSON keyed by hardware ID.
// Stored under its own subfolder so the SD layout matches pilots/ /
// waypoints/ / tasks/ / igc/ / firmware/. The bridge never parses this —
// the portal pulls it once and looks up IDs browser-side.
constexpr const char* kDdbDir  = "/sdcard/ddb";
constexpr const char* kDdbPath = "/sdcard/ddb/ddb.json";
constexpr int         kDdbMaxBytes = 8 * 1024 * 1024; // 8 MB ceiling
}

namespace http_api {

using namespace http_api::detail;

// ---- SD storage -----------------------------------------------------------

// GET /api/sd/status → {enabled, present, mounted, size_bytes, free_bytes, fs_error}
esp_err_t HttpApi::sd_status_handler(httpd_req_t* req) {
    const auto s = sd_store::status();
    // CD pin is informational, not authoritative. A card is "present"
    // if any of these say so:
    //   - mount succeeded -> obviously there
    //   - cd_low reads asserted -> CD switch sees a card (some boards)
    //   - fs_error is non-empty -> the watchdog tried to mount and got
    //     a real filesystem error, which means a card was on the bus
    //     (vs ESP_ERR_TIMEOUT / blank fs_error which is "slot empty").
    // This is the unified rule for breadboard + production board, replacing
    // the old CFB_SD_NO_CD-conditioned branch that had to be flipped per
    // hardware variant.
    const bool present = s.mounted || s.cd_low || !s.fs_error.empty();
    char body[256];
    std::snprintf(body, sizeof(body),
        R"({"enabled":%s,"present":%s,"mounted":%s,)"
        R"("size_bytes":%llu,"free_bytes":%llu,"fs_error":"%s"})",
#if CONFIG_CFB_SD_ENABLE
        "true",
#else
        "false",
#endif
        present     ? "true" : "false",
        s.mounted   ? "true" : "false",
        static_cast<unsigned long long>(s.size_bytes),
        static_cast<unsigned long long>(s.free_bytes),
        s.fs_error.c_str());
    httpd_resp_set_type(req, CT_JSON);
    return httpd_resp_sendstr(req, body);
}

// GET /api/sd/igc → {files: [{name, size_bytes}, ...]}
esp_err_t HttpApi::sd_igc_list_handler(httpd_req_t* req) {
    if (!sd_store::status().mounted) {
        return send_json_error(req, "503 Service Unavailable", "SD not mounted");
    }
    const auto files = sd_store::list_igc();
    // ~80 bytes per entry (filename + size_bytes JSON object + comma).
    // SD cards can hold many hundreds of IGC files, so reserve generously
    // — one allocation up front beats N reallocs on a large card.
    std::string out = R"({"files":[)";
    out.reserve(files.size() * 80 + 16);
    bool first = true;
    for (const auto& n : files) {
        if (!first) out.push_back(',');
        first = false;
        out.push_back('{');
        out.append(R"("name":)");
        append_json_string(out, n);
        char sz[48];
        std::snprintf(sz, sizeof(sz), R"(,"size_bytes":%llu})",
                      static_cast<unsigned long long>(sd_store::igc_size(n)));
        out.append(sz);
    }
    out.append("]}");
    httpd_resp_set_type(req, CT_JSON);
    return httpd_resp_send(req, out.data(), static_cast<ssize_t>(out.size()));
}

// GET /api/sd/igc/<name> → binary IGC body
// DELETE /api/sd/igc/<name> → 200 on success
esp_err_t HttpApi::sd_igc_item_handler(httpd_req_t* req) {
    if (!sd_store::status().mounted) {
        return send_json_error(req, "503 Service Unavailable", "SD not mounted");
    }
    const char* slash = std::strrchr(req->uri, '/');
    if (!slash || !*(slash + 1)) {
        return send_json_error(req, "400 Bad Request", "missing filename");
    }
    // Percent-decode so filenames containing space or parens — e.g. the
    // `<base> (1).igc` form that uniquify_igc_filename produces when the
    // chosen -NN already exists — round-trip correctly through DELETE/GET.
    std::string name = url_decode(std::string_view(slash + 1));
    // Basic path-traversal guard — only our own igc/ dir is exposed. Reject
    // anything with path separators or a leading dot.
    if (name.find('/') != std::string::npos || name.find('\\') != std::string::npos
            || name.empty() || name.front() == '.') {
        return send_json_error(req, "400 Bad Request", "invalid filename");
    }

    if (req->method == HTTP_DELETE) {
        if (!sd_store::delete_igc(name)) {
            return send_json_error(req, "404 Not Found", "delete failed");
        }
        return send_json_ok(req);
    }

    if (req->method != HTTP_GET) {
        return send_json_error(req, "405 Method Not Allowed", "GET or DELETE");
    }

    // Stream the file in 4 KB chunks rather than slurping the whole IGC into
    // RAM — a 5 MB log would otherwise spike heap usage by 5 MB on download.
    // Set Content-Length up-front so the client gets a progress bar.
    const std::uint64_t sz = sd_store::igc_size(name);
    if (sz == 0) {
        return send_json_error(req, "404 Not Found", "missing or empty");
    }
    httpd_resp_set_type(req, CT_BINARY);
    char cd[128];
    std::snprintf(cd, sizeof(cd), "attachment; filename=\"%s\"", name.c_str());
    httpd_resp_set_hdr(req, "Content-Disposition", cd);
    char cl[32];
    std::snprintf(cl, sizeof(cl), "%llu", static_cast<unsigned long long>(sz));
    httpd_resp_set_hdr(req, "Content-Length", cl);
    bool send_ok = true;
    const bool stream_ok = sd_store::stream_igc(name,
        [req, &send_ok](std::span<const std::uint8_t> chunk) {
            if (httpd_resp_send_chunk(req,
                    reinterpret_cast<const char*>(chunk.data()),
                    static_cast<ssize_t>(chunk.size())) != ESP_OK) {
                send_ok = false;
                return false;
            }
            return true;
        });
    if (!stream_ok && send_ok) {
        // Disk-side failure with no client-side error yet — best-effort flush
        // a zero-length terminator so the connection closes cleanly.
        httpd_resp_send_chunk(req, nullptr, 0);
        return ESP_FAIL;
    }
    return httpd_resp_send_chunk(req, nullptr, 0);
}

// POST /api/sd/format → reformat the inserted card as FAT32, 16 KB AU.
// DESTRUCTIVE — wipes everything. Async because format() can take 5-30 s.
// Returns {ok, mounted, size_bytes, free_bytes, fs_error} once the format
// completes (or fails). 503 if SD is disabled at compile time, 409 if no
// card is detected.
esp_err_t HttpApi::sd_format_handler(httpd_req_t* req) {
#if !CONFIG_CFB_SD_ENABLE
    (void)req;
    return send_json_error(req, "503 Service Unavailable", "SD disabled at build time");
#else
    return dispatch_async(req, "sd_fmt", 4096, /*prio=*/4,
        [](httpd_req_t* areq) {
            const bool ok = sd_store::format();
            const auto s  = sd_store::status();
            char body[256];
            std::snprintf(body, sizeof(body),
                R"({"ok":%s,"mounted":%s,"size_bytes":%llu,)"
                R"("free_bytes":%llu,"fs_error":"%s"})",
                ok ? "true" : "false",
                s.mounted ? "true" : "false",
                static_cast<unsigned long long>(s.size_bytes),
                static_cast<unsigned long long>(s.free_bytes),
                s.fs_error.c_str());
            httpd_resp_set_type(areq, CT_JSON);
            if (!ok) httpd_resp_set_status(areq, "500 Internal Server Error");
            httpd_resp_sendstr(areq, body);
        });
#endif
}

// Strip a leaf filename out of req->uri (whatever follows the last '/').
// Returns empty string if missing, contains a path separator, or starts
// with a dot — guards against traversal into anything but /sdcard/ddb/.
static std::string ddb_filename_from_uri(const char* uri) {
    const char* slash = std::strrchr(uri, '/');
    if (!slash || !*(slash + 1)) return {};
    std::string name = url_decode(std::string_view(slash + 1));
    if (name.find('/')  != std::string::npos
     || name.find('\\') != std::string::npos
     || name.empty() || name.front() == '.') return {};
    return name;
}

// GET /api/sd/ddb/status → {mounted, files: [{name, size_bytes}, ...]}
// Cheap probe so the Library Aircraft-DB pane can populate its picker
// without streaming the actual blob bodies.
esp_err_t HttpApi::sd_ddb_status_handler(httpd_req_t* req) {
    const auto s = sd_store::status();
    std::string out = R"({"mounted":)";
    out.append(s.mounted ? "true" : "false");
    out.append(R"(,"files":[)");
    if (s.mounted) {
        DIR* d = ::opendir(kDdbDir);
        if (d) {
            bool first = true;
            struct dirent* ent;
            while ((ent = ::readdir(d)) != nullptr) {
                if (ent->d_name[0] == '.') continue;
                const std::string full = std::string(kDdbDir) + "/" + ent->d_name;
                struct stat st{};
                if (::stat(full.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) continue;
                if (!first) out.push_back(',');
                first = false;
                out.push_back('{');
                out.append(R"("name":)");
                append_json_string(out, ent->d_name);
                char sz[64];
                std::snprintf(sz, sizeof(sz), R"(,"size_bytes":%llu})",
                              static_cast<unsigned long long>(st.st_size));
                out.append(sz);
            }
            ::closedir(d);
        }
    }
    out.append("]}");
    httpd_resp_set_type(req, CT_JSON);
    return httpd_resp_send(req, out.data(), static_cast<ssize_t>(out.size()));
}

// /api/sd/ddb/<name>:
//   GET    → stream the file (Content-Type application/json).
//   HEAD   → headers only.
//   POST   → stream the request body INTO /sdcard/ddb/<name> (max 8 MB).
//   DELETE → remove the file.
//
// All upload/download paths stream in 4 KB chunks so the ESP32 never
// holds the full ~2 MB blob in RAM — heap stays calm even mid-upload.
esp_err_t HttpApi::sd_ddb_handler(httpd_req_t* req) {
    if (!sd_store::status().mounted) {
        return send_json_error(req, "503 Service Unavailable", "SD not mounted");
    }
    const std::string name = ddb_filename_from_uri(req->uri);
    if (name.empty()) {
        return send_json_error(req, "400 Bad Request", "missing or invalid filename");
    }
    const std::string full = std::string(kDdbDir) + "/" + name;

    if (req->method == HTTP_DELETE) {
        const int rc = std::remove(full.c_str());
        if (rc != 0 && errno != ENOENT) {
            return send_json_error(req, "500 Internal Server Error", "delete failed");
        }
        return send_json_ok(req);
    }

    if (req->method == HTTP_POST) {
        if (req->content_len <= 0) {
            return send_json_error(req, "411 Length Required", "Content-Length required");
        }
        if (req->content_len > kDdbMaxBytes) {
            return send_json_error(req, "413 Payload Too Large", "max 8 MB");
        }
        // Run the streaming write off the httpd worker. The httpd thread
        // has limited stack (default ~4 KB) and is single-threaded across
        // request processing — a synchronous 2 MB recv blocks every other
        // route (status WS pushes, /api/status polls) for the duration.
        // Mirrors the firmware OTA upload path.
        return dispatch_async(req, "ddb_wrk", 8192, /*prio=*/4,
            [full, name, content_len = req->content_len](httpd_req_t* areq) {
                ::mkdir(kDdbDir, 0775);
                const std::string tmp_path = full + ".part";
                FILE* fp = std::fopen(tmp_path.c_str(), "wb");
                if (!fp) {
                    send_json_error(areq, "500 Internal Server Error", "fopen failed");
                    return;
                }
                std::vector<char> buf(4096);
                std::size_t remaining = static_cast<std::size_t>(content_len);
                bool ok = true;
                while (remaining > 0) {
                    const std::size_t want = remaining > buf.size() ? buf.size() : remaining;
                    const int n = httpd_req_recv(areq, buf.data(), want);
                    if (n <= 0) { ok = false; break; }
                    if (std::fwrite(buf.data(), 1, static_cast<std::size_t>(n), fp)
                            != static_cast<std::size_t>(n)) { ok = false; break; }
                    remaining -= static_cast<std::size_t>(n);
                }
                std::fclose(fp);
                if (!ok) {
                    std::remove(tmp_path.c_str());
                    send_json_error(areq, "500 Internal Server Error", "stream/write failed");
                    return;
                }
                std::remove(full.c_str());
                if (std::rename(tmp_path.c_str(), full.c_str()) != 0) {
                    std::remove(tmp_path.c_str());
                    send_json_error(areq, "500 Internal Server Error", "rename failed");
                    return;
                }
                char body[160];
                std::snprintf(body, sizeof(body),
                    R"({"ok":true,"name":"%s","size_bytes":%llu})",
                    name.c_str(),
                    static_cast<unsigned long long>(content_len));
                httpd_resp_set_type(areq, CT_JSON);
                httpd_resp_sendstr(areq, body);
            });
    }

    // GET / HEAD
    // Streaming a 2 MB blob over WiFi at 4 KB/chunk easily takes 5–30 s
    // on a busy iPhone link. Run it off the httpd worker so the page's
    // /ws upgrade (fired immediately after this fetch on radar wireup)
    // doesn't queue behind the body — pilot would otherwise see ~30 s
    // of empty radar before any PFLAA arrived. Mirrors the POST path.
    //
    // The 4 KB chunk buffer MUST live on the heap and the task stack
    // must match the POST path's 8192. Earlier revisions allocated buf
    // on a 6144-byte task stack, which overflowed mid-stream and triggered
    // a hard reset (RTC_SW_CPU_RST) every time a browser loaded the FLARM
    // tab. The reboot cycle then masked itself as a "WS streaming stops"
    // bug — the WS died because the whole bridge died. Verified via
    // serial-log capture 2026-05-03.
    return dispatch_async(req, "ddb_get", 8192, /*prio=*/4,
        [full](httpd_req_t* areq) {
            FILE* fp = std::fopen(full.c_str(), "rb");
            if (!fp) {
                send_json_error(areq, "404 Not Found", "no such DDB file");
                return;
            }
            struct stat st{};
            if (::stat(full.c_str(), &st) == 0) {
                char cl[32];
                std::snprintf(cl, sizeof(cl), "%lld", static_cast<long long>(st.st_size));
                httpd_resp_set_hdr(areq, "Content-Length", cl);
            }
            httpd_resp_set_type(areq, CT_JSON);
            httpd_resp_set_hdr(areq, "Cache-Control", "no-cache");
            std::vector<char> buf(4096);
            while (true) {
                const std::size_t n = std::fread(buf.data(), 1, buf.size(), fp);
                if (n == 0) break;
                if (httpd_resp_send_chunk(areq, buf.data(),
                                          static_cast<ssize_t>(n)) != ESP_OK) {
                    std::fclose(fp);
                    return;
                }
            }
            std::fclose(fp);
            httpd_resp_send_chunk(areq, nullptr, 0);
        });
}

// POST /api/sd/ddb → re-scan the DDB directory, clear the bridge-side
// resolution caches, return the new active filename. Called by the
// portal after upload / delete so a fresh DDB takes effect without a
// bridge reboot. Synchronous and quick (just a directory scan + a
// couple of small map clears) — no need for dispatch_async.
esp_err_t HttpApi::sd_ddb_reload_handler(httpd_req_t* req) {
    if (!sd_store::status().mounted) {
        return send_json_error(req, "503 Service Unavailable", "SD not mounted");
    }
    const std::string active = ws_server::ddb_lookup_reload();
    std::string body = R"({"ok":true,"active":)";
    if (active.empty()) {
        body.append("null");
    } else {
        // Strip the leading "/sdcard/ddb/" so the portal sees just the
        // filename, matching the contract used by sd_ddb_status_handler.
        const char* prefix = "/sdcard/ddb/";
        std::string_view name(active);
        if (name.size() > std::strlen(prefix) &&
            name.compare(0, std::strlen(prefix), prefix) == 0) {
            name.remove_prefix(std::strlen(prefix));
        }
        body.push_back('"');
        body.append(name);
        body.push_back('"');
    }
    body.push_back('}');
    httpd_resp_set_type(req, CT_JSON);
    return httpd_resp_send(req, body.data(), static_cast<ssize_t>(body.size()));
}

}  // namespace http_api
