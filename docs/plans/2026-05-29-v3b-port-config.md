# V3β.1 — `port_cfg[3]` Config + Migration + `/api/ports` Implementation Plan

> **For Claude:** REQUIRED SUB-SKILL: Use superpowers:executing-plans to implement this plan task-by-task.

**Goal:** Replace the single `instr_filt` setting with a 3-element `PortConfig` model (FLARM/INSTR1/INSTR2), persisted as one NVS blob with a v1→v2 migration, and exposed via a new `GET /api/ports` plus a transactional `ports[]` write on `POST /api/config`.

**Architecture:** All *pure* logic (the `PortConfig` struct, a fixed-layout `PortCfgBlob` (de)serializer, the `instr_filt`→`port_cfg` migration transform, role→default rules, validation, and the `/api/ports` JSON builder) lives in a new **dual-build `port_config` component** that compiles on host and is GTest-tested — mirroring `bincom`/`nmea`. `config_store` keeps only thin `nvs_get_blob`/`nvs_set_blob` I/O + the schema bump (verified on-target, not host-tested). Routes call the pure builders.

**Tech Stack:** ESP-IDF v6.0 C++20, NVS blob storage + `kMigrations` schema framework, GoogleTest host suites under `firmware/host_tests/`, MSYS2 UCRT64 + Ninja host toolchain.

**Scope note:** β.1 uses the roadmap `PortConfig` fields only — **no `tcp_port`** field yet (that's β.2 TCP-per-UART). `/api/ports` gains `tcp_port` in β.2. Keep this plan to config + migration + read/write API + the nav-emitter multi-port emit.

**Reference:** [2026-05-29-v3b-ports-ui-design.md](2026-05-29-v3b-ports-ui-design.md) §7, [2026-05-08-v3-firmware-roadmap.md](2026-05-08-v3-firmware-roadmap.md) §β.1.

---

## Task 1: `port_config` component skeleton + `PortConfig` struct

**Files:**
- Create: `firmware/components/port_config/include/port_config/port_config.hpp`
- Create: `firmware/components/port_config/src/port_config.cpp`
- Create: `firmware/components/port_config/CMakeLists.txt`

**Step 1: Define the struct + roles/filters enums (header).**

```cpp
#pragma once
#include <array>
#include <cstdint>
#include <string>

namespace port_config {

enum class Role : std::uint8_t { Disabled=0, InstrumentIn=1, AdsbOut=2, Logger=3, Auto=4 };
enum class Filter : std::uint8_t { Off=0, AllTrafficGps=1, GpsOnly=2, TrafficOnly=3, Raw=4 };
enum class Family : std::uint8_t { Unknown=0, Flarm=1, Lx=2, Cai=3, Volks=4, GenericGps=5 };

struct PortConfig {
    std::uint32_t baud_rate          = 0;
    std::uint8_t  filter_mode        = 0;   // Filter
    std::uint8_t  role               = 0;   // Role
    std::uint8_t  detected_family    = 0;   // Family (runtime, read-only)
    char          detected_id[32]    = {};  // runtime, read-only
    bool          auto_detect_enabled = false;
    bool          forward_waypoint   = false;
};

using PortArray = std::array<PortConfig, 3>;   // [0]=FLARM,[1]=INSTR1(P2),[2]=INSTR2(P3)

}  // namespace port_config
```

**Step 2: Make it a dual-build component.** `CMakeLists.txt`:

```cmake
if(ESP_PLATFORM)
    idf_component_register(SRCS src/port_config.cpp INCLUDE_DIRS include)
    target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_20)
else()
    add_library(port_config STATIC src/port_config.cpp)
    target_include_directories(port_config PUBLIC include)
    target_compile_features(port_config PUBLIC cxx_std_20)
endif()
```

(Empty `port_config.cpp` with `#include "port_config/port_config.hpp"` for now.)

**Step 3: Register in the host-test root CMake.** Modify `firmware/host_tests/CMakeLists.txt` — add after the other `add_subdirectory(... components/...)` lines:

```cmake
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../components/port_config
                 ${CMAKE_BINARY_DIR}/components/port_config)
```

**Step 4: Commit.**

```bash
git add firmware/components/port_config firmware/host_tests/CMakeLists.txt
git commit -m "v3 β.1: add port_config dual-build component skeleton"
```

---

## Task 2: Fixed-layout blob (de)serialize — host TDD

**Files:**
- Modify: `firmware/components/port_config/include/port_config/port_config.hpp`
- Modify: `firmware/components/port_config/src/port_config.cpp`
- Create: `firmware/host_tests/port_config/CMakeLists.txt`
- Create: `firmware/host_tests/port_config/test_port_config.cpp`

**Step 1: Add the blob API to the header** (model on `NavTargetBlob` — fixed size, `static_assert`):

```cpp
// Stable on-flash layout. One blob holds all 3 ports. Extend only by
// appending + bumping kPortCfgBlobVersion; never reorder.
inline constexpr std::uint8_t kPortCfgBlobVersion = 1;
inline constexpr std::size_t  kPortCfgBlobSize    = 1 + 3 * 48;  // ver byte + 3×48

// Serialize ports into buf[kPortCfgBlobSize]. Returns bytes written.
std::size_t serialize(const PortArray& ports, std::uint8_t* buf, std::size_t cap);
// Parse buf into ports. Returns false on bad size/version (caller keeps defaults).
bool deserialize(const std::uint8_t* buf, std::size_t len, PortArray& out);
```

**Step 2: Write the failing round-trip test.** `test_port_config.cpp`:

```cpp
#include "port_config/port_config.hpp"
#include <gtest/gtest.h>
using namespace port_config;

TEST(PortCfgBlob, RoundTrips) {
    PortArray in{};
    in[1].baud_rate = 4800; in[1].role = (std::uint8_t)Role::InstrumentIn;
    in[1].filter_mode = (std::uint8_t)Filter::GpsOnly; in[1].forward_waypoint = true;
    std::uint8_t buf[kPortCfgBlobSize];
    ASSERT_EQ(serialize(in, buf, sizeof buf), kPortCfgBlobSize);
    PortArray out{};
    ASSERT_TRUE(deserialize(buf, kPortCfgBlobSize, out));
    EXPECT_EQ(out[1].baud_rate, 4800u);
    EXPECT_EQ(out[1].role, (std::uint8_t)Role::InstrumentIn);
    EXPECT_TRUE(out[1].forward_waypoint);
}
TEST(PortCfgBlob, RejectsShortBuffer) {
    PortArray out{}; std::uint8_t buf[4]{};
    EXPECT_FALSE(deserialize(buf, sizeof buf, out));
}
```

CMakeLists (model on `host_tests/rmb_arbiter/CMakeLists.txt`):

```cmake
add_executable(test_port_config test_port_config.cpp)
target_link_libraries(test_port_config PRIVATE port_config GTest::gtest_main)
gtest_discover_tests(test_port_config)
```

Add `add_subdirectory(port_config)` to `firmware/host_tests/CMakeLists.txt` test section (where the other `add_subdirectory(<suite>)` calls are).

**Step 3: Run — verify it fails to link/compile** (functions undefined):

```
cd firmware/host_tests && cmake -B build && cmake --build build 2>&1 | grep -i "undefined\|error"
```
Expected: link errors for `serialize`/`deserialize`.

**Step 4: Implement** byte-packed (de)serialize in `port_config.cpp` (explicit little-endian field writes; do NOT `memcpy` the struct — avoid padding drift). Pack per port: baud_rate(4) + filter_mode(1) + role(1) + detected_family(1) + auto_detect(1) + forward_waypoint(1) + detected_id(32) + reserved pad to 48. Validate `buf[0]==kPortCfgBlobVersion` and `len>=kPortCfgBlobSize` in deserialize.

**Step 5: Run — verify pass:** `ctest --test-dir build -R PortCfgBlob --output-on-failure` → 2 passed.

**Step 6: Commit.** `git commit -am "v3 β.1: port_config blob serialize/deserialize + host tests"`

---

## Task 3: Migration transform + role defaults — host TDD

**Files:** modify `port_config.hpp` / `port_config.cpp` / `test_port_config.cpp`.

**Step 1: Add pure functions to header:**

```cpp
// Default forward_waypoint for a role (FLARM port is forced false by caller).
bool default_forward_waypoint(Role role);
// Build the V3 port array from the V1 instr_filt value + stored instr baud.
// port[0]=FLARM defaults; port[1]=instrument_in (instr_baud, filter=instr_filt,
// forward=true); port[2]=disabled. Used by the v1→v2 NVS migration.
PortArray migrate_from_v1(int instr_filt, std::uint32_t instr_baud);
```

**Step 2: Failing tests:**

```cpp
TEST(Migrate, V1InstrFiltMapsToPort1) {
    auto p = migrate_from_v1(/*instr_filt=*/2, /*baud=*/4800);
    EXPECT_EQ(p[1].role, (std::uint8_t)Role::InstrumentIn);
    EXPECT_EQ(p[1].filter_mode, 2);
    EXPECT_EQ(p[1].baud_rate, 4800u);
    EXPECT_TRUE(p[1].forward_waypoint);
    EXPECT_EQ(p[2].role, (std::uint8_t)Role::Disabled);
    EXPECT_FALSE(p[0].forward_waypoint);            // FLARM never forwards
}
TEST(Defaults, AdsbOutDoesNotForward) {
    EXPECT_TRUE(default_forward_waypoint(Role::InstrumentIn));
    EXPECT_FALSE(default_forward_waypoint(Role::AdsbOut));
    EXPECT_FALSE(default_forward_waypoint(Role::Disabled));
}
```

**Step 3: Run → fail. Step 4: Implement** the two functions per the rules. **Step 5: Run → pass.** **Step 6: Commit** `"v3 β.1: instr_filt→port_cfg migration transform + role defaults"`.

---

## Task 4: `/api/ports` JSON builder — host TDD

**Files:** modify `port_config.hpp` / `port_config.cpp` / `test_port_config.cpp`.

**Step 1: Header:**

```cpp
// Render the 3 ports as the GET /api/ports JSON array. link_live[i] is the
// runtime "NMEA flowing now" flag (from the router); detected_* are echoed
// read-only. Pure string build — no allocation beyond the returned string.
std::string to_api_json(const PortArray& ports, const std::array<bool,3>& link_live);
```

**Step 2: Failing test** (assert on substrings — keep it robust, not whitespace-exact):

```cpp
TEST(ApiJson, ContainsRolesAndNames) {
    PortArray p = migrate_from_v1(2, 4800);
    auto j = to_api_json(p, {true,false,false});
    EXPECT_NE(j.find("\"name\":\"FLARM\""), std::string::npos);
    EXPECT_NE(j.find("\"name\":\"INSTR1\""), std::string::npos);
    EXPECT_NE(j.find("\"name\":\"INSTR2\""), std::string::npos);
    EXPECT_NE(j.find("\"link_live\":true"), std::string::npos);
    EXPECT_NE(j.find("\"forward_waypoint\":true"), std::string::npos);
}
```

**Step 3: Run → fail. Step 4: Implement** the JSON builder (fixed port names `FLARM`/`INSTR1`/`INSTR2`, emit role/filter/baud/forward_waypoint/auto_detect/detected_family/detected_id/link_live; escape `detected_id`). **Step 5: Run → pass.** **Step 6: Commit** `"v3 β.1: /api/ports JSON builder + host tests"`.

> After Task 4: run the **full** host suite to confirm no regression: `ctest --test-dir build --output-on-failure` → expect prior 265 + the new port_config tests, all green.

---

## Task 5: `config_store` NVS wiring + schema v1→v2 migration (on-target)

**Files:**
- Modify: `firmware/components/config_store/include/config_store/config_store.hpp`
- Modify: `firmware/components/config_store/src/config_store.cpp`
- Modify: `firmware/components/config_store/CMakeLists.txt` (add `port_config` to `REQUIRES`)

**Step 1: Header — add load/save + extend PendingConfig:**

```cpp
#include "port_config/port_config.hpp"
bool load_port_cfg(port_config::PortArray& out);   // false → caller keeps defaults
bool save_port_cfg(const port_config::PortArray& p);
// in PendingConfig:
std::optional<port_config::PortArray> ports;
```

**Step 2: Implement `load_port_cfg`/`save_port_cfg`** using `port_config::serialize/deserialize` + `nvs_set_blob`/`nvs_get_blob` (key `"port_cfg"`), copying the `save_nav_target` pattern. Add `ports` handling to `apply_pending` (one more `nvs_set_blob` inside the existing single-commit block). **`save_port_cfg`/`apply_pending` must never write `detected_*`** as authoritative — they persist whatever is in the struct, so routes must preserve detected fields read-side (see Task 6).

**Step 3: Add the v1→v2 migration.** Bump `kCurrentSchemaVersion = 2`; change `kMigrations` to `std::array<Migration,1>{{ {1,2,&migrate_v1_to_v2} }}`. Implement `migrate_v1_to_v2(nvs_handle_t h)`: read `instr_filt` (default 2/GpsOnly) + `baud_instr` (default 4800) from `h`, build `port_config::migrate_from_v1(...)`, serialize, `nvs_set_blob(h, "port_cfg", ...)`. **Do not call `nvs_commit`** (run_migrations commits per step).

**Step 4: Build for target, both revisions:**

```
. 'C:\Espressif\tools\Microsoft.v6.0.PowerShell_profile.ps1'; cd firmware; idf.py build
```
Expected: clean build.

**Step 5: On-target migration test (bench).** Flash over COM4, capture boot log; expect `config_store: schema_ver: migrating v1→v2` then `NVS ready (schema v2)`, and a `port_cfg` blob that round-trips (verify via the new `/api/ports` in Task 6). Power-cycle → still v2, no re-migrate.

**Step 6: Commit** `"v3 β.1: persist port_cfg blob + v1→v2 NVS migration"`.

---

## Task 6: `GET /api/ports` + `POST /api/config` ports[] staging

**Files:**
- Create: `firmware/components/http_api/src/routes_ports.cpp` (or extend `routes_config.cpp`)
- Modify: `firmware/components/http_api/src/routes_config.cpp` (POST staging)
- Modify: `firmware/components/http_api/src/server.cpp` (register route; mind the handler-cap memory note)

**Step 1 (GET):** handler reads `g_port_cfg` + per-port live-link from the router, calls `port_config::to_api_json(...)`, returns it. Register `GET /api/ports` (bump nothing — 65/128 used, headroom fine).

**Step 2 (POST staging):** in the `POST /api/config` body parser, accept a `ports` array; validate each (role ∈ 0..4, filter ∈ 0..4, baud in allowed set, FLARM port rejects role/forward_waypoint changes), **preserve existing `detected_*`/`auto_detect` from the live `g_port_cfg`** (client never sets detected fields), stage into `PendingConfig.ports`. Existing `apply_pending` commits it transactionally.

**Step 3: On-target verify.** `curl http://192.168.4.1/api/ports` → 3-port JSON; `POST /api/config` with a ports change (e.g. enable INSTR2 as instrument) → `GET` reflects it, persists across reboot.

**Step 4: Commit** `"v3 β.1: GET /api/ports + transactional ports[] on POST /api/config"`.

---

## Task 7: nav_emitter multi-port `$GPRMB` emit

**Files:** Modify `firmware/components/router/src/router.cpp` (nav_emitter path) and/or `firmware/main/app_main.cpp` (`NavEmitterCtx`).

**Step 1:** Generalize the emitter that currently writes `$GPRMB` to the single instrument bus so it iterates the instrument ports and emits to each with `role==InstrumentIn && forward_waypoint==true`. `rmb_arbiter` source-selection is unchanged — only the fan-out target set changes. (In V3α only INSTR1/UART0 carries routing; the second bus exists — wire both into the emitter behind `port_cfg`.)

**Step 2:** If the selection/fan-out decision is extractable as a pure function (`which_ports_forward(const PortArray&) -> mask`), add a host test for it in `test_port_config.cpp` (TDD). Otherwise verify on-target: set a nav target, confirm `$GPRMB` on both INSTR1 and INSTR2 when both are `instrument_in + forward_waypoint`, and absent when a port is disabled / forward off.

**Step 3:** Run full host suite + on-target check. **Step 4: Commit** `"v3 β.1: nav_emitter forwards $GPRMB per port_cfg.forward_waypoint"`.

---

## Done criteria (β.1)
- Host suite green (existing 265 + new port_config tests).
- Clean `idf.py build` for both `CFB_PCB_REV_V2` and `_V3`.
- Fresh-flash device migrates v1→v2 once, persists `port_cfg` across reboot.
- `GET /api/ports` returns correct 3-port state; `POST /api/config` `ports[]` persists transactionally; `detected_*` never client-writable.
- `$GPRMB` fans out to exactly the ports with `forward_waypoint=true`.
- Everything else in the UI design (cards, detection, wizard, TCP selector) builds on this and follows in β.2–β.7.
