#include "nmea/line_reader.hpp"

#include "nmea/checksum.hpp"

namespace nmea {

namespace {

int hex_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

}  // namespace

LineReader::LineReader(std::size_t max_line_bytes, std::size_t max_ready_lines)
    : max_line_(max_line_bytes), max_ready_(max_ready_lines) {}

void LineReader::reset_scanner() {
    state_ = State::Scanning;
    body_.clear();
    calc_checksum_ = 0;
    recv_hi_ = 0;
}

void LineReader::push(std::span<const std::uint8_t> data) {
    for (std::uint8_t b : data) {
        const char c = static_cast<char>(b);

        switch (state_) {
        case State::Scanning:
            if (c == '$') {
                body_.clear();
                body_.push_back('$');
                calc_checksum_ = 0;
                state_ = State::InBody;
            }
            // else: junk, ignore
            break;

        case State::InBody:
            if (c == '$') {
                // Unexpected fresh start — prior sentence was malformed. Restart.
                ++dropped_;
                body_.clear();
                body_.push_back('$');
                calc_checksum_ = 0;
            } else if (c == '*') {
                body_.push_back('*');
                state_ = State::InChecksumHi;
            } else if (c == '\r' || c == '\n') {
                // Line ended without a '*' checksum — discard.
                ++dropped_;
                reset_scanner();
            } else {
                if (body_.size() >= max_line_) {
                    ++dropped_;
                    reset_scanner();
                } else {
                    body_.push_back(c);
                    calc_checksum_ = static_cast<std::uint8_t>(calc_checksum_ ^ static_cast<std::uint8_t>(c));
                }
            }
            break;

        case State::InChecksumHi:
            if (hex_value(c) < 0) {
                ++dropped_;
                reset_scanner();
                // The current byte might still be a '$' starting a new sentence.
                if (c == '$') {
                    body_.push_back('$');
                    state_ = State::InBody;
                }
            } else {
                recv_hi_ = c;
                state_ = State::InChecksumLo;
            }
            break;

        case State::InChecksumLo: {
            const int hi = hex_value(recv_hi_);
            const int lo = hex_value(c);
            if (lo < 0 || hi < 0) {
                ++dropped_;
                reset_scanner();
                if (c == '$') {
                    body_.push_back('$');
                    state_ = State::InBody;
                }
            } else {
                const std::uint8_t declared = static_cast<std::uint8_t>((hi << 4) | lo);
                if (declared == calc_checksum_) {
                    body_.push_back(recv_hi_);
                    body_.push_back(c);
                    // Drop oldest if the consumer has fallen behind. Bounded
                    // ready_ keeps a stuck observer from causing unbounded
                    // memory growth on a chatty UART.
                    if (ready_.size() >= max_ready_) {
                        ready_.pop_front();
                        ++dropped_;
                    }
                    ready_.push_back(std::move(body_));
                } else {
                    ++dropped_;
                }
                reset_scanner();
            }
            break;
        }
        }
    }
}

std::optional<std::string> LineReader::pop_line() {
    if (ready_.empty()) return std::nullopt;
    std::string out = std::move(ready_.front());
    ready_.pop_front();
    return out;
}

}  // namespace nmea
