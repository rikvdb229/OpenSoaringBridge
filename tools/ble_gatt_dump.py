"""
ble_gatt_dump.py -- discover + enumerate a BLE device's GATT tree and log
notify traffic. Used to characterise third-party FLARM bridges (PowerFLARM
BT, Naviter Connect, ...) so we can clone their advertised service UUIDs
on our own ESP32-S3 bridge (Phase W9 in the plan).

Usage:
    pip install bleak        # one-time
    python tools\\ble_gatt_dump.py                 # auto-picks by name match
    python tools\\ble_gatt_dump.py --name PowerFLARM
    python tools\\ble_gatt_dump.py --address AA:BB:CC:DD:EE:FF
    python tools\\ble_gatt_dump.py --duration 60 --out flarm-bt-report.txt

Requires Bleak >= 0.21 and a BLE-capable local Bluetooth adapter (most modern
laptops). On Windows use Python >= 3.10; Bleak uses the WinRT APIs.
"""

from __future__ import annotations

import argparse
import asyncio
import datetime as dt
import pathlib
import sys
from typing import Optional

try:
    from bleak import BleakClient, BleakScanner
    from bleak.backends.characteristic import BleakGATTCharacteristic
    from bleak.backends.device import BLEDevice
except ImportError:
    sys.stderr.write("bleak not installed. Run: pip install bleak\n")
    sys.exit(2)

DEFAULT_NAME_SUBSTRINGS = ("flarm", "pff", "naviter", "air avionics", "s10")


def _match_name(d: BLEDevice, wanted: tuple[str, ...]) -> bool:
    name = (d.name or "").lower()
    return any(w.lower() in name for w in wanted)


async def _pick_device(name_substrings: tuple[str, ...],
                       explicit_address: Optional[str],
                       scan_seconds: float,
                       log) -> Optional[BLEDevice]:
    if explicit_address:
        log(f"scanning for {explicit_address} ...")
        d = await BleakScanner.find_device_by_address(explicit_address, timeout=scan_seconds)
        if not d:
            log(f"  not found after {scan_seconds}s")
        return d

    log(f"scanning {scan_seconds}s for BLE devices matching {name_substrings}...")
    devices = await BleakScanner.discover(timeout=scan_seconds)
    log(f"  saw {len(devices)} devices:")
    matches: list[BLEDevice] = []
    for d in devices:
        tag = " <-- match" if _match_name(d, name_substrings) else ""
        log(f"    {d.address}  {d.name!r}{tag}")
        if _match_name(d, name_substrings):
            matches.append(d)
    if not matches:
        return None
    if len(matches) > 1:
        log(f"  {len(matches)} matches; picking first: {matches[0].address}")
    return matches[0]


def _format_props(c: BleakGATTCharacteristic) -> str:
    # bleak exposes properties as a list of lowercase strings:
    # read, write, write-without-response, notify, indicate, broadcast, ...
    return ",".join(c.properties) or "-"


async def main(argv: Optional[list[str]] = None) -> int:
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--name",    action="append", help="Substring to match in advertised name (repeatable)")
    p.add_argument("--address", help="Explicit MAC / UUID address (skips scan filtering)")
    p.add_argument("--scan",    type=float, default=8.0, help="Scan duration in seconds (default 8)")
    p.add_argument("--duration", type=float, default=30.0, help="Notify capture seconds (default 30)")
    p.add_argument("--out",     default=None, help="Report output path (default ble-gatt-<ts>.txt in CWD)")
    args = p.parse_args(argv)

    name_subs = tuple(args.name) if args.name else DEFAULT_NAME_SUBSTRINGS
    ts = dt.datetime.now().strftime("%Y%m%d-%H%M%S")
    out_path = pathlib.Path(args.out or f"ble-gatt-{ts}.txt").resolve()

    report_lines: list[str] = []

    def log(s: str) -> None:
        print(s, flush=True)
        report_lines.append(s)

    log(f"# ble_gatt_dump {ts}")
    log(f"# report file: {out_path}")

    dev = await _pick_device(name_subs, args.address, args.scan, log)
    if not dev:
        log("no matching device found.")
        out_path.write_text("\n".join(report_lines), encoding="utf-8")
        return 1

    log("")
    log(f"connecting to {dev.address} ({dev.name!r}) ...")
    async with BleakClient(dev) as client:
        if not client.is_connected:
            log("  connect failed")
            out_path.write_text("\n".join(report_lines), encoding="utf-8")
            return 1
        log("  connected.")

        log("")
        log("GATT tree:")
        # Force service resolution.
        services = client.services
        notify_chars: list[BleakGATTCharacteristic] = []
        for svc in services:
            log(f"  service {svc.uuid}  ({svc.description or 'Unknown'})")
            for c in svc.characteristics:
                log(f"    char  {c.uuid}  handle=0x{c.handle:04x}  props=[{_format_props(c)}]  ({c.description or 'Unknown'})")
                if "read" in c.properties:
                    try:
                        v = await client.read_gatt_char(c)
                        preview = v[:64]
                        try:
                            decoded = preview.decode("utf-8")
                            log(f"      read[utf8]: {decoded!r}  (+{max(0, len(v)-64)}B)")
                        except UnicodeDecodeError:
                            log(f"      read[hex]:  {preview.hex()}  (+{max(0, len(v)-64)}B)")
                    except Exception as e:
                        log(f"      read: <error: {e}>")
                if "notify" in c.properties or "indicate" in c.properties:
                    notify_chars.append(c)
                for d in c.descriptors:
                    try:
                        dv = await client.read_gatt_descriptor(d.handle)
                        log(f"      descr {d.uuid}  value={dv.hex()}")
                    except Exception as e:
                        log(f"      descr {d.uuid}  <read failed: {e}>")

        if not notify_chars:
            log("")
            log("no notify/indicate characteristics found — nothing to capture.")
            out_path.write_text("\n".join(report_lines), encoding="utf-8")
            return 0

        log("")
        log(f"subscribing to {len(notify_chars)} notify char(s) for {args.duration}s ...")
        msg_count: dict[str, int] = {c.uuid: 0 for c in notify_chars}

        def _make_cb(uuid: str):
            def _cb(_sender: int, data: bytearray) -> None:
                msg_count[uuid] += 1
                stamp = dt.datetime.now().strftime("%H:%M:%S.%f")[:-3]
                try:
                    decoded = data.decode("utf-8")
                    show = decoded.replace("\r", "\\r").replace("\n", "\\n")
                    log(f"  {stamp}  {uuid[-8:]}  utf8: {show!r}")
                except UnicodeDecodeError:
                    log(f"  {stamp}  {uuid[-8:]}  hex:  {data.hex()}")
            return _cb

        for c in notify_chars:
            try:
                await client.start_notify(c, _make_cb(c.uuid))
            except Exception as e:
                log(f"  subscribe {c.uuid} failed: {e}")

        await asyncio.sleep(args.duration)

        for c in notify_chars:
            try:
                await client.stop_notify(c)
            except Exception:
                pass

        log("")
        log("capture summary:")
        for uuid, n in msg_count.items():
            log(f"  {uuid}: {n} notifications")

    log("")
    log(f"wrote {out_path}")
    out_path.write_text("\n".join(report_lines), encoding="utf-8")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(asyncio.run(main()))
    except KeyboardInterrupt:
        sys.exit(130)
