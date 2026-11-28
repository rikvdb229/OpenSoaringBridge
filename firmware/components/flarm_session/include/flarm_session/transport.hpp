#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace flarm_session {

// Thin, platform-neutral serial transport used by FlarmDevice.
// Three impls are expected across the project:
//   - FakeTransport          (host tests, scripted byte streams)
//   - HostSerialTransport    (host_tests/live on Windows/POSIX)
//   - EspUartTransport       (firmware, ESP-IDF uart_driver)
class Transport {
public:
    virtual ~Transport() = default;

    // Read a single byte with a millisecond timeout. Returns std::nullopt if
    // no byte arrived within the deadline. timeout_ms == 0 means "non-blocking
    // peek" — return immediately with whatever is already buffered.
    virtual std::optional<std::uint8_t> read_byte(int timeout_ms) = 0;

    // Blocking write. Must write the entire buffer or throw/abort — the
    // callers assume write-all semantics for frames.
    virtual void write(std::span<const std::uint8_t> data) = 0;

    // Discard any pending RX bytes. Called by the session before mode changes.
    virtual void flush_input() = 0;
};

}  // namespace flarm_session
