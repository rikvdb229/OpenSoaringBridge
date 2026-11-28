#include "telemetry/pilot.hpp"

#include <cstdio>
#include <set>
#include <string>

namespace telemetry {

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
    // Number / true / false / null — consume to terminator.
    while (!c.eof()) {
        const char x = c.peek();
        if (x == ',' || x == '}' || x == ']' ||
            x == ' ' || x == '\t' || x == '\r' || x == '\n') break;
        c.advance();
    }
    return true;
}

}  // namespace

PilotsParseOutcome parse_pilots_json(std::string_view text) {
    if (text.empty()) {
        return PilotsParseOutcome::failure({0, "empty_input"});
    }

    Cursor c{text.data(), text.data() + text.size(), 1};
    skip_ws(c);

    if (c.eof() || c.peek() != '[') {
        return PilotsParseOutcome::failure({c.line, "expected_array"});
    }
    c.advance();
    skip_ws(c);

    std::vector<Pilot>     out;
    std::set<std::string>  seen;

    if (consume(c, ']')) {
        return PilotsParseOutcome::success(std::move(out));
    }

    while (true) {
        skip_ws(c);
        if (c.eof() || c.peek() != '{') {
            return PilotsParseOutcome::failure({c.line, "expected_object"});
        }
        c.advance();

        std::string name;
        bool found_name = false;
        skip_ws(c);
        if (!consume(c, '}')) {
            while (true) {
                skip_ws(c);
                std::string key, reason;
                if (!parse_string(c, &key, &reason)) {
                    return PilotsParseOutcome::failure({c.line, reason});
                }
                skip_ws(c);
                if (!consume(c, ':')) {
                    return PilotsParseOutcome::failure({c.line, "expected_colon"});
                }
                skip_ws(c);
                if (key == "name" && !c.eof() && c.peek() == '"') {
                    std::string r;
                    if (!parse_string(c, &name, &r)) {
                        return PilotsParseOutcome::failure({c.line, r});
                    }
                    found_name = true;
                } else {
                    // Wrong-typed name or unknown field: consume value.
                    std::string r;
                    if (!skip_value(c, &r)) {
                        return PilotsParseOutcome::failure({c.line, r});
                    }
                }
                skip_ws(c);
                if (consume(c, ',')) continue;
                if (consume(c, '}')) break;
                return PilotsParseOutcome::failure({c.line, "expected_comma_or_brace"});
            }
        }

        if (!found_name) {
            return PilotsParseOutcome::failure({c.line, "missing_name"});
        }
        if (name.empty()) {
            return PilotsParseOutcome::failure({c.line, "empty_name"});
        }
        if (!seen.insert(name).second) {
            return PilotsParseOutcome::failure({c.line, "duplicate_name"});
        }
        out.push_back({std::move(name)});
        if (out.size() > kMaxPilots) {
            return PilotsParseOutcome::failure({c.line, "too_many"});
        }

        skip_ws(c);
        if (consume(c, ',')) continue;
        if (consume(c, ']')) break;
        return PilotsParseOutcome::failure({c.line, "expected_comma_or_bracket"});
    }

    skip_ws(c);
    if (!c.eof()) {
        return PilotsParseOutcome::failure({c.line, "trailing_garbage"});
    }

    return PilotsParseOutcome::success(std::move(out));
}

std::string serialize_pilots_json(const std::vector<Pilot>& pilots) {
    std::string out;
    out.reserve(2 + pilots.size() * 16);
    out.push_back('[');
    bool first = true;
    for (const auto& p : pilots) {
        if (!first) out.push_back(',');
        first = false;
        out += R"({"name":")";
        for (char ch : p.name) {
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
        out += R"("})";
    }
    out.push_back(']');
    return out;
}

}  // namespace telemetry
