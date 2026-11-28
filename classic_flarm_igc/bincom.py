"""FLARM Binary Communication Protocol (bincom) - frame builder/parser.

Based on XCSoar src/Device/Driver/FLARM/BinaryProtocol.hpp and
Cumulus cumulus/flarmbincom.h / flarmbincom.cpp.

Frame format (8-byte header + optional payload):
  [0x73] [len_lo len_hi] [version] [seq_lo seq_hi] [type] [crc_lo crc_hi] [payload...]

Escape sequences (applied to everything after the start byte):
  0x78 0x55 -> 0x78 (ESCAPE)
  0x78 0x31 -> 0x73 (START_FRAME)
"""

import struct

# Protocol constants
START_FRAME = 0x73
ESCAPE = 0x78
ESC_ESC = 0x55    # escaped form of ESCAPE
ESC_START = 0x31  # escaped form of START_FRAME
VERSION = 0x01
HEADER_SIZE = 8

# Message types
MSG_PING = 0x01
MSG_SETBAUDRATE = 0x02
MSG_FLASHUPLOAD = 0x10
MSG_EXIT = 0x12
MSG_SELECTRECORD = 0x20
MSG_GETRECORDINFO = 0x21
MSG_GETIGCDATA = 0x22
MSG_ACK = 0xA0
MSG_NACK = 0xB7

# Baud rate keys for MSG_SETBAUDRATE
BAUD_4800 = 0x00
BAUD_9600 = 0x01
BAUD_19200 = 0x02
BAUD_38400 = 0x04
BAUD_57600 = 0x05

# IGC data EOF marker
IGC_EOF = 0x1A

MSG_NAMES = {
    MSG_PING: "PING",
    MSG_SETBAUDRATE: "SETBAUDRATE",
    MSG_FLASHUPLOAD: "FLASHUPLOAD",
    MSG_EXIT: "EXIT",
    MSG_SELECTRECORD: "SELECTRECORD",
    MSG_GETRECORDINFO: "GETRECORDINFO",
    MSG_GETIGCDATA: "GETIGCDATA",
    MSG_ACK: "ACK",
    MSG_NACK: "NACK",
}


def crc16_ccitt(data: bytes, crc: int = 0x0000) -> int:
    """CRC-16-CCITT (polynomial 0x1021) used by FLARM bincom.

    Matches XCSoar's UpdateCRC16CCITT and Cumulus FlarmCrc.
    """
    for byte in data:
        crc ^= byte << 8
        for _ in range(8):
            if crc & 0x8000:
                crc = (crc << 1) ^ 0x1021
            else:
                crc = crc << 1
            crc &= 0xFFFF
    return crc


def escape_bytes(data: bytes) -> bytes:
    """Apply byte-stuffing to data (everything after the start byte)."""
    result = bytearray()
    for b in data:
        if b == ESCAPE:
            result.append(ESCAPE)
            result.append(ESC_ESC)
        elif b == START_FRAME:
            result.append(ESCAPE)
            result.append(ESC_START)
        else:
            result.append(b)
    return bytes(result)


def unescape_bytes(data: bytes) -> bytes:
    """Remove byte-stuffing from received data."""
    result = bytearray()
    i = 0
    while i < len(data):
        if data[i] == ESCAPE and i + 1 < len(data):
            next_byte = data[i + 1]
            if next_byte == ESC_ESC:
                result.append(ESCAPE)
            elif next_byte == ESC_START:
                result.append(START_FRAME)
            else:
                result.append(data[i])
                result.append(next_byte)
            i += 2
        else:
            result.append(data[i])
            i += 1
    return bytes(result)


def build_frame(msg_type: int, payload: bytes = b"", seq: int = 0) -> bytes:
    """Build a complete escaped binary frame ready to send.

    Returns: start_byte + escaped(header + payload)
    """
    length = HEADER_SIZE + len(payload)
    # Pack header without CRC first (6 bytes for CRC calculation)
    header_no_crc = struct.pack("<HBH B", length, VERSION, seq, msg_type)
    # Calculate CRC over header (first 6 bytes) + payload
    crc = crc16_ccitt(header_no_crc + payload)
    # Full header with CRC
    header = header_no_crc + struct.pack("<H", crc)
    # Escape everything after start byte
    frame_body = header + payload
    return bytes([START_FRAME]) + escape_bytes(frame_body)


def parse_frame(data: bytes) -> tuple[int, bytes, int] | None:
    """Parse an unescaped frame (without start byte) into (msg_type, payload, seq).

    Args:
        data: Unescaped frame data (header + payload, no start byte)

    Returns:
        (msg_type, payload, seq) or None if invalid
    """
    if len(data) < HEADER_SIZE:
        return None

    length, version, seq, msg_type, crc_received = struct.unpack("<HBHBH", data[:HEADER_SIZE])

    payload = data[HEADER_SIZE:]

    # Verify length
    if length != HEADER_SIZE + len(payload):
        return None

    # Verify CRC (over first 6 bytes of header + payload)
    crc_computed = crc16_ccitt(data[:6] + payload)
    if crc_computed != crc_received:
        return None

    return (msg_type, payload, seq)
