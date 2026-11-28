#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "telemetry/task.hpp"

// Persistent on-device task library. Lives in the shared `userdata` LittleFS
// partition (mounted by userdata_fs, alongside pilots and waypoints) — never
// on SD. SD is a transport medium only; library survives card removal and
// reboot.
//
// Storage format: a single `tasks.json` file, the same JSON shape used on
// the wire and on SD. Tasks reference waypoints by name (resolved against
// wp_store at use time); replace_all() does an atomic write (.tmp + rename)
// so power loss never corrupts the live file.
//
// Threading: list()/replace_all() take a tiny internal mutex; safe to call
// from any task. init() is one-shot from app_main.

namespace task_store {

struct Status {
    bool          mounted        = false;
    std::uint64_t partition_size = 0;
    std::uint64_t used_bytes     = 0;
    std::size_t   task_count     = 0;
};

void   init();
Status status();

std::vector<telemetry::Task> list();
bool replace_all(std::span<const telemetry::Task> tasks);
bool add(const telemetry::Task& t);  // rejects duplicate name
bool upsert(const telemetry::Task& t);  // overwrites existing same-name entry
bool remove_by_name(const std::string& name);

// Mirror current library to /sdcard/tasks/<basename>. Empty basename uses
// the canonical `tasks.json`. Returns false when SD absent / write fails.
bool export_to_sd(std::string_view basename = {});

}  // namespace task_store
