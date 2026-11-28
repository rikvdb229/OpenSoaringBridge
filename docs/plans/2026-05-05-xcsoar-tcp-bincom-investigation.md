# XCSoar TCP-bincom path failure (PowerFLARM flight-list download)

**Date:** 2026-05-05
**Status:** **Superseded on 2026-11-22. The conclusion below was wrong.** The fault was in the bridge, not in XCSoar, and it is fixed (commit `7ecaf91`).

> **Correction, 2026-11-22.** XCSoar does send the binary start byte `0x73`. The
> bridge's `tcp_nmea` chose text or binary once, from a connection's first byte;
> XCSoar opens with NMEA queries, so its later `$PFLAX` reached the FLARM while
> the binary pings that followed were dropped. A second fault hid behind the
> first: the passthrough loop never waited (`pdMS_TO_TICKS(2)` is 0 at 100 Hz)
> and the task watchdog restarted the bridge 30 s into a download. With both
> fixed, XCSoar on iOS read the flight list and downloaded a flight from a
> Classic FLARM over TCP 2000. Not yet repeated on a PowerMouse, so the upstream
> issue is not confirmed closed. The rest of this document is kept as the record
> of the original investigation.
**Upstream issue:** [XCSoar/XCSoar#2421](https://github.com/XCSoar/XCSoar/issues/2421)

Pilot reports XCSoar fails to download the flight list from PowerMouse
when connected through ClassicFlarmBridge over TCP/WiFi. Our portal's
flight list works on the same FLARM at the same time, ruling out an
FLARM/UART issue.

This document captures the full bench evidence and upstream context so
a future session doesn't re-investigate the same ground.

## Bench evidence (2026-05-05)

Setup: XCSoar on Android (192.168.4.3) → bridge AP (192.168.4.1) port
2000 → RS-232 → PowerMouse (LXNAV, SWVER 7.40, CAP includes IGC).

Captured bridge serial with UART1 byte trace on while clicking
**Download flight list** in XCSoar:

```
t=68.774  TCP accept sock=44 (XCSoar)
t=68.994  bridge → FLARM   $PFLAE,R*20            (XCSoar's FLARM-detect probe)
          bridge → FLARM   $PFLAV,R*33
t=69.104  FLARM → bridge   $PFLAE,A,0,0,OK*1B
          FLARM → bridge   $PFLAV,A,1.1,7.40,*3F  ← PowerMouse identified
t=70.234  bridge → FLARM   $PFLAX*43              (XCSoar's "enter binary mode")
t=70.304  FLARM → bridge   $PFLAX,A*2E            ← FLARM acked, in bincom mode
t=72.684  TCP accept sock=45 (XCSoar opens a SECOND connection)
t=72.874  sock=44 closed by XCSoar
t=72.974  bridge → FLARM   $PFLAE,R / $PFLAV,R    (sock=45's fresh probe)
t=73.234  sock=45 closed by XCSoar
```

**Key observations:**
- Bridge correctly forwarded `$PFLAX*43` to FLARM.
- FLARM correctly acked `$PFLAX,A*2E` — i.e. FLARM is in binary mode.
- Bridge was ready for `0x73` bincom passthrough (per
  `tcp_nmea/src/client.cpp` "only the bincom start-of-frame byte (0x73)
  drops us into passthrough mode").
- **XCSoar never sent `0x73`.** No "bincom passthrough" log entry. ~2.4 s
  after the ack, XCSoar opened a brand-new TCP socket and started
  probing FLARM identity again — abandoning the bincom session it had
  just established.

## Why this is not a bridge bug

- The bridge's bincom passthrough path is exercised every day by the
  portal's flight-list / IGC download (via session_manager). It works.
- The bridge's TCP NMEA forward is dumb byte-copy with first-byte
  branching: `$` → NMEA accumulator, `0x73` → bincom passthrough,
  anything else → silently dropped (per the 2026-04-26 tightening; see
  `firmware/components/tcp_nmea/src/client.cpp:193`). For the bridge
  to enter passthrough, XCSoar would need to *send* `0x73`. It didn't.
- The user's portal IGC download works on the same FLARM at the same
  time — so RS-232 bincom is fine.

## Upstream context (XCSoar #2421)

The same failure mode is reported by another user with a PowerMouse+
on Android over BLE *and* WiFi. The thread converges on:

- **lordfolken** (XCSoar maintainer): *"The Flarm is not successfully
  completing the binary IGC handshake after $PFLAX: the app never gets
  a proper ACK to the binary PING (and therefore never reaches a real
  flight list / download). The link is up for NMEA (e.g. $PFLAU), so
  this is not a simple 'BLE/Wi-Fi disconnected' case — it's the
  PFLAX/binary IGC step not working on that path."*
- FLARM and LXNAV, asked separately, both pointed at FlarmLink (LXNAV's
  own ESP32 between the FLARM and BLE/WiFi) as a likely filter of the
  binary protocol.
- **Turbo87** (XCSoar member): the PFLAX protocol was reverse-engineered
  by him from email correspondence with FLARM in 2012; FLARM later
  noted that *"PowerFlarm does not support PFLAX"* (their statement,
  contradicted by working UART implementations in the wild — driver
  was implemented from a Java source file FLARM sent privately).

That thread is specifically about FlarmLink (LXNAV's own ESP32 between
the FLARM core and BLE/WiFi). Our bridge is a *different* path —
clean RS-232 to the PowerMouse — but XCSoar's TCP-bincom code path
appears to bail the same way regardless. A reasonable hypothesis is
that XCSoar gives up on bincom for *any* TCP-attached FLARM, perhaps
because all the field reports of "TCP FLARM" historically came from
FlarmLink-style proxies that filter binary anyway.

## Two independent failures, stacked

| Failure | Where | Affects |
|---|---|---|
| XCSoar's TCP-bincom path bails after `$PFLAX,A` | XCSoar FLARM driver | Anyone trying flight download over TCP/BLE, regardless of what's on the other end |
| LXNAV FlarmLink filters binary protocol | LXNAV ESP32 firmware on PowerMouse+ | Users via FlarmLink WiFi/BT |

For a FlarmLink-attached PowerMouse+ via XCSoar to work, **both**
would have to be fixed. LXNAV would need to add binary protocol
pass-through in FlarmLink (per their reply, they haven't); XCSoar
would need to drive bincom over TCP (currently bails).

LXNAV's part is closed-source firmware on their hardware. We can't
fix it.

## Strategic angle for this project

If XCSoar's TCP-bincom path gets fixed, **ClassicFlarmBridge becomes
a complete workaround for the FlarmLink limitation**:

```
XCSoar  →  TCP/WiFi  →  ClassicFlarmBridge  →  RS-232  →  PowerMouse(+)
                        (clean passthrough)
```

PowerMouse has multiple data ports — FlarmLink can keep its WiFi/BT
on its own port; our bridge sits on a different port via RS-232.
Pilot gets FlarmLink's traffic display *and* our bridge's
flight-download path simultaneously.

Worth keeping in marketing copy: *"ClassicFlarmBridge: gets you the
FLARM features your FlarmLink doesn't."*

## Investigation outline (when revisiting in XCSoar)

Repo at a local XCSoar checkout. Already
contributed there (PR #2427 for the LX160 driver).

1. **Reproduce on the bench** with verbose logging:
   - In XCSoar, enable NMEA logger + port debug mode (per lordfolken's
     standard request in #2421).
   - Connect XCSoar to bridge over TCP, click Download flight list.
   - Capture XCSoar's `xcsoar.log` + `*.nmea.log`.
   - Match against our bridge byte trace.
2. **Read the FLARM driver** at `~/src/XCSoar/src/Device/Driver/FLARM/`.
   - Find post-`$PFLAX,A` code path.
   - Look for transport-type checks (e.g. `dynamic_cast<SerialPort*>`,
     `is_serial`, etc.) that would bail on TCP/network port objects.
   - Look for the first `0x73` send and what guards/state-machine it
     sits behind.
3. **Diff against the working UART path.**
   - lordfolken: *"the current implementation is generally successfully
     downloading flights from both classic and powerflarms."* — that's
     via UART/IOIO. If TCP-bincom works for *any* FLARM in any setup,
     the failure is environment-specific. If it never works for TCP,
     the gate is universal.
4. **Test through our bridge** (RS-232 to a real PowerMouse, no
   FlarmLink) — we're a clean TCP-FLARM proxy and a proper test bed.

## Caveats for the future investigator

- **PowerMouse vs PowerMouse+.** Issue #2421 is a PowerMouse+; we have
  a PowerMouse. LXNAV's "Powermouse+ is not implemented" comment is
  about FlarmLink, not the bincom protocol — irrelevant to our RS-232
  path. PowerMouse and PowerMouse+ behave identically on RS-232 from
  the bincom-protocol angle.
- **No AI co-author trailer when committing to XCSoar.** Memory:
  `feedback_no_claude_coauthored_by.md`. Lordfolken asked on PR #2427
  (2026-04-26).
- **WSL XCSoar push trick.** Memory:
  `reference_wsl_xcsoar_push_trick.md`. WSL has no `gh` /
  credential helper; route the push through Windows git on the
  `\\wsl.localhost\...` UNC path.

## Status of this repo's part

ClassicFlarmBridge does the right thing. No firmware change needed
here for #2421. If we want to nudge upstream we can:

- Add a comment on #2421 with our bench evidence (showing the same
  failure mode reproduces against a non-FlarmLink RS-232 path —
  argues for a XCSoar-side bug, not a FlarmLink-only filter issue).
- Or open a separate XCSoar issue specifically for "FLARM bincom over
  TCP transport bails after PFLAX,A" with our trace as evidence.

Both are out of scope for the bridge firmware; they belong to a future
XCSoar session.
