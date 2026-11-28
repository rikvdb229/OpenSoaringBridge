#include "bincom/frame.hpp"
#include "bincom/frame_watch.hpp"
#include <gtest/gtest.h>
#include <vector>

using namespace bincom;

namespace {
// Feed a whole buffer; return the message types seen, in order.
std::vector<std::uint8_t> types_in(FrameWatch& w, const bytes& data) {
    std::vector<std::uint8_t> out;
    for (std::uint8_t b : data)
        if (w.feed(b)) out.push_back(w.last_type());
    return out;
}
}  // namespace

TEST(FrameWatch, ReportsTheTypeOfABuiltFrame) {
    FrameWatch w;
    const auto t = types_in(w, build_frame(MSG_PING, {}, 1));
    ASSERT_EQ(t.size(), 1u);
    EXPECT_EQ(t[0], MSG_PING);
}

TEST(FrameWatch, SeesExitAfterOtherFrames) {
    FrameWatch w;
    bytes stream;
    const std::uint8_t idx = 3;
    for (const auto& f : {build_frame(MSG_PING, {}, 1),
                          build_frame(MSG_SELECTRECORD, std::span<const std::uint8_t>(&idx, 1), 2),
                          build_frame(MSG_GETIGCDATA, {}, 3),
                          build_frame(MSG_EXIT, {}, 4)})
        stream.insert(stream.end(), f.begin(), f.end());
    const auto t = types_in(w, stream);
    ASSERT_EQ(t.size(), 4u);
    EXPECT_EQ(t[0], MSG_PING);
    EXPECT_EQ(t[1], MSG_SELECTRECORD);
    EXPECT_EQ(t[2], MSG_GETIGCDATA);
    EXPECT_EQ(t[3], MSG_EXIT);
    EXPECT_EQ(w.frames(), 4u);
}

TEST(FrameWatch, HandlesEscapedHeaderBytes) {
    // Sequence numbers 0x73 and 0x78 must be escaped on the wire; the type
    // that follows them must still be read from the right place.
    for (std::uint16_t seq : {std::uint16_t{0x0073}, std::uint16_t{0x7800}, std::uint16_t{0x7873}}) {
        FrameWatch w;
        const auto t = types_in(w, build_frame(MSG_EXIT, {}, seq));
        ASSERT_EQ(t.size(), 1u) << "seq " << seq;
        EXPECT_EQ(t[0], MSG_EXIT) << "seq " << seq;
    }
}

TEST(FrameWatch, IgnoresTextAndWorksAcrossSplitBuffers) {
    FrameWatch w;
    // NMEA text before a frame (the FLARM's "$PFLAX,A" answer, say).
    const char* text = "$PFLAX,A*2E\r\n";
    for (const char* p = text; *p; ++p) EXPECT_FALSE(w.feed(static_cast<std::uint8_t>(*p)));
    // A frame delivered one byte at a time.
    const auto f = build_frame(MSG_EXIT, {}, 9);
    int hits = 0;
    for (std::uint8_t b : f) hits += w.feed(b) ? 1 : 0;
    EXPECT_EQ(hits, 1);
    EXPECT_EQ(w.last_type(), MSG_EXIT);
}

TEST(FrameWatch, PayloadBytesAreNotMistakenForAType) {
    // A payload full of 0x12 (MSG_EXIT's value) in a non-EXIT frame.
    FrameWatch w;
    const std::vector<std::uint8_t> payload(40, MSG_EXIT);
    const auto t = types_in(w, build_frame(MSG_FLASHUPLOAD, payload, 5));
    ASSERT_EQ(t.size(), 1u);
    EXPECT_EQ(t[0], MSG_FLASHUPLOAD);
}
