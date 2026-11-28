#include "nmea/checksum.hpp"

namespace nmea {

namespace {

int hex_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

}  // namespace

std::uint8_t checksum(std::string_view body) {
    std::uint8_t c = 0;
    for (char ch : body) {
        c = static_cast<std::uint8_t>(c ^ static_cast<std::uint8_t>(ch));
    }
    return c;
}

bool verify(std::string_view sentence) {
    // Strip trailing \r and \n.
    while (!sentence.empty() && (sentence.back() == '\r' || sentence.back() == '\n')) {
        sentence.remove_suffix(1);
    }
    if (sentence.size() < 4 || sentence.front() != '$') return false;  // "$*XX" is the shortest possible shape
    const auto star = sentence.rfind('*');
    if (star == std::string_view::npos) return false;
    if (star + 3 != sentence.size()) return false;  // need exactly two hex digits after '*'

    const int hi = hex_value(sentence[star + 1]);
    const int lo = hex_value(sentence[star + 2]);
    if (hi < 0 || lo < 0) return false;
    const std::uint8_t declared = static_cast<std::uint8_t>((hi << 4) | lo);

    const auto body = sentence.substr(1, star - 1);
    return checksum(body) == declared;
}

}  // namespace nmea
