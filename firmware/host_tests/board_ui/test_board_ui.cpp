#include <gtest/gtest.h>

#include "board_ui/logic.hpp"

using namespace board_ui;

namespace {

// Feed a constant level from t0 to t1 (inclusive) in 50 ms steps, like the
// firmware tick, and return the last result.
template <typename G, typename R>
R hold(G& g, bool pressed, std::int64_t t0, std::int64_t t1) {
    R r{};
    for (std::int64_t t = t0; t <= t1; t += 50) r = g.update(pressed, t);
    return r;
}

}  // namespace

// ---------------------------------------------------------------- LEDs ----

// Ticks are kTickMs (50 ms) apart.
constexpr std::uint32_t ticks(std::int64_t ms) { return static_cast<std::uint32_t>(ms / kTickMs); }

// Count off->on transitions over `n` consecutive ticks.
template <typename F>
int count_on_edges(F level, std::uint32_t n) {
    int edges = 0;
    bool prev = false;
    for (std::uint32_t k = 0; k < n; ++k) {
        const bool lvl = level(k);
        if (lvl && !prev) ++edges;
        prev = lvl;
    }
    return edges;
}
int on_edges(StatusPattern p, std::uint32_t n) {
    return count_on_edges([p](std::uint32_t k) { return status_led_level(p, k); }, n);
}
int on_edges(GreenPattern p, std::uint32_t n) {
    return count_on_edges([p](std::uint32_t k) { return green_led_level(p, k); }, n);
}

constexpr std::int64_t kUp = kFlarmGraceMs + 1'000;   // past the power-on grace
constexpr Health kAllWell{.flarm_data = true, .session = false, .busy = false, .client = true};

// Red: off when all is well. This is the rule the pilot is told.
TEST(StatusLed, OffWhenAllIsWell) {
    EXPECT_EQ(status_pattern(kAllWell, false, kUp), StatusPattern::Off);
    for (std::uint32_t k = 0; k < 100; ++k) EXPECT_FALSE(status_led_level(StatusPattern::Off, k));
}

TEST(StatusLed, NoFlarmDataBlinksSlowly) {
    Health h = kAllWell;
    h.flarm_data = false;
    EXPECT_EQ(status_pattern(h, false, kUp), StatusPattern::NoFlarm);
    EXPECT_EQ(on_edges(StatusPattern::NoFlarm, ticks(10'000)), 10);  // 1 Hz
}

// The FLARM needs a few seconds to start: no alarm straight after power-on.
TEST(StatusLed, NoFlarmWaitsForTheGracePeriod) {
    Health h = kAllWell;
    h.flarm_data = false;
    EXPECT_EQ(status_pattern(h, false, 0), StatusPattern::Off);
    EXPECT_EQ(status_pattern(h, false, kFlarmGraceMs - 50), StatusPattern::Off);
    EXPECT_EQ(status_pattern(h, false, kFlarmGraceMs), StatusPattern::NoFlarm);
}

// During a download session the FLARM sends no NMEA. That is not a fault.
TEST(StatusLed, DownloadSessionIsNotAFault) {
    Health h = kAllWell;
    h.flarm_data = false;
    h.session    = true;
    EXPECT_EQ(status_pattern(h, false, kUp), StatusPattern::Off);
}

TEST(StatusLed, ChargeFaultIsThreeBlipsPerTwoSeconds) {
    EXPECT_EQ(status_pattern(kAllWell, true, kUp), StatusPattern::Fault);
    EXPECT_EQ(on_edges(StatusPattern::Fault, ticks(2'000)), 3);
    EXPECT_FALSE(status_led_level(StatusPattern::Fault, ticks(1'500)));
}

TEST(StatusLed, NoFlarmComesBeforeTheChargeFault) {
    Health h = kAllWell;
    h.flarm_data = false;
    EXPECT_EQ(status_pattern(h, true, kUp), StatusPattern::NoFlarm);
}

TEST(GreenLed, WaitingBlinksConnectedIsSteady) {
    Health h = kAllWell;
    EXPECT_EQ(green_pattern(h), GreenPattern::Connected);
    for (std::uint32_t k = 0; k < 100; ++k) EXPECT_TRUE(green_led_level(GreenPattern::Connected, k));
    h.client = false;
    EXPECT_EQ(green_pattern(h), GreenPattern::Waiting);
    EXPECT_TRUE(green_led_level(GreenPattern::Waiting, ticks(0)));
    EXPECT_FALSE(green_led_level(GreenPattern::Waiting, ticks(1'000)));
    EXPECT_EQ(on_edges(GreenPattern::Waiting, ticks(10'000)), 5);    // 0.5 Hz
}

// Green shows life whatever the FLARM does: it is the only sign of life
// when red is off.
TEST(GreenLed, ShowsLifeWhateverTheFlarmDoes) {
    Health h{};
    EXPECT_EQ(green_pattern(h), GreenPattern::Waiting);
}

TEST(GreenLed, BusyFlickersForADownloadOrAnUpdate) {
    Health h = kAllWell;
    h.session = true;
    EXPECT_EQ(green_pattern(h), GreenPattern::Busy);
    h.session = false;
    h.busy    = true;
    EXPECT_EQ(green_pattern(h), GreenPattern::Busy);
    EXPECT_EQ(on_edges(GreenPattern::Busy, ticks(1'000)), 10);       // 10 Hz
}

// ------------------------------------------------------ button feedback ----

TEST(ButtonFeedback, NoneLightsNothing) {
    for (std::uint32_t k = 0; k < 40; ++k) {
        const LedPair lv = button_feedback_levels(ButtonFeedback::None, k);
        EXPECT_FALSE(lv.status);
        EXPECT_FALSE(lv.wifi);
    }
}

TEST(ButtonFeedback, WifiHoldingBlinksGreenOnly) {
    int green_on = 0;
    for (std::uint32_t k = 0; k < 20; ++k) {
        const LedPair lv = button_feedback_levels(ButtonFeedback::WifiHolding, k);
        EXPECT_FALSE(lv.status);
        green_on += lv.wifi;
    }
    EXPECT_EQ(green_on, 10);   // 5 Hz, half duty
}

TEST(ButtonFeedback, BootSeenBlinksRedOnly) {
    int red_on = 0;
    for (std::uint32_t k = 0; k < 40; ++k) {
        const LedPair lv = button_feedback_levels(ButtonFeedback::BootSeen, k);
        EXPECT_FALSE(lv.wifi);
        red_on += lv.status;
    }
    EXPECT_EQ(red_on, 20);     // 1 Hz, half duty
}

// "Release to reset": the two take turns, never both and never neither.
TEST(ButtonFeedback, BootReleaseAlternates) {
    int changes = 0;
    bool prev = button_feedback_levels(ButtonFeedback::BootRelease, 0).status;
    for (std::uint32_t k = 0; k < 40; ++k) {
        const LedPair lv = button_feedback_levels(ButtonFeedback::BootRelease, k);
        EXPECT_NE(lv.status, lv.wifi);
        if (lv.status != prev) ++changes;
        prev = lv.status;
    }
    EXPECT_GE(changes, 10);
}

TEST(ButtonFeedback, DoneIsBothSteady) {
    for (std::uint32_t k = 0; k < 40; ++k) {
        const LedPair lv = button_feedback_levels(ButtonFeedback::Done, k);
        EXPECT_TRUE(lv.status);
        EXPECT_TRUE(lv.wifi);
    }
}

// The point of tick-based patterns: whatever the real loop period, the LED
// alternates. With time-based phase, a loop that ran every 200 ms sampled the
// 200 ms blink at the same phase and the LED looked solid.
TEST(ButtonFeedback, FastBlinkNeverLooksSolidToALateLoop) {
    int changes = 0;
    bool prev = button_feedback_levels(ButtonFeedback::WifiHolding, 0).wifi;
    for (std::uint32_t k = 1; k < 8; ++k) {
        const bool lvl = button_feedback_levels(ButtonFeedback::WifiHolding, k).wifi;
        if (lvl != prev) ++changes;
        prev = lvl;
    }
    EXPECT_GE(changes, 3);
}

// -------------------------------------------------------- boot gesture ----

TEST(BootGesture, NotPressedIsNormalBoot) {
    BootGesture g;
    EXPECT_EQ(g.update(false, 0), BootAction::NormalBoot);
}

TEST(BootGesture, ShortHoldIsNormalBoot) {
    BootGesture g;
    EXPECT_EQ((hold<BootGesture, BootAction>(g, true, 0, 3'000)), BootAction::Pending);
    EXPECT_FALSE(g.confirmed());
    EXPECT_EQ(g.update(false, 3'050), BootAction::NormalBoot);
}

TEST(BootGesture, HoldPastConfirmThenReleaseResets) {
    BootGesture g;
    EXPECT_EQ((hold<BootGesture, BootAction>(g, true, 0, BootGesture::kConfirmMs)),
              BootAction::Pending);
    EXPECT_TRUE(g.confirmed());
    EXPECT_EQ(g.update(false, BootGesture::kConfirmMs + 50), BootAction::FactoryReset);
}

TEST(BootGesture, StuckSwitchNeverResets) {
    BootGesture g;
    EXPECT_EQ((hold<BootGesture, BootAction>(g, true, 0, BootGesture::kStuckMs)),
              BootAction::StuckSwitch);
    // Releasing afterwards must not turn it into a reset.
    EXPECT_EQ(g.update(false, BootGesture::kStuckMs + 50), BootAction::StuckSwitch);
}

// ----------------------------------------------------- runtime gesture ----

TEST(RuntimeGesture, NotArmedUntilSeenReleased) {
    RuntimeGesture g;
    // Held from boot (e.g. after a stuck-switch boot): never fires.
    EXPECT_EQ((hold<RuntimeGesture, RuntimeEvent>(g, true, 0, 20'000)), RuntimeEvent::None);
    EXPECT_FALSE(g.armed());
    g.update(false, 20'050);
    EXPECT_TRUE(g.armed());
}

// The reset fires when the button is let go, never while it is still down:
// the reset restarts the bridge, and a button still held at that restart
// would start the factory-reset gesture.
TEST(RuntimeGesture, TenSecondHoldFiresOnceOnRelease) {
    RuntimeGesture g;
    g.update(false, 0);
    bool showed_holding = false;
    bool showed_ready   = false;
    for (std::int64_t t = 1'000; t <= 1'000 + 25'000; t += 50) {
        const RuntimeEvent ev = g.update(true, t);
        EXPECT_NE(ev, RuntimeEvent::WifiReset);   // however long it is held
        if (ev == RuntimeEvent::Holding) {
            showed_holding = true;
            EXPECT_LT(t - 1'000, RuntimeGesture::kWifiResetMs);
        }
        if (ev == RuntimeEvent::Ready) {
            showed_ready = true;
            EXPECT_GE(t - 1'000, RuntimeGesture::kWifiResetMs);
        }
    }
    EXPECT_TRUE(showed_holding);
    EXPECT_TRUE(showed_ready);
    EXPECT_EQ(g.update(false, 26'050), RuntimeEvent::WifiReset);
    EXPECT_EQ(g.update(false, 26'100), RuntimeEvent::None);   // once
}

TEST(RuntimeGesture, ReleaseBeforeTenSecondsDoesNothing) {
    RuntimeGesture g;
    g.update(false, 0);
    EXPECT_EQ((hold<RuntimeGesture, RuntimeEvent>(g, true, 100, 100 + RuntimeGesture::kWifiResetMs - 100)),
              RuntimeEvent::Holding);
    EXPECT_EQ(g.update(false, 20'000), RuntimeEvent::None);
}

TEST(RuntimeGesture, ShortPressDoesNothingAndRearms) {
    RuntimeGesture g;
    g.update(false, 0);
    EXPECT_EQ((hold<RuntimeGesture, RuntimeEvent>(g, true, 100, 1'000)), RuntimeEvent::None);
    g.update(false, 1'050);
    // A later full hold measures from its own press, not the earlier one.
    EXPECT_EQ((hold<RuntimeGesture, RuntimeEvent>(g, true, 5'000, 14'900)), RuntimeEvent::Holding);
    EXPECT_EQ(g.update(true, 15'000), RuntimeEvent::Ready);
    EXPECT_EQ(g.update(false, 15'050), RuntimeEvent::WifiReset);
}

TEST(RuntimeGesture, ReleaseAfterFiringRearms) {
    RuntimeGesture g;
    g.update(false, 0);
    hold<RuntimeGesture, RuntimeEvent>(g, true, 0, RuntimeGesture::kWifiResetMs);
    EXPECT_EQ(g.update(false, 20'000), RuntimeEvent::WifiReset);
    EXPECT_EQ((hold<RuntimeGesture, RuntimeEvent>(g, true, 21'000, 21'000 + RuntimeGesture::kWifiResetMs)),
              RuntimeEvent::Ready);
    EXPECT_EQ(g.update(false, 40'000), RuntimeEvent::WifiReset);
}

// A button that is down from boot and never released (stuck, or held through
// the boot gesture) never arms, so letting go of it later resets nothing.
TEST(RuntimeGesture, StuckFromBootNeverFiresOnRelease) {
    RuntimeGesture g;
    EXPECT_EQ((hold<RuntimeGesture, RuntimeEvent>(g, true, 0, 60'000)), RuntimeEvent::None);
    EXPECT_EQ(g.update(false, 60'050), RuntimeEvent::None);
}

// ----------------------------------------------------- LED brightness ----

TEST(LedDuty, DarkPhaseIsAlwaysZero) {
    for (auto m : {LedMode::On, LedMode::Dim, LedMode::Off})
        for (auto r : {LedRole::Normal, LedRole::Fault, LedRole::Feedback})
            EXPECT_EQ(led_duty(m, r, false), 0u);
}

TEST(LedDuty, NormalFollowsTheSetting) {
    EXPECT_EQ(led_duty(LedMode::On,  LedRole::Normal, true), kDutyMax);
    EXPECT_EQ(led_duty(LedMode::Dim, LedRole::Normal, true), kDutyDim);
    EXPECT_EQ(led_duty(LedMode::Off, LedRole::Normal, true), 0u);
}

TEST(LedDuty, FaultIsNeverHidden) {
    EXPECT_EQ(led_duty(LedMode::On,  LedRole::Fault, true), kDutyMax);
    EXPECT_EQ(led_duty(LedMode::Dim, LedRole::Fault, true), kDutyDim);
    EXPECT_EQ(led_duty(LedMode::Off, LedRole::Fault, true), kDutyDim);
}

TEST(LedDuty, ButtonFeedbackIsAlwaysFull) {
    for (auto m : {LedMode::On, LedMode::Dim, LedMode::Off})
        EXPECT_EQ(led_duty(m, LedRole::Feedback, true), kDutyMax);
}

// Red is only ever lit for a problem, so no setting may hide it. Green "busy"
// means "do not switch off", so it is not hidden either.
TEST(LedDuty, PatternRoles) {
    EXPECT_EQ(status_led_role(StatusPattern::NoFlarm), LedRole::Fault);
    EXPECT_EQ(status_led_role(StatusPattern::Fault),   LedRole::Fault);
    EXPECT_EQ(green_led_role(GreenPattern::Waiting),   LedRole::Normal);
    EXPECT_EQ(green_led_role(GreenPattern::Connected), LedRole::Normal);
    EXPECT_EQ(green_led_role(GreenPattern::Busy),      LedRole::Fault);
}
