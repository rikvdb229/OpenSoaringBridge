"""Shared NMEA helpers for `tools/flarm_sim*.py`.

Stdlib-only so the headless CLI and the Tkinter GUI can both import without
dragging in `tk` (or anything else) on a server.
"""
from __future__ import annotations

import math
from dataclasses import dataclass

KNOTS_TO_MPS = 0.5144444
KNOTS_TO_KMH = 1.852


def kt_to_kmh(kt: float) -> float:
    return kt * KNOTS_TO_KMH


def kmh_to_kt(kmh: float) -> float:
    return kmh / KNOTS_TO_KMH


@dataclass
class Target:
    enabled: bool = True
    alarm_level: int = 0
    rel_n_m: float = 0.0
    rel_e_m: float = 0.0
    rel_v_m: float = 0.0
    id_type: int = 1
    ident: str = "AABBCC"
    track_deg: float = 0.0
    gs_kt: float = 50.0
    climb_mps: float = 0.0
    aircraft_type: int = 1
    # Per-target turn rate, signed: positive = right turn (FTD-014
    # convention). 0 = straight flight. Surfaced as PFLAA TurnRate field.
    turn_rate_deg_s: float = 0.0


def advance_target(t: Target, own_track_deg: float, own_gs_kt: float,
                   dt_s: float) -> None:
    """Update one Target's relative position by `dt_s` seconds.

    Both ownship and target advance along their absolute track at their
    absolute groundspeed; the per-target rel_n/rel_e shifts by the
    DIFFERENCE of those vectors. So a co-directional slower target
    drifts rearward on the bridge's heading-up radar (correct physics).

    If the target has a non-zero turn_rate, its absolute track rotates
    first — so a target with `gs_kt > 0` and `turn_rate_deg_s != 0`
    traces its own circular thermal path.
    """
    if dt_s <= 0:
        return
    if t.turn_rate_deg_s:
        t.track_deg = (t.track_deg + t.turn_rate_deg_s * dt_s) % 360.0
    own_speed_mps = own_gs_kt * KNOTS_TO_MPS
    own_dn = own_speed_mps * dt_s * math.cos(math.radians(own_track_deg))
    own_de = own_speed_mps * dt_s * math.sin(math.radians(own_track_deg))
    t_speed_mps = t.gs_kt * KNOTS_TO_MPS
    t_dn = t_speed_mps * dt_s * math.cos(math.radians(t.track_deg))
    t_de = t_speed_mps * dt_s * math.sin(math.radians(t.track_deg))
    t.rel_n_m += t_dn - own_dn
    t.rel_e_m += t_de - own_de
    t.rel_v_m += t.climb_mps * dt_s


def pflaa_body(t: Target) -> str:
    """Render a Target as the body of a `$PFLAA,...` sentence (no `$`/`*cs`).

    Field 8 is TurnRate (deg/s, signed, positive=right) per FTD-014. We
    emit it whenever the target has a non-zero rate so the bridge can
    draw correct trail predictions on the radar.
    """
    turn = f"{t.turn_rate_deg_s:.1f}" if t.turn_rate_deg_s else ""
    return (f"PFLAA,{t.alarm_level},{int(t.rel_n_m)},{int(t.rel_e_m)},"
            f"{int(t.rel_v_m)},{t.id_type},{t.ident},{int(t.track_deg)},"
            f"{turn},"
            f"{int(t.gs_kt * KNOTS_TO_MPS)},{t.climb_mps:.1f},"
            f"{t.aircraft_type}")


def checksum(body: str) -> int:
    cs = 0
    for c in body:
        cs ^= ord(c)
    return cs


def framed(body: str) -> bytes:
    """Wrap an NMEA body as `$BODY*CS\\r\\n` ASCII bytes.

    Non-ASCII characters (e.g. an accented PILOT name typed into the
    keystore) are substituted with `?` rather than raising — NMEA is
    strict ASCII on the wire and silently mangling beats killing the
    worker thread.
    """
    return f"${body}*{checksum(body):02X}\r\n".encode("ascii", errors="replace")


def dmm(deg: float, is_lat: bool) -> tuple[str, str]:
    """Decimal degrees -> NMEA DDMM.MMMM (lat) / DDDMM.MMMM (lon)."""
    hemi_pos = "N" if is_lat else "E"
    hemi_neg = "S" if is_lat else "W"
    hemi = hemi_neg if deg < 0 else hemi_pos
    ad = abs(deg)
    d = int(ad)
    m = (ad - d) * 60.0
    if is_lat:
        return f"{d:02d}{m:07.4f}", hemi
    return f"{d:03d}{m:07.4f}", hemi


def step_latlon(lat: float, lon: float, gs_knots: float, track_deg: float,
                dt_s: float) -> tuple[float, float]:
    """Advance (lat, lon) by gs_knots along track_deg over dt_s seconds."""
    distance_nm = gs_knots * (dt_s / 3600.0)
    distance_deg = distance_nm / 60.0
    tr = math.radians(track_deg)
    dlat = distance_deg * math.cos(tr)
    dlon = distance_deg * math.sin(tr) / max(math.cos(math.radians(lat)), 1e-6)
    return lat + dlat, lon + dlon


@dataclass
class Scenario:
    """A bench scenario loaded from a JSON file under tools/scenarios/.

    `gs_kt` and `targets[*].gs_kt` are always knots (storage / wire unit),
    matching how scenario JSON files are authored. The GUI converts to
    its display unit at presentation time.

    `turn_rate_deg_s` is the signed ownship turn rate (positive=right);
    0 means straight flight. Per-target turn rates live on each Target.
    """
    lat: float
    lon: float
    alt_m: float
    gs_kt: float
    track_deg: float
    rate_hz: float
    duration_s: float
    targets: list[Target]
    turn_rate_deg_s: float = 0.0


def load_scenario(path) -> Scenario:
    """Parse a scenario JSON file. See tools/scenarios/*.json for the format."""
    import json
    with open(path, "r", encoding="utf-8") as f:
        scn = json.load(f)
    own = scn.get("own", {})
    targets: list[Target] = []
    for t in scn.get("targets", []):
        targets.append(Target(
            alarm_level=int(t.get("alarm", 0)),
            rel_n_m=float(t.get("rel_n", 0.0)),
            rel_e_m=float(t.get("rel_e", 0.0)),
            rel_v_m=float(t.get("rel_v", 0.0)),
            id_type=int(t.get("id_type", 1)),
            ident=str(t.get("id", "AABBCC")),
            track_deg=float(t.get("track", 0.0)),
            gs_kt=float(t.get("gs", 0.0)),
            climb_mps=float(t.get("climb", 0.0)),
            aircraft_type=int(t.get("acft", 1)),
            turn_rate_deg_s=float(t.get("turn", 0.0)),
        ))
    return Scenario(
        lat=float(own.get("lat", 44.7051)),
        lon=float(own.get("lon", 6.6163)),
        alt_m=float(own.get("alt", 250.0)),
        gs_kt=float(own.get("gs", 45.0)),
        track_deg=float(own.get("track", 90.0)),
        rate_hz=float(scn.get("rate_hz", 1.0)),
        duration_s=float(scn.get("duration_s", 0.0)),
        targets=targets,
        turn_rate_deg_s=float(own.get("turn", 0.0)),
    )


def parse_nmea_fields(raw: str) -> list[str] | None:
    """Split a raw NMEA line into comma-separated fields. Drops `$` and `*CS`.

    Returns None if the line doesn't start with `$`. Does NOT verify the
    checksum (the sim is permissive — real FLARMs respond even when a host
    forgets the checksum, and we want to behave the same for our bridge).
    """
    s = raw.strip()
    if not s.startswith("$"):
        return None
    body = s[1:]
    if "*" in body:
        body, _cs = body.rsplit("*", 1)
    return body.split(",")
