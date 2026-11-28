"""CLI interface for Classic FLARM IGC downloader."""

import logging
import os
import sys

import click

from . import stress as stress_mod
from .flarm import FlarmDevice
from .transport import FlarmTransport


def setup_logging(verbose: bool) -> None:
    level = logging.DEBUG if verbose else logging.INFO
    logging.basicConfig(
        level=level,
        format="%(asctime)s %(levelname)s %(name)s: %(message)s",
        datefmt="%H:%M:%S",
    )


@click.group()
@click.option("--port", "-p", required=True, help="Serial port (e.g. COM3, /dev/ttyUSB0)")
@click.option("--baud", "-b", default=19200, help="Baud rate (default: 19200)")
@click.option("--verbose", "-v", is_flag=True, help="Enable debug logging")
@click.pass_context
def cli(ctx: click.Context, port: str, baud: int, verbose: bool) -> None:
    """Classic FLARM IGC file downloader.

    Downloads IGC flight recordings from Classic FLARM devices
    via the bincom binary protocol.
    """
    setup_logging(verbose)
    ctx.ensure_object(dict)
    ctx.obj["port"] = port
    ctx.obj["baud"] = baud


@cli.command()
@click.pass_context
def list(ctx: click.Context) -> None:
    """List recorded flights on the FLARM."""
    transport = FlarmTransport(ctx.obj["port"], ctx.obj["baud"])
    transport.open()
    try:
        device = FlarmDevice(transport)
        if not device.enter_binary_mode():
            click.echo("Error: Failed to enter binary mode", err=True)
            sys.exit(1)

        flights = device.list_flights()
        if not flights:
            click.echo("No flights found.")
        else:
            click.echo(f"{'#':>3}  {'Date':<12} {'Start':<10} {'Duration':<10}")
            click.echo("-" * 45)
            for f in flights:
                click.echo(f"{f.index:>3}  {f.date:<12} {f.start_time:<10} {f.duration:<10}")
            click.echo(f"\n{len(flights)} flight(s) found.")

        device.exit_binary_mode()
    finally:
        transport.close()


@cli.command()
@click.argument("index", type=int)
@click.option("--output", "-o", default=None, help="Output file path (default: auto-named)")
@click.pass_context
def download(ctx: click.Context, index: int, output: str | None) -> None:
    """Download a single flight by INDEX."""
    transport = FlarmTransport(ctx.obj["port"], ctx.obj["baud"])
    transport.open()
    try:
        device = FlarmDevice(transport)
        if not device.enter_binary_mode():
            click.echo("Error: Failed to enter binary mode", err=True)
            sys.exit(1)

        igc_data = device.download_flight(index)
        if igc_data is None:
            click.echo(f"Error: Failed to download flight {index}", err=True)
            device.exit_binary_mode()
            sys.exit(1)

        if output is None:
            output = f"flight_{index:03d}.igc"

        with open(output, "wb") as f:
            f.write(igc_data)

        click.echo(f"Downloaded flight {index} -> {output} ({len(igc_data)} bytes)")
        device.exit_binary_mode()
    finally:
        transport.close()


@cli.command(name="download-all")
@click.option("--dir", "-d", "output_dir", default=".", help="Output directory")
@click.pass_context
def download_all(ctx: click.Context, output_dir: str) -> None:
    """Download all recorded flights."""
    os.makedirs(output_dir, exist_ok=True)

    transport = FlarmTransport(ctx.obj["port"], ctx.obj["baud"])
    transport.open()
    try:
        device = FlarmDevice(transport)
        if not device.enter_binary_mode():
            click.echo("Error: Failed to enter binary mode", err=True)
            sys.exit(1)

        flights = device.list_flights()
        if not flights:
            click.echo("No flights found.")
            device.exit_binary_mode()
            return

        click.echo(f"Found {len(flights)} flight(s). Downloading...")
        for flight in flights:
            igc_data = device.download_flight(flight.index)
            if igc_data is None:
                click.echo(f"  Flight {flight.index}: FAILED", err=True)
                continue

            filename = f"{flight.date}_{flight.start_time.replace(':', '')}.igc"
            filepath = os.path.join(output_dir, filename)
            with open(filepath, "wb") as f:
                f.write(igc_data)
            click.echo(f"  Flight {flight.index}: {filepath} ({len(igc_data)} bytes)")

        device.exit_binary_mode()
        click.echo("Done.")
    finally:
        transport.close()


@cli.command()
@click.option("--skip-idle", is_flag=True, help="Skip the 30s idle-in-bincom test")
@click.pass_context
def stress(ctx: click.Context, skip_idle: bool) -> None:
    """Run FLARM recovery stress-test matrix.

    Drives the FLARM into unusual states (malformed frames, port drops,
    mid-transfer EXIT, etc.) and checks whether it recovers via software
    alone. Used to decide whether the carrier PCB needs a hardware
    MOSFET reset line.
    """
    report = stress_mod.run_all(ctx.obj["port"], ctx.obj["baud"], skip_idle=skip_idle)

    click.echo("")
    click.echo(f"{'Test':<28} {'Result':<8} {'Recovery':<42} {'Time':>6}")
    click.echo("-" * 90)
    for r in report.results:
        status = "PASS" if r.passed else "FAIL"
        click.echo(f"{r.name:<28} {status:<8} {r.recovery:<42} {r.duration_s:>5.1f}s")
        if r.notes:
            click.echo(f"{'':<28} notes: {r.notes}")

    click.echo("-" * 90)
    click.echo(f"Summary: {report.passed}/{report.total} passed")

    if report.passed == report.total:
        verdict = "MOSFET justification: WEAK — software recovery handled every scenario."
    elif report.passed >= report.total - 1:
        verdict = "MOSFET justification: BORDERLINE — one scenario needed help."
    else:
        verdict = "MOSFET justification: STRONG — multiple scenarios needed hardware reset."
    click.echo(verdict)

    if report.passed != report.total:
        sys.exit(1)


def main() -> None:
    cli()


if __name__ == "__main__":
    main()
