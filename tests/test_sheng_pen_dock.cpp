// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for ShengPenDockCore.h (active-low Hall polarity, state
// machine, battery resolver, auto-pair debounce & exponential backoff,
// notification edge triggers, MAC codec, bounded kernel [pen] diag parser)
// and ShengPenSettingsCore.h (3-button remapper, Focus Pen 80 ms HID key
// correlation, AXRole/Bundle smart scroll bypass, tap-vs-drag, and inertia).

#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "../assets/stylus-m80p/macos-tools/ShengPenDockCore.h"
#include "../assets/stylus-m80p/macos-tools/ShengPenSettingsCore.h"

static ShengPenDockSnapshot makeBaseSnap(uint64_t nowMs) {
    ShengPenDockSnapshot s;
    memset(&s, 0, sizeof(s));
    s.hall3 = 1u; // active-low: 1 = no magnet
    s.hall4 = 1u; // active-low: 1 = no magnet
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

    // Phase 1.8/1.9.3 forward-compatibility: appended str=, r5hex=, rstr= and dmin= tokens must not break parsing
    const char *p18 =
        "[pen] mode=4 init=0 m=1 cmd=0 svc=1 ev=999 f1d=1200 dec=990 rng=1 tip=1 "
        "xy=1000,2000 tilt=10,-5 palm=4 ble=1/1 r5=88 len=15 raw=1024 "
        "r2=12 r2len=2 key=0x4b p=1024 pmax=8191 dt=16ms str=2/391 r5hex=0500040000505f40 rstr=185/172 dmin=260\n";
    assert(sheng_pen_dock_parse_kernel_diag(p18, &d) == 1);
    assert(d.present == 1u && d.mode == 4u && d.r5Count == 88u && d.r2Count == 12u);
    assert(d.lastKey == 0x4bu && d.pMax == 8191u && d.bleDtMs == 16u);

    // Missing [pen] line
    assert(sheng_pen_dock_parse_kernel_diag("[touch] st=4\n", &d) == 0);
    assert(d.present == 0u);
    assert(sheng_pen_dock_parse_kernel_diag(nullptr, &d) == 0);
    printf("[PASS] test_kernel_diag_parser\n");
}

static void test_active_low_hall_hardware_states() {
    ShengPenDockStateMachine sm;
    sheng_pen_dock_sm_init(&sm);
    ShengPenDockViewState view;
    uint32_t notify = 0u;
    int autoPair = 0;

    // 1. Empty validMask == 0 must NEVER report docked even if raw fields are 0 / non-zero
    ShengPenDockSnapshot s = makeBaseSnap(1000ull);
    s.dockFound = 1u;
    s.validMask = 0u;
    s.hall3 = 0u;
    s.hall4 = 0u;
    s.txState = 128u;
    s.voutMv = 4954u;
    s.ioutMa = 261u;
    s.placeErr = 2u;
    s.soc = 100;
    sheng_pen_dock_step(&sm, &s, &view, &notify, &autoPair);
    assert(view.dockPresent == 0u);
    assert(view.status == SHENG_PEN_UI_DISCONNECTED);
    assert(view.bestBattery == -1);

    // 2. Real hardware: Docked & charging (hall3=1, hall4=0, soc=100, txState=128, placeErr=0, iout=261, vout=4954)
    s = makeBaseSnap(3000ull);
    s.dockFound = 1u;
    s.validMask = SHENG_PEN_VALID_HALL3 | SHENG_PEN_VALID_HALL4 | SHENG_PEN_VALID_SOC |
                  SHENG_PEN_VALID_TX_STATE | SHENG_PEN_VALID_TX_VOUT | SHENG_PEN_VALID_TX_IOUT |
                  SHENG_PEN_VALID_PLACE_ERROR;
    s.hall3 = 1u;
    s.hall4 = 0u;
    s.soc = 100;
    s.txState = 128u;
    s.placeErr = 0u;
    s.ioutMa = 261u;
    s.voutMv = 4954u;
    sheng_pen_dock_step(&sm, &s, &view, &notify, &autoPair);
    assert(view.dockPresent == 1u);
    assert(view.status == SHENG_PEN_UI_CHARGING);
    assert(view.bestBattery == 100 && view.batterySource == SHENG_PEN_BATT_SRC_DOCK);
    assert(view.powerMw == 1293u); // (4954 * 261 + 500) / 1000 = 1293
    assert((notify & SHENG_PEN_NOTIFY_CHARGING_STARTED) != 0u);

    // 3. Real hardware: Docked & misaligned (hall3=0, hall4=1, placeErr=2)
    s = makeBaseSnap(5000ull);
    s.dockFound = 1u;
    s.validMask = SHENG_PEN_VALID_HALL3 | SHENG_PEN_VALID_HALL4 | SHENG_PEN_VALID_PLACE_ERROR;
    s.hall3 = 0u;
    s.hall4 = 1u;
    s.placeErr = 2u;
    sheng_pen_dock_step(&sm, &s, &view, &notify, &autoPair);
    assert(view.dockPresent == 1u);
    assert(view.status == SHENG_PEN_UI_MISALIGNED);

    // 4. Real hardware: Undocked pen in hand (hall3=1, hall4=1, soc=-1, txState=0, placeErr=0, iout=0, vout=0)
    s = makeBaseSnap(7000ull);
    s.dockFound = 1u;
    s.validMask = SHENG_PEN_VALID_HALL3 | SHENG_PEN_VALID_HALL4 | SHENG_PEN_VALID_TX_STATE |
                  SHENG_PEN_VALID_TX_VOUT | SHENG_PEN_VALID_TX_IOUT | SHENG_PEN_VALID_PLACE_ERROR;
    s.hall3 = 1u;
    s.hall4 = 1u;
    s.soc = -1;
    s.txState = 0u;
    s.placeErr = 0u;
    s.ioutMa = 0u;
    s.voutMv = 0u;
    s.bleConnected = 1u;
    s.bleBattery = 96;
    sheng_pen_dock_step(&sm, &s, &view, &notify, &autoPair);
    assert(view.dockPresent == 0u);
    assert(view.status == SHENG_PEN_UI_CONNECTED);
    assert(view.bestBattery == 96 && view.batterySource == SHENG_PEN_BATT_SRC_BLE);

    // Undocked & BLE disconnected with hall3=1, hall4=1 -> DISCONNECTED
    s.bleConnected = 0u;
    s.bleBattery = -1;
    s.nowMs = 9000ull;
    sheng_pen_dock_step(&sm, &s, &view, &notify, &autoPair);
    assert(view.dockPresent == 0u);
    assert(view.status == SHENG_PEN_UI_DISCONNECTED);

    // 5. Docked full standby (hall3=1, hall4=0, txState=0, vout=0, iout=0) -> DOCKED_IDLE
    s.hall3 = 1u;
    s.hall4 = 0u;
    s.validMask |= SHENG_PEN_VALID_SOC;
    s.soc = 100;
    s.nowMs = 11000ull;
    sheng_pen_dock_step(&sm, &s, &view, &notify, &autoPair);
    assert(view.dockPresent == 1u);
    assert(view.status == SHENG_PEN_UI_DOCKED_IDLE);
    assert(view.bestBattery == 100 && view.batterySource == SHENG_PEN_BATT_SRC_DOCK);

    printf("[PASS] test_active_low_hall_hardware_states\n");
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

    // 2. Docked & charging (active-low hall4=0) -> dock SOC preferred over BLE battery
    s = makeBaseSnap(3000ull);
    s.dockFound = 1u;
    s.validMask = SHENG_PEN_VALID_HALL3 | SHENG_PEN_VALID_HALL4 | SHENG_PEN_VALID_SOC |
                  SHENG_PEN_VALID_TX_STATE | SHENG_PEN_VALID_TX_VOUT | SHENG_PEN_VALID_TX_IOUT |
                  SHENG_PEN_VALID_PLACE_ERROR;
    s.hall3 = 1u;
    s.hall4 = 0u;
    s.soc = 88;
    s.txState = 128u;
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
    s.hall3 = 0u;
    s.hall4 = 1u;
    s.placeErr = 2u;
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

    // 4. Docked full standby (no TX current/state/vout, active-low hall4=0)
    s.hall3 = 1u;
    s.hall4 = 0u;
    s.placeErr = 0u;
    s.txState = 0u;
    s.voutMv = 0u;
    s.ioutMa = 0u;
    s.soc = 100;
    s.nowMs = 11000ull;
    sheng_pen_dock_step(&sm, &s, &view, &notify, &autoPair);
    assert(view.status == SHENG_PEN_UI_DOCKED_IDLE);
    assert(view.bestBattery == 100 && view.batterySource == SHENG_PEN_BATT_SRC_DOCK);

    // 5. Undocked (hall3=1, hall4=1) & BLE connected without BLE battery -> falls back to < 30 min cached 100%
    s.hall3 = 1u;
    s.hall4 = 1u;
    s.bleConnected = 1u;
    s.bleBattery = -1;
    s.nowMs = 15000ull;
    sheng_pen_dock_step(&sm, &s, &view, &notify, &autoPair);
    assert(view.dockPresent == 0u);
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
    s.validMask = SHENG_PEN_VALID_HALL3 | SHENG_PEN_VALID_HALL4 |
                  SHENG_PEN_VALID_MAC_LOW | SHENG_PEN_VALID_MAC_HIGH |
                  SHENG_PEN_VALID_PLACE_ERROR;
    s.hall3 = 1u;
    s.hall4 = 0u; // active-low magnet present
    s.macValid = 1u;
    s.bleConnected = 0u;

    // t=1000: first dock sample -> starts 1.5s debounce, does NOT trigger yet
    sheng_pen_dock_step(&sm, &s, &view, &notify, &autoPair);
    assert(view.dockPresent == 1u);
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

    // Undock (hall3=1, hall4=1) resets backoff
    s.hall3 = 1u;
    s.hall4 = 1u;
    s.nowMs = 1002000ull;
    sheng_pen_dock_step(&sm, &s, &view, &notify, &autoPair);
    assert(view.dockPresent == 0u);
    assert(sm.autoPairExhausted == 0u && sm.consecutiveFailures == 0u);

    // Redock (hall4=0) -> triggers cleanly after 1.5s steady dock
    s.hall4 = 0u;
    s.nowMs = 1005000ull;
    sheng_pen_dock_step(&sm, &s, &view, &notify, &autoPair);
    assert(autoPair == 0);
    s.nowMs = 1006500ull;
    sheng_pen_dock_step(&sm, &s, &view, &notify, &autoPair);
    assert(autoPair == 1);

    // Pairing -> BLE connected fires NOTIFY_PAIRED_CONNECTED once
    s.hall4 = 1u;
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

// ============================================================================
// ShengPenSettingsCore.h Exhaustive Host Tests
// ============================================================================

static void test_settings_config_presets_and_sanitize() {
    ShengPenUserConfig cfg;
    sheng_pen_config_init_default(&cfg);

    // Default mode has zero overhead: no event tap required!
    assert(cfg.scrollMode == SHENG_SCROLL_OFF);
    assert(cfg.naturalScroll == 1u && cfg.inertiaEnabled == 1u);
    assert(cfg.dragThresholdPx == 10.0);
    assert(cfg.lowerKeyAction == SHENG_BTN_NATIVE);
    assert(cfg.upperKeyAction == SHENG_BTN_NATIVE);
    assert(cfg.focusKeyAction == SHENG_BTN_NATIVE);
    assert(sheng_pen_config_needs_event_tap(&cfg) == 0);
    assert(sheng_pen_config_has_hold_scroll_button(&cfg) == 0);
    assert(sheng_pen_bundle_in_csv(cfg.bypassBundles, "com.apple.freeform") == 1);
    assert(sheng_pen_bundle_in_csv(cfg.bypassBundles, "com.apple.Safari") == 0);

    // Tablet browse preset (10 pt drag threshold; lower=SCROLL_DOWN, upper=SCROLL_UP, focus=FOCUS_SMART)
    sheng_pen_preset_tablet(&cfg);
    assert(cfg.scrollMode == SHENG_SCROLL_SMART_GLOBAL);
    assert(cfg.naturalScroll == 1u && cfg.inertiaEnabled == 1u);
    assert(cfg.scrollSensitivity == 1.2);
    assert(cfg.dragThresholdPx == 10.0);
    assert(cfg.lowerKeyAction == SHENG_BTN_SCROLL_DOWN);
    assert(cfg.upperKeyAction == SHENG_BTN_SCROLL_UP);
    assert(cfg.focusKeyAction == SHENG_BTN_FOCUS_SMART);
    assert(sheng_pen_config_is_drawing_mode(&cfg) == 0);
    assert(sheng_pen_config_needs_event_tap(&cfg) == 1);

    // Apply preset enum delegates identically
    sheng_pen_config_init_default(&cfg);
    sheng_pen_config_apply_preset(&cfg, SHENG_PRESET_TABLET_BROWSE);
    assert(cfg.scrollMode == SHENG_SCROLL_SMART_GLOBAL && cfg.dragThresholdPx == 10.0);
    assert(cfg.lowerKeyAction == SHENG_BTN_SCROLL_DOWN);
    assert(cfg.upperKeyAction == SHENG_BTN_SCROLL_UP);
    assert(cfg.focusKeyAction == SHENG_BTN_FOCUS_SMART);

    // Drawing / creative preset (scrollMode=OFF; lower=UNDO, upper=REDO, focus=FOCUS_SMART)
    sheng_pen_preset_drawing(&cfg);
    assert(cfg.scrollMode == SHENG_SCROLL_OFF);
    assert(cfg.lowerKeyAction == SHENG_BTN_UNDO);
    assert(cfg.upperKeyAction == SHENG_BTN_REDO);
    assert(cfg.focusKeyAction == SHENG_BTN_FOCUS_SMART);
    assert(sheng_pen_config_is_drawing_mode(&cfg) == 1);
    assert(sheng_pen_config_has_hold_scroll_button(&cfg) == 0);
    assert(sheng_pen_config_needs_event_tap(&cfg) == 1);

    sheng_pen_config_init_default(&cfg);
    sheng_pen_config_apply_preset(&cfg, SHENG_PRESET_CREATIVE);
    assert(cfg.scrollMode == SHENG_SCROLL_OFF);
    assert(cfg.lowerKeyAction == SHENG_BTN_UNDO);
    assert(cfg.upperKeyAction == SHENG_BTN_REDO);
    assert(cfg.focusKeyAction == SHENG_BTN_FOCUS_SMART);

    // Toggle Tablet <-> Drawing helper
    assert(sheng_pen_config_toggle_tablet_drawing(&cfg) == 1); // Drawing -> Tablet
    assert(cfg.scrollMode == SHENG_SCROLL_SMART_GLOBAL && cfg.lowerKeyAction == SHENG_BTN_SCROLL_DOWN);
    assert(cfg.upperKeyAction == SHENG_BTN_SCROLL_UP && cfg.focusKeyAction == SHENG_BTN_FOCUS_SMART);
    assert(sheng_pen_config_toggle_tablet_drawing(&cfg) == 0); // Tablet -> Drawing
    assert(cfg.scrollMode == SHENG_SCROLL_OFF && cfg.lowerKeyAction == SHENG_BTN_UNDO);
    assert(cfg.upperKeyAction == SHENG_BTN_REDO && cfg.focusKeyAction == SHENG_BTN_FOCUS_SMART);
    // From native default -> switches to Drawing first, then Tablet
    sheng_pen_config_init_default(&cfg);
    assert(sheng_pen_config_is_drawing_mode(&cfg) == 0);
    assert(sheng_pen_config_toggle_tablet_drawing(&cfg) == 0);
    assert(sheng_pen_config_is_drawing_mode(&cfg) == 1);
    assert(sheng_pen_config_toggle_tablet_drawing(&cfg) == 1);
    assert(cfg.scrollMode == SHENG_SCROLL_SMART_GLOBAL);

    // Backwards-compatible enum numbering & needs_event_tap for new actions
    assert((int)SHENG_BTN_NATIVE == 0 && (int)SHENG_BTN_UNDO == 3 && (int)SHENG_BTN_REDO == 4);
    assert((int)SHENG_BTN_SCREENSHOT == 5 && (int)SHENG_BTN_DISABLED == 11);
    assert((int)SHENG_BTN_SCROLL_DOWN == 12 && (int)SHENG_BTN_SCROLL_UP == 13);
    assert((int)SHENG_BTN_FOCUS_SMART == 14);
    assert((int)SHENG_BTN_ACTION_COUNT == 15 && (int)SHENG_BTN_COUNT == 15);
    assert(sheng_pen_sanitize_action(12) == SHENG_BTN_SCROLL_DOWN);
    assert(sheng_pen_sanitize_action(13) == SHENG_BTN_SCROLL_UP);
    assert(sheng_pen_sanitize_action(14) == SHENG_BTN_FOCUS_SMART);
    assert(sheng_pen_sanitize_action(15) == SHENG_BTN_NATIVE);

    sheng_pen_config_init_default(&cfg);
    cfg.lowerKeyAction = SHENG_BTN_SCROLL_DOWN;
    assert(sheng_pen_config_needs_event_tap(&cfg) == 1);
    cfg.lowerKeyAction = SHENG_BTN_NATIVE;
    cfg.upperKeyAction = SHENG_BTN_SCROLL_UP;
    assert(sheng_pen_config_needs_event_tap(&cfg) == 1);
    cfg.upperKeyAction = SHENG_BTN_NATIVE;
    cfg.focusKeyAction = SHENG_BTN_REDO;
    assert(sheng_pen_config_needs_event_tap(&cfg) == 1);
    cfg.focusKeyAction = SHENG_BTN_FOCUS_SMART;
    assert(sheng_pen_config_needs_event_tap(&cfg) == 1);

    // Default preset restores zero-overhead native state & 10 pt threshold
    sheng_pen_config_apply_preset(&cfg, SHENG_PRESET_DEFAULT);
    assert(cfg.dragThresholdPx == 10.0);
    assert(sheng_pen_config_needs_event_tap(&cfg) == 0);

    // Sanitization of out-of-range raw integers & NaN/out-of-bounds float values
    assert(sheng_pen_sanitize_scroll_mode(-1) == SHENG_SCROLL_OFF);
    assert(sheng_pen_sanitize_scroll_mode(99) == SHENG_SCROLL_OFF);
    assert(sheng_pen_sanitize_action(-5) == SHENG_BTN_NATIVE);
    assert(sheng_pen_sanitize_action(999) == SHENG_BTN_NATIVE);
    assert(sheng_pen_sanitize_action((int)SHENG_BTN_DISABLED) == SHENG_BTN_DISABLED);

    cfg.scrollMode = sheng_pen_sanitize_scroll_mode(99);
    cfg.lowerKeyAction = sheng_pen_sanitize_action(-5);
    cfg.upperKeyAction = sheng_pen_sanitize_action(999);
    cfg.focusKeyAction = SHENG_BTN_DISABLED;
    cfg.naturalScroll = 7u;
    cfg.inertiaEnabled = 3u;
    cfg.scrollSensitivity = NAN;
    cfg.dragThresholdPx = 42.0;
    sheng_pen_config_sanitize(&cfg);
    assert(cfg.scrollMode == SHENG_SCROLL_OFF);
    assert(cfg.naturalScroll == 1u && cfg.inertiaEnabled == 1u);
    assert(cfg.lowerKeyAction == SHENG_BTN_NATIVE);
    assert(cfg.upperKeyAction == SHENG_BTN_NATIVE);
    assert(cfg.focusKeyAction == SHENG_BTN_DISABLED);
    assert(cfg.scrollSensitivity == SHENG_PEN_SENSITIVITY_MIN);
    assert(cfg.dragThresholdPx == SHENG_PEN_DRAG_THRESHOLD_MAX);
    assert(sheng_pen_config_needs_event_tap(&cfg) == 1);

    printf("[PASS] test_settings_config_presets_and_sanitize\n");
}

static void test_settings_key_correlator_and_keyboard_isolation() {
    // Key slot mapping
    assert(sheng_pen_key_slot_from_hid_usage(0x4Eu) == SHENG_PEN_KEY_LOWER);
    assert(sheng_pen_key_slot_from_hid_usage(0x4Bu) == SHENG_PEN_KEY_UPPER);
    assert(sheng_pen_key_slot_from_hid_usage(0x6Eu) == SHENG_PEN_KEY_FOCUS);
    assert(sheng_pen_key_slot_from_hid_usage(0x04u) == SHENG_PEN_KEY_NONE);
    assert(sheng_pen_key_slot_from_vk(121) == SHENG_PEN_KEY_LOWER);
    assert(sheng_pen_key_slot_from_vk(116) == SHENG_PEN_KEY_UPPER);
    assert(sheng_pen_key_slot_from_vk(80) == SHENG_PEN_KEY_FOCUS);
    assert(sheng_pen_key_slot_from_vk(0) == SHENG_PEN_KEY_NONE);
    assert(sheng_pen_hid_usage_for_slot(SHENG_PEN_KEY_LOWER) == 0x4Eu);
    assert(sheng_pen_hid_usage_for_slot(SHENG_PEN_KEY_UPPER) == 0x4Bu);
    assert(sheng_pen_hid_usage_for_slot(SHENG_PEN_KEY_FOCUS) == 0x6Eu);

    ShengPenKeyCorrelator corr;
    sheng_pen_key_correlator_init(&corr);
    ShengPenUserConfig cfg;
    sheng_pen_config_init_default(&cfg);
    cfg.lowerKeyAction = SHENG_BTN_HOLD_SCROLL;

    // 1. Main Xiaomi Magnetic Keyboard presses PageDown -> NO Focus Pen HID report -> MUST NOT match!
    assert(sheng_pen_key_correlator_match_cg_event(&corr, SHENG_PEN_KEY_LOWER, 1, 0, 1000ull) == 0);
    assert(sheng_pen_key_correlator_match_cg_event(&corr, SHENG_PEN_KEY_LOWER, 0, 0, 1050ull) == 0);
    assert(sheng_pen_key_correlator_is_hold_scroll_active(&corr, &cfg) == 0);

    // 2. Focus Pen HID reports 0x4E down at t=2000, CG KeyDown arrives at t=2035 (35ms <= 80ms) -> matches!
    sheng_pen_key_correlator_record_hid(&corr, SHENG_PEN_KEY_LOWER, 1, 2000ull);
    assert(sheng_pen_key_correlator_is_hold_scroll_active(&corr, &cfg) == 1);
    assert(sheng_pen_key_correlator_match_cg_event(&corr, SHENG_PEN_KEY_LOWER, 1, 0, 2035ull) == 1);
    // Double-claim by another non-repeat KeyDown from main keyboard 5ms later -> rejected!
    assert(sheng_pen_key_correlator_match_cg_event(&corr, SHENG_PEN_KEY_LOWER, 1, 0, 2040ull) == 0);
    // Auto-repeat while Focus Pen key is held -> matches!
    assert(sheng_pen_key_correlator_match_cg_event(&corr, SHENG_PEN_KEY_LOWER, 1, 1, 2400ull) == 1);
    // Paired KeyUp -> matches & clears active hold-scroll state!
    sheng_pen_key_correlator_record_hid(&corr, SHENG_PEN_KEY_LOWER, 0, 2600ull);
    assert(sheng_pen_key_correlator_match_cg_event(&corr, SHENG_PEN_KEY_LOWER, 0, 0, 2610ull) == 1);
    assert(sheng_pen_key_correlator_is_hold_scroll_active(&corr, &cfg) == 0);

    // 3. Stale Focus Pen HID report (> 80ms ago) -> main keyboard PageDown MUST NOT match!
    sheng_pen_key_correlator_record_hid(&corr, SHENG_PEN_KEY_UPPER, 1, 5000ull);
    assert(sheng_pen_key_correlator_match_cg_event(&corr, SHENG_PEN_KEY_UPPER, 1, 0, 5081ull) == 0);
    // Exact boundary (80ms) matches cleanly on fresh report
    sheng_pen_key_correlator_record_hid(&corr, SHENG_PEN_KEY_FOCUS, 1, 6000ull);
    assert(sheng_pen_key_correlator_match_cg_event(&corr, SHENG_PEN_KEY_FOCUS, 1, 0, 6080ull) == 1);
    assert(sheng_pen_key_correlator_match_cg_event(&corr, SHENG_PEN_KEY_FOCUS, 0, 0, 6150ull) == 1);

    // 4. [Regression B2-3] Unpaired KeyUp with hasHidUp==1 within 80ms MUST NOT be swallowed
    //    when cgInterceptedActive==0 (i.e. KeyDown was passed through to macOS).
    sheng_pen_key_correlator_init(&corr);
    sheng_pen_key_correlator_record_hid(&corr, SHENG_PEN_KEY_LOWER, 0, 7000ull);
    assert(corr.hasHidUp[SHENG_PEN_KEY_LOWER] == 1u);
    assert(corr.cgInterceptedActive[SHENG_PEN_KEY_LOWER] == 0u);
    assert(sheng_pen_key_correlator_match_cg_event(&corr, SHENG_PEN_KEY_LOWER, 0, 0, 7010ull) == 0);
    assert(corr.hasHidUp[SHENG_PEN_KEY_LOWER] == 0u);

    printf("[PASS] test_settings_key_correlator_and_keyboard_isolation\n");
}

static void test_settings_drag_bypass_classifier() {
    ShengPenUserConfig cfg;
    sheng_pen_config_init_default(&cfg);

    // 1. OFF mode -> never intercepts drags
    assert(sheng_pen_should_intercept_drag(&cfg, 1, 0, 0, "com.apple.Safari", "AXWebArea", 0) == SHENG_DRAG_PASSTHROUGH);

    // 2. HOLD_BUTTON mode -> passthrough without hold key, HOLD_SCROLL when key held (even in drawing app)
    cfg.scrollMode = SHENG_SCROLL_HOLD_BUTTON;
    cfg.lowerKeyAction = SHENG_BTN_HOLD_SCROLL;
    assert(sheng_pen_should_intercept_drag(&cfg, 1, 0, 0, "com.apple.Safari", "AXWebArea", 0) == SHENG_DRAG_PASSTHROUGH);
    assert(sheng_pen_should_intercept_drag(&cfg, 1, 1, 0, "org.kde.krita", "AXGroup", 0) == SHENG_DRAG_HOLD_SCROLL);

    // 3. SMART_GLOBAL mode
    cfg.scrollMode = SHENG_SCROLL_SMART_GLOBAL;
    // Trackpad/mouse (is_stylus=0) -> NEVER intercepted!
    assert(sheng_pen_should_intercept_drag(&cfg, 0, 0, 0, "com.apple.Safari", "AXWebArea", 0) == SHENG_DRAG_PASSTHROUGH);
    // Modifier bypass (Shift/Cmd/Opt/Ctrl) -> native text select / drag!
    assert(sheng_pen_should_intercept_drag(&cfg, 1, 0, 1, "com.apple.Safari", "AXWebArea", 0) == SHENG_DRAG_PASSTHROUGH);
    // Drawing / creative apps (case-insensitive CSV + custom bundle ID) -> native drawing!
    assert(sheng_pen_should_intercept_drag(&cfg, 1, 0, 0, "com.apple.freeform", "AXScrollArea", 0) == SHENG_DRAG_PASSTHROUGH);
    assert(sheng_pen_should_intercept_drag(&cfg, 1, 0, 0, "COM.APPLE.PREVIEW", "AXGroup", 0) == SHENG_DRAG_PASSTHROUGH);
    assert(sheng_pen_should_intercept_drag(&cfg, 1, 0, 0, "org.kde.krita", "AXUnknown", 0) == SHENG_DRAG_PASSTHROUGH);
    assert(sheng_pen_should_intercept_drag(&cfg, 1, 0, 0, "com.figma.Desktop", "AXWebArea", 0) == SHENG_DRAG_PASSTHROUGH);
    // Custom bundle list with spaces & semicolons
    sheng_pen_copy_str(cfg.bypassBundles, sizeof(cfg.bypassBundles), "  com.custom.Paint ; com.my.SketchApp , ");
    assert(sheng_pen_should_intercept_drag(&cfg, 1, 0, 0, "com.custom.paint", "AXScrollArea", 0) == SHENG_DRAG_PASSTHROUGH);
    assert(sheng_pen_should_intercept_drag(&cfg, 1, 0, 0, "com.my.SketchApp", "AXWebArea", 0) == SHENG_DRAG_PASSTHROUGH);
    // Interactive AXRole controls -> native drag!
    const char *bypassRoles[] = {
        "AXSlider", "AXScrollBar", "AXValueIndicator", "AXSplitter",
        "AXTitleBar", "AXCloseButton", "AXMinimizeButton", "AXZoomButton",
        "AXToolbar", "AXMenuBar", "AXMenuItem", "AXDockItem",
        "AXTab", "AXRadioButton", "AXPopUpButton", "AXComboBox",
        "AXTextField", "AXGrowArea"
    };
    for (size_t i = 0; i < sizeof(bypassRoles) / sizeof(bypassRoles[0]); ++i) {
        assert(sheng_pen_should_intercept_drag(&cfg, 1, 0, 0, "com.apple.Safari", bypassRoles[i], 0) == SHENG_DRAG_PASSTHROUGH);
    }
    // Editable text area -> native text selection!
    assert(sheng_pen_should_intercept_drag(&cfg, 1, 0, 0, "com.apple.Safari", "AXTextArea", 1) == SHENG_DRAG_PASSTHROUGH);

    // Scrollable content in normal apps -> SMART_SCROLL!
    const char *scrollRoles[] = { "AXWebArea", "AXScrollArea", "AXList", "AXOutline", "AXTable", "AXStaticText", "AXGroup", "AXUnknown", nullptr };
    for (size_t i = 0; i < sizeof(scrollRoles) / sizeof(scrollRoles[0]); ++i) {
        assert(sheng_pen_should_intercept_drag(&cfg, 1, 0, 0, "com.apple.Safari", scrollRoles[i], 0) == SHENG_DRAG_SMART_SCROLL);
    }

    printf("[PASS] test_settings_drag_bypass_classifier\n");
}

static void test_settings_scroll_tap_vs_drag_and_direction() {
    ShengPenUserConfig cfg;
    sheng_pen_config_init_default(&cfg);
    cfg.scrollMode = SHENG_SCROLL_SMART_GLOBAL;
    cfg.naturalScroll = 1u;
    cfg.inertiaEnabled = 0u;
    cfg.scrollSensitivity = 1.2;
    cfg.dragThresholdPx = 6.0;

    ShengPenScrollEngine eng;
    sheng_pen_scroll_engine_init(&eng);
    ShengPenScrollOutput out;

    // 1. Tap with small jitter (< 6pt) -> synthesizes crisp click at original point, zero scroll!
    sheng_pen_scroll_on_down(&eng, &cfg, 300.0, 400.0, 1000ull, SHENG_DRAG_SMART_SCROLL, &out);
    assert(out.consumeEvent == 1u && out.emitClick == 0u && out.emitScroll == 0u);
    assert(eng.state == SHENG_SCROLL_STATE_PENDING);

    sheng_pen_scroll_on_move(&eng, &cfg, 303.0, 404.0, 1016ull, 1, 0, &out); // dist = 5.0 < 6.0
    assert(out.consumeEvent == 1u && out.emitScroll == 0u);
    assert(eng.state == SHENG_SCROLL_STATE_PENDING);

    sheng_pen_scroll_on_up(&eng, &cfg, 1040ull, &out);
    assert(out.consumeEvent == 1u && out.emitClick == 1u);
    assert(out.clickX == 300.0 && out.clickY == 400.0);
    assert(eng.state == SHENG_SCROLL_STATE_IDLE);

    // 2. Drag past threshold with naturalScroll=1: dragging UP (y decreases 400 -> 380) emits negative scrollDy
    sheng_pen_scroll_on_down(&eng, &cfg, 300.0, 400.0, 2000ull, SHENG_DRAG_SMART_SCROLL, &out);
    sheng_pen_scroll_on_move(&eng, &cfg, 300.0, 380.0, 2016ull, 1, 0, &out); // dy = -20 * 1.2 = -24
    assert(eng.state == SHENG_SCROLL_STATE_SCROLLING);
    assert(out.consumeEvent == 1u && out.emitScroll == 1u);
    assert(out.scrollDx == 0 && out.scrollDy == -24);

    sheng_pen_scroll_on_up(&eng, &cfg, 2032ull, &out);
    assert(out.consumeEvent == 1u && out.emitClick == 0u && out.startInertiaTimer == 0u);
    assert(eng.state == SHENG_SCROLL_STATE_IDLE);

    // 3. Classic scroll (naturalScroll=0): dragging UP (y decreases) emits positive scrollDy
    cfg.naturalScroll = 0u;
    sheng_pen_scroll_on_down(&eng, &cfg, 300.0, 400.0, 3000ull, SHENG_DRAG_SMART_SCROLL, &out);
    sheng_pen_scroll_on_move(&eng, &cfg, 300.0, 380.0, 3016ull, 1, 0, &out);
    assert(out.emitScroll == 1u && out.scrollDy == 24);
    sheng_pen_scroll_on_up(&eng, &cfg, 3032ull, &out);
    assert(eng.state == SHENG_SCROLL_STATE_IDLE);

    printf("[PASS] test_settings_scroll_tap_vs_drag_and_direction\n");
}

static void test_settings_scroll_inertia_hover_and_smooth_page() {
    ShengPenUserConfig cfg;
    sheng_pen_config_init_default(&cfg);
    cfg.scrollMode = SHENG_SCROLL_SMART_GLOBAL;
    cfg.naturalScroll = 1u;
    cfg.inertiaEnabled = 1u;
    cfg.scrollSensitivity = 1.2;
    cfg.dragThresholdPx = 6.0;

    ShengPenScrollEngine eng;
    sheng_pen_scroll_engine_init(&eng);
    ShengPenScrollOutput out;

    // 1. Fast upward flick -> launches inertia timer, decays monotonically, stops cleanly
    sheng_pen_scroll_on_down(&eng, &cfg, 200.0, 500.0, 1000ull, SHENG_DRAG_SMART_SCROLL, &out);
    sheng_pen_scroll_on_move(&eng, &cfg, 200.0, 470.0, 1016ull, 1, 0, &out);
    sheng_pen_scroll_on_move(&eng, &cfg, 200.0, 430.0, 1032ull, 1, 0, &out);
    sheng_pen_scroll_on_up(&eng, &cfg, 1040ull, &out);
    assert(out.startInertiaTimer == 1u);
    assert(eng.state == SHENG_SCROLL_STATE_INERTIA);

    int32_t totalDy = 0;
    int ticks = 0;
    uint64_t t = 1040ull;
    while (eng.state == SHENG_SCROLL_STATE_INERTIA && ticks < 500) {
        t += 8ull;
        sheng_pen_scroll_on_inertia_tick(&eng, t, &out);
        if (out.emitScroll) {
            assert(out.scrollDy <= 0); // Must never reverse sign
            totalDy += out.scrollDy;
        }
        ticks++;
    }
    assert(eng.state == SHENG_SCROLL_STATE_IDLE);
    assert(out.stopInertiaTimer == 1u);
    assert(totalDy < -100); // Meaningful smooth glide

    // 2. Pause before lift (> 120ms) suppresses fling cleanly
    sheng_pen_scroll_on_down(&eng, &cfg, 200.0, 500.0, 5000ull, SHENG_DRAG_SMART_SCROLL, &out);
    sheng_pen_scroll_on_move(&eng, &cfg, 200.0, 440.0, 5016ull, 1, 0, &out);
    sheng_pen_scroll_on_up(&eng, &cfg, 5200ull, &out); // 184ms pause > 120ms
    assert(out.startInertiaTimer == 0u);
    assert(eng.state == SHENG_SCROLL_STATE_IDLE);

    // 3. Instant inertia cancel on new pen down
    sheng_pen_scroll_trigger_smooth_page(&eng, &cfg, 1, 6000ull, &out);
    assert(out.startInertiaTimer == 1u && eng.state == SHENG_SCROLL_STATE_INERTIA);
    sheng_pen_scroll_on_inertia_tick(&eng, 6008ull, &out);
    assert(out.emitScroll == 1u && out.scrollDy < 0); // page_down -> negative wheel1
    sheng_pen_scroll_on_down(&eng, &cfg, 200.0, 200.0, 6020ull, SHENG_DRAG_PASSTHROUGH, &out);
    assert(out.stopInertiaTimer == 1u && eng.state == SHENG_SCROLL_STATE_IDLE);

    // Smooth page UP -> positive wheel1 + explicit cancel
    sheng_pen_scroll_trigger_smooth_page(&eng, &cfg, 0, 7000ull, &out);
    assert(out.startInertiaTimer == 1u && eng.state == SHENG_SCROLL_STATE_INERTIA);
    sheng_pen_scroll_on_inertia_tick(&eng, 7008ull, &out);
    assert(out.emitScroll == 1u && out.scrollDy > 0);
    sheng_pen_scroll_cancel_inertia(&eng, &out);
    assert(out.stopInertiaTimer == 1u && eng.state == SHENG_SCROLL_STATE_IDLE);

    // 4. Hold-scroll hover mode (MouseMoved while holding side button, zero tip contact required)
    cfg.scrollMode = SHENG_SCROLL_HOLD_BUTTON;
    cfg.lowerKeyAction = SHENG_BTN_HOLD_SCROLL;
    sheng_pen_scroll_on_move(&eng, &cfg, 400.0, 400.0, 8000ull, 0, 1, &out);
    assert(eng.state == SHENG_SCROLL_STATE_SCROLLING && eng.holdHoverMode == 1u);
    assert(out.consumeEvent == 0u);
    sheng_pen_scroll_on_move(&eng, &cfg, 400.0, 380.0, 8016ull, 0, 1, &out);
    assert(out.consumeEvent == 0u && out.emitScroll == 1u && out.scrollDy == -24);
    sheng_pen_scroll_on_hold_key_released(&eng, &cfg, 8024ull, &out);
    assert(out.startInertiaTimer == 1u && eng.state == SHENG_SCROLL_STATE_INERTIA);
    sheng_pen_scroll_cancel_inertia(&eng, &out);
    assert(eng.state == SHENG_SCROLL_STATE_IDLE);

    // 5. [Regression B2-2] Non-dragged MouseMoved self-heals missed LeftMouseUp from
    //    both PENDING and SCROLLING (holdHoverMode==0) with ZERO scroll emitted.
    cfg.scrollMode = SHENG_SCROLL_SMART_GLOBAL;
    // 5a. Recovery from PENDING
    sheng_pen_scroll_on_down(&eng, &cfg, 300.0, 300.0, 9000ull, SHENG_DRAG_SMART_SCROLL, &out);
    assert(eng.state == SHENG_SCROLL_STATE_PENDING && eng.holdHoverMode == 0u);
    sheng_pen_scroll_on_move(&eng, &cfg, 320.0, 260.0, 9016ull, 0, 0, &out);
    assert(eng.state == SHENG_SCROLL_STATE_IDLE);
    assert(out.consumeEvent == 0u && out.emitClick == 0u && out.emitScroll == 0u && out.startInertiaTimer == 0u);

    // 5b. Recovery from SCROLLING (holdHoverMode==0) -> closes open scroll phase with CANCELLED (0,0)
    //     and never emits scroll deltas on mouse/trackpad hover
    sheng_pen_scroll_on_down(&eng, &cfg, 300.0, 300.0, 10000ull, SHENG_DRAG_SMART_SCROLL, &out);
    sheng_pen_scroll_on_move(&eng, &cfg, 300.0, 280.0, 10016ull, 1, 0, &out);
    assert(eng.state == SHENG_SCROLL_STATE_SCROLLING && eng.holdHoverMode == 0u);
    assert(out.emitScroll == 1u && out.scrollPhase == SHENG_SCROLL_PHASE_BEGAN);
    sheng_pen_scroll_on_move(&eng, &cfg, 300.0, 240.0, 10032ull, 0, 0, &out); // missed LeftMouseUp -> MouseMoved
    assert(eng.state == SHENG_SCROLL_STATE_IDLE && eng.scrollPhaseOpen == 0u);
    assert(out.consumeEvent == 0u && out.emitScroll == 1u && out.scrollDx == 0 && out.scrollDy == 0);
    assert(out.scrollPhase == SHENG_SCROLL_PHASE_CANCELLED && out.momentumPhase == SHENG_MOMENTUM_NONE);
    assert(out.startInertiaTimer == 0u);
    // Subsequent plain mouse moves remain IDLE with zero scroll
    sheng_pen_scroll_on_move(&eng, &cfg, 300.0, 200.0, 10048ull, 0, 0, &out);
    assert(eng.state == SHENG_SCROLL_STATE_IDLE && out.consumeEvent == 0u && out.emitScroll == 0u);

    printf("[PASS] test_settings_scroll_inertia_hover_and_smooth_page\n");
}

static void test_v21_scroll_and_momentum_phase_balance() {
    ShengPenUserConfig cfg;
    sheng_pen_config_init_default(&cfg);
    cfg.scrollMode = SHENG_SCROLL_SMART_GLOBAL;
    cfg.naturalScroll = 1u;
    cfg.inertiaEnabled = 1u;
    cfg.scrollSensitivity = 1.0;
    cfg.dragThresholdPx = 10.0;

    ShengPenScrollEngine eng;
    sheng_pen_scroll_engine_init(&eng);
    ShengPenScrollOutput out;

    // 1. Full gesture: BEGAN -> CHANGED -> ENDED -> MOMENTUM_BEGIN -> CONTINUE -> END
    sheng_pen_scroll_on_down(&eng, &cfg, 200.0, 500.0, 1000ull, SHENG_DRAG_SMART_SCROLL, &out);
    assert(out.emitScroll == 0u);

    // Move 12pt (> 10pt threshold) -> BEGAN
    sheng_pen_scroll_on_move(&eng, &cfg, 200.0, 488.0, 1010ull, 1, 0, &out);
    assert(out.emitScroll == 1u && out.scrollDy == -12);
    assert(out.scrollPhase == SHENG_SCROLL_PHASE_BEGAN && out.momentumPhase == SHENG_MOMENTUM_NONE);
    assert(eng.scrollPhaseOpen == 1u);

    // Move another 15pt -> CHANGED
    sheng_pen_scroll_on_move(&eng, &cfg, 200.0, 473.0, 1020ull, 1, 0, &out);
    assert(out.emitScroll == 1u && out.scrollDy == -15);
    assert(out.scrollPhase == SHENG_SCROLL_PHASE_CHANGED && out.momentumPhase == SHENG_MOMENTUM_NONE);

    // Lift -> ENDED (0,0) + startInertiaTimer (vel = -27 / 0.020 = -1350 px/s >= 260)
    sheng_pen_scroll_on_up(&eng, &cfg, 1024ull, &out);
    assert(out.emitScroll == 1u && out.scrollDx == 0 && out.scrollDy == 0);
    assert(out.scrollPhase == SHENG_SCROLL_PHASE_ENDED && out.momentumPhase == SHENG_MOMENTUM_NONE);
    assert(eng.scrollPhaseOpen == 0u);
    assert(out.startInertiaTimer == 1u && eng.state == SHENG_SCROLL_STATE_INERTIA);

    // First inertia tick -> MOMENTUM_BEGIN
    uint64_t t = 1032ull;
    sheng_pen_scroll_on_inertia_tick(&eng, t, &out);
    assert(out.emitScroll == 1u && out.scrollDy < 0);
    assert(out.scrollPhase == SHENG_SCROLL_PHASE_NONE && out.momentumPhase == SHENG_MOMENTUM_BEGIN);
    assert(eng.momentumPhaseOpen == 1u);

    // Second inertia tick -> MOMENTUM_CONTINUE
    t += 8ull;
    sheng_pen_scroll_on_inertia_tick(&eng, t, &out);
    assert(out.emitScroll == 1u && out.scrollDy < 0);
    assert(out.scrollPhase == SHENG_SCROLL_PHASE_NONE && out.momentumPhase == SHENG_MOMENTUM_CONTINUE);

    // Coast to natural stop -> MOMENTUM_END (0,0)
    int gotEnd = 0;
    for (int i = 0; i < 600 && eng.state == SHENG_SCROLL_STATE_INERTIA; ++i) {
        t += 8ull;
        sheng_pen_scroll_on_inertia_tick(&eng, t, &out);
        if (out.momentumPhase == SHENG_MOMENTUM_END) {
            assert(out.emitScroll == 1u && out.scrollDx == 0 && out.scrollDy == 0);
            assert(out.scrollPhase == SHENG_SCROLL_PHASE_NONE && out.stopInertiaTimer == 1u);
            gotEnd = 1;
        }
    }
    assert(gotEnd == 1 && eng.state == SHENG_SCROLL_STATE_IDLE && eng.momentumPhaseOpen == 0u);

    // 2. Momentum cancelled mid-glide by new touch -> MUST emit MOMENTUM_END (0,0)
    sheng_pen_scroll_trigger_smooth_page(&eng, &cfg, 1, 5000ull, &out);
    sheng_pen_scroll_on_inertia_tick(&eng, 5008ull, &out);
    assert(out.momentumPhase == SHENG_MOMENTUM_BEGIN);
    sheng_pen_scroll_on_down(&eng, &cfg, 200.0, 200.0, 5020ull, SHENG_DRAG_SMART_SCROLL, &out);
    assert(out.stopInertiaTimer == 1u && out.emitScroll == 1u);
    assert(out.scrollDx == 0 && out.scrollDy == 0);
    assert(out.scrollPhase == SHENG_SCROLL_PHASE_NONE && out.momentumPhase == SHENG_MOMENTUM_END);
    assert(eng.momentumPhaseOpen == 0u);

    // Cancel all during active drag -> MUST emit CANCELLED (0,0)
    sheng_pen_scroll_on_move(&eng, &cfg, 200.0, 180.0, 5030ull, 1, 0, &out);
    assert(out.scrollPhase == SHENG_SCROLL_PHASE_BEGAN && eng.scrollPhaseOpen == 1u);
    sheng_pen_scroll_on_cancel_all(&eng, &out);
    assert(out.emitScroll == 1u && out.scrollDx == 0 && out.scrollDy == 0);
    assert(out.scrollPhase == SHENG_SCROLL_PHASE_CANCELLED && eng.scrollPhaseOpen == 0u);
    assert(eng.state == SHENG_SCROLL_STATE_IDLE);

    printf("[PASS] test_v21_scroll_and_momentum_phase_balance\n");
}

static void test_v21_sliding_window_velocity_no_paired_spike() {
    ShengPenUserConfig cfg;
    sheng_pen_config_init_default(&cfg);
    cfg.scrollMode = SHENG_SCROLL_SMART_GLOBAL;
    cfg.naturalScroll = 1u;
    cfg.inertiaEnabled = 1u;
    cfg.scrollSensitivity = 1.0;
    cfg.dragThresholdPx = 10.0;

    ShengPenScrollEngine eng;
    sheng_pen_scroll_engine_init(&eng);
    ShengPenScrollOutput out;

    // Simulate real Phase 1.7 BackBoard paired 2ms / 6ms LDrag bursts moving at a steady
    // 1000 px/s (4px per 4ms average, delivered as 0px at +6ms, 8px at +2ms -> single-sample
    // dy/dt would have spiked to 4000 px/s!).
    sheng_pen_scroll_on_down(&eng, &cfg, 300.0, 500.0, 1000ull, SHENG_DRAG_SMART_SCROLL, &out);
    // Cross 10pt threshold at t=1010
    sheng_pen_scroll_on_move(&eng, &cfg, 300.0, 488.0, 1010ull, 1, 0, &out);
    // Paired 6ms / 2ms bursts: net -32px over 32ms = -1000 px/s
    sheng_pen_scroll_on_move(&eng, &cfg, 300.0, 488.0, 1016ull, 1, 0, &out); // +6ms, 0px
    sheng_pen_scroll_on_move(&eng, &cfg, 300.0, 480.0, 1018ull, 1, 0, &out); // +2ms, -8px (4000 px/s instant!)
    sheng_pen_scroll_on_move(&eng, &cfg, 300.0, 480.0, 1024ull, 1, 0, &out); // +6ms, 0px
    sheng_pen_scroll_on_move(&eng, &cfg, 300.0, 472.0, 1026ull, 1, 0, &out); // +2ms, -8px
    sheng_pen_scroll_on_move(&eng, &cfg, 300.0, 472.0, 1032ull, 1, 0, &out); // +6ms, 0px
    sheng_pen_scroll_on_move(&eng, &cfg, 300.0, 464.0, 1034ull, 1, 0, &out); // +2ms, -8px
    sheng_pen_scroll_on_move(&eng, &cfg, 300.0, 464.0, 1040ull, 1, 0, &out); // +6ms, 0px
    sheng_pen_scroll_on_move(&eng, &cfg, 300.0, 456.0, 1042ull, 1, 0, &out); // +2ms, -8px (instant 4000 px/s!)

    sheng_pen_scroll_on_up(&eng, &cfg, 1044ull, &out);
    assert(out.startInertiaTimer == 1u && eng.state == SHENG_SCROLL_STATE_INERTIA);
    // True speed is ~1000-1100 px/s; MUST NOT spike to 3000-4000 px/s!
    assert(eng.velY < -800.0 && eng.velY > -1500.0);

    // Slow wobble (~150 px/s < 260 px/s min threshold) MUST NOT launch inertia!
    sheng_pen_scroll_engine_init(&eng);
    sheng_pen_scroll_on_down(&eng, &cfg, 300.0, 500.0, 2000ull, SHENG_DRAG_SMART_SCROLL, &out);
    sheng_pen_scroll_on_move(&eng, &cfg, 300.0, 488.0, 2080ull, 1, 0, &out);
    sheng_pen_scroll_on_move(&eng, &cfg, 300.0, 485.0, 2100ull, 1, 0, &out); // -3px / 20ms = 150 px/s
    sheng_pen_scroll_on_up(&eng, &cfg, 2104ull, &out);
    assert(out.startInertiaTimer == 0u && eng.state == SHENG_SCROLL_STATE_IDLE);

    // Extreme flick MUST be capped cleanly at SHENG_PEN_INERTIA_MAX_VEL (2200 px/s)
    sheng_pen_scroll_engine_init(&eng);
    sheng_pen_scroll_on_down(&eng, &cfg, 300.0, 800.0, 3000ull, SHENG_DRAG_SMART_SCROLL, &out);
    sheng_pen_scroll_on_move(&eng, &cfg, 300.0, 600.0, 3020ull, 1, 0, &out); // -200px / 20ms = 10000 px/s
    sheng_pen_scroll_on_up(&eng, &cfg, 3022ull, &out);
    assert(out.startInertiaTimer == 1u && fabs(eng.velY) <= SHENG_PEN_INERTIA_MAX_VEL + 0.001);

    printf("[PASS] test_v21_sliding_window_velocity_no_paired_spike\n");
}

static void test_v21_post_scroll_refractory_and_proximity_leave() {
    ShengPenUserConfig cfg;
    sheng_pen_config_init_default(&cfg);
    cfg.scrollMode = SHENG_SCROLL_SMART_GLOBAL;
    cfg.naturalScroll = 1u;
    cfg.inertiaEnabled = 1u;
    cfg.scrollSensitivity = 1.0;
    cfg.dragThresholdPx = 10.0;

    ShengPenScrollEngine eng;
    sheng_pen_scroll_engine_init(&eng);
    ShengPenScrollOutput out;

    // 1. Finish a normal scroll at t=5000ms (sets lastScrollEndMs = 5000)
    sheng_pen_scroll_on_down(&eng, &cfg, 200.0, 500.0, 4950ull, SHENG_DRAG_SMART_SCROLL, &out);
    sheng_pen_scroll_on_move(&eng, &cfg, 200.0, 480.0, 4980ull, 1, 0, &out);
    sheng_pen_scroll_on_up(&eng, &cfg, 5000ull, &out);
    assert(eng.lastScrollEndMs == 5000ull);

    // 2. 100ms later (within 140ms refractory window): stray 12pt phantom pulse MUST NOT scroll!
    sheng_pen_scroll_on_down(&eng, &cfg, 200.0, 480.0, 5100ull, SHENG_DRAG_SMART_SCROLL, &out);
    assert(eng.state == SHENG_SCROLL_STATE_PENDING);
    assert(eng.activeDragThresholdPx == SHENG_PEN_REFRACTORY_MIN_THRESH_PX); // 16.0 pt
    sheng_pen_scroll_on_move(&eng, &cfg, 200.0, 468.0, 5120ull, 1, 0, &out); // 12pt < 16pt
    assert(eng.state == SHENG_SCROLL_STATE_PENDING && out.emitScroll == 0u);
    // Intentional tap still passes through as click on up
    sheng_pen_scroll_on_up(&eng, &cfg, 5130ull, &out);
    assert(out.emitClick == 1u && out.emitScroll == 0u && eng.state == SHENG_SCROLL_STATE_IDLE);

    // 3. Deliberate fast swipe (>= 16pt) within refractory window STILL scrolls!
    sheng_pen_scroll_on_down(&eng, &cfg, 200.0, 480.0, 5135ull, SHENG_DRAG_SMART_SCROLL, &out);
    sheng_pen_scroll_on_move(&eng, &cfg, 200.0, 460.0, 5150ull, 1, 0, &out); // 20pt >= 16pt
    assert(eng.state == SHENG_SCROLL_STATE_SCROLLING && out.scrollPhase == SHENG_SCROLL_PHASE_BEGAN);
    sheng_pen_scroll_on_up(&eng, &cfg, 5160ull, &out);
    assert(out.scrollPhase == SHENG_SCROLL_PHASE_ENDED);

    // 4. After > 140ms, threshold returns to normal 10pt
    sheng_pen_scroll_on_down(&eng, &cfg, 200.0, 480.0, 5350ull, SHENG_DRAG_SMART_SCROLL, &out);
    assert(eng.activeDragThresholdPx == 10.0);
    sheng_pen_scroll_on_move(&eng, &cfg, 200.0, 468.0, 5365ull, 1, 0, &out); // 12pt >= 10pt
    assert(eng.state == SHENG_SCROLL_STATE_SCROLLING && out.scrollPhase == SHENG_SCROLL_PHASE_BEGAN);

    // 5. Proximity leave during SCROLLING cancels with CANCELLED (0,0) and NO synthetic click!
    sheng_pen_scroll_on_proximity_leave(&eng, 5380ull, &out);
    assert(eng.state == SHENG_SCROLL_STATE_IDLE && eng.scrollPhaseOpen == 0u);
    assert(out.emitClick == 0u && out.emitScroll == 1u && out.scrollDx == 0 && out.scrollDy == 0);
    assert(out.scrollPhase == SHENG_SCROLL_PHASE_CANCELLED);

    // 6. Proximity leave during PENDING resets to IDLE with NO click and NO scroll!
    sheng_pen_scroll_on_down(&eng, &cfg, 200.0, 480.0, 6000ull, SHENG_DRAG_SMART_SCROLL, &out);
    assert(eng.state == SHENG_SCROLL_STATE_PENDING);
    sheng_pen_scroll_on_proximity_leave(&eng, 6020ull, &out);
    assert(eng.state == SHENG_SCROLL_STATE_IDLE && out.emitClick == 0u && out.emitScroll == 0u);

    // 7. Proximity leave during INERTIA MUST NOT kill natural coasting!
    sheng_pen_scroll_trigger_smooth_page(&eng, &cfg, 1, 7000ull, &out);
    assert(eng.state == SHENG_SCROLL_STATE_INERTIA);
    sheng_pen_scroll_on_proximity_leave(&eng, 7020ull, &out);
    assert(eng.state == SHENG_SCROLL_STATE_INERTIA && out.stopInertiaTimer == 0u && out.emitScroll == 0u);

    printf("[PASS] test_v21_post_scroll_refractory_and_proximity_leave\n");
}

static void test_v21_double_click_tracker() {
    ShengPenClickTracker ct;
    sheng_pen_click_tracker_init(&ct);

    // Click 1 -> 1
    assert(sheng_pen_click_tracker_next(&ct, 100.0, 200.0, 1000ull) == 1);
    // Click 2 within 450ms & <= 6pt -> 2
    assert(sheng_pen_click_tracker_next(&ct, 103.0, 204.0, 1300ull) == 2); // dist=5.0 <= 6.0, dt=300 <= 450
    // Click 3 within 450ms & <= 6pt -> 3
    assert(sheng_pen_click_tracker_next(&ct, 103.0, 204.0, 1500ull) == 3);
    // Click 4 wraps cleanly back to 1
    assert(sheng_pen_click_tracker_next(&ct, 103.0, 204.0, 1700ull) == 1);

    // Beyond 450ms -> resets to 1
    assert(sheng_pen_click_tracker_next(&ct, 103.0, 204.0, 2151ull) == 1); // dt=451 > 450
    // Beyond 6pt -> resets to 1
    assert(sheng_pen_click_tracker_next(&ct, 110.0, 204.0, 2250ull) == 1); // dist=7.0 > 6.0

    printf("[PASS] test_v21_double_click_tracker\n");
}

static void test_v22_button_scroll_glide_animator() {
    ShengPenButtonGlide g;
    sheng_pen_btn_glide_init(&g);
    ShengPenButtonGlideOutput out;

    // 1. SCROLL_DOWN: balanced BEGAN -> CHANGED+ -> ENDED (0), exact total = -360 pt
    sheng_pen_btn_glide_start(&g, 1, 1000ull, &out);
    assert(out.startTimer == 1u && out.emitCancelPrev == 0u && g.active == 1u);

    int beganCount = 0, changedCount = 0, endedCount = 0;
    int32_t totalDy = 0;
    uint64_t t = 1000ull;
    for (int i = 0; i < 64 && g.active; ++i) {
        t += SHENG_PEN_BTN_GLIDE_STEP_MS;
        sheng_pen_btn_glide_tick(&g, t, &out);
        if (out.emitScroll) {
            if (out.scrollPhase == SHENG_SCROLL_PHASE_BEGAN) {
                assert(beganCount == 0 && changedCount == 0 && endedCount == 0);
                assert(out.scrollDy < 0);
                beganCount++;
            } else if (out.scrollPhase == SHENG_SCROLL_PHASE_CHANGED) {
                assert(beganCount == 1 && endedCount == 0);
                assert(out.scrollDy < 0);
                changedCount++;
            } else if (out.scrollPhase == SHENG_SCROLL_PHASE_ENDED) {
                assert(beganCount == 1 && endedCount == 0);
                assert(out.scrollDy == 0 && out.stopTimer == 1u);
                endedCount++;
            } else {
                assert(false && "unexpected scroll phase during normal glide");
            }
            totalDy += out.scrollDy;
        }
    }
    assert(g.active == 0u && g.phaseOpen == 0u);
    assert(beganCount == 1 && changedCount > 5 && endedCount == 1);
    assert(totalDy == -(int32_t)SHENG_PEN_BTN_GLIDE_TOTAL_PT); // exact -360 pt

    // 2. SCROLL_UP: balanced BEGAN -> CHANGED+ -> ENDED (0), exact total = +360 pt
    sheng_pen_btn_glide_start(&g, 0, 2000ull, &out);
    assert(out.startTimer == 1u && out.emitCancelPrev == 0u);
    beganCount = changedCount = endedCount = 0;
    totalDy = 0;
    t = 2000ull;
    for (int i = 0; i < 64 && g.active; ++i) {
        t += SHENG_PEN_BTN_GLIDE_STEP_MS;
        sheng_pen_btn_glide_tick(&g, t, &out);
        if (out.emitScroll) {
            if (out.scrollPhase == SHENG_SCROLL_PHASE_BEGAN) { assert(out.scrollDy > 0); beganCount++; }
            else if (out.scrollPhase == SHENG_SCROLL_PHASE_CHANGED) { assert(out.scrollDy > 0); changedCount++; }
            else if (out.scrollPhase == SHENG_SCROLL_PHASE_ENDED) { assert(out.scrollDy == 0); endedCount++; }
            totalDy += out.scrollDy;
        }
    }
    assert(g.active == 0u && g.phaseOpen == 0u && beganCount == 1 && endedCount == 1);
    assert(totalDy == (int32_t)SHENG_PEN_BTN_GLIDE_TOTAL_PT); // exact +360 pt

    // 3. Preemption mid-glide emits CANCELLED for previous glide, then fresh glide completes cleanly
    sheng_pen_btn_glide_start(&g, 1, 3000ull, &out);
    sheng_pen_btn_glide_tick(&g, 3008ull, &out);
    assert(out.scrollPhase == SHENG_SCROLL_PHASE_BEGAN && g.phaseOpen == 1u);
    sheng_pen_btn_glide_start(&g, 0, 3016ull, &out);
    assert(out.emitCancelPrev == 1u && out.prevClosePhase == SHENG_SCROLL_PHASE_CANCELLED);
    assert(g.active == 1u && g.phaseOpen == 0u && g.emittedDy == 0);
    // Cancel before any tick on the new glide -> NO unmatched CANCELLED!
    sheng_pen_btn_glide_cancel(&g, &out);
    assert(out.stopTimer == 1u && out.emitScroll == 0u && g.active == 0u && g.phaseOpen == 0u);

    // 4. Explicit cancel while phaseOpen==1 emits CANCELLED (0)
    sheng_pen_btn_glide_start(&g, 1, 4000ull, &out);
    sheng_pen_btn_glide_tick(&g, 4008ull, &out);
    assert(g.phaseOpen == 1u);
    sheng_pen_btn_glide_cancel(&g, &out);
    assert(out.stopTimer == 1u && out.emitScroll == 1u && out.scrollDy == 0);
    assert(out.scrollPhase == SHENG_SCROLL_PHASE_CANCELLED && g.active == 0u && g.phaseOpen == 0u);

    // 5. Huge single time jump still stays balanced (tick 1: BEGAN -360, tick 2: ENDED 0)
    sheng_pen_btn_glide_start(&g, 1, 5000ull, &out);
    sheng_pen_btn_glide_tick(&g, 5500ull, &out);
    assert(out.emitScroll == 1u && out.scrollDy == -360 && out.scrollPhase == SHENG_SCROLL_PHASE_BEGAN);
    assert(g.active == 1u && g.phaseOpen == 1u);
    sheng_pen_btn_glide_tick(&g, 5508ull, &out);
    assert(out.emitScroll == 1u && out.scrollDy == 0 && out.scrollPhase == SHENG_SCROLL_PHASE_ENDED);
    assert(out.stopTimer == 1u && g.active == 0u && g.phaseOpen == 0u);

    printf("[PASS] test_v22_button_scroll_glide_animator\n");
}

static void test_v22_focus_key_short_long_press_and_reset() {
    ShengPenFocusPress fp;
    sheng_pen_focus_press_init(&fp);
    ShengPenFocusPressOutput out;

    // 1. Short press (< 450 ms) with auto-repeat ignored -> TOGGLE_MODE on KeyUp
    sheng_pen_focus_press_on_down(&fp, 0, 1000ull, &out);
    assert(out.startTimer == 1u && out.action == SHENG_FOCUS_ACT_NONE);
    assert(fp.active == 1u && fp.longFired == 0u);
    const uint64_t gen1 = out.timerGeneration;

    // Auto-repeat KeyDown while active MUST be ignored without restarting timer
    sheng_pen_focus_press_on_down(&fp, 1, 1200ull, &out);
    assert(out.startTimer == 0u && out.action == SHENG_FOCUS_ACT_NONE && fp.generation == gen1);

    // Duplicate non-repeat KeyDown while active MUST also be ignored
    sheng_pen_focus_press_on_down(&fp, 0, 1220ull, &out);
    assert(out.startTimer == 0u && out.action == SHENG_FOCUS_ACT_NONE && fp.generation == gen1);

    // KeyUp at 1449 ms (449 ms < 450 ms) -> cancel timer & toggle mode!
    sheng_pen_focus_press_on_up(&fp, 1449ull, &out);
    assert(out.cancelTimer == 1u && out.action == SHENG_FOCUS_ACT_TOGGLE_MODE);
    assert(fp.active == 0u && fp.longFired == 0u);

    // Stale timer callback from gen1 MUST NOT fire screenshot!
    sheng_pen_focus_press_on_timer(&fp, gen1, &out);
    assert(out.action == SHENG_FOCUS_ACT_NONE);

    // 2. Long press (>= 450 ms): timer fires SCREENSHOT immediately; KeyUp clears without toggling!
    sheng_pen_focus_press_on_down(&fp, 0, 2000ull, &out);
    assert(out.startTimer == 1u && fp.active == 1u);
    const uint64_t gen2 = out.timerGeneration;

    // Timer reaches 450 ms while held -> fires SCREENSHOT immediately!
    sheng_pen_focus_press_on_timer(&fp, gen2, &out);
    assert(out.action == SHENG_FOCUS_ACT_SCREENSHOT && fp.longFired == 1u && fp.active == 1u);

    // Duplicate timer fire for same generation -> ignored
    sheng_pen_focus_press_on_timer(&fp, gen2, &out);
    assert(out.action == SHENG_FOCUS_ACT_NONE);

    // Auto-repeat after long press fired -> ignored
    sheng_pen_focus_press_on_down(&fp, 1, 2600ull, &out);
    assert(out.startTimer == 0u && out.action == SHENG_FOCUS_ACT_NONE);

    // KeyUp at 2750 ms -> MUST NOT toggle mode, just clears state cleanly
    sheng_pen_focus_press_on_up(&fp, 2750ull, &out);
    assert(out.cancelTimer == 1u && out.action == SHENG_FOCUS_ACT_NONE);
    assert(fp.active == 0u && fp.longFired == 0u);

    // 3. Delayed timer race: held >= 450 ms and KeyUp arrives before timer callback
    sheng_pen_focus_press_on_down(&fp, 0, 3000ull, &out);
    const uint64_t gen3 = out.timerGeneration;
    sheng_pen_focus_press_on_up(&fp, 3450ull, &out); // exact 450 ms threshold -> SCREENSHOT
    assert(out.cancelTimer == 1u && out.action == SHENG_FOCUS_ACT_SCREENSHOT);
    assert(fp.active == 0u);
    // Late timer callback MUST NOT double-fire!
    sheng_pen_focus_press_on_timer(&fp, gen3, &out);
    assert(out.action == SHENG_FOCUS_ACT_NONE);

    // 4. Tap timeout / disable / quit reset cancels timer cleanly with zero dangling state
    sheng_pen_focus_press_on_down(&fp, 0, 4000ull, &out);
    const uint64_t gen4 = out.timerGeneration;
    assert(fp.active == 1u);
    sheng_pen_focus_press_reset(&fp, &out);
    assert(out.cancelTimer == 1u && out.action == SHENG_FOCUS_ACT_NONE);
    assert(fp.active == 0u && fp.longFired == 0u);
    sheng_pen_focus_press_on_timer(&fp, gen4, &out);
    assert(out.action == SHENG_FOCUS_ACT_NONE);
    sheng_pen_focus_press_on_up(&fp, 4100ull, &out);
    assert(out.action == SHENG_FOCUS_ACT_NONE && out.cancelTimer == 0u);

    // 5. Correlator cleanly matches Focus key 0x6E (KeyDown + auto-repeat + KeyUp) without hijacking keyboard
    ShengPenKeyCorrelator corr;
    sheng_pen_key_correlator_init(&corr);
    assert(sheng_pen_key_correlator_match_cg_event(&corr, SHENG_PEN_KEY_FOCUS, 1, 0, 5000ull) == 0);
    sheng_pen_key_correlator_record_hid(&corr, SHENG_PEN_KEY_FOCUS, 1, 5100ull);
    assert(sheng_pen_key_correlator_match_cg_event(&corr, SHENG_PEN_KEY_FOCUS, 1, 0, 5120ull) == 1);
    assert(sheng_pen_key_correlator_match_cg_event(&corr, SHENG_PEN_KEY_FOCUS, 1, 1, 5500ull) == 1);
    sheng_pen_key_correlator_record_hid(&corr, SHENG_PEN_KEY_FOCUS, 0, 5600ull);
    assert(sheng_pen_key_correlator_match_cg_event(&corr, SHENG_PEN_KEY_FOCUS, 0, 0, 5610ull) == 1);
    assert(corr.cgInterceptedActive[SHENG_PEN_KEY_FOCUS] == 0u);

    printf("[PASS] test_v22_focus_key_short_long_press_and_reset\n");
}

static void test_v22_sysctl_allowlist_and_sanitizer() {
    ShengPenKernelSysctlId id = SHENG_SYSCTL_NONE;
    int32_t clamped = 0;
    char buf[96];

    // 1. Valid allowlisted keys & boundary values
    assert(sheng_pen_sysctl_validate("kern.unixnu_pen_hover_move", 0, &id, &clamped) == 1);
    assert(id == SHENG_SYSCTL_HOVER_MOVE && clamped == 0);
    assert(sheng_pen_sysctl_validate("kern.unixnu_pen_hover_move", 1, &id, &clamped) == 1);
    assert(id == SHENG_SYSCTL_HOVER_MOVE && clamped == 1);
    assert(sheng_pen_sysctl_validate("kern.unixnu_pen_hover_move", -1, &id, &clamped) == 0);
    assert(id == SHENG_SYSCTL_HOVER_MOVE && clamped == 0);
    assert(sheng_pen_sysctl_validate("kern.unixnu_pen_hover_move", 2, &id, &clamped) == 0);
    assert(id == SHENG_SYSCTL_HOVER_MOVE && clamped == 1);

    assert(sheng_pen_sysctl_validate("kern.unixnu_pen_lift_drop", 0, &id, &clamped) == 1 && clamped == 0);
    assert(sheng_pen_sysctl_validate("kern.unixnu_pen_lift_drop", 55, &id, &clamped) == 1 && clamped == 55);
    assert(sheng_pen_sysctl_validate("kern.unixnu_pen_lift_drop", 100, &id, &clamped) == 1 && clamped == 100);
    assert(sheng_pen_sysctl_validate("kern.unixnu_pen_lift_drop", -1, &id, &clamped) == 0 && clamped == 0);
    assert(sheng_pen_sysctl_validate("kern.unixnu_pen_lift_drop", 101, &id, &clamped) == 0 && clamped == 100);

    assert(sheng_pen_sysctl_validate("kern.unixnu_pen_tap_slop", 0, &id, &clamped) == 1 && clamped == 0);
    assert(sheng_pen_sysctl_validate("kern.unixnu_pen_tap_slop", 120, &id, &clamped) == 1 && clamped == 120);
    assert(sheng_pen_sysctl_validate("kern.unixnu_pen_tap_slop", 200, &id, &clamped) == 1 && clamped == 200);
    assert(sheng_pen_sysctl_validate("kern.unixnu_pen_tap_slop", -5, &id, &clamped) == 0 && clamped == 0);
    assert(sheng_pen_sysctl_validate("kern.unixnu_pen_tap_slop", 201, &id, &clamped) == 0 && clamped == 200);

    assert(sheng_pen_sysctl_validate("kern.unixnu_pen_pmax", 1024, &id, &clamped) == 1 && clamped == 1024);
    assert(sheng_pen_sysctl_validate("kern.unixnu_pen_pmax", 3000, &id, &clamped) == 1 && clamped == 3000);
    assert(sheng_pen_sysctl_validate("kern.unixnu_pen_pmax", 4095, &id, &clamped) == 1 && clamped == 4095);
    assert(sheng_pen_sysctl_validate("kern.unixnu_pen_pmax", 6000, &id, &clamped) == 1 && clamped == 6000);
    assert(sheng_pen_sysctl_validate("kern.unixnu_pen_pmax", 8191, &id, &clamped) == 1 && clamped == 8191);
    assert(sheng_pen_sysctl_validate("kern.unixnu_pen_pmax", 1023, &id, &clamped) == 0 && clamped == 1024);
    assert(sheng_pen_sysctl_validate("kern.unixnu_pen_pmax", 8192, &id, &clamped) == 0 && clamped == 8191);

    // 2. Reject unknown OIDs and shell/AppleScript injection payloads strictly
    const char *badKeys[] = {
        nullptr,
        "",
        "kern.ostype",
        "kern.unixnu_disp_diag",
        "kern.unixnu_pen_hover_move; id",
        "kern.unixnu_pen_hover_move$(whoami)",
        "kern.unixnu_pen_hover_move\" && reboot",
        "kern.unixnu_pen_hover_move`id`",
        "kern.unixnu_pen_hover_move ",
        " kern.unixnu_pen_hover_move",
        "KERN.UNIXNU_PEN_HOVER_MOVE",
        "kern.unixnu_pen_pmax\n"
    };
    for (size_t i = 0; i < sizeof(badKeys) / sizeof(badKeys[0]); ++i) {
        assert(sheng_pen_sysctl_validate(badKeys[i], 1, &id, &clamped) == 0);
        assert(id == SHENG_SYSCTL_NONE && clamped == 0);
        assert(sheng_pen_sysctl_format_assignment(badKeys[i], 1, buf, sizeof(buf)) == 0);
        assert(buf[0] == '\0');
    }

    // 3. Safe assignment formatting (only canonical OID + bounded integer)
    assert(sheng_pen_sysctl_format_assignment("kern.unixnu_pen_hover_move", 1, buf, sizeof(buf)) == 1);
    assert(strcmp(buf, "kern.unixnu_pen_hover_move=1") == 0);
    assert(sheng_pen_sysctl_format_assignment("kern.unixnu_pen_lift_drop", 55, buf, sizeof(buf)) == 1);
    assert(strcmp(buf, "kern.unixnu_pen_lift_drop=55") == 0);
    assert(sheng_pen_sysctl_format_assignment("kern.unixnu_pen_tap_slop", 120, buf, sizeof(buf)) == 1);
    assert(strcmp(buf, "kern.unixnu_pen_tap_slop=120") == 0);
    assert(sheng_pen_sysctl_format_assignment("kern.unixnu_pen_pmax", 4095, buf, sizeof(buf)) == 1);
    assert(strcmp(buf, "kern.unixnu_pen_pmax=4095") == 0);
    // Out-of-range value rejected by formatter
    assert(sheng_pen_sysctl_format_assignment("kern.unixnu_pen_pmax", 9999, buf, sizeof(buf)) == 0);
    assert(buf[0] == '\0');
    // Insufficient buffer rejected cleanly
    char tiny[8];
    assert(sheng_pen_sysctl_format_assignment("kern.unixnu_pen_pmax", 4095, tiny, sizeof(tiny)) == 0);
    assert(tiny[0] == '\0');

    // 4. Pressure sensitivity preset bucketing
    assert(sheng_pen_sysctl_pmax_to_preset_index(3000) == 0);
    assert(sheng_pen_sysctl_pmax_to_preset_index(3096) == 0);
    assert(sheng_pen_sysctl_pmax_to_preset_index(4095) == 1);
    assert(sheng_pen_sysctl_pmax_to_preset_index(5000) == 1);
    assert(sheng_pen_sysctl_pmax_to_preset_index(6000) == 2);
    assert(sheng_pen_sysctl_pmax_to_preset_index(8191) == 2);
    assert(sheng_pen_sysctl_preset_index_to_pmax(0) == 3000);
    assert(sheng_pen_sysctl_preset_index_to_pmax(1) == 4095);
    assert(sheng_pen_sysctl_preset_index_to_pmax(2) == 6000);

    printf("[PASS] test_v22_sysctl_allowlist_and_sanitizer\n");
}

int main() {
    test_mac_codec();
    test_kernel_diag_parser();
    test_active_low_hall_hardware_states();
    test_status_priority_and_battery_resolver();
    test_auto_pair_debounce_and_backoff();
    test_low_battery_hysteresis();
    test_settings_config_presets_and_sanitize();
    test_settings_key_correlator_and_keyboard_isolation();
    test_settings_drag_bypass_classifier();
    test_settings_scroll_tap_vs_drag_and_direction();
    test_settings_scroll_inertia_hover_and_smooth_page();
    test_v21_scroll_and_momentum_phase_balance();
    test_v21_sliding_window_velocity_no_paired_spike();
    test_v21_post_scroll_refractory_and_proximity_leave();
    test_v21_double_click_tracker();
    test_v22_button_scroll_glide_animator();
    test_v22_focus_key_short_long_press_and_reset();
    test_v22_sysctl_allowlist_and_sanitizer();
    printf("ALL SHENG PEN DOCK + SETTINGS CORE TESTS PASSED (18/18)\n");
    return 0;
}
