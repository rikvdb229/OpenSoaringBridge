#pragma once

#include <cstddef>
#include <cstdint>

namespace bincom {

inline constexpr std::uint8_t START_FRAME = 0x73;
inline constexpr std::uint8_t ESCAPE      = 0x78;
inline constexpr std::uint8_t ESC_ESC     = 0x55;
inline constexpr std::uint8_t ESC_START   = 0x31;
inline constexpr std::uint8_t VERSION     = 0x01;
inline constexpr std::size_t  HEADER_SIZE = 8;
inline constexpr std::uint8_t IGC_EOF     = 0x1A;

inline constexpr std::uint8_t MSG_PING          = 0x01;
inline constexpr std::uint8_t MSG_SETBAUDRATE   = 0x02;
inline constexpr std::uint8_t MSG_FLASHUPLOAD   = 0x10;
inline constexpr std::uint8_t MSG_EXIT          = 0x12;
inline constexpr std::uint8_t MSG_SELECTRECORD  = 0x20;
inline constexpr std::uint8_t MSG_GETRECORDINFO = 0x21;
inline constexpr std::uint8_t MSG_GETIGCDATA    = 0x22;
inline constexpr std::uint8_t MSG_ACK           = 0xA0;
inline constexpr std::uint8_t MSG_NACK          = 0xB7;

inline constexpr std::uint8_t BAUD_4800  = 0x00;
inline constexpr std::uint8_t BAUD_9600  = 0x01;
inline constexpr std::uint8_t BAUD_19200 = 0x02;
inline constexpr std::uint8_t BAUD_38400 = 0x04;
inline constexpr std::uint8_t BAUD_57600 = 0x05;

inline constexpr std::uint16_t CRC_POLY = 0x1021;
inline constexpr std::uint16_t CRC_INIT = 0x0000;

}  // namespace bincom
