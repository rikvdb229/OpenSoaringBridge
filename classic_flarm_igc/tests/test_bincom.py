"""Tests for FLARM bincom binary protocol framing."""

import struct
import pytest
from classic_flarm_igc.bincom import (
    START_FRAME, ESCAPE, ESC_ESC, ESC_START, HEADER_SIZE, VERSION,
    MSG_PING, MSG_ACK, MSG_NACK, MSG_SELECTRECORD, MSG_GETIGCDATA,
    crc16_ccitt, escape_bytes, unescape_bytes, build_frame, parse_frame,
)


class TestCRC16:
    def test_empty(self):
        assert crc16_ccitt(b"") == 0x0000

    def test_known_value(self):
        # CRC-16-CCITT of "123456789" with init=0x0000 = 0x31C3
        result = crc16_ccitt(b"123456789")
        assert result == 0x31C3

    def test_incremental(self):
        """CRC can be computed incrementally."""
        data = b"Hello World"
        full = crc16_ccitt(data)
        partial = crc16_ccitt(data[:5])
        incremental = crc16_ccitt(data[5:], partial)
        assert full == incremental


class TestEscaping:
    def test_no_special_bytes(self):
        data = bytes([0x01, 0x02, 0x03, 0x04])
        assert escape_bytes(data) == data

    def test_escape_start_frame(self):
        data = bytes([START_FRAME])
        escaped = escape_bytes(data)
        assert escaped == bytes([ESCAPE, ESC_START])

    def test_escape_escape_byte(self):
        data = bytes([ESCAPE])
        escaped = escape_bytes(data)
        assert escaped == bytes([ESCAPE, ESC_ESC])

    def test_mixed(self):
        data = bytes([0x01, START_FRAME, 0x02, ESCAPE, 0x03])
        escaped = escape_bytes(data)
        expected = bytes([0x01, ESCAPE, ESC_START, 0x02, ESCAPE, ESC_ESC, 0x03])
        assert escaped == expected

    def test_roundtrip(self):
        """Escaping then unescaping returns original data."""
        data = bytes([START_FRAME, ESCAPE, 0x00, 0xFF, START_FRAME, ESCAPE])
        assert unescape_bytes(escape_bytes(data)) == data

    def test_unescape_no_specials(self):
        data = bytes([0x01, 0x02, 0x03])
        assert unescape_bytes(data) == data

    def test_unescape_start_frame(self):
        data = bytes([ESCAPE, ESC_START])
        assert unescape_bytes(data) == bytes([START_FRAME])

    def test_unescape_escape(self):
        data = bytes([ESCAPE, ESC_ESC])
        assert unescape_bytes(data) == bytes([ESCAPE])


class TestBuildFrame:
    def test_ping_frame_structure(self):
        """PING frame should have start byte + escaped header."""
        frame = build_frame(MSG_PING, b"", seq=1)
        # First byte is always START_FRAME
        assert frame[0] == START_FRAME
        # Rest is escaped header
        assert len(frame) >= 1 + HEADER_SIZE  # at least start + header (may be longer if escaped)

    def test_ping_frame_parseable(self):
        """A built frame should be parseable after removing start byte and unescaping."""
        frame = build_frame(MSG_PING, b"", seq=1)
        assert frame[0] == START_FRAME
        unescaped = unescape_bytes(frame[1:])
        result = parse_frame(unescaped)
        assert result is not None
        msg_type, payload, seq = result
        assert msg_type == MSG_PING
        assert payload == b""
        assert seq == 1

    def test_selectrecord_with_payload(self):
        """SELECTRECORD frame with 1-byte payload."""
        frame = build_frame(MSG_SELECTRECORD, bytes([5]), seq=3)
        unescaped = unescape_bytes(frame[1:])
        result = parse_frame(unescaped)
        assert result is not None
        msg_type, payload, seq = result
        assert msg_type == MSG_SELECTRECORD
        assert payload == bytes([5])
        assert seq == 3

    def test_frame_length_field(self):
        """Length field should equal HEADER_SIZE + payload length."""
        payload = bytes([0x01, 0x02, 0x03])
        frame = build_frame(MSG_GETIGCDATA, payload, seq=10)
        unescaped = unescape_bytes(frame[1:])
        length = struct.unpack_from("<H", unescaped, 0)[0]
        assert length == HEADER_SIZE + len(payload)

    def test_version_field(self):
        """Version field should be 0x01."""
        frame = build_frame(MSG_PING, b"", seq=1)
        unescaped = unescape_bytes(frame[1:])
        version = unescaped[2]
        assert version == VERSION


class TestParseFrame:
    def test_valid_frame(self):
        """Parse a manually constructed valid frame."""
        payload = b"test"
        msg_type = MSG_ACK
        seq = 42
        length = HEADER_SIZE + len(payload)
        header_no_crc = struct.pack("<HBH B", length, VERSION, seq, msg_type)
        crc = crc16_ccitt(header_no_crc + payload)
        header = header_no_crc + struct.pack("<H", crc)
        data = header + payload
        result = parse_frame(data)
        assert result is not None
        r_type, r_payload, r_seq = result
        assert r_type == msg_type
        assert r_payload == payload
        assert r_seq == seq

    def test_too_short(self):
        assert parse_frame(b"\x00\x01\x02") is None

    def test_wrong_crc(self):
        """Frame with wrong CRC should return None."""
        payload = b""
        msg_type = MSG_PING
        seq = 1
        length = HEADER_SIZE
        header_no_crc = struct.pack("<HBH B", length, VERSION, seq, msg_type)
        crc = 0xDEAD  # wrong CRC
        header = header_no_crc + struct.pack("<H", crc)
        result = parse_frame(header)
        assert result is None

    def test_wrong_length(self):
        """Frame with mismatched length field should return None."""
        payload = b"data"
        msg_type = MSG_ACK
        seq = 1
        length = 99  # wrong length
        header_no_crc = struct.pack("<HBH B", length, VERSION, seq, msg_type)
        crc = crc16_ccitt(header_no_crc + payload)
        header = header_no_crc + struct.pack("<H", crc)
        result = parse_frame(header + payload)
        assert result is None

    def test_nack_frame(self):
        """Parse a NACK frame."""
        frame = build_frame(MSG_NACK, b"", seq=5)
        unescaped = unescape_bytes(frame[1:])
        result = parse_frame(unescaped)
        assert result is not None
        msg_type, payload, seq = result
        assert msg_type == MSG_NACK


class TestRoundtrip:
    """Test build_frame -> escape -> unescape -> parse_frame roundtrip."""

    @pytest.mark.parametrize("msg_type,payload,seq", [
        (MSG_PING, b"", 1),
        (MSG_ACK, b"", 100),
        (MSG_SELECTRECORD, bytes([0]), 2),
        (MSG_SELECTRECORD, bytes([255]), 3),
        (MSG_GETIGCDATA, bytes(range(50)), 999),
        # Payload containing special bytes
        (MSG_ACK, bytes([START_FRAME, ESCAPE, 0x00, 0xFF]), 7),
    ])
    def test_roundtrip(self, msg_type, payload, seq):
        frame = build_frame(msg_type, payload, seq)
        assert frame[0] == START_FRAME
        unescaped = unescape_bytes(frame[1:])
        result = parse_frame(unescaped)
        assert result is not None
        r_type, r_payload, r_seq = result
        assert r_type == msg_type
        assert r_payload == payload
        assert r_seq == seq
