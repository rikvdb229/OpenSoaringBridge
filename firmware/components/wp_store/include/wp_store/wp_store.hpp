#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "telemetry/waypoint.hpp"

// Persistent on-device waypoint library. Lives in the shared `userdata`
// LittleFS partition (mounted by userdata_fs, alongside the pilot roster)
// — never on SD. SD is a transport medium only; library survives card
// removal and reboot.
//
// Storage format: a single `library.cup` file in CUP text verbatim. The
// partition is created blank and formatted on first mount. replace_all() does
// an atomic write (.tmp + rename) so power loss never corrupts the live file.
//
// Threading: list()/replace_all() take a tiny internal mutex; safe to call
// from any task. init() is one-shot from app_main.

namespace wp_store {

constexpr std::size_t kMaxWaypoints = 1000;

struct Status {
    bool          mounted        = false;
    std::uint64_t partition_size = 0;
    std::uint64_t used_bytes     = 0;
    std::size_t   waypoint_count = 0;
};

void init();
Status status();

std::vector<telemetry::Waypoint> list();
bool replace_all(std::span<const telemetry::Waypoint> wps);
bool add(const telemetry::Waypoint& wp);
bool remove_by_name(const std::string& name);

// Mirror current library to /sdcard/waypoints/<basename>. Empty basename
// uses the canonical `library.cup`. Returns false when SD absent / write
// fails.
bool export_to_sd(std::string_view basename = {});

}  // namespace wp_store
