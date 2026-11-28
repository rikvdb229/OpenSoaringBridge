#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>

#include "flarm_session/transport.hpp"

#if !defined(_WIN32)
#error "HostSerialTransport is Windows-only in this build"
#endif

// Windows-only serial port transport. Uses \\.\COM<N> naming so COM10+ works.
// 8N1, no flow control. Per-read timeout is set via SetCommTimeouts when the
// requested timeout changes between calls.
class HostSerialTransport : public flarm_session::Transport {
public:
    HostSerialTransport(const std::string& port, int baud, int default_timeout_ms = 2000);
    ~HostSerialTransport() override;

    HostSerialTransport(const HostSerialTransport&) = delete;
    HostSerialTransport& operator=(const HostSerialTransport&) = delete;

    std::optional<std::uint8_t> read_byte(int timeout_ms) override;
    void write(std::span<const std::uint8_t> data) override;
    void flush_input() override;

private:
    void apply_read_timeout(int timeout_ms);

    void*    handle_ = nullptr;   // HANDLE (opaque in the header so we don't leak <windows.h>)
    int      last_timeout_ms_ = -1;
    int      default_timeout_ms_;
    std::string port_name_;
};
