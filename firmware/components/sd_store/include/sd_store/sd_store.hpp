#pragma once

#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// SPI2-mode microSD driver + thin FAT-filesystem façade.
//
// Pinout (see docs/hardware.md):
//   CLK  = GPIO7
//   CMD  = GPIO15  (MOSI in SPI mode)
//   D0   = GPIO6   (MISO in SPI mode)
//   D3   = GPIO16  (CS   in SPI mode)
//   D1   = GPIO5   (SDMMC 4-bit only)
//   D2   = GPIO17  (SDMMC 4-bit only)
//   CD   = GPIO18  (internal pull-up, LOW = card present)
//
// Compile-out when `CONFIG_CFB_SD_ENABLE=n` — every function still links but
// `status().mounted` stays false and file-ops return false. That keeps the
// HTTP API code path-agnostic so the Kconfig flag is the ONLY place a
// deployment decision about SD lives.
//
// Threading: refresh() is cheap (one GPIO read + maybe a mount/unmount) but
// not re-entrant; call from a single background task. File-ops are protected
// by FATFS's own locking (fatfs is MT-safe by default in ESP-IDF).

namespace sd_store {

struct Status {
    bool          cd_low       = false;  // GPIO18 level; true = "insert switch closed"
    bool          mounted      = false;
    std::uint64_t size_bytes   = 0;
    std::uint64_t free_bytes   = 0;
    std::string   fs_error;              // set when cd_low=true but mount failed
};

// One-time setup of the card-detect GPIO. Runs the first mount attempt if a
// card is already present. Safe to call on every boot; no-op when disabled.
void init();

// Poll card-detect and bring the filesystem into sync with the physical state:
//   card inserted + not mounted → attempt mount
//   card removed + mounted      → unmount
// Call periodically (a watchdog task inside this component takes care of it
// automatically — `init()` spawns it).
void refresh();

Status status();

// Append bytes to /sdcard/igc/<filename>. Creates the directory if missing.
// Returns false when SD is disabled, absent, or the write fails partway.
bool append_igc(const std::string& filename,
                std::span<const std::uint8_t> bytes);

// Directory listing of /sdcard/igc/. Empty vector when absent.
std::vector<std::string> list_igc();

// Absolute byte size of a named IGC in /sdcard/igc/, or 0 when missing.
std::uint64_t igc_size(const std::string& filename);

// Read the entire file into `out`. Returns false if absent / I/O error.
// Note: a multi-MB IGC is one big heap allocation — prefer stream_igc() for
// HTTP responses so we don't spike RAM. Kept for callers that genuinely need
// the file as a single buffer (none in firmware today; tests + future SD-OTA).
bool read_igc(const std::string& filename, std::string& out);

// Stream the file in chunks of up to `chunk_size` bytes, invoking `on_chunk`
// for each. The callback returns false to abort early (e.g. a TCP send
// failed); stream_igc returns false on missing file, I/O error, or callback
// abort. Default 4 KB chunk keeps heap pressure flat regardless of file size.
bool stream_igc(const std::string& filename,
                const std::function<bool(std::span<const std::uint8_t>)>& on_chunk,
                std::size_t chunk_size = 4096);

bool delete_igc(const std::string& filename);

// Rename /sdcard/igc/<from> → /sdcard/igc/<to>. Both names are leaf
// filenames in the IGC directory. Returns false when SD is absent or the
// rename syscall fails (e.g. source missing, target already exists on a
// FAT volume that doesn't allow overwrite). Used by the download path to
// stream into a temp name and finalise once the IGC A-record is known.
bool rename_igc(const std::string& from, const std::string& to);

// True when /sdcard/igc/<a> and /sdcard/igc/<b> both exist and hold the same
// bytes. Lets the download path skip a second copy of a flight already saved.
bool igc_files_equal(const std::string& a, const std::string& b);

// Cheap runtime check for "should /api/archive mirror a downloaded IGC to
// the card?". Returns true only when CONFIG_CFB_SD_ENABLE + CONFIG_CFB_SD_MIRROR_ARCHIVE
// are both on AND a card is currently mounted.
bool archive_mirror_enabled();

// List regular files in /sdcard/<subdir>/ whose extension (lowercased,
// includes the leading dot) matches one of `exts`. Empty when no card,
// directory missing, or no matches. Subdir is created on demand for the
// known waypoints/ directory; other names are read-only.
std::vector<std::string> list_dir(const std::string& subdir,
                                  std::span<const std::string> exts);

// Read a file from /sdcard/waypoints/<filename>. Returns false on missing
// or no SD. Mirrors read_igc shape.
bool read_waypoints_file(const std::string& filename, std::string& out);

// Write the library to /sdcard/waypoints/<basename> (creating the directory
// if needed). When `basename` is empty the canonical "library.cup" is used,
// matching the pre-existing default that the device-loader expects.
// Non-empty basenames let the caller park region-specific copies side-by-
// side (e.g. "2026-04-27-italy.cup") without overwriting the default.
// `basename` MUST be sanitized by the caller — sd_store treats it as a
// trusted leaf name. Returns false when SD absent / write fails.
bool write_waypoints_library(std::span<const std::uint8_t> bytes,
                             std::string_view basename = {});

// Mirror of read_waypoints_file / write_waypoints_library for the pilot
// roster. Files live at /sdcard/pilots/<filename> (typically pilots.json).
bool read_pilots_file(const std::string& filename, std::string& out);
bool write_pilots_library(std::span<const std::uint8_t> bytes,
                          std::string_view basename = {});

// Same shape for the task library at /sdcard/tasks/<filename>
// (typically tasks.json).
bool read_tasks_file(const std::string& filename, std::string& out);
bool write_tasks_library(std::span<const std::uint8_t> bytes,
                         std::string_view basename = {});

// Erase the card and re-format as FAT32 with 16 KB allocation units. Drops
// any current mount, formats, then re-mounts. ALL data on the card is
// destroyed. Used by the recovery path when a freshly-inserted card fails
// to mount (wrong filesystem, blank, corrupt). Returns true when the
// resulting state is "mounted with usable filesystem". Blocking — takes
// 3-30 s depending on card size; call from an async worker, not from a
// synchronous HTTP handler.
bool format();

}  // namespace sd_store
