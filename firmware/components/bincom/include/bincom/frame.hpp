#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "bincom/constants.hpp"

namespace bincom {

using bytes = std::vector<std::uint8_t>;

bytes escape(std::span<const std::uint8_t> data);
bytes unescape(std::span<const std::uint8_t> data);

// Build a complete escaped frame ready to send on the wire:
//   START_FRAME byte, then escape(header + payload)
bytes build_frame(std::uint8_t msg_type,
                  std::span<const std::uint8_t> payload,
                  std::uint16_t seq);

struct ParsedFrame {
    std::uint8_t msg_type;
    std::uint16_t seq;
    bytes payload;
};

// Parse an UNESCAPED frame (header + payload, no start byte).
// Returns std::nullopt on any validation failure (too short, length mismatch, CRC mismatch).
std::optional<ParsedFrame> parse_frame(std::span<const std::uint8_t> data);

}  // namespace bincom
