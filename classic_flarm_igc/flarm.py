"""High-level FLARM operations: binary mode, flight listing, IGC download.

Implements the bincom protocol sequence for Classic FLARM devices:
1. $PFLAX to enter binary mode
2. PING with retry (Classic FLARM ignores first ping)
3. SELECTRECORD / GETRECORDINFO to list flights
4. SELECTRECORD / GETIGCDATA to download IGC data
5. EXIT to return to NMEA mode
"""

import logging
from dataclasses import dataclass

from . import bincom
from .transport import FlarmTransport

log = logging.getLogger(__name__)

PING_TIMEOUT = 2.0        # Classic FLARM ignores first ping
PING_RETRIES = 5           # Max ping attempts
FRAME_TIMEOUT = 10.0       # Timeout for data frames
PFLAX_TIMEOUT = 3.0        # Timeout waiting for $PFLAX,A response


@dataclass
class FlightInfo:
    """Metadata for one recorded flight."""
    index: int
    date: str       # e.g. "2024-03-15"
    start_time: str # e.g. "10:23:45"
    duration: str   # e.g. "02:15:30"
    raw: str = ""   # raw info string from FLARM


class FlarmDevice:
    """High-level interface to a FLARM device via serial."""

    def __init__(self, transport: FlarmTransport):
        self.transport = transport
        self._in_binary_mode = False

    def enter_binary_mode(self) -> bool:
        """Switch FLARM from NMEA text mode to binary mode.

        Sends $PFLAX, waits for acknowledgment, then pings with retry
        (Classic FLARM ignores the first ping).
        """
        log.info("Switching to binary mode ($PFLAX)")
        self.transport.flush_input()
        self.transport.send_nmea("PFLAX")

        # Wait for $PFLAX,A*2E response
        deadline_end = PFLAX_TIMEOUT
        response = self.transport.read_nmea(timeout=deadline_end)
        if response and "PFLAX,A" in response and "ERROR" not in response:
            log.info("PFLAX acknowledged: %s", response)
        else:
            log.warning("PFLAX response: %s (trying binary ping anyway)", response)

        # Binary ping with retry — Classic FLARM ignores first ping
        for attempt in range(1, PING_RETRIES + 1):
            log.debug("Binary ping attempt %d/%d", attempt, PING_RETRIES)
            seq = self.transport.send_frame(bincom.MSG_PING)
            if self.transport.wait_for_ack(seq, timeout=PING_TIMEOUT):
                log.info("Binary ping ACK received (attempt %d)", attempt)
                self._in_binary_mode = True
                return True
            log.debug("No ACK for ping attempt %d", attempt)

        log.error("Failed to enter binary mode after %d ping attempts", PING_RETRIES)
        return False

    def exit_binary_mode(self) -> None:
        """Send EXIT to return FLARM to NMEA text mode."""
        if self._in_binary_mode:
            log.info("Sending EXIT to return to NMEA mode")
            self.transport.send_frame(bincom.MSG_EXIT)
            self._in_binary_mode = False

    def list_flights(self) -> list[FlightInfo]:
        """List all recorded flights on the FLARM.

        Iterates SELECTRECORD(i) + GETRECORDINFO until NACK.
        """
        flights = []
        for i in range(256):  # max 256 flights
            log.debug("Selecting record %d", i)
            seq = self.transport.send_frame(bincom.MSG_SELECTRECORD, bytes([i]))
            result = self.transport.recv_frame(timeout=FRAME_TIMEOUT)
            if result is None:
                log.warning("Timeout selecting record %d", i)
                break
            msg_type, payload, resp_seq = result
            if msg_type == bincom.MSG_NACK:
                log.debug("NACK at record %d — end of flight list", i)
                break
            if msg_type != bincom.MSG_ACK:
                log.warning("Unexpected response type 0x%02X for SELECTRECORD", msg_type)
                break

            # Get record info
            seq = self.transport.send_frame(bincom.MSG_GETRECORDINFO)
            result = self.transport.recv_frame(timeout=FRAME_TIMEOUT)
            if result is None:
                log.warning("Timeout getting record info for flight %d", i)
                break
            msg_type, payload, resp_seq = result
            if msg_type == bincom.MSG_NACK:
                break

            flight = self._parse_record_info(i, payload)
            if flight:
                flights.append(flight)
                log.info("Flight %d: %s %s (%s)", i, flight.date, flight.start_time, flight.duration)

        return flights

    def download_flight(self, index: int) -> bytes | None:
        """Download IGC data for flight at given index.

        Returns the raw IGC file content as bytes, or None on failure.
        """
        # Select the record
        log.info("Selecting flight %d for download", index)
        seq = self.transport.send_frame(bincom.MSG_SELECTRECORD, bytes([index]))
        result = self.transport.recv_frame(timeout=FRAME_TIMEOUT)
        if result is None or result[0] == bincom.MSG_NACK:
            log.error("Failed to select flight %d", index)
            return None

        # Download IGC data chunks
        igc_data = bytearray()
        chunk_count = 0
        while True:
            seq = self.transport.send_frame(bincom.MSG_GETIGCDATA)
            result = self.transport.recv_frame(timeout=FRAME_TIMEOUT)
            if result is None:
                log.error("Timeout receiving IGC data chunk %d", chunk_count)
                return None

            msg_type, payload, resp_seq = result
            if msg_type == bincom.MSG_NACK:
                log.debug("NACK — end of IGC data")
                break

            if msg_type != bincom.MSG_ACK or len(payload) < 3:
                log.warning("Unexpected response: type=0x%02X len=%d", msg_type, len(payload))
                continue

            # payload[0:2] = unknown/flags, payload[2] = progress percentage
            # payload[3:] = IGC data
            progress = payload[2] if len(payload) > 2 else 0
            data_chunk = payload[3:] if len(payload) > 3 else b""

            # Check for EOF marker in chunk
            eof_pos = data_chunk.find(bytes([bincom.IGC_EOF]))
            if eof_pos >= 0:
                igc_data.extend(data_chunk[:eof_pos])
                log.info("IGC download complete (%d chunks, %d bytes)", chunk_count + 1, len(igc_data))
                break
            else:
                igc_data.extend(data_chunk)

            chunk_count += 1
            if chunk_count % 50 == 0:
                log.info("Download progress: %d%% (%d bytes)", progress, len(igc_data))

        return bytes(igc_data) if igc_data else None

    @staticmethod
    def _parse_record_info(index: int, payload: bytes) -> FlightInfo | None:
        """Parse GETRECORDINFO response payload into FlightInfo.

        XCSoar's ParseRecordInfo handles two formats:
        - Filename first: "filename|date|start_time|duration"
        - Date first: "date|start_time|duration"
        Fields are pipe-separated or contained in a fixed binary layout.
        """
        if not payload:
            return None

        try:
            text = payload.decode("ascii", errors="replace").strip("\x00").strip()
        except Exception:
            return None

        if not text:
            return None

        # Try pipe-separated format
        parts = text.split("|")
        if len(parts) >= 3:
            # Could be "filename|date|start|duration" or "date|start|duration"
            if len(parts) >= 4:
                date_str, start_str, duration_str = parts[1], parts[2], parts[3]
            else:
                date_str, start_str, duration_str = parts[0], parts[1], parts[2]

            return FlightInfo(
                index=index,
                date=date_str.strip(),
                start_time=start_str.strip(),
                duration=duration_str.strip(),
                raw=text,
            )

        # Fallback: return raw text
        return FlightInfo(
            index=index,
            date=text,
            start_time="",
            duration="",
            raw=text,
        )
