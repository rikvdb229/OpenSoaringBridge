#pragma once

// The unit's own WiFi password: made once from the hardware random number
// generator and kept for the life of the unit (config_store::unit_password()).
// It replaces the password every unit used to share, `glider123`.
//
// The format is three groups of four characters, e.g. "K7RX-9QMH-4TPA": 12
// characters from a 31-character alphabet, about 59 bits. The alphabet leaves
// out 0/O, 1/I/L, which are easily misread on a printed card. Pure, so the
// host tests can check it.

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace config_store {

inline constexpr std::string_view kUnitPasswordAlphabet = "ABCDEFGHJKMNPQRSTUVWXYZ23456789";
inline constexpr std::size_t      kUnitPasswordChars    = 12;  // without the two dashes
inline constexpr std::size_t      kUnitPasswordRandomBytes = 64;

// Turns random bytes into a password. Rejection sampling keeps every
// character equally likely: a byte is used only when it is below the largest
// multiple of 31 that fits in a byte (248). Returns an empty string when the
// bytes run out first, which needs more than 52 of 64 bytes rejected.
inline std::string format_unit_password(const std::uint8_t* random, std::size_t n) {
    constexpr std::size_t k = kUnitPasswordAlphabet.size();
    constexpr unsigned    limit = static_cast<unsigned>(256 / k * k);
    std::string out;
    std::size_t chars = 0;
    for (std::size_t i = 0; i < n && chars < kUnitPasswordChars; ++i) {
        if (random[i] >= limit) continue;
        if (chars > 0 && chars % 4 == 0) out.push_back('-');
        out.push_back(kUnitPasswordAlphabet[random[i] % k]);
        ++chars;
    }
    return chars == kUnitPasswordChars ? out : std::string{};
}

// True for a string format_unit_password() can produce.
inline bool is_unit_password(std::string_view s) {
    if (s.size() != kUnitPasswordChars + 2) return false;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (i == 4 || i == 9) {
            if (s[i] != '-') return false;
        } else if (kUnitPasswordAlphabet.find(s[i]) == std::string_view::npos) {
            return false;
        }
    }
    return true;
}

}  // namespace config_store
