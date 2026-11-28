#include "telemetry/task.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>

namespace telemetry {

// JSON tokenizer here is a copy of the one in pilot.cpp; both files keep it
// internal to avoid coupling. If a third user appears we lift it into a
// shared header — for two it's still cheaper to duplicate than to add a
// new compilation unit.
namespace {

struct Cursor {
    const char* p;
    const char* end;
    std::size_t line = 1;

    bool eof() const { return p >= end; }
    char peek() const { return *p; }
    void advance() {
        if (*p == '\n') ++line;
        ++p;
    }
};

void skip_ws(Cursor& c) {
    while (!c.eof()) {
        char ch = c.peek();
        if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') c.advance();
        else break;
    }
}

bool consume(Cursor& c, char want) {
    if (c.eof() || c.peek() != want) return false;
    c.advance();
    return true;
}

bool parse_string(Cursor& c, std::string* out, std::string* reason) {
    if (!consume(c, '"')) { *reason = "expected_string"; return false; }
    out->clear();
    while (!c.eof()) {
        char ch = c.peek();
        if (ch == '"') { c.advance(); return true; }
        if (ch == '\\') {
            c.advance();
            if (c.eof()) { *reason = "unterminated_escape"; return false; }
            char esc = c.peek();
            c.advance();
            switch (esc) {
                case '"':  out->push_back('"');  break;
                case '\\': out->push_back('\\'); break;
                case '/':  out->push_back('/');  break;
                case 'n':  out->push_back('\n'); break;
                case 'r':  out->push_back('\r'); break;
                case 't':  out->push_back('\t'); break;
                case 'b':  out->push_back('\b'); break;
                case 'f':  out->push_back('\f'); break;
                case 'u': {
                    if (c.end - c.p < 4) { *reason = "bad_unicode_escape"; return false; }
                    unsigned int cp = 0;
                    for (int i = 0; i < 4; ++i) {
                        const char h = c.p[i];
                        unsigned int d;
                        if      (h >= '0' && h <= '9') d = static_cast<unsigned int>(h - '0');
                        else if (h >= 'a' && h <= 'f') d = static_cast<unsigned int>(10 + (h - 'a'));
                        else if (h >= 'A' && h <= 'F') d = static_cast<unsigned int>(10 + (h - 'A'));
                        else { *reason = "bad_unicode_escape"; return false; }
                        cp = (cp << 4) | d;
                    }
                    for (int i = 0; i < 4; ++i) c.advance();
                    if (cp < 0x80) {
                        out->push_back(static_cast<char>(cp));
                    } else if (cp < 0x800) {
                        out->push_back(static_cast<char>(0xC0 | (cp >> 6)));
                        out->push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                    } else {
                        out->push_back(static_cast<char>(0xE0 | (cp >> 12)));
                        out->push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                        out->push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                    }
                    break;
                }
                default: *reason = "bad_escape"; return false;
            }
        } else if (static_cast<unsigned char>(ch) < 0x20) {
            *reason = "control_in_string";
            return false;
        } else {
            out->push_back(ch);
            c.advance();
        }
    }
    *reason = "unterminated_string";
    return false;
}

bool skip_value(Cursor& c, std::string* reason) {
    skip_ws(c);
    if (c.eof()) { *reason = "unexpected_eof"; return false; }
    const char ch = c.peek();
    if (ch == '"') { std::string dummy; return parse_string(c, &dummy, reason); }
    if (ch == '{') {
        c.advance();
        skip_ws(c);
        if (consume(c, '}')) return true;
        while (true) {
            skip_ws(c);
            std::string key;
            if (!parse_string(c, &key, reason)) return false;
            skip_ws(c);
            if (!consume(c, ':')) { *reason = "expected_colon"; return false; }
            if (!skip_value(c, reason)) return false;
            skip_ws(c);
            if (consume(c, ',')) continue;
            if (consume(c, '}')) return true;
            *reason = "expected_comma_or_brace";
            return false;
        }
    }
    if (ch == '[') {
        c.advance();
        skip_ws(c);
        if (consume(c, ']')) return true;
        while (true) {
            if (!skip_value(c, reason)) return false;
            skip_ws(c);
            if (consume(c, ',')) continue;
            if (consume(c, ']')) return true;
            *reason = "expected_comma_or_bracket";
            return false;
        }
    }
    while (!c.eof()) {
        const char x = c.peek();
        if (x == ',' || x == '}' || x == ']' ||
            x == ' ' || x == '\t' || x == '\r' || x == '\n') break;
        c.advance();
    }
    return true;
}

// Consume a JSON number token at the cursor and parse it as int64. Returns
// false (without advancing) when the next non-ws byte isn't a number-ish
// character. Tolerates trailing junk inside the consumed range — strtoll
// stops at the first non-digit, and we already skipped to the delimiter,
// so the cursor is positioned correctly for the caller's next consume().
bool parse_int_token(Cursor& c, std::int64_t& out) {
    skip_ws(c);
    if (c.eof()) return false;
    const char first = c.peek();
    if (first != '-' && first != '+' && (first < '0' || first > '9')) return false;
    const char* start = c.p;
    while (!c.eof()) {
        char ch = c.peek();
        if (ch == ',' || ch == '}' || ch == ']' ||
            ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r') break;
        c.advance();
    }
    char buf[32];
    const std::size_t n = std::min(static_cast<std::size_t>(c.p - start),
                                   sizeof(buf) - 1);
    std::memcpy(buf, start, n);
    buf[n] = '\0';
    char* endp = nullptr;
    const long long v = std::strtoll(buf, &endp, 10);
    if (endp == buf) return false;  // not a number after all
    out = static_cast<std::int64_t>(v);
    return true;
}

// Parse a `["WP1","WP2",...]` array into `out`. Validates non-empty strings
// and the per-task length cap. Sets `reason` and returns false on any
// schema or syntax issue.
bool parse_waypoint_array(Cursor& c, std::vector<std::string>& out,
                          std::string& reason) {
    skip_ws(c);
    if (c.eof() || c.peek() != '[') { reason = "expected_waypoints_array"; return false; }
    c.advance();
    skip_ws(c);
    if (consume(c, ']')) return true;
    while (true) {
        skip_ws(c);
        if (c.eof() || c.peek() != '"') { reason = "expected_string"; return false; }
        std::string wp;
        if (!parse_string(c, &wp, &reason)) return false;
        if (wp.empty()) { reason = "empty_waypoint"; return false; }
        out.push_back(std::move(wp));
        if (out.size() > kMaxWaypointsPerTask) {
            reason = "too_many_waypoints";
            return false;
        }
        skip_ws(c);
        if (consume(c, ',')) continue;
        if (consume(c, ']')) return true;
        reason = "expected_comma_or_bracket";
        return false;
    }
}

// Parse one `{"name":"...","waypoints":[...]}` object. Returns false with
// a reason on schema/syntax failure; on success, fills `out`.
bool parse_one_task_object(Cursor& c, Task& out, std::string& reason) {
    skip_ws(c);
    if (c.eof() || c.peek() != '{') { reason = "expected_object"; return false; }
    c.advance();

    bool found_name = false;
    bool found_wps  = false;
    skip_ws(c);
    if (!consume(c, '}')) {
        while (true) {
            skip_ws(c);
            std::string key;
            if (!parse_string(c, &key, &reason)) return false;
            skip_ws(c);
            if (!consume(c, ':')) { reason = "expected_colon"; return false; }
            skip_ws(c);
            if (key == "name" && !c.eof() && c.peek() == '"') {
                if (!parse_string(c, &out.name, &reason)) return false;
                found_name = true;
            } else if (key == "waypoints" && !c.eof() && c.peek() == '[') {
                if (!parse_waypoint_array(c, out.waypoints, reason)) return false;
                found_wps = true;
            } else if (key == "last_used_us") {
                std::int64_t v = 0;
                if (parse_int_token(c, v)) {
                    out.last_used_us = v;
                } else {
                    // Malformed — keep default 0, consume the value to recover.
                    if (!skip_value(c, &reason)) return false;
                }
            } else {
                if (!skip_value(c, &reason)) return false;
            }
            skip_ws(c);
            if (consume(c, ',')) continue;
            if (consume(c, '}')) break;
            reason = "expected_comma_or_brace";
            return false;
        }
    }

    if (!found_name)        { reason = "missing_name";       return false; }
    if (out.name.empty())   { reason = "empty_name";         return false; }
    if (!found_wps)         { reason = "missing_waypoints";  return false; }
    if (out.waypoints.size() < 2) { reason = "empty_waypoints"; return false; }
    return true;
}

}  // namespace

TasksParseOutcome parse_tasks_json(std::string_view text) {
    if (text.empty()) {
        return TasksParseOutcome::failure({0, "empty_input"});
    }

    Cursor c{text.data(), text.data() + text.size(), 1};
    skip_ws(c);

    if (c.eof() || c.peek() != '[') {
        return TasksParseOutcome::failure({c.line, "expected_array"});
    }
    c.advance();
    skip_ws(c);

    std::vector<Task>       out;
    std::set<std::string>   seen;

    if (consume(c, ']')) {
        return TasksParseOutcome::success(std::move(out));
    }

    while (true) {
        Task        t;
        std::string reason;
        if (!parse_one_task_object(c, t, reason)) {
            return TasksParseOutcome::failure({c.line, reason});
        }
        if (!seen.insert(t.name).second) {
            return TasksParseOutcome::failure({c.line, "duplicate_name"});
        }
        out.push_back(std::move(t));
        if (out.size() > kMaxTasks) {
            return TasksParseOutcome::failure({c.line, "too_many"});
        }

        skip_ws(c);
        if (consume(c, ',')) continue;
        if (consume(c, ']')) break;
        return TasksParseOutcome::failure({c.line, "expected_comma_or_bracket"});
    }

    skip_ws(c);
    if (!c.eof()) {
        return TasksParseOutcome::failure({c.line, "trailing_garbage"});
    }
    return TasksParseOutcome::success(std::move(out));
}

bool parse_task_object(std::string_view text, Task& out) {
    if (text.empty()) return false;
    Cursor c{text.data(), text.data() + text.size(), 1};
    std::string reason;
    out = Task{};
    return parse_one_task_object(c, out, reason);
}

namespace {

void append_json_string(std::string& out, const std::string& s) {
    out.push_back('"');
    for (char ch : s) {
        switch (ch) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            case '\b': out += "\\b";  break;
            case '\f': out += "\\f";  break;
            default:
                if (static_cast<unsigned char>(ch) < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof buf, "\\u%04x",
                                  static_cast<unsigned int>(static_cast<unsigned char>(ch)));
                    out += buf;
                } else {
                    out.push_back(ch);
                }
        }
    }
    out.push_back('"');
}

void append_task_object(std::string& out, const Task& t) {
    out += R"({"name":)";
    append_json_string(out, t.name);
    out += R"(,"waypoints":[)";
    bool first = true;
    for (const auto& wp : t.waypoints) {
        if (!first) out.push_back(',');
        first = false;
        append_json_string(out, wp);
    }
    out.push_back(']');
    if (t.last_used_us > 0) {
        // Skip the field for entries that have never been used so v1-flat
        // tasks round-trip identically and disk size stays smallest.
        char buf[40];
        std::snprintf(buf, sizeof(buf), R"(,"last_used_us":%lld)",
                      static_cast<long long>(t.last_used_us));
        out += buf;
    }
    out.push_back('}');
}

}  // namespace

std::string serialize_tasks_json(const std::vector<Task>& tasks) {
    std::string out;
    out.reserve(2 + tasks.size() * 64);
    out.push_back('[');
    bool first = true;
    for (const auto& t : tasks) {
        if (!first) out.push_back(',');
        first = false;
        append_task_object(out, t);
    }
    out.push_back(']');
    return out;
}

std::string serialize_task_object(const Task& task) {
    std::string out;
    out.reserve(64);
    append_task_object(out, task);
    return out;
}

}  // namespace telemetry
