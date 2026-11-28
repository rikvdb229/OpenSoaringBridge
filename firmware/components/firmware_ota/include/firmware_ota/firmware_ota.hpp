#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

// Shared OTA streaming + SD-card auto-flash. Used by:
//   - http_api firmware upload (POST /api/firmware/upload — body source).
//   - http_api SD flash (POST /api/firmware/sd-flash?file=… — file source).
//   - app_main boot scan (auto-flash from /sdcard/firmware on cold boot).
//
// Single-source-of-truth for: app-descriptor validation (magic byte +
// project_name match), sha256 extraction, OTA partition begin/write/end,
// set_boot_partition, plus the audit log on the SD card.

namespace firmware_ota {

constexpr const char* kSdFirmwareDir   = "/sdcard/firmware";
constexpr const char* kSdFlashLogPath  = "/sdcard/firmware/flash.log";

struct StreamResult {
    bool ok = false;
    int  bytes_written = 0;
    // Validated app description fields. Populated on success and on
    // wrong-project failures so callers can include them in error toasts /
    // log lines.
    std::string project_name;
    std::string version;
    std::array<std::uint8_t, 32> sha256{};
    // Diagnostic detail when !ok.
    std::string error;
};

// Caller-supplied chunk reader. Fills up to `want` bytes into `dst`.
// Returns the number of bytes actually read; 0 means "no more bytes
// available" (EOF) which is treated as failure mid-stream and as success
// at the declared `total_bytes` boundary; negative means a transport
// error (connection drop, fread fail), aborts the OTA write.
using ChunkReader = std::function<int(std::uint8_t* dst, std::size_t want)>;

// Stream `total_bytes` from `read` into the next OTA partition. Validates
// the magic byte + matching project_name + extracts app_elf_sha256 from the
// app_desc inside the first ~256 bytes; aborts early on a wrong-project
// upload (saves the ~12 s flash cycle on a 1.2 MB bin). On success calls
// esp_ota_set_boot_partition; caller is responsible for esp_restart.
StreamResult flash_from_stream(int total_bytes, ChunkReader read);

// Open `path`, fseek to size, then drive flash_from_stream with a small
// fread loop. Convenience wrapper for the SD-card paths (boot scan +
// portal action).
StreamResult flash_from_sd_file(const std::string& path);

// True when `sha256` matches the running image's app_elf_sha256. Used to
// gate boot-time auto-flash so re-power-cycling with the same SD card is
// a no-op.
bool matches_running_image(const std::array<std::uint8_t, 32>& sha256);

// Read the first ~256 bytes of `path` and pull out the app_desc fields.
// Returns false when the file is not a valid ESP image, the project name
// doesn't match this firmware, or fread fails. Populates `project`,
// `version`, `sha256` on success.
bool read_app_desc(const std::string& path,
                   std::string&                       project,
                   std::string&                       version,
                   std::array<std::uint8_t, 32>&      sha256,
                   std::string*                       err = nullptr);

// Hex-encode the first 4 bytes of `sha256` into a stable 8-char tag used
// in the post-flash file rename ("foo.bin" -> "foo.<tag>.flashed").
std::string short_sha_tag(const std::array<std::uint8_t, 32>& sha256);

// Append `line` (with timestamp + newline) to /sdcard/firmware/flash.log.
// Best-effort; failure is logged but never raised.
void log_event(const std::string& line);

// Firmware images on the card: *.bin in the root and in /firmware, as
// paths relative to /sdcard ("osb.bin", "firmware/osb.bin"), sorted. A user
// copying a .bin to the card will try the root first, so both count.
std::vector<std::string> list_sd_images();

// Boot-time auto-flash. Scans list_sd_images() in order, picks the first
// matching project_name, and flashes it iff its sha256 differs from the
// running image AND from the last attempted sha (NVS-cached so a rolled-
// back image doesn't loop). On success: renames the source file to
// "<basename>.<sha8>.flashed", reboots. On no-action: returns immediately
// so app_main proceeds normally. Safe to call before the rest of init —
// blocking flash takes 20-40 s while watchdogs aren't yet armed.
void scan_and_flash_on_boot();

// Same as flash_from_sd_file but also handles the success-side rename
// + NVS sha cache write. Used by both the boot scanner and the
// /api/firmware/sd-flash handler.
StreamResult apply_sd_file(const std::string& path);

}  // namespace firmware_ota
