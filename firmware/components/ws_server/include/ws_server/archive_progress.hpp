#pragma once

#include <atomic>
#include <cstdint>

// Single-writer / multi-reader progress state for the multi- and single-file
// IGC download paths in http_api. Writers are the HTTP handlers; the reader
// is the ws_server broadcaster task, which pushes JSON events to subscribed
// browsers over /ws (topic:"archive").
//
// Lives in ws_server instead of http_api because the broadcaster task needs
// to read it without depending on http_api (http_api already depends on
// ws_server, so the other direction would be circular).
//
// `epoch` increments on every state change so readers can detect updates
// without race-y field reads.

namespace ws_server {

struct ArchiveProgress {
    std::atomic<int>      total_files{0};
    std::atomic<int>      completed_files{0};
    std::atomic<int>      current_index{-1};
    std::atomic<int>      current_percent{0};
    std::atomic<bool>     active{false};
    std::atomic<uint32_t> epoch{0};

    void bump() { epoch.fetch_add(1, std::memory_order_release); }
};

ArchiveProgress& archive_progress();

}  // namespace ws_server
