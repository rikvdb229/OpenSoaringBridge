#include "board_ui/logic.hpp"

namespace board_ui {

namespace {

constexpr bool fast(std::uint32_t tick) { return (tick / 2) % 2 == 0; }    // 2 ticks on, 2 off (5 Hz)
constexpr bool slow(std::uint32_t tick) { return (tick / 10) % 2 == 0; }   // 10 ticks on, 10 off (1 Hz)

}  // namespace

StatusPattern status_pattern(const Health& h, bool charge_fault, std::int64_t uptime_ms) {
    if (!h.flarm_data && !h.session && uptime_ms >= kFlarmGraceMs) return StatusPattern::NoFlarm;
    return charge_fault ? StatusPattern::Fault : StatusPattern::Off;
}

GreenPattern green_pattern(const Health& h) {
    if (h.session || h.busy) return GreenPattern::Busy;
    return h.client ? GreenPattern::Connected : GreenPattern::Waiting;
}

bool status_led_level(StatusPattern p, std::uint32_t tick) {
    switch (p) {
        case StatusPattern::Off:
            return false;
        case StatusPattern::NoFlarm:
            return slow(tick);
        case StatusPattern::Fault: {
            const std::uint32_t ph = tick % 40;      // 2 s cycle
            return ph < 12 && (ph % 4) < 2;          // on at ticks 0-1, 4-5, 8-9
        }
    }
    return false;
}

bool green_led_level(GreenPattern p, std::uint32_t tick) {
    switch (p) {
        case GreenPattern::Waiting:   return (tick / 20) % 2 == 0;  // 1 s on / 1 s off
        case GreenPattern::Connected: return true;
        case GreenPattern::Busy:      return tick % 2 == 0;         // 1 tick on, 1 off (10 Hz)
    }
    return false;
}

LedPair button_feedback_levels(ButtonFeedback f, std::uint32_t tick) {
    switch (f) {
        case ButtonFeedback::None:        return {false, false};
        case ButtonFeedback::WifiHolding: return {false, fast(tick)};
        case ButtonFeedback::BootSeen:    return {slow(tick), false};
        case ButtonFeedback::BootRelease: return {fast(tick), !fast(tick)};
        case ButtonFeedback::Done:        return {true, true};
    }
    return {false, false};
}

std::uint32_t led_duty(LedMode mode, LedRole role, bool lit) {
    if (!lit) return 0;
    switch (role) {
        case LedRole::Feedback: return kDutyMax;
        case LedRole::Fault:    return mode == LedMode::On ? kDutyMax : kDutyDim;
        case LedRole::Normal:
            return mode == LedMode::On ? kDutyMax : mode == LedMode::Dim ? kDutyDim : 0;
    }
    return kDutyMax;
}

LedRole status_led_role(StatusPattern) { return LedRole::Fault; }

LedRole green_led_role(GreenPattern p) {
    return p == GreenPattern::Busy ? LedRole::Fault : LedRole::Normal;
}

BootAction BootGesture::update(bool pressed, std::int64_t t_ms) {
    if (result_ != BootAction::Pending) return result_;
    if (pressed) {
        if (t_ms >= kStuckMs) {
            result_ = BootAction::StuckSwitch;
        } else if (t_ms >= kConfirmMs) {
            confirmed_ = true;
        }
    } else {
        result_ = confirmed_ ? BootAction::FactoryReset : BootAction::NormalBoot;
    }
    return result_;
}

RuntimeEvent RuntimeGesture::update(bool pressed, std::int64_t t_ms) {
    if (!pressed) {
        const bool fire = ready_;
        armed_   = true;
        holding_ = false;
        ready_   = false;
        return fire ? RuntimeEvent::WifiReset : RuntimeEvent::None;
    }
    if (!armed_) return RuntimeEvent::None;
    if (!holding_) {
        holding_     = true;
        press_start_ = t_ms;
    }
    const std::int64_t held = t_ms - press_start_;
    if (held >= kWifiResetMs) {
        ready_ = true;
        return RuntimeEvent::Ready;
    }
    return held >= kShowMs ? RuntimeEvent::Holding : RuntimeEvent::None;
}

}  // namespace board_ui
