# Charge-port firmware control (V3.2 rev d), 2026-10-29

Firmware for the CHG_EN line and the VBUS_SENSE divider that rev d adds: the
user can switch the USB-A port on and off, the firmware sheds it on high die
temperature, and a short or hard overload backs it off. The board is not fabbed yet, so only host tests and builds
have checked this; it is not bench-validated. Hardware: release
`EDA/*_2026-10-30` (commit f7d3a89).

## Hardware it relies on

| Net | ESP32-S3 | Behaviour |
|---|---|---|
| `CHG_EN` | IO40 (MTDO pad) | → U2 AP22653 EN, active-high, **R19 10 kΩ pull-up**. Released = on. |
| `CHARGE_FAULT` | IO38 | ← U2 FAULT#, active-low, R5 10 kΩ pull-up. |
| `VBUS_SENSE` | IO2 (ADC1_CH1, module pin 38) | ← USB_VBUS through R20 100 kΩ / R21 100 kΩ, C30 100 nF to GND at the pin. Ratio 0.5, τ ≈ 5 ms; read at 12 dB attenuation with curve-fitting calibration. |

U2 switches in ≤ 1 ms (off) and ≤ 4 ms (on). The limit is ≈ 1 A.

## Design

- **Component:** `firmware/components/charge_port/`.
  - `logic.{hpp,cpp}`: the pure `Controller`. It is host-tested in
    `host_tests/charge_port/`.
  - `charge_port.cpp`: the ESP driver. It polls every 500 ms.
  - It replaces the old `charge_fault_task` in `app_main` and the
    `telemetry/charge` atomic.
- **EN is driven open-drain and never driven high.**
  - On: the pin is released and R19 holds EN high. Off: the pin is pulled low.
  - Reset, a panic reboot and firmware that never runs `init()` all leave the
    port **on**.
  - At boot, the port is on until `charge_port::init()` applies the stored
    setting. That happens right after `board_ui::start()`, about 1 s in,
    after any recovery-button gesture.
- **Board gating:** the pins come from `app_main`.
  - V3.2 (`CONFIG_CFB_PCB_V3_2`): EN on IO40, FAULT# on IO38, VBUS on IO2.
  - V3.1: FAULT# only, and the port reports `control:false`.
  - V2: die temperature only.
- **Effective state:** `on = user && !thermal && !backoff`. With no EN line it
  is always on.

### Thermal shedding (ESP32-S3 internal sensor, 20–100 °C range, ±2 °C)

| | Threshold | Hold |
|---|---|---|
| Shed | die ≥ **85 °C** | 10 s continuous |
| Restore | die ≤ **75 °C** | 120 s continuous |

The die runs about 15–25 °C above the air inside the box with the AP up.
- At 85 °C on the die, the box is around 60–70 °C. That is at the N16R8's
  65 °C rating without ECC, and inside the 85 °C rating with PSRAM ECC, which
  is enabled in `sdkconfig.defaults`.
- The 2026-08-09 thermal audit estimates charging adds about 9 °C to the box.
  The 10 °C band therefore keeps a restore from tripping straight back.
- If the sensor gives no reading, the port fails **open** and follows the user
  setting, which matches the hardware default.
- **The die-to-box offset is an estimate.** Log `die_c` against a box
  thermocouple at bring-up and move the thresholds in `charge_port::Limits`
  if needed.

### Fault back-off

FAULT# stays low for the whole time U2 limits current, so on its own it can't
tell a phone at the ~1 A limit from a short. FAULT# says *that* U2 is
limiting; VBUS says *how hard*:

| FAULT# | VBUS | Meaning | Action |
|---|---|---|---|
| low | ≥ **4.0 V** | phone at the limit | keep charging; report `at_limit` (no LED alarm) |
| low | < **4.0 V** for **5 s** without a break | short or hard overload | back off |
| high | < 1.0 V for 2 samples, EN on | port dead (U2 / EN line) | report `no_output` + LED alarm |

- **Why 4.0 V:** phones that regulate their input current hold VBUS around
  4.4–4.6 V. Below 4 V, U2 drops more than 1 V at 1 A (more than 1 W inside
  the box) or is cycling in thermal shutdown.
  - The hardware session suggested ≥ 4 V for "at limit" and < 3.5 V for
    "short". The firmware uses one line at 4.0 V so there is no undecided band.
- **Action:** the port goes off for **5 min**, then retries. A user off→on
  toggle retries at once.
- **Fallback:** if the ADC is down (no calibration, read errors), the rule
  reverts to FAULT# low on every sample for **60 s**. In that mode a phone at
  the limit with no gap could be cycled, which is why the divider was added.

### PROG mode

`usb_serial_jtag_is_connected()` reports SOF frames from a USB host. Those
only arrive with SW1 in PROG and a host attached.
- With no 12 V, U2 sees OUT > IN through D6, so FAULT# reads low by design.
- While a host is attached, a low FAULT# is reported (`fault:true,
  usb_host:true`) but not alarmed on the LED and not counted towards a
  back-off.
- **2026-10-31 (independent review, issue 16):** while a host is attached the
  port is switched **off** (`host_off:true`, on boards with the EN line), so a
  board left on 12 V in PROG does not push 5 V into the PC's VBUS. It comes back
  as soon as the host goes, and it does not override the user setting or thermal
  shed. The ROM download stage is not covered (firmware isn't running), so the
  "PROG: unplug P1 + FLARM!" rule stays.

### Status LED

The board_ui `Fault` pattern shows for a fault that neither PROG mode nor a
phone at the limit explains, during a back-off, and for `no_output`. Thermal
shedding is not shown on the LED; it shows in the portal.

## Interfaces

- **NVS:** `cfb_cfg:chg_en` (i32, 1 = on). The schema goes **v2 → v3**, and
  `migrate_v2_to_v3` seeds the key with 1.
- **POST `/api/config`:** body `{"charge":{"enabled":bool}}`.
  - It goes through `PendingConfig::charge_enabled` / `apply_pending`.
  - It applies **live**. When `charge` is the only field, the response is
    `reboot_in_s:0` and the bridge does not reboot. Bodies with other fields
    still reboot.
  - No new HTTP route was added.
- **GET `/api/config`:** returns `"charge":{"control":bool,"enabled":bool}`,
  where `enabled` is the stored user setting.
- **`/api/status` and `/ws` status:** add a `"charge"` object, built by
  `charge_port::to_json`:
  `{"control","sense","vsense","user_on","thermal_off","backoff","host_off","on","fault",
  "at_limit","no_output","usb_host","vbus_v","die_c"}`. `vbus_v` (volts, 2
  decimals) and `die_c` are null when there is no reading. Since 2026-10-31
  `vbus_v` is also null while the port is off (unless a USB host drives VBUS):
  with U2 off, D6's reverse leakage lifts the floating USB_VBUS towards +5V when
  hot, so the reading would be a phantom. `charge_fault`
  stays for compatibility.
- **Portal:** the Device view gets a "Charge port" card. It has a live switch,
  which is hidden without an EN line, plus the port state, the fault line, the
  port voltage (hidden without VBUS sense) and the processor temperature.

## Bench checklist (when boards arrive)

1. Toggle the switch in the portal. EN (U2 pin 3) should follow, and VBUS on
   USB-A should drop and return.
2. Reboot with the setting off. The port should be on for about 1 s, then off.
   Reboot with a crash (`abort()` from the console). The port should be on
   during the reset.
3. Heat the module (hot air or an enclosure test). Check the shed and restore
   log lines and record die versus box temperature.
4. Short USB-A through a load. FAULT# should be low and VBUS near 0, and
   after 5 s the back-off should start. Check the retry after 5 min.
5. Charge a phone at the limit. Expect `at_limit:true` with VBUS ≥ 4 V and no
   back-off however long it runs. Record the VBUS it settles at.
6. Check the ADC against a meter at the USB-A pins (idle ≈ 5.08 V; there is
   no VBUS test point). Expect agreement within ~0.1 V. The install guide
   points users to the portal's `charge.vbus_v`.
7. Put SW1 in PROG with no 12 V. Expect `fault:true, usb_host:true`,
   `host_off:true, on:false`, VBUS ≈ the PC's 5 V, with no LED alarm and no
   back-off.
