#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "telemetry/pilot.hpp"

// Persistent on-device pilot roster. Lives in the shared `userdata` LittleFS
// partition (mounted by userdata_fs, alongside the waypoint library) — never
// on SD. SD is a transport medium only; roster survives card removal and
// reboot.
//
// Storage format: a single `pilots.json` file in the same JSON shape used on
// the wire and on SD. replace_all() does an atomic write (.tmp + rename) so
// power loss never corrupts the live file.
//
// Threading: list()/replace_all() take a tiny internal mutex; safe to call
// from any task. init() is one-shot from app_main.

namespace pilot_store {

struct Status {
    bool          mounted      = false;
    std::uint64_t partition_size = 0;
    std::uint64_t used_bytes     = 0;
    std::size_t   pilot_count    = 0;
};

void   init();
Status status();

std::vector<telemetry::Pilot> list();
bool replace_all(std::span<const telemetry::Pilot> pilots);
bool add(const telemetry::Pilot& p);
bool remove_by_name(const std::string& name);

// Mirror current roster to /sdcard/pilots/<basename>. Empty basename uses
// the canonical `pilots.json`. Returns false when SD absent / write fails.
bool export_to_sd(std::string_view basename = {});

}  // namespace pilot_store
