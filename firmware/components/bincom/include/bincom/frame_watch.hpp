#pragma once

#include <cstdint>

#include "bincom/constants.hpp"

namespace bincom {

// Watches a raw byte stream of binary frames and reports the message type of
// each frame as its header passes. It does not check the CRC or keep the
// payload: it only has to answer "which message did the app just send?".
//
// Used by the TCP passthrough to notice an app's MSG_EXIT, which ends the
// binary session. Pure and host-tested.
//
// Frame on the wire: START_FRAME, then the escaped header and payload. Header:
// length (2), version (1), sequence (2), message type (1), CRC (2).
class FrameWatch {
public:
    // Feed one byte. Returns true when this byte completed a frame's message
    // type; read it with last_type().
    bool feed(std::uint8_t b) {
        if (b == START_FRAME) {          // never appears inside a frame: it is escaped
            pos_ = 0;
            esc_ = false;
            return false;
        }
        if (pos_ < 0) return false;      // between frames
        if (esc_) {
            esc_ = false;
            if (b == ESC_ESC) b = ESCAPE;
            else if (b == ESC_START) b = START_FRAME;
        } else if (b == ESCAPE) {
            esc_ = true;
            return false;
        }
        if (pos_ == kTypeIndex) {
            last_type_ = b;
            pos_ = -1;                   // the rest of the frame does not matter
            ++frames_;
            return true;
        }
        ++pos_;
        return false;
    }

    std::uint8_t  last_type() const { return last_type_; }
    std::uint32_t frames() const { return frames_; }

private:
    static constexpr int kTypeIndex = 5;
    int           pos_       = -1;       // index of the next header byte, -1 = idle
    bool          esc_       = false;
    std::uint8_t  last_type_ = 0;
    std::uint32_t frames_    = 0;
};

}  // namespace bincom
