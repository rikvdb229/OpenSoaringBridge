#pragma once

#include <cstddef>

// Shared LittleFS partition for user-supplied data: waypoint library
// (wp_store) and pilot roster (pilot_store) live here side-by-side.
//
// Mount is idempotent: whichever component initialises first does the
// mount, the rest no-op. Survives reboot, never touches SD.

namespace userdata_fs {

constexpr const char* kBasePath  = "/userdata";
constexpr const char* kPartLabel = "userdata";

bool ensure_mounted();
bool mounted();

// Partition usage. Returns false when not mounted or query failed.
bool partition_info(std::size_t* total_bytes, std::size_t* used_bytes);

}  // namespace userdata_fs
