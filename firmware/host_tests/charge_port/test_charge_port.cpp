#include <gtest/gtest.h>

#include <cstdint>
#include <string>

#include "charge_port/logic.hpp"

using charge_port::Board;
using charge_port::Controller;
using charge_port::Limits;
using charge_port::Sample;
using charge_port::Status;

namespace {

constexpr std::int64_t kStepMs = 500;  // the driver's poll period

// Board variants. kNoVbus is the FAULT#-only fallback (rev d with the ADC
// down); kRevD has every line.
constexpr Board kNoVbus {.control = true,  .fault = true,  .vbus = false};
constexpr Board kRevD   {.control = true,  .fault = true,  .vbus = true};
constexpr Board kV31    {.control = false, .fault = true,  .vbus = false};
constexpr Board kNoSense{.control = true,  .fault = false, .vbus = false};

Sample at(std::int64_t t, bool fault_low = false, float die = 50.0f,
          bool usb_host = false, bool die_valid = true) {
    Sample s;
    s.now_ms    = t;
    s.fault_low = fault_low;
    s.usb_host  = usb_host;
    s.die_valid = die_valid;
    s.die_c     = die;
    return s;
}

// Feed identical samples every kStepMs over [t0, t1). Returns t1.
std::int64_t run(Controller& c, std::int64_t t0, std::int64_t t1,
                 bool fault_low = false, float die = 50.0f, bool usb_host = false) {
    for (std::int64_t t = t0; t < t1; t += kStepMs) c.update(at(t, fault_low, die, usb_host));
    return t1;
}

// Rev d sample with a port-voltage reading.
Sample atv(std::int64_t t, bool fault_low, float vbus, bool usb_host = false) {
    Sample s = at(t, fault_low, 50.0f, usb_host);
    s.vbus_valid = true;
    s.vbus_v     = vbus;
    return s;
}

std::int64_t runv(Controller& c, std::int64_t t0, std::int64_t t1,
                  bool fault_low, float vbus, bool usb_host = false) {
    for (std::int64_t t = t0; t < t1; t += kStepMs) c.update(atv(t, fault_low, vbus, usb_host));
    return t1;
}

}  // namespace

// ---------------------------------------------------------------- basics ----

TEST(ChargePort, DefaultsOnWithControl) {
    Controller c(kNoVbus);
    EXPECT_TRUE(c.status().enabled);
    EXPECT_TRUE(c.status().user_enabled);
    EXPECT_FALSE(c.status().alarm());
}

TEST(ChargePort, PersistedOffAppliesFromConstruction) {
    Controller c(kNoVbus, /*user_enabled=*/false);
    EXPECT_FALSE(c.status().enabled);
}

TEST(ChargePort, UserToggleAppliesImmediately) {
    Controller c(kNoVbus);
    c.set_user_enabled(false);
    EXPECT_FALSE(c.status().enabled);
    c.set_user_enabled(true);
    EXPECT_TRUE(c.status().enabled);
}

TEST(ChargePort, NoControlLineMeansAlwaysOn) {
    // V3.1: no EN line. The setting is remembered but cannot switch anything,
    // and the controller never claims to shed or back off.
    Controller c(kV31, /*user_enabled=*/false);
    EXPECT_TRUE(c.status().enabled);
    run(c, 0, 600'000, /*fault_low=*/true, /*die=*/120.0f);
    EXPECT_TRUE(c.status().enabled);
    EXPECT_FALSE(c.status().thermal_shed);
    EXPECT_FALSE(c.status().fault_backoff);
    EXPECT_TRUE(c.status().fault);  // still reported
}

// ---------------------------------------------------------- fault debounce ----

TEST(ChargePort, FaultNeedsTwoAgreeingSamples) {
    Controller c(kNoVbus);
    c.update(at(0, true));
    EXPECT_FALSE(c.status().fault);
    c.update(at(500, true));
    EXPECT_TRUE(c.status().fault);
    EXPECT_TRUE(c.status().alarm());
    c.update(at(1000, false));
    EXPECT_TRUE(c.status().fault);
    c.update(at(1500, false));
    EXPECT_FALSE(c.status().fault);
}

TEST(ChargePort, NoSenseLineNeverReportsFault) {
    Controller c(kNoSense);
    run(c, 0, 120'000, /*fault_low=*/true);
    EXPECT_FALSE(c.status().fault);
    EXPECT_FALSE(c.status().fault_backoff);
}

TEST(ChargePort, FaultInProgModeIsNotAnAlarm) {
    Controller c(kNoVbus);
    run(c, 0, 2'000, /*fault_low=*/true, 50.0f, /*usb_host=*/true);
    EXPECT_TRUE(c.status().fault);
    EXPECT_TRUE(c.status().usb_host);
    EXPECT_FALSE(c.status().alarm());
}

// --------------------------------------------------------------- thermal ----

TEST(ChargePort, ShedsAfterHoldAtThreshold) {
    Controller c(kNoVbus);
    const Limits L;
    std::int64_t t = run(c, 0, L.shed_hold_ms, false, L.shed_c);
    EXPECT_FALSE(c.status().thermal_shed);  // held for hold - 1 step
    c.update(at(t, false, L.shed_c));
    EXPECT_TRUE(c.status().thermal_shed);
    EXPECT_FALSE(c.status().enabled);
    EXPECT_FALSE(c.status().alarm());  // shedding is not a fault
}

TEST(ChargePort, ShortHotSpikeDoesNotShed) {
    Controller c(kNoVbus);
    std::int64_t t = run(c, 0, 8'000, false, 90.0f);
    t = run(c, t, t + 500, false, 84.9f);  // one cool sample resets the timer
    t = run(c, t, t + 8'000, false, 90.0f);
    EXPECT_FALSE(c.status().thermal_shed);
}

TEST(ChargePort, HysteresisBandHoldsShed) {
    Controller c(kNoVbus);
    const Limits L;
    std::int64_t t = run(c, 0, L.shed_hold_ms + kStepMs, false, 90.0f);
    ASSERT_TRUE(c.status().thermal_shed);
    // Between restore and shed: stays off however long it sits there.
    t = run(c, t, t + 30 * 60'000, false, 80.0f);
    EXPECT_TRUE(c.status().thermal_shed);
    // At restore for the full hold: back on.
    t = run(c, t, t + L.restore_hold_ms, false, L.restore_c);
    EXPECT_TRUE(c.status().thermal_shed);
    c.update(at(t, false, L.restore_c));
    EXPECT_FALSE(c.status().thermal_shed);
    EXPECT_TRUE(c.status().enabled);
}

TEST(ChargePort, WarmSampleRestartsRestoreHold) {
    Controller c(kNoVbus);
    const Limits L;
    std::int64_t t = run(c, 0, L.shed_hold_ms + kStepMs, false, 90.0f);
    ASSERT_TRUE(c.status().thermal_shed);
    t = run(c, t, t + L.restore_hold_ms - kStepMs, false, 70.0f);
    t = run(c, t, t + kStepMs, false, 76.0f);  // without the reset, restore lands in the next stretch
    t = run(c, t, t + L.restore_hold_ms, false, 70.0f);
    EXPECT_TRUE(c.status().thermal_shed);
    c.update(at(t, false, 70.0f));
    EXPECT_FALSE(c.status().thermal_shed);
}

TEST(ChargePort, InvalidReadingFailsOpen) {
    Controller c(kNoVbus);
    std::int64_t t = run(c, 0, 20'000, false, 95.0f);
    ASSERT_TRUE(c.status().thermal_shed);
    c.update(at(t, false, 0.0f, false, /*die_valid=*/false));
    EXPECT_FALSE(c.status().thermal_shed);
    EXPECT_FALSE(c.status().die_valid);
    EXPECT_TRUE(c.status().enabled);
}

TEST(ChargePort, UserOnDoesNotOverrideThermal) {
    Controller c(kNoVbus);
    run(c, 0, 20'000, false, 95.0f);
    ASSERT_TRUE(c.status().thermal_shed);
    c.set_user_enabled(false);
    c.set_user_enabled(true);
    EXPECT_FALSE(c.status().enabled);
}

// ------------------------------------------- back-off, FAULT#-only fallback ----

TEST(ChargePort, PulsesAtCurrentLimitNeverTrip) {
    // A phone at the ~1 A limit: FAULT# low most of the time but with gaps.
    Controller c(kNoVbus);
    std::int64_t t = 0;
    for (int i = 0; i < 600; ++i) {
        t = run(c, t, t + 50'000, /*fault_low=*/true);
        t = run(c, t, t + kStepMs, /*fault_low=*/false);
    }
    EXPECT_FALSE(c.status().fault_backoff);
    EXPECT_TRUE(c.status().enabled);
}

TEST(ChargePort, ContinuousFaultBacksOffThenRetries) {
    Controller c(kNoVbus);
    const Limits L;
    std::int64_t t = run(c, 0, L.fault_trip_ms, /*fault_low=*/true);
    EXPECT_FALSE(c.status().fault_backoff);
    c.update(at(t, true));
    t += kStepMs;
    EXPECT_TRUE(c.status().fault_backoff);
    EXPECT_FALSE(c.status().enabled);
    EXPECT_TRUE(c.status().alarm());

    // Held off for the whole back-off, whatever FAULT# does meanwhile.
    t = run(c, t, L.fault_trip_ms + L.backoff_ms, /*fault_low=*/true);
    EXPECT_TRUE(c.status().fault_backoff);
    c.update(at(t, true));
    t += kStepMs;
    EXPECT_FALSE(c.status().fault_backoff);
    EXPECT_TRUE(c.status().enabled);

    // Still shorted: trips again after another full trip window.
    t = run(c, t, t + L.fault_trip_ms, /*fault_low=*/true);
    EXPECT_FALSE(c.status().fault_backoff);
    c.update(at(t, true));
    EXPECT_TRUE(c.status().fault_backoff);
}

TEST(ChargePort, ProgModeFaultNeverBacksOff) {
    Controller c(kNoVbus);
    const Limits L;
    std::int64_t t = run(c, 0, 10 * 60'000, /*fault_low=*/true, 50.0f, /*usb_host=*/true);
    EXPECT_FALSE(c.status().fault_backoff);
    EXPECT_FALSE(c.status().enabled);  // held off for the host, not backed off
    // Host gone (SW1 back to RUN): straight back on, no back-off pending.
    t = run(c, t, t + L.fault_trip_ms / 2, /*fault_low=*/false);
    EXPECT_FALSE(c.status().fault_backoff);
    EXPECT_TRUE(c.status().enabled);
}

TEST(ChargePort, FaultWhilePortOffDoesNotCount) {
    Controller c(kNoVbus, /*user_enabled=*/false);
    std::int64_t t = run(c, 0, 10 * 60'000, /*fault_low=*/true);
    EXPECT_FALSE(c.status().fault_backoff);
    // Switching on starts a fresh window rather than tripping at once.
    c.set_user_enabled(true);
    c.update(at(t, true));
    EXPECT_FALSE(c.status().fault_backoff);
}

TEST(ChargePort, UserReenableIsAManualRetry) {
    Controller c(kNoVbus);
    const Limits L;
    run(c, 0, L.fault_trip_ms + kStepMs, /*fault_low=*/true);
    ASSERT_TRUE(c.status().fault_backoff);
    c.set_user_enabled(false);
    EXPECT_FALSE(c.status().enabled);
    c.set_user_enabled(true);
    EXPECT_FALSE(c.status().fault_backoff);
    EXPECT_TRUE(c.status().enabled);
}

// ------------------------------------------------- back-off with VBUS (rev d) ----

TEST(ChargePort, PhoneAtLimitKeepsCharging) {
    // FAULT# low without a break for 10 min, but VBUS held up: a phone at
    // the ~1 A limit. Never cut, not an alarm, shown as at_limit.
    Controller c(kRevD);
    runv(c, 0, 10 * 60'000, /*fault_low=*/true, 4.6f);
    EXPECT_FALSE(c.status().fault_backoff);
    EXPECT_TRUE(c.status().enabled);
    EXPECT_TRUE(c.status().fault);
    EXPECT_TRUE(c.status().at_limit);
    EXPECT_FALSE(c.status().alarm());
}

TEST(ChargePort, ShortBacksOffFast) {
    Controller c(kRevD);
    const Limits L;
    std::int64_t t = runv(c, 0, L.short_trip_ms, /*fault_low=*/true, 0.2f);
    EXPECT_FALSE(c.status().fault_backoff);
    EXPECT_FALSE(c.status().at_limit);
    EXPECT_TRUE(c.status().alarm());  // a fault that is not "at limit"
    c.update(atv(t, true, 0.2f));
    EXPECT_TRUE(c.status().fault_backoff);
    EXPECT_FALSE(c.status().enabled);
}

TEST(ChargePort, VbusThresholdSeparatesLimitFromShort) {
    const Limits L;
    Controller limit(kRevD);
    runv(limit, 0, 60'000, true, L.short_v);  // exactly at the line: still a phone
    EXPECT_FALSE(limit.status().fault_backoff);
    Controller hard(kRevD);
    runv(hard, 0, 60'000, true, L.short_v - 0.1f);
    EXPECT_TRUE(hard.status().fault_backoff);
}

TEST(ChargePort, VbusRecoveryRestartsShortTimer) {
    Controller c(kRevD);
    const Limits L;
    std::int64_t t = runv(c, 0, L.short_trip_ms - kStepMs, true, 0.5f);
    t = runv(c, t, t + kStepMs, true, 4.7f);  // phone recovered for a moment
    t = runv(c, t, t + L.short_trip_ms, true, 0.5f);
    EXPECT_FALSE(c.status().fault_backoff);
    c.update(atv(t, true, 0.5f));
    EXPECT_TRUE(c.status().fault_backoff);
}

TEST(ChargePort, ShortRetriesAfterBackoff) {
    Controller c(kRevD);
    const Limits L;
    std::int64_t t = runv(c, 0, L.short_trip_ms + kStepMs, true, 0.1f);
    ASSERT_TRUE(c.status().fault_backoff);
    // Port off: FAULT# releases, VBUS sits at 0. Neither is "no output".
    t = runv(c, t, L.short_trip_ms + L.backoff_ms, false, 0.0f);
    EXPECT_TRUE(c.status().fault_backoff);
    EXPECT_FALSE(c.status().no_output);
    c.update(atv(t, false, 0.0f));
    EXPECT_FALSE(c.status().fault_backoff);
    EXPECT_TRUE(c.status().enabled);
}

TEST(ChargePort, ProgModeWithVbusIsNeitherLimitNorShort) {
    // SW1 in PROG, no 12 V: FAULT# low (OUT > IN), VBUS = the PC's 5 V.
    Controller c(kRevD);
    runv(c, 0, 10 * 60'000, true, 5.0f, /*usb_host=*/true);
    EXPECT_TRUE(c.status().fault);
    EXPECT_FALSE(c.status().at_limit);
    EXPECT_FALSE(c.status().fault_backoff);
    EXPECT_FALSE(c.status().alarm());
}

TEST(ChargePort, AdcDropoutFallsBackToFaultOnlyTiming) {
    // Rev d board, but no VBUS reading: the 60 s FAULT#-only rule applies.
    Controller c(kRevD);
    const Limits L;
    run(c, 0, L.fault_trip_ms, /*fault_low=*/true);
    EXPECT_FALSE(c.status().fault_backoff);
    EXPECT_FALSE(c.status().vbus_valid);
    c.update(at(L.fault_trip_ms, true));
    EXPECT_TRUE(c.status().fault_backoff);
}

TEST(ChargePort, VbusIgnoredWithoutSenseLine) {
    Controller c(kNoVbus);
    c.update(atv(0, false, 5.0f));
    EXPECT_FALSE(c.status().vbus_valid);
    EXPECT_FALSE(c.status().vsense);
}

// --------------------------------------------------------------- no output ----

TEST(ChargePort, NoOutputNeedsTwoSamples) {
    Controller c(kRevD);
    c.update(atv(0, false, 0.1f));
    EXPECT_FALSE(c.status().no_output);
    c.update(atv(500, false, 0.1f));
    EXPECT_TRUE(c.status().no_output);
    EXPECT_TRUE(c.status().alarm());
    EXPECT_TRUE(c.status().enabled);  // report only
    c.update(atv(1000, false, 5.0f));
    c.update(atv(1500, false, 5.0f));
    EXPECT_FALSE(c.status().no_output);
}

TEST(ChargePort, NoOutputNotReportedWhilePortOff) {
    Controller c(kRevD, /*user_enabled=*/false);
    runv(c, 0, 10'000, false, 0.0f);
    EXPECT_FALSE(c.status().no_output);
    // Just switched on: the first sample may catch VBUS still rising.
    c.set_user_enabled(true);
    c.update(atv(10'000, false, 0.3f));
    EXPECT_FALSE(c.status().no_output);
    c.update(atv(10'500, false, 5.0f));
    EXPECT_FALSE(c.status().no_output);
}

// ------------------------------------------------------------- USB host ----

TEST(ChargePort, UsbHostHoldsPortOffThenRestores) {
    // SW1 in PROG with a PC attached: U2 must not drive +5V into the PC's
    // VBUS, so the port is off for as long as the host is seen.
    Controller c(kRevD);
    c.update(atv(0, false, 5.0f, /*usb_host=*/true));
    EXPECT_TRUE(c.status().host_off);
    EXPECT_FALSE(c.status().enabled);
    EXPECT_FALSE(c.status().alarm());
    std::int64_t t = runv(c, 500, 60'000, false, 5.0f, /*usb_host=*/true);
    EXPECT_FALSE(c.status().enabled);
    // Host gone: the normal decision (user on, cool, no fault) applies again.
    c.update(atv(t, false, 0.0f));
    EXPECT_FALSE(c.status().host_off);
    EXPECT_TRUE(c.status().enabled);
    EXPECT_FALSE(c.status().no_output);
}

TEST(ChargePort, UsbHostGoneKeepsUserOff) {
    Controller c(kRevD, /*user_enabled=*/false);
    std::int64_t t = runv(c, 0, 5'000, false, 5.0f, /*usb_host=*/true);
    EXPECT_FALSE(c.status().enabled);
    runv(c, t, t + 5'000, false, 0.0f);
    EXPECT_FALSE(c.status().host_off);
    EXPECT_FALSE(c.status().enabled);
}

TEST(ChargePort, UsbHostDoesNotOverrideThermal) {
    Controller c(kNoVbus);
    const Limits L;
    std::int64_t t = run(c, 0, L.shed_hold_ms + kStepMs, false, 90.0f, /*usb_host=*/true);
    EXPECT_TRUE(c.status().thermal_shed);
    run(c, t, t + kStepMs, false, 90.0f);  // host gone, still hot
    EXPECT_FALSE(c.status().host_off);
    EXPECT_FALSE(c.status().enabled);
}

TEST(ChargePort, UsbHostWithoutControlLineCannotSwitch) {
    // V3.1: no EN line, so the host is reported but the port stays on.
    Controller c(kV31);
    run(c, 0, 5'000, false, 50.0f, /*usb_host=*/true);
    EXPECT_TRUE(c.status().usb_host);
    EXPECT_FALSE(c.status().host_off);
    EXPECT_TRUE(c.status().enabled);
}

// ------------------------------------------------------- VBUS while off ----

TEST(ChargePort, VbusDroppedWhilePortOff) {
    // User off: USB_VBUS floats and D6 leakage can lift it to near +5V when
    // hot. That phantom reading must not reach the status or the JSON.
    Controller c(kRevD, /*user_enabled=*/false);
    std::int64_t t = runv(c, 0, 5'000, false, 4.9f);
    EXPECT_FALSE(c.status().vbus_valid);
    EXPECT_NE(charge_port::to_json(c.status()).find(R"("vbus_v":null,)"), std::string::npos);
    // Switched on: the next sample is taken with EN on and is reported.
    c.set_user_enabled(true);
    c.update(atv(t, false, 5.05f));
    EXPECT_TRUE(c.status().vbus_valid);
    EXPECT_NE(charge_port::to_json(c.status()).find(R"("vbus_v":5.05,)"), std::string::npos);
}

TEST(ChargePort, VbusDroppedWhileThermallyShed) {
    // The review case: thermal shedding turns the port off exactly when the
    // board is hot enough for D6's leakage to fake a live port.
    Controller c(kRevD);
    const Limits L;
    for (std::int64_t t = 0; t <= L.shed_hold_ms + kStepMs; t += kStepMs) {
        Sample s = atv(t, false, 5.05f);
        s.die_c  = 90.0f;
        c.update(s);
    }
    ASSERT_TRUE(c.status().thermal_shed);
    Sample s = atv(L.shed_hold_ms + 2 * kStepMs, false, 4.7f);
    s.die_c  = 90.0f;
    c.update(s);
    EXPECT_FALSE(c.status().vbus_valid);
    EXPECT_FALSE(c.status().no_output);
}

TEST(ChargePort, VbusReportedFromUsbHost) {
    // PROG: the port is off, but the host drives USB_VBUS, so the reading
    // is real (the PC's 5 V) and is reported.
    Controller c(kRevD);
    runv(c, 0, 2'000, true, 4.95f, /*usb_host=*/true);
    EXPECT_FALSE(c.status().enabled);
    EXPECT_TRUE(c.status().vbus_valid);
    EXPECT_FLOAT_EQ(c.status().vbus_v, 4.95f);
}

// ------------------------------------------------------------------ json ----

TEST(ChargePort, JsonShape) {
    Status s;
    s.control    = true;
    s.sense      = true;
    s.vsense     = true;
    s.vbus_valid = true;
    s.vbus_v     = 5.07f;
    s.die_valid  = true;
    s.die_c      = 47.3f;
    EXPECT_EQ(charge_port::to_json(s),
              R"({"control":true,"sense":true,"vsense":true,"user_on":true,"thermal_off":false,)"
              R"("backoff":false,"host_off":false,"brownout_off":false,"on":true,"fault":false,)"
              R"("at_limit":false,"no_output":false,"usb_host":false,"vbus_v":5.07,"die_c":47.3})");
}

TEST(ChargePort, JsonBrownoutHold) {
    Controller c(kRevD);
    c.hold_after_brownout(0);
    const std::string j = charge_port::to_json(c.status());
    EXPECT_NE(j.find(R"("brownout_off":true,"on":false,)"), std::string::npos) << j;
}

// ------------------------------------------------------ brown-out hold ----

TEST(ChargePort, BrownoutHoldsPortOffThenRetries) {
    // Weak supply: the phone pulled the buck into UVLO and the ESP32 reset.
    // The port stays off for the hold, then gets one more try.
    Controller c(kRevD);
    const Limits L;
    c.hold_after_brownout(0);
    EXPECT_TRUE(c.status().brownout_hold);
    EXPECT_FALSE(c.status().enabled);
    EXPECT_TRUE(c.status().alarm());
    std::int64_t t = runv(c, 0, L.brownout_hold_ms, false, 0.0f);
    EXPECT_TRUE(c.status().brownout_hold);
    EXPECT_FALSE(c.status().enabled);
    EXPECT_FALSE(c.status().no_output);  // port off: no voltage is expected
    c.update(atv(t, false, 0.0f));
    EXPECT_FALSE(c.status().brownout_hold);
    EXPECT_TRUE(c.status().enabled);
    EXPECT_FALSE(c.status().alarm());
}

TEST(ChargePort, BrownoutHoldCountsFromTheGivenTime) {
    // init() runs a second or so after reset; the hold starts there.
    Controller c(kNoVbus);
    const Limits L;
    c.hold_after_brownout(1'200);
    c.update(at(L.brownout_hold_ms));
    EXPECT_TRUE(c.status().brownout_hold);
    c.update(at(L.brownout_hold_ms + 1'200));
    EXPECT_FALSE(c.status().brownout_hold);
}

TEST(ChargePort, UserReenableEndsBrownoutHold) {
    Controller c(kRevD);
    c.hold_after_brownout(0);
    c.set_user_enabled(true);  // already on: not a retry
    EXPECT_TRUE(c.status().brownout_hold);
    c.set_user_enabled(false);
    c.set_user_enabled(true);
    EXPECT_FALSE(c.status().brownout_hold);
    EXPECT_TRUE(c.status().enabled);
}

TEST(ChargePort, BrownoutHoldKeepsUserOff) {
    // The hold ending must not turn on a port the pilot switched off.
    Controller c(kRevD, /*user_enabled=*/false);
    const Limits L;
    c.hold_after_brownout(0);
    runv(c, 0, L.brownout_hold_ms + kStepMs, false, 0.0f);
    EXPECT_FALSE(c.status().brownout_hold);
    EXPECT_FALSE(c.status().enabled);
}

TEST(ChargePort, BrownoutHoldWithoutControlLineIsIgnored) {
    // V3.1: nothing to switch, so no hold and no alarm.
    Controller c(kV31);
    c.hold_after_brownout(0);
    EXPECT_FALSE(c.status().brownout_hold);
    EXPECT_TRUE(c.status().enabled);
    EXPECT_FALSE(c.status().alarm());
}

TEST(ChargePort, JsonNullTemperature) {
    Status s;
    const std::string j = charge_port::to_json(s);
    EXPECT_NE(j.find(R"("die_c":null})"), std::string::npos) << j;
    EXPECT_NE(j.find(R"("vbus_v":null,)"), std::string::npos) << j;
    EXPECT_NE(j.find(R"("control":false)"), std::string::npos) << j;
}
