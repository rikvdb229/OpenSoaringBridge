#pragma once

#include <string>
#include <string_view>
#include <vector>

// Bridge-side OGN-DDB / FlarmNet-style aircraft-name lookup.
//
// Replaces the previous client-side design where the portal fetched the
// entire ~2 MB JSON over WiFi at every page load. Browsers (especially
// iPhone Safari over flaky WiFi) frequently lost the streaming fetch
// half-way through and surfaced "DDB load failed" — a 2 MB transfer is
// fundamentally fragile compared to the bridge's 261-byte WS frames.
//
// In this design the SD card stays the source of truth, and the bridge
// looks up exactly the IDs it actually sees in $PFLAA traffic — typically
// 30-50 unique aircraft per session. Each ID is looked up once (cached in
// a session "seen" set) and the resolved entry is published once over the
// WS as `{"topic":"ddb","data":{"id":...,"cn":...,"reg":...,"model":...,"type":...}}`.
// All connected portals build their local Map from that stream — no bulk
// fetch needed. Net bandwidth: ~50 × ~80 B = 4 KB instead of 2 MB.
//
// Lookups happen on a dedicated worker task off the broadcast hot path,
// so a slow SD scan can't stall WS pushes. SDSPI dev (~3 MB/s) sees a
// first-time lookup take ~500 ms; SDMMC fab (~15 MB/s) drops that to
// ~150 ms. Either way the name appears within a frame or two of the
// hex ID — invisible to the user.
//
// Thread-safety: `request()` is hot-path safe (called from the same
// task that calls broadcast_nmea on every NMEA line). It does one
// short mutex acquisition + a non-blocking queue push, nothing more.

namespace ws_server {

// Initialise the DDB lookup worker. Scans `sd_dir` for the active DDB
// JSON file (picks the first `*.json`, alphabetical) and spawns the
// background lookup task. Idempotent — extra calls are ignored. Safe
// to call before SD is mounted; if no JSON is present at init time
// the lookup task simply returns "not found" for every request, which
// the portal treats the same as "no DDB on card".
void ddb_lookup_init(const char* sd_dir);

// Hot-path entry: queue an aircraft ID for lookup if we haven't already
// seen it this session. ID should be the 6-hex device id straight from
// $PFLAA field 6 (no quotes, uppercase). Returns immediately — the
// lookup runs on a worker task and emits a `ddb` WS topic on success.
void ddb_lookup_request(std::string_view id);

// Re-scan the DDB directory to pick a (possibly different) active
// JSON file, AND wipe the resolved/seen caches so all aircraft
// re-resolve against the new file. Called after a portal-side upload
// or delete so the user doesn't have to reboot the bridge to apply.
// Returns the active filename now in use, or empty if no JSON found.
std::string ddb_lookup_reload();

// Snapshot of every DDB entry resolved this session, each pre-formatted
// as a full `{"topic":"ddb",...}` WS frame ready to send. Used by
// ws_server's add_client path to replay history to a freshly-connected
// client so aircraft resolved before the client joined still get their
// names. Returns by value (copy of cached payloads); typical session
// has 30-50 entries × ~150 B so the copy cost is negligible.
std::vector<std::string> ddb_lookup_resolved_payloads();

}  // namespace ws_server
