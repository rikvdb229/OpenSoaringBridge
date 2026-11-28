#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>

#include "port_config/port_config.hpp"
#include "telemetry/nav.hpp"
#include "telemetry/task.hpp"

// NVS-backed persistence for device-local config (currently: nav target).
// Intended to be called once at boot by app_main.
//
// Design rule: persistence shouldn't live inside telemetry (which is the
// host-testable NMEA/parsing layer); this component is the bridge between
// those portable value types and ESP-IDF's NVS subsystem.

namespace config_store {

// Initialise NVS and run any pending schema migrations. Erases + re-inits
// if NVS reports incompatible page layout (first boot after OTA to a larger
// partition, etc.). Idempotent.
//
// Schema versioning: a `schema_ver` u32 in the cfb_cfg namespace tracks
// which on-flash layout the data was written by. On first boot of a build
// that bumps kCurrentSchemaVersion (in config_store.cpp), the registered
// migration callbacks run in order before any load_*() returns data, so
// callers always see the current layout. A pre-versioning NVS (no
// `schema_ver` key) is treated as v1 and stamped without running migrations.
// If migration fails or NVS is from a newer firmware, persistence is
// disabled (load_*/save_* all no-op + return false) so a half-applied
// schema can't corrupt user data.
void init();

// Read the persisted nav target and apply it via telemetry::set_target().
// Returns true when a stored target was loaded; false on first boot or
// read error. Safe to call before init(), but will no-op.
bool load_nav_target();

// Persist `t` so the next boot loads it. Returns true on successful write
// (and commit). Called by the nav-target HTTP handler after set_target().
bool save_nav_target(const telemetry::NavTarget& t);

// Batched-write payload for POST /api/config. Each std::optional carries
// "this field was supplied in the request body and validated"; unset
// fields are left untouched on flash. Validation (range, baud table,
// length bounds) is the caller's responsibility — apply_pending() only
// performs NVS I/O. The keys correspond 1:1 to the individual save_*
// counterparts below.
struct PendingConfig {
    std::optional<std::string> wifi_ssid;
    std::optional<std::string> wifi_pass;
    std::optional<int>         tcp_port_flarm;
    std::optional<int>         tcp_port_lx;
    std::optional<int>         baud_flarm;
    std::optional<int>         baud_instr;
    std::optional<port_config::PortArray> ports;
    std::optional<bool>        charge_enabled;
    std::optional<bool>        ble_enabled;
    std::optional<bool>        ble_include_lx;
    std::optional<int>         led_mode;   // 0 on, 1 dim, 2 off; applied live
};

// Apply all set fields under a single nvs_open(NVS_READWRITE) +
// sequence of nvs_set_* + one nvs_commit + nvs_close. The handle is
// closed on every path so an error mid-sequence discards uncommitted
// writes (NVS holds them in RAM until commit). Returns true only when
// every set field reached flash. Replaces the prior pattern of N
// independent save_* calls with N independent commits.
bool apply_pending(const PendingConfig& p);

// UART baud persistence. load_* writes the stored value into `baud` and
// returns true; returns false (leaving `baud` untouched) on first boot or
// read error. save_* persists the value and returns true on commit.
//
// Applied at boot by app_main; writable from POST /api/config.
bool load_baud_flarm(int& baud);
bool save_baud_flarm(int baud);
bool load_baud_instr(int& baud);
bool save_baud_instr(int baud);

// Instrument-port (UART2) forwarder mode. Stored as the same uint8 the
// portal dropdown emits, matching FLARM's $PFLAC,NMEAOUT vocabulary
// (FTD-014): 0=off, 1=all traffic+GPS, 2=GPS only, 3=traffic only.
// Default 2 (GPS only) keeps the LX160-class vario use case working
// at 4800 baud without the user touching anything.
bool load_instr_filter(int& filter);
bool save_instr_filter(int filter);

// Per-port configuration blob (V3 three-port model). One NVS blob holds all
// 3 ports ([0]=FLARM, [1]=INSTR1/P2, [2]=INSTR2/P3) via
// port_config::serialize/deserialize. load_port_cfg writes the stored array
// into `out` and returns true; on first boot (no blob) or a bad/old blob it
// returns false and leaves `out` untouched so the caller keeps its defaults.
// save_port_cfg persists whatever is in `p` verbatim — the runtime-only
// detected_* fields are written as-is, so routes must preserve them read-side
// (they are not authoritative config).
bool load_port_cfg(port_config::PortArray& out);
bool save_port_cfg(const port_config::PortArray& p);

// WiFi AP credentials — empty string means "use the compiled default" for
// SSID, and "no password (open AP)" for password. Password length must be 0
// or 8..63 chars for WPA2-PSK; app_main clamps / rejects on load if invalid.
bool load_wifi_ssid(std::string& ssid);
bool save_wifi_ssid(const std::string& ssid);
bool load_wifi_pass(std::string& pass);
bool save_wifi_pass(const std::string& pass);

// TCP server ports — two-port architecture (2026-04-26).
//   port_flarm: FLARM-origin NMEA + bincom passthrough (default 2000).
//   port_lx:    LX160 / instrument-origin NMEA only, no bincom (default 4000).
// Each port maps cleanly to one UART so the inbound dispatcher needs no
// sentence-type classification.
bool load_tcp_port_flarm(int& port);
bool save_tcp_port_flarm(int port);
bool load_tcp_port_lx(int& port);
bool save_tcp_port_lx(int port);

// BLE radio enable (default true on first boot — preserves prior behaviour).
// Disabling skips ble_nmea::start() entirely at boot, freeing ~21 KB heap
// and removing antenna-coex pressure for pilots who use the bridge over
// WiFi/TCP only. Reboot required.
bool load_ble_enabled(bool& enabled);
bool save_ble_enabled(bool enabled);

// BLE LX-passthrough (default false). When true, the router fans LX-port
// NMEA ($LXWP0/$LXWP2 etc.) into the BLE pipe alongside FLARM data so a
// phone client gets vario data on the same channel. Safe with the current
// non-blocking BLE tx queue: a slow link drops BLE notifies instead of
// stalling the producer task. Reboot required.
bool load_ble_include_lx(bool& include);
bool save_ble_include_lx(bool include);

// Diagnostic UART1 byte-trace flag (router::set_uart1_byte_trace). Default
// false on first boot; persisted across reboots so an in-progress
// flight-time investigation survives a power cycle. Toggleable from the
// HTTP debug endpoint without reflashing.
bool load_uart1_trace(bool& enabled);
bool save_uart1_trace(bool enabled);

// USB-A charge-port user setting (V3.2 rev d EN line, see charge_port).
// Default true; the v2->v3 migration seeds it. Written only through
// PendingConfig::charge_enabled (POST /api/config), which applies it live —
// no reboot. Thermal shedding and fault back-off are runtime-only and never
// stored.
bool load_charge_enabled(bool& enabled);

// Status / WiFi LED brightness (board_ui::LedMode): 0 = on, 1 = dim, 2 = off.
// Default 0; the v3->v4 migration seeds it. Written only through
// PendingConfig::led_mode (POST /api/config {"leds":{"mode":"on|dim|off"}}),
// applied live. Returns false for a missing or out-of-range value.
bool load_led_mode(int& mode);

// Most-recent declared task — single slot, persisted as JSON in NVS so the
// schema can grow (waypoint metadata, scoring) without a binary blob bump.
// save_recent_task() is idempotent. clear_recent_task() removes the entry
// (used by DELETE /api/recent-task). load_recent_task() returns false when
// no entry is present or on parse failure (stale schema).
bool save_recent_task(const telemetry::Task& task);
bool load_recent_task(telemetry::Task& out);
bool clear_recent_task();

// (Aircraft-identity NVS cache removed 2026-05-03. The /api/aircraft
// route is the canonical surface; the FLARM device itself owns the
// stored values via PFLAC GLIDERID/GLIDERTYPE/COMPID/COMPCLASS — see
// the planned full read/write wiring on the v1 roadmap. The dead
// save/load/clear API was never actually called from any handler.)

// SD-flash attempt cache — 32-byte sha256 of the last image we tried to
// boot-flash from /sdcard/firmware/. The boot scanner skips a candidate
// whose sha256 matches this, so a rolled-back image doesn't re-attempt
// the same broken bin every reboot. Saved BEFORE esp_ota_set_boot_partition
// so a boot crash still leaves the cache populated.
bool save_last_sd_attempt_sha256(const std::array<std::uint8_t, 32>& sha);
bool load_last_sd_attempt_sha256(std::array<std::uint8_t, 32>& out);
bool clear_last_sd_attempt_sha256();

// Factory reset — erases the entire `cfb_cfg` NVS namespace. Next boot uses
// compiled defaults. Recovery path when a mistyped WiFi credential locks
// the user out of the AP. Caller typically pairs with `esp_restart()`.
bool factory_reset();

// Erase only `wifi_ssid` + `wifi_pass`, so the AP falls back to the default
// per-device SSID and password while every other setting survives. Used by
// the V3.2 recovery button's runtime long-press. Caller pairs with
// `esp_restart()`.
bool clear_wifi_credentials();

// The unit's own WiFi password, used whenever no password has been set
// (new unit, after factory_reset() or clear_wifi_credentials()). Made from the
// hardware RNG on first use and stored in the `cfb_id` namespace, which
// factory_reset() does not touch. Format: see unit_password.hpp. False only
// when NVS does not work.
bool unit_password(std::string& out);

}  // namespace config_store
