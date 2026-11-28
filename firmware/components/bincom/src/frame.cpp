#include "bincom/frame.hpp"

#include <cstring>

#include "bincom/crc16.hpp"

namespace bincom {

namespace {

// Little-endian read/write helpers — the wire format is LE regardless of host endianness.
std::uint16_t read_u16_le(const std::uint8_t* p) {
    return static_cast<std::uint16_t>(p[0]) |
           static_cast<std::uint16_t>(static_cast<std::uint16_t>(p[1]) << 8);
}

void write_u16_le(std::uint8_t* p, std::uint16_t v) {
    p[0] = static_cast<std::uint8_t>(v & 0xFF);
    p[1] = static_cast<std::uint8_t>((v >> 8) & 0xFF);
}

}  // namespace

bytes escape(std::span<const std::uint8_t> data) {
    bytes out;
    out.reserve(data.size());
    for (std::uint8_t b : data) {
        if (b == ESCAPE) {
            out.push_back(ESCAPE);
            out.push_back(ESC_ESC);
        } else if (b == START_FRAME) {
            out.push_back(ESCAPE);
            out.push_back(ESC_START);
        } else {
            out.push_back(b);
        }
    }
    return out;
}

bytes unescape(std::span<const std::uint8_t> data) {
    bytes out;
    out.reserve(data.size());
    std::size_t i = 0;
    while (i < data.size()) {
        if (data[i] == ESCAPE && i + 1 < data.size()) {
            std::uint8_t next = data[i + 1];
            if (next == ESC_ESC) {
                out.push_back(ESCAPE);
            } else if (next == ESC_START) {
                out.push_back(START_FRAME);
            } else {
                // Edge case (matches classic_flarm_igc/bincom.py:100-102):
                // escape byte followed by an unrecognized byte — emit both verbatim.
                out.push_back(data[i]);
                out.push_back(next);
            }
            i += 2;
        } else {
            out.push_back(data[i]);
            i += 1;
        }
    }
    return out;
}

bytes build_frame(std::uint8_t msg_type,
                  std::span<const std::uint8_t> payload,
                  std::uint16_t seq) {
    const std::uint16_t length = static_cast<std::uint16_t>(HEADER_SIZE + payload.size());

    // Build the 6-byte "header without CRC" used for CRC computation.
    std::uint8_t header_no_crc[6];
    write_u16_le(&header_no_crc[0], length);
    header_no_crc[2] = VERSION;
    write_u16_le(&header_no_crc[3], seq);
    header_no_crc[5] = msg_type;

    // CRC over header[0:6] + payload.
    bytes crc_input;
    crc_input.reserve(6 + payload.size());
    crc_input.insert(crc_input.end(), std::begin(header_no_crc), std::end(header_no_crc));
    crc_input.insert(crc_input.end(), payload.begin(), payload.end());
    const std::uint16_t crc = crc16_ccitt(crc_input);

    // Assemble full header + payload (unescaped).
    bytes frame_body;
    frame_body.reserve(HEADER_SIZE + payload.size());
    frame_body.insert(frame_body.end(), std::begin(header_no_crc), std::end(header_no_crc));
    std::uint8_t crc_bytes[2];
    write_u16_le(crc_bytes, crc);
    frame_body.push_back(crc_bytes[0]);
    frame_body.push_back(crc_bytes[1]);
    frame_body.insert(frame_body.end(), payload.begin(), payload.end());

    // Wire format: START_FRAME + escape(frame_body).
    bytes wire;
    wire.reserve(1 + frame_body.size());
    wire.push_back(START_FRAME);
    const bytes escaped = escape(frame_body);
    wire.insert(wire.end(), escaped.begin(), escaped.end());
    return wire;
}

std::optional<ParsedFrame> parse_frame(std::span<const std::uint8_t> data) {
    if (data.size() < HEADER_SIZE) {
        return std::nullopt;
    }

    const std::uint16_t length    = read_u16_le(&data[0]);
    const std::uint8_t  version   = data[2];
    const std::uint16_t seq       = read_u16_le(&data[3]);
    const std::uint8_t  msg_type  = data[5];
    const std::uint16_t crc_recv  = read_u16_le(&data[6]);
    (void)version;  // version byte is consumed for framing; we do not enforce a specific value here

    const auto payload_view = data.subspan(HEADER_SIZE);

    if (length != HEADER_SIZE + payload_view.size()) {
        return std::nullopt;
    }

    // CRC is computed over first 6 bytes of header + payload.
    bytes crc_input;
    crc_input.reserve(6 + payload_view.size());
    crc_input.insert(crc_input.end(), data.begin(), data.begin() + 6);
    crc_input.insert(crc_input.end(), payload_view.begin(), payload_view.end());
    const std::uint16_t crc_computed = crc16_ccitt(crc_input);
    if (crc_computed != crc_recv) {
        return std::nullopt;
    }

    ParsedFrame out;
    out.msg_type = msg_type;
    out.seq      = seq;
    out.payload.assign(payload_view.begin(), payload_view.end());
    return out;
}

}  // namespace bincom
