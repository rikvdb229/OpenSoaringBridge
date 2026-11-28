#include "ddb_scanner/ddb_scanner.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

namespace ddb_scanner {

namespace {

// Walk back from `pos` to the enclosing '{', then forward to the
// matching '}', and return the [start, end) record bounds. Returns
// false on malformed input (no opening brace found before pos, or
// no balanced closer before end of haystack).
bool find_record_bounds(std::string_view haystack, std::size_t pos,
                        std::size_t& out_start, std::size_t& out_end) {
    if (pos >= haystack.size()) return false;
    std::size_t i = pos;
    while (i > 0 && haystack[i] != '{') --i;
    if (haystack[i] != '{') return false;
    out_start = i;
    int depth = 0;
    for (std::size_t j = i; j < haystack.size(); ++j) {
        if (haystack[j] == '{') ++depth;
        else if (haystack[j] == '}') {
            --depth;
            if (depth == 0) { out_end = j + 1; return true; }
        }
    }
    return false;
}

}  // namespace

std::string find_record_in_buffer(std::string_view haystack,
                                  std::string_view id) {
    if (id.empty()) return {};
    // Try both common DDB id-key spellings: OGN uses "device_id",
    // some FlarmNet exports use just "id".
    std::string n_dev = "\"device_id\":\"";
    n_dev.append(id);
    n_dev.push_back('"');
    std::string n_short = "\"id\":\"";
    n_short.append(id);
    n_short.push_back('"');
    const auto p1 = haystack.find(n_dev);
    const auto p2 = haystack.find(n_short);
    const auto p  = std::min(p1, p2);
    if (p == std::string_view::npos) return {};
    std::size_t s = 0, e = 0;
    if (!find_record_bounds(haystack, p, s, e)) return {};
    return std::string(haystack.substr(s, e - s));
}

std::string extract_string_field(std::string_view rec, std::string_view key) {
    std::string needle = "\"";
    needle.append(key);
    needle.append("\":\"");
    const auto pos = rec.find(needle);
    if (pos == std::string_view::npos) return {};
    const std::size_t start = pos + needle.size();
    const auto end = rec.find('"', start);
    if (end == std::string_view::npos) return {};
    return std::string(rec.substr(start, end - start));
}

std::string scan_file_for_id(const std::string& path, std::string_view id) {
    if (path.empty() || id.empty()) return {};
    FILE* fp = std::fopen(path.c_str(), "rb");
    if (!fp) return {};

    std::string n_dev = "\"device_id\":\"";
    n_dev.append(id);
    n_dev.push_back('"');
    std::string n_short = "\"id\":\"";
    n_short.append(id);
    n_short.push_back('"');

    constexpr std::size_t kReadBufBytes = 4096;
    constexpr std::size_t kOverlap      = 64;
    std::string window;
    window.reserve(kReadBufBytes + kOverlap);
    std::vector<char> buf(kReadBufBytes);
    std::size_t file_off = 0;
    std::size_t hit_off  = std::string::npos;

    while (true) {
        const std::size_t got = std::fread(buf.data(), 1, buf.size(), fp);
        if (got == 0) break;
        window.append(buf.data(), got);
        const auto p1 = window.find(n_dev);
        const auto p2 = window.find(n_short);
        const auto p  = std::min(p1, p2);
        if (p != std::string::npos) {
            hit_off = file_off + p;
            break;
        }
        if (window.size() > kOverlap) {
            const std::size_t drop = window.size() - kOverlap;
            file_off += drop;
            window.erase(0, drop);
        }
    }

    if (hit_off == std::string::npos) {
        std::fclose(fp);
        return {};
    }

    // Slurp a chunk around the hit so we can find the {...} bounds.
    constexpr long kCtxBefore = 2048;
    constexpr long kCtxAfter  = 4096;
    const long start = hit_off >= static_cast<std::size_t>(kCtxBefore)
                           ? static_cast<long>(hit_off) - kCtxBefore
                           : 0;
    if (std::fseek(fp, start, SEEK_SET) != 0) { std::fclose(fp); return {}; }
    std::string ctx;
    ctx.resize(kCtxBefore + kCtxAfter);
    const std::size_t ctx_got = std::fread(ctx.data(), 1, ctx.size(), fp);
    std::fclose(fp);
    if (ctx_got == 0) return {};
    ctx.resize(ctx_got);

    const std::size_t ctx_hit = hit_off - static_cast<std::size_t>(start);
    std::size_t s = 0, e = 0;
    if (!find_record_bounds(ctx, ctx_hit, s, e)) return {};
    return ctx.substr(s, e - s);
}

void append_json_string(std::string& out, std::string_view s) {
    out.push_back('"');
    for (char c : s) {
        switch (c) {
            case '"':  out.append("\\\""); break;
            case '\\': out.append("\\\\"); break;
            case '\n': out.append("\\n");  break;
            case '\r': out.append("\\r");  break;
            case '\t': out.append("\\t");  break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    char esc[8];
                    std::snprintf(esc, sizeof(esc), "\\u%04x", c);
                    out.append(esc);
                } else {
                    out.push_back(c);
                }
        }
    }
    out.push_back('"');
}

}  // namespace ddb_scanner
