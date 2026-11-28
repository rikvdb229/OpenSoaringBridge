#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace port_config {

enum class Role : std::uint8_t { Disabled=0, InstrumentIn=1, AdsbOut=2, Logger=3, Auto=4 };
enum class Filter : std::uint8_t { Off=0, AllTrafficGps=1, GpsOnly=2, TrafficOnly=3, Raw=4, Custom=5 };

// Sentence classes for what the bridge sends to an instrument port. One bit
// per class; a port's pass mask is the set of classes it lets through.
inline constexpr std::uint16_t kPassGga   = 1u << 0;  // position fix
inline constexpr std::uint16_t kPassRmc   = 1u << 1;  // position, speed, time
inline constexpr std::uint16_t kPassGsa   = 1u << 2;  // satellite status
inline constexpr std::uint16_t kPassPgrmz = 1u << 3;  // pressure altitude
inline constexpr std::uint16_t kPassPflau = 1u << 4;  // FLARM status and alarms
inline constexpr std::uint16_t kPassPflaa = 1u << 5;  // traffic
inline constexpr std::uint16_t kPassRmb   = 1u << 6;  // waypoint (has its own switch)
inline constexpr std::uint16_t kPassOther = 1u << 7;  // any other sentence
// The classes a pilot can tick in the portal's Custom list. RMB is not one of
// them: the Goto waypoint has its own switch (forward_waypoint).
inline constexpr std::uint16_t kPassUserBits =
    kPassGga | kPassRmc | kPassGsa | kPassPgrmz | kPassPflau | kPassPflaa | kPassOther;
enum class Family : std::uint8_t { Unknown=0, Flarm=1, Lx=2, Cai=3, Volks=4, GenericGps=5 };

struct PortConfig {
    std::uint32_t baud_rate          = 0;
    std::uint16_t tcp_port           = 0;   // TCP listener port; 0 = role default (see default_tcp_port)
    std::uint8_t  filter_mode        = 0;   // Filter
    std::uint16_t pass_mask          = 0;   // kPass* bits, used when filter_mode == Custom
    std::uint8_t  role               = 0;   // Role
    std::uint8_t  detected_family    = 0;   // Family (runtime, read-only)
    char          detected_id[32]    = {};  // runtime, read-only
    bool          auto_detect_enabled = false;
    bool          forward_waypoint   = false;
};

using PortArray = std::array<PortConfig, 3>;   // [0]=FLARM,[1]=INSTR1(P2),[2]=INSTR2(P3)

// Process-wide authoritative live port array. Single owner: this accessor
// returns a reference to one function-local static instance.
//
// BOOT-ONLY / NOT THREAD-SAFE. Use this ONLY for the single-threaded boot
// load in app_main (config_store::load_port_cfg(port_config::live_ports()))
// before any task that touches the array has started. Once tasks are running
// — the HTTP task writes on a successful POST /api/config, the nav_emitter
// task reads on every tick — ALL access must go through snapshot()/update(),
// which guard this same instance with a mutex. Reading or writing the bare
// reference post-boot is a data race.
PortArray& live_ports();

// Thread-safe accessors over the same live array live_ports() returns, guarded
// by a file-local std::mutex (builds on both host and ESP-IDF). Use these for
// all post-boot access.
//
// snapshot() returns a COPY taken under the mutex — callers read fields off the
// returned value with no further locking and never see a torn write.
// update() assigns the live array under the same mutex.
PortArray snapshot();
void update(const PortArray& p);

// Stable on-flash layout. One blob holds all 3 ports. Extend only by
// appending + bumping kPortCfgBlobVersion; never reorder.
//
// pass_mask (added 2026-11-22) takes the next 2 reserved bytes the same way:
// an older blob reads back as pass_mask==0, and Custom is a new filter value
// that no older blob holds.
//
// tcp_port (added 2026-06-18) reuses the first 2 of each port's 7 reserved
// bytes, so the blob size and version are UNCHANGED: pre-2026-06-18 blobs
// have those bytes zeroed, which reads back as tcp_port==0 ("use role
// default"), and older firmware reads the bytes as reserved and ignores
// them. Fully forward/backward compatible — no version bump required.
inline constexpr std::uint8_t kPortCfgBlobVersion = 1;
inline constexpr std::size_t  kPortCfgBlobPortSize = 48;   // bytes per port
inline constexpr std::size_t  kPortCfgBlobSize    = 1 + 3 * kPortCfgBlobPortSize;  // ver byte + 3×48

// FLARM data-port default baud rate (FLARM ships at 19200 8N1).
inline constexpr std::uint32_t kFlarmDefaultBaud = 19200;

// Default TCP listener port for a port index when its tcp_port is 0 (unset):
// [0]=FLARM 2000 (bincom-capable), [1]=INSTR1 8880, [2]=INSTR2 8881. All three
// are in XCSoar's device-config preset dropdown. Returns 0 for out-of-range.
std::uint16_t default_tcp_port(std::size_t port_index);

// The port a listener actually binds: `stored` (the per-port value) when set,
// else `legacy` (the old device key, 0 = none) when it is a valid port, else
// the role default.
std::uint16_t resolve_tcp_port(std::size_t port_index, std::uint16_t stored, int legacy);

// XCSoar's TCP-port dropdown is a fixed preset list; custom ports need an XML
// profile edit (verified 2026-05-08). The Ports tab constrains tcp_port to
// these so a user never picks a port XCSoar can't select.
bool is_valid_tcp_port(std::uint16_t port);

// The class of one NMEA line: exactly one kPass* bit, or 0 when the line is not
// a sentence (too short, or not starting with '$'). GGA / RMC / GSA / RMB match
// any talker ($GP, $GN, ...).
std::uint16_t sentence_class(std::string_view line);

// The pass mask a port runs with: the preset for `filter_mode`, or the stored
// `custom_mask` (user bits only, RMB always added) for Filter::Custom. An
// unknown filter value gives GPS only, the safe default for a 4800 baud line.
//   Off            nothing
//   AllTrafficGps  GGA RMC GSA PGRMZ PFLAU PFLAA RMB   (not "other")
//   GpsOnly        GGA RMC RMB
//   TrafficOnly    PFLAU PFLAA
//   Raw            everything
std::uint16_t pass_mask_for(std::uint8_t filter_mode, std::uint16_t custom_mask);

// The mask a port really runs with, given its role. Only an instrument is sent
// the Goto waypoint: every other role has RMB removed, whatever the filter says.
// A transponder fed as "ADS-B out" must never be handed a navigation sentence.
std::uint16_t pass_mask_for_port(const PortConfig& port);

// May an app, through this port's TCP port, put sentences on the port's wire?
// Not on an "ADS-B out" port: the transponder would transmit whatever position
// the app sent. Not on a logger or an unused port either; both only listen.
bool accepts_app_input(Role role);

// True when `line` may go out on a port running with `mask`.
bool passes(std::uint16_t mask, std::string_view line);

// Default forward_waypoint for a role (FLARM port is forced false by caller).
// Only an instrument consumes the $GPRMB active-waypoint sentence; ADS-B-out,
// logger, disabled and auto-detect ports do not forward it.
bool default_forward_waypoint(Role role);

// Build the V3 port array from the V1 instr_filt value + stored instr baud.
// port[0]=FLARM defaults (kFlarmDefaultBaud, role=default, forward=false);
// port[1]=instrument_in (instr_baud, filter=instr_filt, forward=true);
// port[2]=disabled. Used by the v1->v2 NVS migration.
PortArray migrate_from_v1(int instr_filt, std::uint32_t instr_baud);

// Render the 3 ports as the GET /api/ports JSON array. link_live[i] is the
// runtime "NMEA flowing now" flag (from the router); detected_* are echoed
// read-only. Pure string build — no allocation beyond the returned string.
std::string to_api_json(const PortArray& ports, const std::array<bool,3>& link_live);

// Serialize ports into buf[kPortCfgBlobSize]. Returns bytes written.
std::size_t serialize(const PortArray& ports, std::uint8_t* buf, std::size_t cap);
// Parse buf into ports. Returns false on bad size/version (caller keeps defaults).
bool deserialize(const std::uint8_t* buf, std::size_t len, PortArray& out);

}  // namespace port_config
