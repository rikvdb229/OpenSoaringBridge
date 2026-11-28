# OpenSoaringBridge V3β — 3-Port Settings UI Design

**Date:** 2026-05-29
**Status:** validated design (brainstorm complete); precedes a β.1 implementation plan.
**Companion to:** [2026-05-08-v3-firmware-roadmap.md](2026-05-08-v3-firmware-roadmap.md) (β.1–β.7), [2026-05-08-v3-spec.md](2026-05-08-v3-spec.md).

Defines the portal UI and its config/API surface for the V3β multi-port
architecture (FLARM + INSTR1 + INSTR2). The firmware data model is the
`PortConfig g_port_cfg[3]` struct from roadmap β.1; this doc is the user-facing
counterpart that was previously specified only as scattered deltas.

---

## 1. Information architecture

A **dedicated "Ports" top-level view** (new tab alongside Flights / Declare /
FLARM / Device), laid out as **three accordion cards**: FLARM (J1/J2), INSTR1
(P2), INSTR2 (P3).

Rationale: 3 ports × ~6 fields is too much to bury as a Device sub-section;
master–detail adds a navigation hop for only three items. A dedicated tab gives
the ports first-class status (the headline V3 feature), and a **collapsed card
doubles as a live dashboard** (role, baud, detected family, live-link dot).

Rejected: (B) a section inside Device — makes Device view too long; (C)
master-detail push views — extra tap per port for only three.

## 2. Port card — role-driven progressive disclosure

Collapsed card = status line. Expanded card is **role-first**: pick Role, which
sets smart defaults and reveals only relevant fields; baud/filter/TCP sit under
an **Advanced** disclosure so a typical pilot sees ~2 controls.

```
▾ INSTR1 (P2)                    ● 4800
  ┌──────────────────────────────────────┐
  │ Detected: LXNAV LX9000 (IGC)  [Apply] │  ← β.4 fingerprinter banner
  ├──────────────────────────────────────┤
  │ Role          [ Instrument ▾ ]        │  disabled│instrument│ADS-B out│logger
  │ ☑ Forward active waypoint ($GPRMB)    │  ← instrument role only
  │ ▸ Advanced                            │
  │     Baud     [ 4800 ▾ ]               │
  │     Filter   [ GPS + Traffic ▾ ]      │
  │     TCP port [ 8880 ▾ ]               │
  └──────────────────────────────────────┘
```

**Field visibility by role:**
- **Disabled** — collapse all (port off).
- **Instrument** — show `forward_waypoint` + Advanced (baud/filter/TCP).
- **ADS-B out / Logger** — hide `forward_waypoint` (don't consume $GPRMB); keep Advanced.
- **FLARM card** — read-mostly: fixed 19200, no role/waypoint toggle; shows live
  status + detected family only.

**Collapsed status line:** `▸ <PORT> (<connector>)   <link-dot> <baud|disabled>`,
e.g. `▸ INSTR2 (P3)   ○ disabled`. Link dot: `●` NMEA flowing now / `○` silent.

## 3. Detection flow (β.4 integration)

When `auto_detect_enabled`, the port runs autobaud + NMEA fingerprint and shows a
banner at the top of the card:
- **Detected** → `Detected: LXNAV LX9000 (IGC-capable)  [Apply]`. **[Apply]**
  writes `role=instrument`, suggested `baud`, `filter`, `forward_waypoint=true`
  in one tap; pilot may then tweak Advanced.
- **Nothing** → `No instrument detected — pick a role to configure manually`.
- Toggling **auto-detect off** (`auto_detect_enabled=false`) stops re-suggestions
  so a manual config sticks.

Detection (detected *what*) and the live-link dot (talking *now*) are visually
distinct. `detected_family` / `detected_id` are runtime/read-only — never written
by the client.

## 4. Navigation card reconciliation

Device → Navigation stays the **source/target** control (mode bridge/auto/off +
the waypoint) — that's the global `rmb_arbiter` strategy
(project_bridge_gprmb_strategy (a private working note)).
Changes:
- Relabel "**$GPRMB to LX160**" → "**Active waypoint ($GPRMB)**" (port-agnostic).
- Add a derived read-only line "**Forwarding to: INSTR1, INSTR2**" (computed from
  ports with `forward_waypoint=true`), linking to the Ports tab.

Mental model, no setting in two places: **Navigation = what target + which source
wins; Ports = who receives it + how each port talks.**

## 5. First-boot wizard reuse (β.6)

The wizard's P2/P3 detect steps render the **same per-port config partial** from
§2, one per step (detect → suggest → role + forward-waypoint → confirm/skip), and
write through the **same endpoint** as the Ports tab — no parallel UI. Skipping a
port → `role=disabled`. After `wizard_complete=true`, the Ports tab is the ongoing
editor; Device carries a "**Re-run setup wizard**" link.

## 6. TCP port selector (β.2)

Under each port's **Advanced**: dropdown of XCSoar's 9 preset ports + "**Custom
(advanced)**". Defaults FLARM=`2000`, INSTR1=`8880`, INSTR2=`8881`. Custom shows
the "XCSoar GUI users must edit profile XML manually" warning. One-time migration
notice for V1 users (`4000 → 8880`).

## 7. Config / API surface

- **`GET /api/ports`** *(new)* → array of 3 live port states:
  `{ role, baud, filter, forward_waypoint, tcp_port, detected_family,
  detected_id, link_live }`. Cards **and** wizard render from this.
- **`POST /api/config`** → extend the existing transactional `PendingConfig` /
  `apply_pending` path to accept a `ports[]` block; one `nvs_commit` for the whole
  save (no partial writes). FLARM (port 0) rejects `role`/`forward_waypoint`
  writes server-side.
- **NVS migration** `cfb_cfg:instr_filt` → `cfb_cfg:port_cfg` blob via the existing
  schema-version framework (roadmap β.1 / phase 1-2 refactor (a private working note)).

## 8. Non-goals / open items

- Native protocol drivers (per-family declaration encoders beyond FLARM) are
  V3γ — declaration UI grays out unsupported families (β.5).
- No live waveform/scope per port; the link dot + detected family are the only
  live indicators.
- Exact CSS/markup deferred to implementation against `portal.html` /
  `portal.css` / `portal.js` idioms.

---

## Build order

β.1 (`port_cfg[3]` + migration + `GET /api/ports` + transactional `ports[]`
write) is the dependency root — everything above renders from it. Recommended
first implementation plan target.
