"""FLARM recovery stress test.

Runs a matrix of scenarios that intentionally drive the FLARM into
unusual states, then checks whether it recovers without a power cycle.

Purpose: decide whether the ESP32 carrier board needs a hardware
MOSFET-based 12V switch for FLARM hard-reset. If the FLARM survives
every scenario via software recovery alone, the MOSFET is YAGNI.
"""

from __future__ import annotations

import logging
import struct
import time
from dataclasses import dataclass, field

from . import bincom
from .flarm import FlarmDevice
from .transport import FlarmTransport

log = logging.getLogger(__name__)


@dataclass
class TestResult:
    name: str
    passed: bool
    recovery: str  # how recovery was achieved (or "none needed" / "FAILED")
    notes: str = ""
    duration_s: float = 0.0


@dataclass
class StressReport:
    results: list[TestResult] = field(default_factory=list)

    def add(self, r: TestResult) -> None:
        self.results.append(r)

    @property
    def passed(self) -> int:
        return sum(1 for r in self.results if r.passed)

    @property
    def total(self) -> int:
        return len(self.results)


def _wait_until_booted(port: str, baud: int, max_wait: float = 50.0, min_sentences: int = 2) -> bool:
    """Wait until FLARM has finished booting and NMEA stream is stable.

    Classic FLARM reboots on MSG_EXIT; during boot it emits a banner
    ("o.k. 16 Mbit internal FLASH memory", "......."). We poll for
    at least <min_sentences> real NMEA sentences ($GPRMC, $PFLAU, ...)
    to confirm the FLARM is fully back to runtime NMEA mode.
    """
    t = FlarmTransport(port, baud, timeout=0.5)
    t.open()
    try:
        end = time.monotonic() + max_wait
        sentences = 0
        last = ""
        while time.monotonic() < end:
            line = t.read_nmea(timeout=1.0)
            if not line:
                continue
            last = line
            if line.startswith("$") and "*" in line and len(line) > 6:
                sentences += 1
                if sentences >= min_sentences:
                    log.debug("FLARM boot settled (%d NMEA sentences seen, last: %s)", sentences, line)
                    # Drain any final boot residue
                    end_drain = time.monotonic() + 0.3
                    while time.monotonic() < end_drain:
                        t.serial.read(256)
                    return True
        log.warning("FLARM boot wait timeout (%.1fs, %d sentences seen, last: %s)", max_wait, sentences, last)
        return False
    finally:
        t.close()


def _enter_bincom_robust(port: str, baud: int, attempts: int = 3) -> tuple[FlarmTransport, FlarmDevice]:
    """More tolerant version of enter_binary_mode for the stress harness.

    The stock enter_binary_mode reads one line for the PFLAX,A response —
    if a $GPRMC is in the buffer, it returns that and the attempt fails.
    This version reads lines until PFLAX,A appears or a short timeout.
    """
    last_err: Exception | None = None
    for _ in range(attempts):
        t = FlarmTransport(port, baud)
        t.open()
        try:
            t.flush_input()
            t.send_nmea("PFLAX")
            got_pflax_ack = False
            end = time.monotonic() + 4.0
            while time.monotonic() < end:
                line = t.read_nmea(timeout=1.0)
                if not line:
                    continue
                if "PFLAX,A" in line and "ERROR" not in line:
                    got_pflax_ack = True
                    break
                if "ERROR" in line:
                    log.debug("FLARM rejected PFLAX: %s", line)
                    break
            d = FlarmDevice(t)
            d._in_binary_mode = False
            # Retry binary pings regardless (Classic FLARM ignores first ping)
            import struct as _s
            acked = False
            for _i in range(5):
                seq = t.send_frame(bincom.MSG_PING)
                if t.wait_for_ack(seq, timeout=2.0):
                    acked = True
                    break
            if acked:
                d._in_binary_mode = True
                return t, d
            last_err = RuntimeError(f"bincom entry failed (PFLAX_ack={got_pflax_ack})")
        except Exception as e:
            last_err = e
        t.close()
        time.sleep(2.0)
    raise RuntimeError(f"could not enter binary mode after {attempts} attempts: {last_err}")


def _fresh_bincom(port: str, baud: int) -> tuple[FlarmTransport, FlarmDevice]:
    """Open port, enter bincom. Caller must close transport."""
    return _enter_bincom_robust(port, baud)


def _drain(t: FlarmTransport, seconds: float = 1.0) -> bytes:
    """Drain any pending serial bytes for <seconds>."""
    end = time.monotonic() + seconds
    data = bytearray()
    old = t.serial.timeout
    t.serial.timeout = 0.1
    try:
        while time.monotonic() < end:
            chunk = t.serial.read(256)
            if not chunk:
                break
            data.extend(chunk)
    finally:
        t.serial.timeout = old
    return bytes(data)


def _soft_recover(port: str, baud: int) -> tuple[bool, str]:
    """After a destructive test, verify we can get back to a known-good bincom+exit cycle."""
    try:
        t, d = _fresh_bincom(port, baud)
    except Exception as e:
        return False, f"re-enter bincom FAILED: {e}"
    try:
        d.exit_binary_mode()
        return True, "re-entered bincom + EXIT ok"
    finally:
        t.close()


# ---------- Individual tests ----------


def test_baseline(port: str, baud: int) -> TestResult:
    """Sanity: clean enter/ping/exit cycle."""
    t0 = time.monotonic()
    try:
        t, d = _fresh_bincom(port, baud)
    except Exception as e:
        return TestResult("1. baseline", False, "FAILED", f"could not enter bincom: {e}", time.monotonic() - t0)
    try:
        d.exit_binary_mode()
        return TestResult("1. baseline", True, "none needed", "enter+ping+exit ok", time.monotonic() - t0)
    finally:
        t.close()


def test_malformed_frame(port: str, baud: int) -> TestResult:
    """Send a frame with a wrong CRC, then verify PING still works."""
    t0 = time.monotonic()
    try:
        t, d = _fresh_bincom(port, baud)
    except Exception as e:
        return TestResult("2. malformed frame", False, "FAILED", f"could not enter bincom: {e}", time.monotonic() - t0)
    try:
        # Build a valid PING frame then corrupt its CRC
        good = bincom.build_frame(bincom.MSG_PING, b"", seq=999)
        # Flip a byte inside the header to break CRC (index 1 = length byte,
        # safer to flip index 3 = version, which will break CRC cleanly)
        bad = bytearray(good)
        bad[3] ^= 0xFF
        t.serial.write(bytes(bad))
        _drain(t, 0.5)
        # Now try a clean ping
        seq = t.send_frame(bincom.MSG_PING)
        ok = t.wait_for_ack(seq, timeout=2.0)
        if ok:
            d._in_binary_mode = True
            d.exit_binary_mode()
            return TestResult("2. malformed frame", True, "bad frame ignored; next PING ACKed", "", time.monotonic() - t0)
        return TestResult("2. malformed frame", False, "PING after bad frame did not ACK", "", time.monotonic() - t0)
    finally:
        t.close()


def test_unknown_msg_type(port: str, baud: int) -> TestResult:
    """Send a valid frame with msg_type=0xFF, then verify PING still works."""
    t0 = time.monotonic()
    try:
        t, d = _fresh_bincom(port, baud)
    except Exception as e:
        return TestResult("3. unknown msg type", False, "FAILED", f"could not enter bincom: {e}", time.monotonic() - t0)
    try:
        t.send_frame(0xFF, b"")
        _drain(t, 0.5)
        seq = t.send_frame(bincom.MSG_PING)
        ok = t.wait_for_ack(seq, timeout=2.0)
        if ok:
            d._in_binary_mode = True
            d.exit_binary_mode()
            return TestResult("3. unknown msg type", True, "ignored/NACKed; next PING ACKed", "", time.monotonic() - t0)
        return TestResult("3. unknown msg type", False, "PING after unknown type did not ACK", "", time.monotonic() - t0)
    finally:
        t.close()


def test_ping_flood(port: str, baud: int, count: int = 20) -> TestResult:
    """Flood FLARM with rapid pings, then verify it's still responsive.

    Note: FLARM serial processing is not pipelined — it may drop most of
    rapid-fire pings. What matters for YAGNI is whether it HANGS, not
    whether all pings ACK. Test passes if a single PING works after the flood.
    """
    t0 = time.monotonic()
    try:
        t, d = _fresh_bincom(port, baud)
    except Exception as e:
        return TestResult("4. ping flood", False, "FAILED", f"could not enter bincom: {e}", time.monotonic() - t0)
    try:
        for _ in range(count):
            t.send_frame(bincom.MSG_PING)
        _drain(t, 1.0)  # let FLARM process/drop the flood
        # Now verify responsiveness with a single PING
        seq = t.send_frame(bincom.MSG_PING)
        ok = t.wait_for_ack(seq, timeout=3.0)
        if ok:
            d._in_binary_mode = True
            d.exit_binary_mode()
            return TestResult("4. ping flood", True, f"survived {count}-PING flood; next PING ACKed", "", time.monotonic() - t0)
        return TestResult("4. ping flood", False, f"unresponsive after {count}-PING flood", "", time.monotonic() - t0)
    finally:
        t.close()


def test_port_close_mid_download(port: str, baud: int) -> TestResult:
    """Start IGC download, drop the port mid-transfer, reopen, verify recovery."""
    t0 = time.monotonic()
    try:
        t, d = _fresh_bincom(port, baud)
    except Exception as e:
        return TestResult("5. port close mid-dl", False, "FAILED", f"could not enter bincom: {e}", time.monotonic() - t0)

    try:
        # Select flight 0
        seq = t.send_frame(bincom.MSG_SELECTRECORD, bytes([0]))
        result = t.recv_frame(timeout=3.0)
        if result is None or result[0] == bincom.MSG_NACK:
            t.close()
            return TestResult("5. port close mid-dl", True, "SKIPPED (no flights on device)", "no flights", time.monotonic() - t0)

        # Pull a few chunks
        for _ in range(3):
            t.send_frame(bincom.MSG_GETIGCDATA)
            t.recv_frame(timeout=3.0)

        # Slam the port shut mid-transfer (no EXIT)
        t.close()
    except Exception as e:
        try:
            t.close()
        except Exception:
            pass
        return TestResult("5. port close mid-dl", False, "FAILED", f"during transfer: {e}", time.monotonic() - t0)

    time.sleep(2.0)
    ok, recovery = _soft_recover(port, baud)
    return TestResult("5. port close mid-dl", ok, recovery, "", time.monotonic() - t0)


def test_exit_mid_download(port: str, baud: int) -> TestResult:
    """Send EXIT mid-IGC-transfer, verify FLARM cleanly returns to NMEA."""
    t0 = time.monotonic()
    try:
        t, d = _fresh_bincom(port, baud)
    except Exception as e:
        return TestResult("6. EXIT mid-dl", False, "FAILED", f"could not enter bincom: {e}", time.monotonic() - t0)
    try:
        seq = t.send_frame(bincom.MSG_SELECTRECORD, bytes([0]))
        result = t.recv_frame(timeout=3.0)
        if result is None or result[0] == bincom.MSG_NACK:
            d._in_binary_mode = True
            d.exit_binary_mode()
            return TestResult("6. EXIT mid-dl", True, "SKIPPED (no flights on device)", "no flights", time.monotonic() - t0)

        for _ in range(3):
            t.send_frame(bincom.MSG_GETIGCDATA)
            t.recv_frame(timeout=3.0)

        t.send_frame(bincom.MSG_EXIT)
        _drain(t, 0.5)

        # EXIT triggers a FLARM reboot — allow up to 50s for NMEA to return
        end = time.monotonic() + 50.0
        got_nmea = False
        saw_boot = False
        last_line = ""
        while time.monotonic() < end:
            line = t.read_nmea(timeout=1.0)
            if not line:
                continue
            last_line = line
            if not line.startswith("$"):
                saw_boot = True
                continue
            if line.startswith("$") and "*" in line:
                got_nmea = True
                break

        if got_nmea:
            msg = "NMEA resumed after EXIT" + (" (saw boot banner first)" if saw_boot else "")
            return TestResult("6. EXIT mid-dl", True, msg, f"first sentence: {last_line}", time.monotonic() - t0)
        return TestResult("6. EXIT mid-dl", False, "no NMEA within 25s", f"last: {last_line}", time.monotonic() - t0)
    finally:
        t.close()


def test_idle_in_bincom(port: str, baud: int, idle_s: float = 30.0) -> TestResult:
    """Idle in bincom for <idle_s>, then verify PING still works (or FLARM cleanly reverted)."""
    t0 = time.monotonic()
    try:
        t, d = _fresh_bincom(port, baud)
    except Exception as e:
        return TestResult("7. idle in bincom", False, "FAILED", f"could not enter bincom: {e}", time.monotonic() - t0)
    try:
        # Drain any residual bytes before idling so we don't misread later
        _drain(t, 0.2)
        time.sleep(idle_s)
        # First, check if FLARM emitted anything during the idle (auto-revert?)
        buffered = _drain(t, 0.3)
        seq = t.send_frame(bincom.MSG_PING)
        ok = t.wait_for_ack(seq, timeout=2.0)
        if ok:
            d._in_binary_mode = True
            d.exit_binary_mode()
            return TestResult("7. idle in bincom", True, f"still responsive after {idle_s:.0f}s idle", "", time.monotonic() - t0)
        # Maybe FLARM auto-exited to NMEA — check for $..* sentence
        line = t.read_nmea(timeout=3.0)
        if line and line.startswith("$") and "*" in line:
            return TestResult("7. idle in bincom", True, "auto-reverted to NMEA", f"line: {line}", time.monotonic() - t0)
        return TestResult(
            "7. idle in bincom",
            False,
            "no response after idle",
            f"buffered={len(buffered)}B last_line={line!r}",
            time.monotonic() - t0,
        )
    finally:
        t.close()


def test_final_recovery(port: str, baud: int) -> TestResult:
    """After all stress tests, verify the FLARM is still fully functional."""
    t0 = time.monotonic()
    ok, msg = _soft_recover(port, baud)
    return TestResult("8. final recovery", ok, msg, "", time.monotonic() - t0)


# ---------- Runner ----------


def run_all(port: str, baud: int, skip_idle: bool = False) -> StressReport:
    report = StressReport()

    tests = [
        ("1. baseline", test_baseline),
        ("2. malformed frame", test_malformed_frame),
        ("3. unknown msg type", test_unknown_msg_type),
        ("4. ping flood", test_ping_flood),
        ("5. port close mid-dl", test_port_close_mid_download),
        ("6. EXIT mid-dl", test_exit_mid_download),
    ]
    if not skip_idle:
        tests.append(("7. idle in bincom", test_idle_in_bincom))
    tests.append(("8. final recovery", test_final_recovery))

    for name, fn in tests:
        log.info("--- %s ---", name)
        try:
            r = fn(port, baud)
        except Exception as e:
            log.exception("test %s crashed", name)
            r = TestResult(name, False, "CRASHED", str(e))
        report.add(r)
        # FLARM reboots on MSG_EXIT — wait for NMEA to resume before next test
        log.info("waiting for FLARM to finish booting before next test...")
        booted = _wait_until_booted(port, baud, max_wait=50.0)
        if not booted:
            log.warning("FLARM did not emit NMEA within 25s after %s", name)

    return report
