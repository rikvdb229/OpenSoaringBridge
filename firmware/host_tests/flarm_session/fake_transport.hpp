#pragma once

#include <cstdint>
#include <deque>
#include <span>
#include <vector>

#include "flarm_session/transport.hpp"

// A scriptable Transport for unit tests. RX bytes are queued ahead of time
// via push_rx(); calls to read_byte() pop one byte each. write() captures
// every outgoing byte into written().
class FakeTransport : public flarm_session::Transport {
public:
    void push_rx(std::span<const std::uint8_t> data) {
        for (std::uint8_t b : data) rx_.push_back(b);
    }

    void push_rx_str(std::string_view s) {
        for (char c : s) rx_.push_back(static_cast<std::uint8_t>(c));
    }

    const std::vector<std::uint8_t>& written() const { return written_; }
    std::size_t rx_remaining() const { return rx_.size(); }

    // flarm_session::Transport
    std::optional<std::uint8_t> read_byte(int /*timeout_ms*/) override {
        if (rx_.empty()) return std::nullopt;
        const std::uint8_t b = rx_.front();
        rx_.pop_front();
        return b;
    }

    void write(std::span<const std::uint8_t> data) override {
        written_.insert(written_.end(), data.begin(), data.end());
    }

    void flush_input() override {
        rx_.clear();
    }

private:
    std::deque<std::uint8_t> rx_;
    std::vector<std::uint8_t> written_;
};
