"""Serial transport layer for FLARM communication.

Handles both NMEA text mode and binary frame mode over a serial port.
"""

import struct
import time
import serial
from . import bincom


class FlarmTransport:
    """Serial transport for FLARM devices."""

    def __init__(self, port: str, baudrate: int = 19200, timeout: float = 2.0):
        self.port = port
        self.baudrate = baudrate
        self.timeout = timeout
        self._serial: serial.Serial | None = None
        self._seq = 0

    def open(self) -> None:
        self._serial = serial.Serial(
            port=self.port,
            baudrate=self.baudrate,
            bytesize=serial.EIGHTBITS,
            parity=serial.PARITY_NONE,
            stopbits=serial.STOPBITS_ONE,
            timeout=self.timeout,
        )
        self._seq = 0

    def close(self) -> None:
        if self._serial and self._serial.is_open:
            self._serial.close()
        self._serial = None

    @property
    def serial(self) -> serial.Serial:
        if self._serial is None or not self._serial.is_open:
            raise RuntimeError("Serial port not open")
        return self._serial

    def next_seq(self) -> int:
        self._seq += 1
        return self._seq

    # --- NMEA text mode ---

    def send_nmea(self, sentence: str) -> None:
        """Send an NMEA sentence (without checksum). Adds checksum and CRLF."""
        # Strip leading $ if present for checksum calculation
        body = sentence.lstrip("$")
        checksum = 0
        for c in body:
            checksum ^= ord(c)
        line = f"${body}*{checksum:02X}\r\n"
        self.serial.write(line.encode("ascii"))

    def read_nmea(self, timeout: float | None = None) -> str | None:
        """Read one NMEA sentence. Returns the line (stripped) or None on timeout."""
        old_timeout = self.serial.timeout
        if timeout is not None:
            self.serial.timeout = timeout
        try:
            line = self.serial.readline()
            if not line:
                return None
            return line.decode("ascii", errors="replace").strip()
        finally:
            self.serial.timeout = old_timeout

    def flush_input(self) -> None:
        """Discard any buffered input data."""
        self.serial.reset_input_buffer()

    # --- Binary frame mode ---

    def send_frame(self, msg_type: int, payload: bytes = b"") -> int:
        """Build and send a binary frame. Returns the sequence number used."""
        seq = self.next_seq()
        frame = bincom.build_frame(msg_type, payload, seq)
        self.serial.write(frame)
        return seq

    def recv_frame(self, timeout: float | None = None) -> tuple[int, bytes, int] | None:
        """Receive and parse one binary frame.

        Strategy: wait for start byte, then read bytes one at a time,
        unescaping on the fly. First read the 8-byte header to get the
        length field, then read remaining payload bytes.

        Returns (msg_type, payload, seq) or None on timeout/error.
        """
        old_timeout = self.serial.timeout
        effective_timeout = timeout if timeout is not None else self.timeout
        self.serial.timeout = effective_timeout

        try:
            # Wait for start byte
            deadline = time.monotonic() + effective_timeout
            while time.monotonic() < deadline:
                b = self.serial.read(1)
                if not b:
                    return None
                if b[0] == bincom.START_FRAME:
                    break
            else:
                return None

            # Read escaped bytes and unescape on the fly
            unescaped = bytearray()
            while time.monotonic() < deadline:
                b = self.serial.read(1)
                if not b:
                    return None
                if b[0] == bincom.START_FRAME:
                    # Unexpected start of next frame
                    break
                if b[0] == bincom.ESCAPE:
                    b2 = self.serial.read(1)
                    if not b2:
                        return None
                    if b2[0] == bincom.ESC_ESC:
                        unescaped.append(bincom.ESCAPE)
                    elif b2[0] == bincom.ESC_START:
                        unescaped.append(bincom.START_FRAME)
                    else:
                        unescaped.append(b[0])
                        unescaped.append(b2[0])
                else:
                    unescaped.append(b[0])

                # Once we have the header, check if we've read enough
                if len(unescaped) >= bincom.HEADER_SIZE:
                    frame_length = struct.unpack_from("<H", unescaped, 0)[0]
                    if len(unescaped) >= frame_length:
                        break

            return bincom.parse_frame(bytes(unescaped))

        finally:
            self.serial.timeout = old_timeout

    def wait_for_ack(self, expected_seq: int, timeout: float | None = None) -> bool:
        """Wait for an ACK frame with the expected sequence number.

        The FLARM ACK echoes our sequence number in the payload (2 bytes LE),
        while the header seq is the FLARM's own counter.
        """
        result = self.recv_frame(timeout)
        if result is None:
            return False
        msg_type, payload, _seq = result
        if msg_type != bincom.MSG_ACK:
            return False
        if len(payload) >= 2:
            acked_seq = struct.unpack_from("<H", payload, 0)[0]
            return acked_seq == expected_seq
        return True  # ACK without payload — accept it

    def recv_ack_or_nack(self, timeout: float | None = None) -> tuple[int, bytes, int] | None:
        """Wait for an ACK or NACK response. Returns the parsed frame or None."""
        result = self.recv_frame(timeout)
        if result is None:
            return None
        msg_type, payload, seq = result
        if msg_type in (bincom.MSG_ACK, bincom.MSG_NACK):
            return result
        return None
