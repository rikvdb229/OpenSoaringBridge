# OpenSoaringBridge V3 — Firmware Roadmap

**Companion to**: [2026-05-08-v3-spec.md](2026-05-08-v3-spec.md), [2026-05-08-v3-schematic-guide.md](2026-05-08-v3-schematic-guide.md), [2026-05-08-v3-layout-guide.md](2026-05-08-v3-layout-guide.md)

**Phasing**: V1 (current) → V3α (hardware adapt) → V3β (multi-port) → V3γ (native protocol drivers, deferred).

> **Updated 2026-06-14** — for the fab-ready **V3.1** board (charge-port
> AP22653 rework + full designator re-annotation). **No firmware change is
> *required* for the rework: V1/V3 firmware still runs UNCHANGED on V3.1.**
> Two things changed for firmware authors:
> 1. **Designator re-annotation** (silkscreen/schematic refs only — GPIOs
>    unchanged): ESP32-S3 `U3→U4`, AMS1117 LDO `U2→U3`, **new** AP22653
>    charge switch `U2`, MAX3232 #1 (FLARM ch1 + INSTR2 ch2) `U4→U7`,
>    MAX3232 #2 (INSTR1) `U4b→U8`, USBLC6 USB ESD `D5→D4`, DPDT PROG/RUN
>    slide switch `SW3→SW1`, BOOT/RESET tact buttons `SW1/SW2→SW2/SW3`.
> 2. **New optional firmware-relevant input**: AP22653 charge-fault on
>    **IO38** — see the V3α "α.7 — charge-fault input (optional)" item
>    below. Non-blocking; IO38 was a free spare and is now wired to
>    `CHARGE_FAULT`.

---

## V1 — Current shipping firmware (unchanged)

**Status**: code-complete, in QA. No firmware changes for V3 hardware compatibility — V1 runs unchanged on V3 / V3.1 PCB **Classic SKU** (U8/SW1/P3 unstuffed).

**Capabilities**:
- FLARM J1/J2 passthrough (bincom + NMEA)
- INSTR P2 bidirectional (LX160 / vario)
- WiFi AP + STA, BLE, TCP, SD card, OTA
- Portal: pilot/aircraft, declarations, IGC download/archive
- Existing components: `flarm_session`, `bincom`, `router`, `instr_bus`, `nav_emitter`, `rmb_arbiter`, `tcp_nmea`, `ble_nmea`, `ws_server`, `http_api`, `sd_store`, `task_lib`, `pilot_lib`, `wp_lib`, `config_store`, `telemetry`

**Ships first**: validates code base, gathers field data, no scope-expansion delays.

---

## V3α — Hardware adaptation (~3 days)

**Goal**: V1 functional behavior on fully-stuffed V3 hardware. Pure adaptation, no new features.

### Checkpoints

#### α.1 — `CFB_PCB_REVISION` Kconfig

Add Kconfig choice:
```
choice CFB_PCB_REVISION
    prompt "PCB revision"
    default CFB_PCB_REV_V2
    config CFB_PCB_REV_V2
        bool "v2 (2-port, H1 programming header)"
    config CFB_PCB_REV_V3
        bool "V3 (3-port, USB-Serial-JTAG, SW1 PROG/RUN)"
endchoice
```

All V3-specific code paths gate on `#ifdef CONFIG_CFB_PCB_REV_V3`. Allows the same firmware tree to build for either PCB during transition.

**Done when**: clean build for both Kconfig choices on host CMake + `idf.py build`.

#### α.2 — UART0 GPIO-matrix rebind

In `app_main.cpp`, after early-init but before any RS-232 component starts:

```cpp
#ifdef CONFIG_CFB_PCB_REV_V3
    // V3 designator-role mapping (silkscreen names match the as-laid-out PCB,
    // with INSTR1 on the left connector P2 and INSTR2 on the right P3). The
    // physical traces have INSTR1 wired to U8 and INSTR2 wired to U7 ch2 —
    // we keep those traces and assign roles to the matching UART block here.
    // (V3.1 re-annotation: old draft U4b→U8 for INSTR1, U4→U7 for INSTR2.)

    // INSTR1 (U8 on left/P2): rebind UART0 to IO13/IO14 via GPIO matrix.
    uart_config_t u0_cfg = {
        .baud_rate = 9600,
        .data_bits = UART_DATA_8_BITS,
        .parity    = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    ESP_ERROR_CHECK(uart_param_config(UART_NUM_0, &u0_cfg));
    ESP_ERROR_CHECK(uart_set_pin(UART_NUM_0,
        GPIO_NUM_14,  // TX → U8 T1IN  (was Status LED in v2; relocated to IO48)
        GPIO_NUM_13,  // RX ← U8 R1OUT (was INSTR_RX in v2)
        UART_PIN_NO_CHANGE,
        UART_PIN_NO_CHANGE));
    // Note: TX is on IO14, RX on IO13 — that's the U8 channel-1 pinout.

    // INSTR2 (U7 ch2 on right/P3): UART2 takes the IO11/IO12 pair (closes the
    //   v2 IO11 gap on the left edge).
    //   v2: UART2 TX=IO12, RX=IO13 (single INSTR port)
    //   V3: UART2 TX=IO11, RX=IO12 (now the INSTR2 role)
    ESP_ERROR_CHECK(uart_set_pin(UART_NUM_2,
        GPIO_NUM_11,  // TX → U7 T2IN
        GPIO_NUM_12,  // RX ← U7 R2OUT
        UART_PIN_NO_CHANGE,
        UART_PIN_NO_CHANGE));

    // Status LED relocated from IO14 → IO48 (frees IO14 for INSTR1_TX_TTL on UART0)
    // (status_led component initialization handles GPIO selection via Kconfig
    //  CFB_STATUS_LED_GPIO=14 for V2, =48 for V3)
    ESP_ERROR_CHECK(uart_driver_install(UART_NUM_0, 1024, 1024, 0, NULL, 0));
#endif
```

Boot ROM still uses the silicon-default UART0 pads briefly during pre-firmware phase — those messages have nowhere to go on V3 (no H1) but flashing still works because USB-Serial-JTAG is the active host path during programming.

**Done when**: INSTR1 TTL signal verified on IO13/IO14 (UART0 → U8 → P2), INSTR2 TTL on IO11/IO12 (UART2 → U7 ch2 → P3), Status LED operational on IO48 — all with logic analyzer; no boot crash.

#### α.3 — `esp_log` redirect to WS + SD

Replace UART0 console output with a custom log sink:

```cpp
static int my_log_sink(const char* fmt, va_list args) {
    char buf[256];
    int n = vsnprintf(buf, sizeof(buf), fmt, args);
    ws_server::push_log(buf, n);          // /ws/log endpoint
    sd_store::append_log(buf, n);         // rolling 1 MB log file
    #ifdef CONFIG_CFB_PCB_REV_V3
        // also keep USB-CDC console output via native USB-Serial-JTAG
        // (handled automatically by ESP_CONSOLE_USB_SERIAL_JTAG)
    #endif
    return n;
}

// in app_main:
esp_log_set_vprintf(my_log_sink);
```

**Done when**: `idf.py monitor` shows live log messages over USB-CDC; portal `/ws/log` carries timestamped messages; SD card has rolling `/log/openbridge.log` file.

#### α.4 — Console redirect to USB-Serial-JTAG

```
sdkconfig:
  CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=y
  CONFIG_ESP_CONSOLE_UART_NONE=n
```

Boot ROM messages and panic backtraces route to native USB. Available whenever USB1 is plugged in to a PC and SW1 is in PROG mode.

**Done when**: panic test (`abort()`) produces a backtrace visible in `idf.py monitor` over USB-CDC.

#### α.5 — Regression test

Run all existing host_tests:

```powershell
cd firmware\host_tests
foreach ($suite in (ls -Directory)) {
    cd $suite.Name
    cmake -B build && cmake --build build && ctest --test-dir build
    cd ..
}
```

Expected: all suites pass. No new tests yet — V3α is pure hardware adaptation.

**Done when**: 100% host-test pass on Kconfig=`V3` build, identical to `V2` build pass rate.

#### α.6 — On-target validation

Bench-test on breadboard prototype:

- [ ] Power-on with 12V on P1, no USB → status LED, BLE adv, WiFi AP appear
- [ ] Plug FLARM into J1, verify NMEA stream on TCP 2000
- [ ] Plug LX160 into P2, verify NMEA stream on TCP 8880 (V3 default; was 4000 in V1)
- [ ] Loopback test on P3 (TX→RX with jumper wire), verify echo
- [ ] SW1 → PROG, plug USB to PC, verify USB-CDC enumeration + `idf.py monitor`
- [ ] SW1 → RUN, plug phone to USB1, verify DCP charging (AP22653 charge switch U2)
- [ ] Charge-fault input: pull IO38 low (or trip current-limit on USB-A) → firmware reads `CHARGE_FAULT` asserted (see α.7)

**Done when**: all 6 bullets pass on breadboard.

#### α.7 — Charge-fault input on IO38 (optional / non-blocking)

**New in V3.1.** The AP22653 USB-A charge switch (**U2**) reports faults on
its open-drain, active-LOW `FAULT#` pin. Wiring: `U2.FAULT#` → net
`CHARGE_FAULT` → R6 (10 kΩ pull-up to +3V3) **and** → ESP32 **U4 IO38**
(pin 31). IO38 was previously a free spare; it is now the charge-fault
input. (It is NOT a JTAG pin — IO39–42 remain free for pin-JTAG.)

This item is **optional and does not block any release** — V1/V3 firmware
runs unchanged on V3.1 without it. It only adds charge-port fault
visibility:

```cpp
#ifdef CONFIG_CFB_PCB_REV_V3
    // CHARGE_FAULT on IO38: external 10 kΩ pull-up (R6) present, so no
    // internal pull needed. High = charge OK, Low = charge fault
    // (current-limit / thermal / reverse event on the USB-A port).
    gpio_config_t fault_cfg = {
        .pin_bit_mask = 1ULL << GPIO_NUM_38,
        .mode         = GPIO_MODE_INPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,   // R6 external pull-up
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_ANYEDGE,     // optional: edge for surfacing
    };
    ESP_ERROR_CHECK(gpio_config(&fault_cfg));
    // bool charge_fault = (gpio_get_level(GPIO_NUM_38) == 0);
#endif
```

Optionally surface the fault — log it, blink the status LED (IO48), or
expose it on the portal — so a charge-port fault is visible to the user.
The AP22653 is the **auto-recovering (non-latching)** variant, so the
fault clears itself when the condition clears (no replug / no reboot
needed); firmware should treat `CHARGE_FAULT` as a live level, not a
latched event.

**Done when** (if implemented): IO38 reads High in normal charging, reads
Low when the USB-A current-limit / thermal fault is tripped, and recovers
to High on its own once the fault clears.

### V3α total effort: ~3 days including bringup (α.7 optional, ~½ day if taken).

---

## V3β — Multi-port architecture (~5 weeks calendar / ~25 dev days)

**Goal**: full multi-instrument support per V3 spec. New abstractions, generalizations, UI.

### Checkpoints

#### β.1 — `port_cfg[3]` generalization (2 days)

**Files**: `firmware/components/config_store/`, `firmware/components/router/`, `firmware/components/http_api/src/routes_config.cpp`

Replace single `instr_filt` with array:
```cpp
struct PortConfig {
    uint32_t baud_rate;
    uint8_t  filter_mode;      // 0=Off, 1=AllTrafficGps, 2=GpsOnly, 3=TrafficOnly, 4=raw
    uint8_t  role;             // 0=disabled, 1=instrument_in, 2=adsb_out, 3=logger, 4=auto
    uint8_t  detected_family;  // 0=unknown, 1=FLARM, 2=LX, 3=CAI, 4=Volks, 5=GenericGPS
    char     detected_id[32];
    bool     auto_detect_enabled;
    bool     forward_waypoint; // emit $GPRMB (active nav target) to this port
};

extern PortConfig g_port_cfg[3];   // [0]=FLARM (J1/J2), [1]=INSTR1 (P2), [2]=INSTR2 (P3)
```

`forward_waypoint` defaults:
- `port_cfg[0]` (FLARM): **always false, UI-gated** — FLARM doesn't consume waypoint NMEA usefully
- `port_cfg[1]` (P2 instrument): **true** when `role=instrument_in`, false otherwise
- `port_cfg[2]` (P3): **true** when `role=instrument_in`, false otherwise (e.g. ADS-B-out gets only GPS, no GPRMB)

The existing `nav_emitter_task` (in [router.cpp](../../firmware/components/router/src/router.cpp)) currently writes `$GPRMB` only to UART2. V3β generalizes it to iterate `g_port_cfg[1..2]` and emit to any port with `forward_waypoint=true`. The `rmb_arbiter` ([rmb_arbiter](../../firmware/components/rmb_arbiter/)) selection logic stays unchanged — it still chooses the active source (portal-set default vs. external XCSoar/SeeYou override per project_bridge_gprmb_strategy_2026-04-25.md (a private working note)) — it just emits to multiple ports now.

**Value capture**: this single setting unlocks the "WiFi-enable a legacy LX 7000/8000/9000" use case. User wires LX nav-computer to P2, gets:
- WiFi/BLE/TCP NMEA stream to phone (XCSoar, SeeYou, etc.)
- IGC download via XCSoar passthrough (already infrastructure-complete)
- Active waypoint forwarding from phone-set targets back to LX display
- Can be combined with FLARM on J1/J2 in the same install

This effectively turns OpenSoaringBridge into a WiFi adapter for any legacy soaring instrument — €100–200 retail value per board.

NVS migration: from V1 schema (`cfb_cfg:instr_filt`) to V3 schema (`cfb_cfg:port_cfg` blob). Use existing migration framework per project_phase_1_2_refactor_state_2026-04-27.md (a private working note). Migration writes:
- `port_cfg[0]`: defaults for FLARM (always)
- `port_cfg[1]`: copies V1's `instr_filt` value into `filter_mode`, sets `baud_rate=4800`, `role=instrument_in`
- `port_cfg[2]`: defaults to `role=disabled`, all fields zero (user can enable via wizard or settings)

**Done when**: config persists across reboot, V1→V3 migration tested with bench-imaged flash.

#### β.2 — TCP per UART (2 days)

**Files**: `firmware/components/tcp_nmea/`

**V3 port allocation** (changed from V1):

| Slot | V1 default | **V3 default** | Reason |
|---|---|---|---|
| FLARM (J1/J2) | 2000 | **2000** | unchanged — de facto industry standard |
| INSTR1 (P2) | 4000 | **8880** | re-grouped into 8880-family for clarity |
| INSTR2 (P3) | (didn't exist) | **8881** | sequential with INSTR1 |
| (V4 reserve) | — | 8882 | future 4th port |

Mental model: "FLARM lives at 2000, all instruments live in the 8880-family." Both INSTR1 and INSTR2 in the same numerical neighborhood reflects their symmetric role in firmware (`port_cfg[1]` and `port_cfg[2]`).

**Why these specific values**: XCSoar's device-config UI has a fixed dropdown of preset TCP ports — only `4353 / 10110 / 4352 / 2000 / 4000 / 23 / 8880 / 8881 / 8882` ([DeviceEditWidget.cpp:47-58](a local XCSoar checkout Custom ports require manual XML profile edit. All three V3 defaults are in this dropdown — zero-friction XCSoar setup.

**V1 → V3 migration**: V1 users with port 4000 in their existing XCSoar configs change one dropdown value to 8880 when migrating to V3. The portal's NVS migration step displays a one-time notification: *"INSTR1 default port changed from 4000 to 8880 in V3. Update your XCSoar device profile if needed."*

**Portal port-selector UI** (V3β implementation): per-port dropdown limited to XCSoar's 9 preset values plus a "Custom (advanced)" escape hatch that allows free-form integer entry. Custom-port selections trigger a warning: *"Custom ports work with OpenSoaringBridge but XCSoar GUI users will need to edit their profile XML manually."* Default selections: FLARM=2000, INSTR1=8880, INSTR2=8881.

Each listener bound to one UART:
- Inbound NMEA writes only to that UART
- Outbound bytes from that UART only go to that listener's clients
- No cross-talk between port listeners

Add `/api/portmap` endpoint:
```json
{
  "port_2000": { "uart": "J1J2", "role": "FLARM", "detected": "PowerMouse" },
  "port_8880": { "uart": "P2",   "role": "instrument_in", "detected": "LXNAV LX9000" },
  "port_8881": { "uart": "P3",   "role": "adsb_out",      "detected": "Trig TT22" }
}
```

**Done when**: tcpdump on each port shows only that port's traffic; portal portmap endpoint returns correct mapping.

#### β.3 — `gps_arbiter` component (4 days)

**Files**: `firmware/components/gps_arbiter/` (new), modeled on existing `rmb_arbiter`.

Header:
```cpp
namespace gps_arbiter {
    enum class Source { kJ1J2 = 0, kP2 = 1, kP3 = 2 };

    void offer_sentence(Source src, std::string_view sentence);

    std::string_view best_gpgga();
    std::string_view best_gprmc();

    void pin_source(std::optional<Source>);
    Source active_source();

    struct SourceStatus {
        Source src;
        bool   has_fix;
        uint8_t fix_quality;  // NMEA GGA field 6
        uint8_t satellites;
        uint64_t last_seen_ms;
    };
    std::array<SourceStatus, 3> all_sources();
}
```

Selection rules:
1. If user pinned: use that source unless `last_seen_ms > 5000` (stale) → fall back to auto
2. Auto: highest fix_quality (4=DGPS > 1=fix > 0=invalid)
3. Tie break: highest satellite count
4. Tie break: most recent timestamp

Stale source aged out after 5 s.

Tests in `host_tests/gps_arbiter/`: stale-fallback, switching on quality change, pinning, multi-source convergence.

**Done when**: unit tests cover all selection paths; bench test with 2 simultaneous GPS sources confirms correct switching.

#### β.4 — NMEA fingerprinter (3 days)

**Files**: `firmware/components/nmea_fingerprint/` (new)

```cpp
namespace nmea_fingerprint {
    enum class DeviceFamily {
        kUnknown = 0,
        kFLARMClassic,
        kPowerFLARM,
        kLXNAVNav,        // LX 7000/8000/9000
        kLXNAVVario,      // V7, S-series, LX1600
        kCambridge,       // CAI 302
        kVolkslogger,
        kIMI,
        kGenericGPS,
    };

    struct Detection {
        DeviceFamily family;
        std::string vendor;
        std::string model;
        std::string sw_ver;
    };

    std::optional<Detection> identify(std::span<const std::string> recent_sentences);
}
```

Identification rules:
- `$PFLAU` + `$PFLAA` → FLARM family; identify Classic vs Power via subsequent `$PFLAC,R,DEVTYPE` + CAP probe
- `$LXWP0` + nav-style $GPGGA from same source → LXNAV nav (LX 7000/8000/9000)
- `$LXWP0` only, no GPS, with `$LXVF` or `$PLXVF` → LXNAV vario
- `$PCAID` → Cambridge CAI 302
- `$PGCS` → Volkslogger
- `$IMI` family sentences → IMI Erixx
- GPGGA/GPRMC only → generic GPS source

Test fixtures: NMEA captures from each device family in `host_tests/nmea_fingerprint/fixtures/`.

**Done when**: 95%+ correct identification on fixture corpus; ambiguous cases return `kUnknown` with reason.

#### β.5 — Multi-target declaration (2 days)

**Files**: `firmware/components/http_api/src/routes_declaration.cpp`, `firmware/components/declaration/` (new)

Existing FLARM declaration encoder stays. Add dispatch:

```cpp
struct DeclarationTarget {
    Port      port;
    DeviceFamily family;
    bool      enabled;
};

struct DeclarationResult {
    Port port;
    bool success;
    std::string error;  // empty on success
};

std::vector<DeclarationResult> send_declaration(
    const Task& task,
    std::span<const DeclarationTarget> targets);
```

Per-family encoders stub out for V3β release (only FLARM implemented). Other families return `success=false, error="not yet implemented"`. UI grays out unsupported families.

Portal UI delta: replace single "Send to FLARM" button with checkbox list per `port_cfg[].detected_family` IGC capability.

**Done when**: portal sends declaration to FLARM via existing path, UI correctly gates checkboxes by detected family.

#### β.6 — First-boot wizard (4 days)

**Files**: `firmware/components/http_api/assets/wizard.html`, `firmware/components/http_api/src/routes_wizard.cpp`

Six-step wizard at `/wizard`, linked from settings if `cfb_cfg:wizard_complete=false`:

1. **WiFi setup** — existing AP-mode flow, embed
2. **J1/J2 FLARM detect** — autobaud + `$PFLAU` fingerprint, "Detected: PowerMouse 7.40, IGC-capable" → confirm/skip
3. **P2 detect** — autobaud + NMEA fingerprint → "Detected: LXNAV LX9000, IGC-capable" → role + filter prompts → confirm/skip; **on skip: port_cfg[1].role = disabled**
4. **P3 detect** — same as P2; **on skip: port_cfg[2].role = disabled**
5. **GPS arbiter** — only shown if >1 GPS source detected; radio buttons: Auto / J1J2 / P2 / P3
6. **Pilot/aircraft** — existing form + multi-target declaration enable checkboxes

Wizard writes to `g_port_cfg`, sets `wizard_complete=true`. Power users access "Advanced Settings" link to bypass wizard.

**Done when**: fresh-imaged device with no existing config goes through wizard, all 6 steps work, completed config persists across reboot.

#### β.7 — Multi-device flight scan + concurrent download (3 days)

**Files**: `firmware/components/http_api/src/routes_flights.cpp`, `firmware/components/flight_scanner/` (new), `firmware/components/http_api/assets/flights.html`

Generalize the existing FLARM-only flight list/download into a per-port scan.

**Architecture**:

```
GET /api/flights
    │
    ├─► flight_scanner::scan(Port::J1J2)  ──► FLARM bincom flight list
    │                                          (existing flarm_session::list_flights)
    │
    ├─► flight_scanner::scan(Port::P2)    ──► LX command-mode (V3γ) /
    │                                          CAI 302 (V3γ) / etc.
    │
    └─► flight_scanner::scan(Port::P3)    ──► same dispatch, different UART
                                               │
                                               ▼
                                       merged JSON response:
                                       [
                                         { "source": "FLARM",  "device": "PowerMouse",
                                           "index": 0, "date": "2026-05-07",
                                           "duration": "4:12", "size_kb": 142, ... },
                                         { "source": "LX9000", "device": "LXNAV LX9000",
                                           "index": 5, "date": "2026-05-07",
                                           "duration": "4:12", "size_kb": 318, ... }
                                       ]
```

Per-device scans run in parallel via 3 dedicated tasks. WS endpoint `/ws/scan_progress` reports per-source state (`{"port":"P2","status":"scanning","found":3}`).

**Multi-select download** via `POST /api/archive`:
```json
{
  "selections": [
    { "source": "FLARM",  "index": 0 },
    { "source": "FLARM",  "index": 2 },
    { "source": "LX9000", "index": 5 }
  ]
}
```

Per-source download tasks dequeue selected indices and download serially within their source. Cross-source is parallel: total wall-clock = `max(t_flarm, t_lx9000)`, not the sum.

**SD output**: each flight written to its own IGC file using existing filename convention per project_igc_filename_convention (a private working note), extended for non-FLARM sources:
- FLARM IGC-approved: `YYYY-MM-DD-XFL-IGCSER-NN.igc`
- FLARM Classic (non-IGC): `YYYY-MM-DD-flarm-FULLSER-NN.igc`
- LX classic (V3γ): `YYYY-MM-DD-LXN-SER-NN.igc`
- CAI 302 (V3γ): `YYYY-MM-DD-CAI-SER-NN.igc`
- (extend per-family as drivers ship)

**Portal UI**: merged list view with source-tagged badges per flight row, filter dropdown ("All sources" / "FLARM only" / "LX9000 only"), multi-select checkboxes, "Download selected" button. Progress indicator shows per-source status during concurrent download.

**ESP32-S3 capacity**: 3-source concurrent download = ~30 KB SRAM (well within budget), ~5% CPU (I/O bound), ~150 KB/s aggregate SD write (15-100× headroom). No architectural risk.

**V3β scope**: scan + multi-select UI infrastructure ships with FLARM as the only working source. V3γ adds non-FLARM device scanners as protocol drivers come online — same generic UI handles all sources transparently.

**Done when**:
- `/api/flights` returns merged JSON with `source` field per entry
- `/api/archive` accepts multi-source selection list
- Portal UI renders merged list with source badges and per-source filter
- WS progress reports per-source scan/download state
- V3γ-side scanners land in dispatch as `flight_scanner::scan(Port)` strategy implementations without UI changes

---

#### β.8 — Advanced "Settings → Ports" page (2 days)

**Files**: `firmware/components/http_api/assets/settings_ports.html`

Per-port editing form with all `PortConfig` fields exposed:
- Baud rate (dropdown common + custom)
- Filter mode (dropdown)
- Role (dropdown)
- Detected family (read-only display + "force redetect" button)
- Detected ID (read-only)
- Auto-detect toggle

Plus full `gps_arbiter` view (all 3 sources with live fix-quality, satellite count, last-seen timestamps), source-pinning UI, and a "force best-fix" override.

**Done when**: power user can configure any port from scratch without going through wizard; live arbiter view updates via `/ws/gps_arbiter` push.

#### β.9 — Integration testing (4 days)

Bench scenarios:
- FLARM only (J1/J2): V1-equivalent behavior
- FLARM + LX9000 (J1/J2 + P2): both detected, GPS arbiter prefers LXNAV (better fix quality typically), declarations send to both
- FLARM + LX160 + Trig TT22 (J1/J2 + P2 + P3): LX160 at 4800, Trig at 9600, independent baud confirmed
- LX9000 only (P2, no FLARM): bridge runs without FLARM, GPS comes from LXNAV
- ADS-B-out scenario (P3 as TX-only): GPS arbiter sends best-fix to P3 only, no NMEA from P3
- Wizard skip P3: port disabled, no traffic on UART0
- Per-port `forward_waypoint`: GPRMB emits to P2 only, P3 only, both, or neither based on `port_cfg[]`
- Multi-source flight scan (FLARM + V3γ-shipped device): merged list with source tags, multi-select download serializes within source but parallelizes across sources

**Done when**: all 8 scenarios pass, no regressions vs V1 in single-FLARM setup.

#### β.10 — Documentation + migration guide (2 days)

- Update [README.md](../../README.md): rename to OpenSoaringBridge, add multi-port description
- New [user-manual.md](../user-manual.md, TBD): wizard walkthrough, settings reference, recovery procedure
- New [docs/upgrade-from-v1.md](../upgrade-from-v1.md, TBD): hardware swap, firmware reflash, NVS migration
- Update [v2-pinout.md](../v2-pinout.md) → archive as v2-pinout.md, create v3-pinout.md

### V3β total: ~28 dev-days, ~6 calendar weeks.

---

## V3γ — Native protocol drivers (deferred, gated on collaborators)

Each adds ~1–2 weeks of work + bench validation against real hardware. Order driven by collaborator demand.

### γ.1 — LX command-mode (LX 7000/8000/9000, Colibri, LX20)

**Effort**: ~2 weeks
**Reference**: XCSoar `Device/Driver/LX/Logger.cpp` + `Convert.cpp` (LXN→IGC), `Declare.cpp`

Components:
- `firmware/components/lx_protocol/` — port from XCSoar
- `firmware/components/lx_logger/` — IGC download with bulk-baud-bump (38400/57600 mid-session)
- `firmware/components/lx_declare/` — `WRITE_FLIGHT_INFO` + `WRITE_CONTEST_CLASS`
- LXN→IGC converter for SD storage

**Done when**: bench-validated against real LX9000, IGC files match XCSoar's downloads bit-for-bit.

### γ.2 — CAI 302 (Cambridge)

**Effort**: ~2 weeks
**Reference**: XCSoar `Device/Driver/CAI302/Protocol.cpp` + `Logger.cpp` + `Declare.cpp`

CAI 302 is text-based, simpler than LX. Same component pattern.

**Done when**: bench-validated against real CAI 302.

### γ.3 — IMI Erixx

**Effort**: ~1.5 weeks
**Reference**: XCSoar `Device/Driver/IMI/Protocol/`

Includes binary protocol + IGC.cpp converter.

### γ.4 — Volkslogger

**Effort**: ~1 week
**Reference**: XCSoar's Volkslogger driver

### γ.5 — Future devices

EW MicroRecorder, Flytec, FlymasterF1, BorgeltB50 — order driven by user demand. Not committed.

---

## V3 firmware infrastructure already shipped

The following do NOT need new development for V3 — they're V1 infrastructure that already supports multi-device once the protocol drivers exist:

- **IGC download to SD**: `FlarmDevice::download_flight_chunked()` ([session.cpp:242](../../firmware/components/flarm_session/src/session.cpp#L242)) shows the pattern
- **`/api/flights/<idx>` + `/api/archive`**: REST endpoints + multipart download + SSE progress ([routes_flights.cpp](../../firmware/components/http_api/src/routes_flights.cpp))
- **SD archive mirror**: `sd_store::archive_mirror_enabled()`
- **WS progress**: `ws_server::archive_progress()`
- **IGC filename convention**: documented per project_igc_filename_convention.md (a private working note)
- **OTA**: dual 4 MB slots, rollback, `/api/ota` ([partitions.csv](../../firmware/partitions.csv))

V3γ work is per-family protocol code slotting into existing infrastructure, not new plumbing.

---

## Total V3 firmware effort summary

| Phase | Effort | Calendar | When |
|---|---|---|---|
| V3α | 3 days | 1 week | After breadboard arrives |
| V3β | 28 days | 6 weeks | After V3α validated |
| V3γ.1 (LX) | 10 days | 2 weeks | When collaborator with LX hardware signs up |
| V3γ.2 (CAI) | 10 days | 2 weeks | When collaborator with CAI hardware signs up |
| V3γ.3 (IMI) | 7 days | 1.5 weeks | When collaborator signs up |
| V3γ.4 (Volks) | 5 days | 1 week | When collaborator signs up |
| **Through V3β release** | **~31 days** | **~7 weeks** | First public V3 firmware |
| **Through full V3γ** | **~63 days** | **~3.5 months** | Complete OpenSoaringBridge feature set |

V1 ships unchanged in parallel — no V3 work blocks V1 release.

---

## References

- Schematic guide: [2026-05-08-v3-schematic-guide.md](2026-05-08-v3-schematic-guide.md)
- Layout guide: [2026-05-08-v3-layout-guide.md](2026-05-08-v3-layout-guide.md)
- Memory: project_v2_5_three_port_pivot_2026-05-08.md (a private working note)
- XCSoar drivers (reference for V3γ): a local XCSoar checkout
- ESP-IDF UART matrix: ESP-IDF programming guide `peripherals/uart.html` + ESP32-S3 datasheet §5.4
