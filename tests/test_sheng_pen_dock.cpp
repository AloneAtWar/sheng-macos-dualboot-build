// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for ShengPenDockCore.h (state machine, battery resolver,
// auto-pair debounce & exponential backoff, notification edge triggers, MAC
// codec, and bounded kernel [pen] diag parser).

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "../assets/stylus-m80p/macos-tools/ShengPenDockCore.h"

static ShengPenDockSnapshot makeBaseSnap(uint64_t nowMs) {
    ShengPenDockSnapshot s;
    memset(&s, 0, sizeof(s));
    s.soc = -1;
    s.bleBattery = -1;
    s.btPoweredOn = 1u;
    s.nowMs = nowMs;
    return s;
}

static void test_mac_codec() {
    uint8_t msb[6] = {}, lsb[6] = {};
    // Missing valid bits -> invalid
    assert(sheng_pen_dock_mac_from_words(SHENG_PEN_VALID_MAC_LOW, 0x11223344u, 0x00005566u, msb, lsb) == 0);
    // All-zero MAC -> invalid
    assert(sheng_pen_dock_mac_from_words(SHENG_PEN_VALID_MAC_LOW | SHENG_PEN_VALID_MAC_HIGH, 0u, 0u, msb, lsb) == 0);
    // Valid non-zero MAC
    assert(sheng_pen_dock_mac_from_words(SHENG_PEN_VALID_MAC_LOW | SHENG_PEN_VALID_MAC_HIGH,
                                         0xAABBCCDDu, 0x00001122u, msb, lsb) == 1);
    char mStr[18], lStr[18];
    sheng_pen_dock_format_mac(msb, mStr);
    sheng_pen_dock_format_mac(lsb, lStr);
    assert(strcmp(mStr, "11:22:AA:BB:CC:DD") == 0);
    assert(strcmp(lStr, "DD:CC:BB:AA:22:11") == 0);

    uint8_t parsed[6] = {};
    assert(sheng_pen_dock_parse_mac("  11-22-aa-bb-cc-dd \n", parsed) == 1);
    assert(memcmp(parsed, msb, 6u) == 0);
    assert(sheng_pen_dock_parse_mac("1:2:3:4:5:6", parsed) == 1);
    assert(parsed[0] == 1 && parsed[5] == 6);
    assert(sheng_pen_dock_parse_mac("11:22:33:44:55", parsed) == 0);
    assert(sheng_pen_dock_parse_mac("11:22:33:44:55:GG", parsed) == 0);
    assert(sheng_pen_dock_parse_mac("11:22:33:44:55:66:77", parsed) == 0);
    assert(sheng_pen_dock_parse_mac("", parsed) == 0);
    printf("[PASS] test_mac_codec\n");
}

static void test_kernel_diag_parser() {
    const char *sample =
        "[disp] ok=1\n"
        "[touch] st=4 fr=61323 err=0\n"
        "[pen] mode=4 init=0 m=1 cmd=0 svc=1 ev=3896 f1d=5636 dec=3869 rng=0 tip=0 "
        "xy=17570,11324 tilt=69,-18 palm=36 ble=1/1 r5=201 len=15 raw=1915 "
        "r2=17 r2len=2 key=0x4e p=1915 pmax=3096 dt=102ms\n";
    ShengPenKernelDiag d;
    assert(sheng_pen_dock_parse_kernel_diag(sample, &d) == 1);
    assert(d.present == 1u);
    assert(d.mode == 4u && d.initMode == 0u && d.model == 1u && d.cmdRc == 0);
    assert(d.svcActive == 1u && d.svcEvents == 3896u);
    assert(d.frames1d == 5636u && d.decoded == 3869u && d.palmDrops == 36u);
    assert(d.bleSeen == 1u && d.bleAttached == 1u);
    assert(d.r5Count == 201u && d.r2Count == 17u && d.lastKey == 0x4eu);
    assert(d.pressure == 1915u && d.pMax == 3096u && d.bleDtMs == 102u);

    // Negative cmd rc & reordered/partial tokens & junk tolerance
    const char *partial = "[pen] cmd=-110 pmax=4095 bogus=xyz ble=bad/token dt=ms mode=5\n";
    assert(sheng_pen_dock_parse_kernel_diag(partial, &d) == 1);
    assert(d.present == 1u && d.cmdRc == -110 && d.pMax == 4095u && d.mode == 5u);
    assert(d.bleSeen == 0u && d.bleAttached == 0u && d.bleDtMs == 0u);

    // Missing [pen] line
    assert(sheng_pen_dock_parse_kernel_diag("[touch] st=4\n", &d) == 0);
    assert(d.present == 0u);
    assert(sheng_pen_dock_parse_kernel_diag(nullptr, &d) == 0);
    printf("[PASS] test_kernel_diag_parser\n");
}

static void test_status_priority_and_battery_resolver() {
    ShengPenDockStateMachine sm;
    sheng_pen_dock_sm_init(&sm);
    ShengPenDockViewState view;
    uint32_t notify = 0u;
    int autoPair = 0;

    // 1. Disconnected baseline -> idle poll 5000ms
    ShengPenDockSnapshot s = makeBaseSnap(1000ull);
    sheng_pen_dock_step(&sm, &s, &view, &notify, &autoPair);
    assert(view.status == SHENG_PEN_UI_DISCONNECTED);
    assert(view.bestBattery == -1 && view.batterySource == SHENG_PEN_BATT_SRC_NONE);
    assert(view.pollIntervalMs == SHENG_PEN_POLL_IDLE_MS);
    assert(notify == SHENG_PEN_NOTIFY_NONE);

    // 2. Docked & charging -> dock SOC preferred over BLE battery, powerMw computed
    s = makeBaseSnap(3000ull);
    s.dockFound = 1u;
    s.validMask = SHENG_PEN_VALID_HALL3 | SHENG_PEN_VALID_SOC | SHENG_PEN_VALID_TX_STATE |
                  SHENG_PEN_VALID_TX_VOUT | SHENG_PEN_VALID_TX_IOUT | SHENG_PEN_VALID_PLACE_ERROR;
    s.hall3 = 1u;
    s.soc = 88;
    s.txState = 2u;
    s.voutMv = 4950u;
    s.ioutMa = 252u;
    s.placeErr = 0u;
    s.bleConnected = 1u;
    s.bleBattery = 85;
    sheng_pen_dock_step(&sm, &s, &view, &notify, &autoPair);
    assert(view.status == SHENG_PEN_UI_CHARGING);
    assert(view.bestBattery == 88 && view.batterySource == SHENG_PEN_BATT_SRC_DOCK);
    assert(view.powerMw == 1247u); // (4950 * 252 + 500) / 1000 = 1247
    assert(view.pollIntervalMs == SHENG_PEN_POLL_ACTIVE_MS);
    assert(notify == SHENG_PEN_NOTIFY_CHARGING_STARTED);

    // 3. Misaligned overrides charging
    s.placeErr = 1u;
    s.nowMs = 5000ull;
    sheng_pen_dock_step(&sm, &s, &view, &notify, &autoPair);
    assert(view.status == SHENG_PEN_UI_MISALIGNED);
    assert((notify & SHENG_PEN_NOTIFY_MISALIGNED) == 0u); // < 2s

    // After >= 2s misaligned -> fires once, not again on next tick
    s.nowMs = 7000ull;
    sheng_pen_dock_step(&sm, &s, &view, &notify, &autoPair);
    assert((notify & SHENG_PEN_NOTIFY_MISALIGNED) != 0u);
    s.nowMs = 9000ull;
    sheng_pen_dock_step(&sm, &s, &view, &notify, &autoPair);
    assert((notify & SHENG_PEN_NOTIFY_MISALIGNED) == 0u);

    // 4. Docked full standby (no TX current/state/vout)
    s.placeErr = 0u;
    s.txState = 0u;
    s.voutMv = 0u;
    s.ioutMa = 0u;
    s.soc = 100;
    s.nowMs = 11000ull;
    sheng_pen_dock_step(&sm, &s, &view, &notify, &autoPair);
    assert(view.status == SHENG_PEN_UI_DOCKED_IDLE);
    assert(view.bestBattery == 100 && view.batterySource == SHENG_PEN_BATT_SRC_DOCK);

    // 5. Undocked & BLE connected without BLE battery -> falls back to < 30 min cached 100%
    s.hall3 = 0u;
    s.bleConnected = 1u;
    s.bleBattery = -1;
    s.nowMs = 15000ull;
    sheng_pen_dock_step(&sm, &s, &view, &notify, &autoPair);
    assert(view.status == SHENG_PEN_UI_CONNECTED);
    assert(view.bestBattery == 100 && view.batterySource == SHENG_PEN_BATT_SRC_CACHED);

    // 6. After >= 30 min -> cache expires cleanly
    s.nowMs = 11000ull + SHENG_PEN_CACHE_MAX_AGE_MS + 1ull;
    sheng_pen_dock_step(&sm, &s, &view, &notify, &autoPair);
    assert(view.bestBattery == -1 && view.batterySource == SHENG_PEN_BATT_SRC_NONE);

    printf("[PASS] test_status_priority_and_battery_resolver\n");
}

static void test_auto_pair_debounce_and_backoff() {
    ShengPenDockStateMachine sm;
    sheng_pen_dock_sm_init(&sm);
    ShengPenDockViewState view;
    uint32_t notify = 0u;
    int autoPair = 0;

    ShengPenDockSnapshot s = makeBaseSnap(1000ull);
    s.dockFound = 1u;
    s.validMask = SHENG_PEN_VALID_HALL3 | SHENG_PEN_VALID_MAC_LOW | SHENG_PEN_VALID_MAC_HIGH |
                  SHENG_PEN_VALID_PLACE_ERROR;
    s.hall3 = 1u;
    s.macValid = 1u;
    s.bleConnected = 0u;

    // t=1000: first dock sample -> starts 1.5s debounce, does NOT trigger yet
    sheng_pen_dock_step(&sm, &s, &view, &notify, &autoPair);
    assert(autoPair == 0);

    // t=2000: 1.0s < 1.5s -> still debouncing
    s.nowMs = 2000ull;
    sheng_pen_dock_step(&sm, &s, &view, &notify, &autoPair);
    assert(autoPair == 0);

    // t=2500: 1.5s reached -> triggers attempt #1!
    s.nowMs = 2500ull;
    sheng_pen_dock_step(&sm, &s, &view, &notify, &autoPair);
    assert(autoPair == 1);

    // Failure #1 -> 10s backoff
    sheng_pen_dock_record_pair_result(&sm, 0, 5000ull);
    s.nowMs = 14999ull;
    sheng_pen_dock_step(&sm, &s, &view, &notify, &autoPair);
    assert(autoPair == 0);
    s.nowMs = 15000ull;
    sheng_pen_dock_step(&sm, &s, &view, &notify, &autoPair);
    assert(autoPair == 1);

    // Failure #2 -> 30s backoff
    sheng_pen_dock_record_pair_result(&sm, 0, 20000ull);
    s.nowMs = 49999ull;
    sheng_pen_dock_step(&sm, &s, &view, &notify, &autoPair);
    assert(autoPair == 0);
    s.nowMs = 50000ull;
    sheng_pen_dock_step(&sm, &s, &view, &notify, &autoPair);
    assert(autoPair == 1);

    // Failure #3 -> 60s backoff
    sheng_pen_dock_record_pair_result(&sm, 0, 55000ull);
    s.nowMs = 114999ull;
    sheng_pen_dock_step(&sm, &s, &view, &notify, &autoPair);
    assert(autoPair == 0);
    s.nowMs = 115000ull;
    sheng_pen_dock_step(&sm, &s, &view, &notify, &autoPair);
    assert(autoPair == 1);

    // Failure #4 -> exhausted, stops auto-pairing indefinitely until undock/redock
    sheng_pen_dock_record_pair_result(&sm, 0, 120000ull);
    assert(sm.autoPairExhausted == 1u);
    s.nowMs = 999999ull;
    sheng_pen_dock_step(&sm, &s, &view, &notify, &autoPair);
    assert(autoPair == 0);

    // Undock resets backoff
    s.hall3 = 0u;
    s.nowMs = 1002000ull;
    sheng_pen_dock_step(&sm, &s, &view, &notify, &autoPair);
    assert(sm.autoPairExhausted == 0u && sm.consecutiveFailures == 0u);

    // Redock -> triggers cleanly after 1.5s steady dock
    s.hall3 = 1u;
    s.nowMs = 1005000ull;
    sheng_pen_dock_step(&sm, &s, &view, &notify, &autoPair);
    assert(autoPair == 0);
    s.nowMs = 1006500ull;
    sheng_pen_dock_step(&sm, &s, &view, &notify, &autoPair);
    assert(autoPair == 1);

    // Pairing -> BLE connected fires NOTIFY_PAIRED_CONNECTED once
    s.hall3 = 0u;
    s.bleConnected = 1u;
    s.bleBattery = 75;
    s.nowMs = 1009000ull;
    sheng_pen_dock_step(&sm, &s, &view, &notify, &autoPair);
    assert((notify & SHENG_PEN_NOTIFY_PAIRED_CONNECTED) != 0u);
    s.nowMs = 1011000ull;
    sheng_pen_dock_step(&sm, &s, &view, &notify, &autoPair);
    assert((notify & SHENG_PEN_NOTIFY_PAIRED_CONNECTED) == 0u);

    printf("[PASS] test_auto_pair_debounce_and_backoff\n");
}

static void test_low_battery_hysteresis() {
    ShengPenDockStateMachine sm;
    sheng_pen_dock_sm_init(&sm);
    ShengPenDockViewState view;
    uint32_t notify = 0u;
    int autoPair = 0;

    // Initial state at 30% connected
    ShengPenDockSnapshot s = makeBaseSnap(1000ull);
    s.bleConnected = 1u;
    s.bleBattery = 30;
    sheng_pen_dock_step(&sm, &s, &view, &notify, &autoPair);
    assert(notify == SHENG_PEN_NOTIFY_NONE);

    // Drops to 20% -> fires once
    s.bleBattery = 20;
    s.nowMs = 3000ull;
    sheng_pen_dock_step(&sm, &s, &view, &notify, &autoPair);
    assert((notify & SHENG_PEN_NOTIFY_LOW_BATTERY) != 0u);

    // Fluctuates 18% -> 24% -> 19% (never > 25%) -> must NOT fire again
    s.bleBattery = 18; s.nowMs = 5000ull;
    sheng_pen_dock_step(&sm, &s, &view, &notify, &autoPair);
    assert((notify & SHENG_PEN_NOTIFY_LOW_BATTERY) == 0u);
    s.bleBattery = 24; s.nowMs = 7000ull;
    sheng_pen_dock_step(&sm, &s, &view, &notify, &autoPair);
    assert((notify & SHENG_PEN_NOTIFY_LOW_BATTERY) == 0u);
    s.bleBattery = 19; s.nowMs = 9000ull;
    sheng_pen_dock_step(&sm, &s, &view, &notify, &autoPair);
    assert((notify & SHENG_PEN_NOTIFY_LOW_BATTERY) == 0u);

    // Recharged > 25% (e.g. 26%) -> resets hysteresis; dropping back to 20% fires again
    s.bleBattery = 26; s.nowMs = 11000ull;
    sheng_pen_dock_step(&sm, &s, &view, &notify, &autoPair);
    assert((notify & SHENG_PEN_NOTIFY_LOW_BATTERY) == 0u);
    s.bleBattery = 20; s.nowMs = 13000ull;
    sheng_pen_dock_step(&sm, &s, &view, &notify, &autoPair);
    assert((notify & SHENG_PEN_NOTIFY_LOW_BATTERY) != 0u);

    printf("[PASS] test_low_battery_hysteresis\n");
}

int main() {
    test_mac_codec();
    test_kernel_diag_parser();
    test_status_priority_and_battery_resolver();
    test_auto_pair_debounce_and_backoff();
    test_low_battery_hysteresis();
    printf("ALL SHENG PEN DOCK CORE TESTS PASSED (5/5)\n");
    return 0;
}
