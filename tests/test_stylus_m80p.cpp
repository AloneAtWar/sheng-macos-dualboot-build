// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for Xiaomi Focus Stylus 1st-Gen (M80p) pure-integer modules:
//   - TouchPen.h (4-plane 0x1d decoder, M80p tilt LUT, PalmCooldown)
//   - TouchPenStroke.h (hover/contact/lift/edge-hold & adaptive BLE cadence)
//   - PenBlePressure.h (15B prefixed, 14B unprefixed incl. low-byte=0x05, 3B, 2B, P81c, invalid)
//   - PenBleProfile.h (table-driven M80p / P81c / custom stylus profile matching & decoding)
//   - qbt_ble_adv_fixup.h (LE Meta 0x02/0x0D ADV discoverability fixup, SCAN_RSP learning, ShengBattery MAC LE)
//   - ShengPenHidCore.h (axis/pressure/tilt scaling, barrel isolation, 4-phase hover_move
//     dispatch planner with 2-step fast-lift/fast-down split, deterministic FNV-1a UUID v5)
//   - ShengPenPower.h (PMIC GLINK 0x53..0x5b encode/decode, double-MAC guard, timeout)
//   - penDescriptor byte-level USB HID report descriptor validation

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "../assets/stylus-m80p/PenBlePressure.h"
#include "../assets/stylus-m80p/PenBleProfile.h"
#include "../assets/stylus-m80p/qbt_ble_adv_fixup.h"
#include "../assets/stylus-m80p/ShengPenHidCore.h"
#include "../assets/stylus-m80p/ShengPenPower.h"
#include "../assets/stylus-m80p/TouchPen.h"
#include "../assets/stylus-m80p/TouchPenStroke.h"

static void put_le16(uint8_t *p, int16_t v) {
    uint16_t u = static_cast<uint16_t>(v);
    p[0] = static_cast<uint8_t>(u & 0xffu);
    p[1] = static_cast<uint8_t>((u >> 8) & 0xffu);
}

static void put_plane_short(uint8_t *plane, unsigned node, unsigned line, int16_t val) {
    // Nodes=40, Lines=12, RowMajor=false -> index = node * 12 + line
    put_le16(plane + (node * 12u + line) * 2u, val);
}

static void put_plane_long(uint8_t *plane, unsigned node, unsigned line, int16_t val) {
    // Nodes=60, Lines=8, RowMajor=true -> index = line * 60 + node
    put_le16(plane + (line * 60u + node) * 2u, val);
}

static void test_touch_pen_decode_and_tilt() {
    uint8_t payload[5160];
    memset(payload, 0, sizeof(payload));
    payload[shengPen::kindOffset] = shengPen::kind;

    // Empty planes must not decode.
    shengPen::Point pt = {};
    assert(!shengPen::decode(payload, sizeof(payload), false, pt));
    // Wrong kind must not decode.
    payload[shengPen::kindOffset] = 0x00;
    assert(!shengPen::decode(payload, sizeof(payload), false, pt));
    payload[shengPen::kindOffset] = shengPen::kind;

    uint8_t *p0 = payload + shengPen::planeOffset;
    uint8_t *p1 = p0 + shengPen::planeBytes;
    uint8_t *p2 = p1 + shengPen::planeBytes;
    uint8_t *p3 = p2 + shengPen::planeBytes;

    // Synthesize symmetric tip peak at short node 20 (centre=1056 -> 10560) and long node 30 (centre=1549 -> 15490)
    put_plane_short(p0, 19, 4, 400);
    put_plane_short(p0, 20, 4, 1200);
    put_plane_short(p0, 21, 4, 400);

    put_plane_long(p1, 29, 3, 400);
    put_plane_long(p1, 30, 3, 1200);
    put_plane_long(p1, 31, 3, 400);

    // Without ring signal, tip decodes and tilt stays neutral (0, 0).
    assert(shengPen::decode(payload, sizeof(payload), false, pt));
    assert(pt.x >= 15400 && pt.x <= 15580);
    // y is mirrored: shortMax - shortAxis = 20319 - 10560 = 9759
    assert(pt.y >= 9680 && pt.y <= 9840);
    assert(pt.tiltX == 0 && pt.tiltY == 0);
    // Symmetric 3-tap energy: 400 + 1200 + 400 = 2000 on both axes -> tipStrength == 2000.
    assert(pt.tipStrength == 2000);

    // Add ring shifted +1 long node (+500 in 0.1px -> +15 deg) and -2 short nodes (dy = 10560 - 9560 = +1000 -> ~59 deg)
    put_plane_short(p2, 17, 4, 300);
    put_plane_short(p2, 18, 4, 900);
    put_plane_short(p2, 19, 4, 300);

    put_plane_long(p3, 30, 3, 300);
    put_plane_long(p3, 31, 3, 900);
    put_plane_long(p3, 32, 3, 300);

    assert(shengPen::decode(payload, sizeof(payload), true, pt));
    assert(pt.tiltX >= 12 && pt.tiltX <= 18);
    assert(pt.tiltY >= 55 && pt.tiltY <= 62);

    // Direct M80p tilt LUT boundary verification.
    assert(shengPen::tilt(0) == 0);
    assert(shengPen::tilt(500) == 15);
    assert(shengPen::tilt(650) == 30);
    assert(shengPen::tilt(870) == 45);
    assert(shengPen::tilt(1010) == 60);
    assert(shengPen::tilt(1080) == 70);
    assert(shengPen::tilt(2000) == 70);
    assert(shengPen::tilt(-650) == -30);
    assert(shengPen::tilt(-1500) == -70);

    // Tunable decodeMin floor & raw rejected-frame peak energy telemetry.
    assert(shengPen::defaultDecodeMin == 260);
    assert(shengPen::decodeTrackThreshold(260) == 200);
    assert(shengPen::decodeTrackThreshold(130) == 100);
    assert(shengPen::decodeTrackThreshold(60) == 46);
    assert(shengPen::decodeTrackThreshold(10) == 46);
    assert(shengPen::decodeTrackThreshold(2000) == 769);

    // Exact default (260/200/200) boundary check.
    memset(payload, 0, sizeof(payload));
    payload[shengPen::kindOffset] = shengPen::kind;
    put_plane_short(p0, 19, 4, 59);
    put_plane_short(p0, 20, 4, 141);
    put_plane_short(p0, 21, 4, 59);
    put_plane_long(p1, 29, 3, 80);
    put_plane_long(p1, 30, 3, 180);
    put_plane_long(p1, 31, 3, 80);
    int rawShort = -1, rawLong = -1;
    assert(!shengPen::decode(payload, sizeof(payload), false, pt, 260, &rawShort, &rawLong));
    assert(rawShort == 259 && rawLong == 340);
    assert(shengPen::decode(payload, sizeof(payload), true, pt, 260, &rawShort, &rawLong));
    assert(rawShort == 259 && rawLong == 340 && pt.tipStrength == 259 && pt.tiltX == 0 && pt.tiltY == 0);
    put_plane_short(p0, 20, 4, 142);
    assert(shengPen::decode(payload, sizeof(payload), false, pt, 260, &rawShort, &rawLong));
    assert(rawShort == 260 && pt.tipStrength == 260);
    put_plane_short(p2, 17, 4, 49);
    put_plane_short(p2, 18, 4, 101);
    put_plane_short(p2, 19, 4, 49);
    put_plane_long(p3, 30, 3, 50);
    put_plane_long(p3, 31, 3, 100);
    put_plane_long(p3, 32, 3, 50);
    assert(shengPen::decode(payload, sizeof(payload), true, pt, 260, &rawShort, &rawLong));
    assert(pt.tiltX == 0 && pt.tiltY == 0);
    put_plane_short(p2, 18, 4, 102);
    assert(shengPen::decode(payload, sizeof(payload), true, pt, 260, &rawShort, &rawLong));
    assert(pt.tiltX >= 12 && pt.tiltX <= 18 && pt.tiltY >= 55 && pt.tiltY <= 62);

    // Weak signal unit (~180..350 tip & ~140 ring): rejected at default 260, decoded cleanly at decodeMin=130.
    memset(payload, 0, sizeof(payload));
    payload[shengPen::kindOffset] = shengPen::kind;
    put_plane_short(p0, 19, 4, 40);
    put_plane_short(p0, 20, 4, 110);
    put_plane_short(p0, 21, 4, 40);
    put_plane_long(p1, 29, 3, 45);
    put_plane_long(p1, 30, 3, 120);
    put_plane_long(p1, 31, 3, 45);
    put_plane_short(p2, 17, 4, 30);
    put_plane_short(p2, 18, 4, 80);
    put_plane_short(p2, 19, 4, 30);
    put_plane_long(p3, 30, 3, 30);
    put_plane_long(p3, 31, 3, 80);
    put_plane_long(p3, 32, 3, 30);
    assert(!shengPen::decode(payload, sizeof(payload), false, pt, 260, &rawShort, &rawLong));
    assert(rawShort == 190 && rawLong == 210);
    assert(!shengPen::decode(payload, sizeof(payload), true, pt, 260, &rawShort, &rawLong));
    assert(rawShort == 190 && rawLong == 210);
    assert(shengPen::decode(payload, sizeof(payload), false, pt, 130, &rawShort, &rawLong));
    assert(rawShort == 190 && rawLong == 210 && pt.tipStrength == 190);
    assert(pt.x >= 15400 && pt.x <= 15580 && pt.y >= 9680 && pt.y <= 9840);
    assert(pt.tiltX >= 12 && pt.tiltX <= 18 && pt.tiltY >= 55 && pt.tiltY <= 62);

    // Sub-floor noise (< 130 acquire, < 100 track) is still rejected at decodeMin=130 while reporting raw energies.
    memset(payload, 0, sizeof(payload));
    payload[shengPen::kindOffset] = shengPen::kind;
    put_plane_short(p0, 19, 4, 20);
    put_plane_short(p0, 20, 4, 55);
    put_plane_short(p0, 21, 4, 20);
    put_plane_long(p1, 29, 3, 25);
    put_plane_long(p1, 30, 3, 65);
    put_plane_long(p1, 31, 3, 25);
    assert(!shengPen::decode(payload, sizeof(payload), false, pt, 130, &rawShort, &rawLong));
    assert(rawShort == 95 && rawLong == 115);
    assert(!shengPen::decode(payload, sizeof(payload), true, pt, 130, &rawShort, &rawLong));
    assert(rawShort == 95 && rawLong == 115);

    printf("[PASS] test_touch_pen_decode_and_tilt\n");
}

static void test_palm_cooldown() {
    shengPen::PalmCooldown pc = {};
    constexpr uint64_t ms = 1000000ull;

    // Inactive initially -> passes finger frames.
    assert(!pc.shouldDropFingerFrame(100 * ms, 1, 12));

    // Arm at t = 1000 ms (250 ms cooldown -> until 1250 ms).
    pc.arm(1000 * ms);
    assert(pc.shouldDropFingerFrame(1050 * ms, 1, 12));
    assert(pc.shouldDropFingerFrame(1249 * ms, 2, 12));
    assert(pc.dropped == 2u);

    // At t = 1250 ms cooldown expired, but full-slot burst guard (n == 12) STILL suppresses transition burst.
    assert(pc.shouldDropFingerFrame(1250 * ms, 12, 12));
    assert(pc.dropped == 3u);

    // Normal 1-finger touch after cooldown passes cleanly.
    assert(!pc.shouldDropFingerFrame(1260 * ms, 1, 12));
    // Clean empty frame disarms burst guard.
    assert(!pc.shouldDropFingerFrame(1270 * ms, 0, 12));
    assert(!pc.burstGuard);
    assert(!pc.shouldDropFingerFrame(1280 * ms, 12, 12));

    printf("[PASS] test_palm_cooldown\n");
}

static void test_pen_ble_pressure() {
    uint32_t p = 0, raw = 0;

    // 1. 15-byte 0x05-prefixed M80p Report 5 (pressure = 0x08AB = 2219)
    uint8_t r15[15] = {0x05, 0xAB, 0x08, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    assert(sheng_pen_ble_decode_pressure_for_pid(SHENG_PEN_PID_FOCUS_M80P, 5, r15, sizeof(r15), &p, &raw) == 1);
    assert(raw == 2219u && p == 2219u);

    // 2. 15-byte with WRONG report prefix must be rejected.
    r15[0] = 0x04;
    assert(sheng_pen_ble_decode_pressure_for_pid(SHENG_PEN_PID_FOCUS_M80P, 5, r15, sizeof(r15), &p, &raw) == 0);

    // 3. 14-byte unprefixed M80p Report 5 (pressure = 3000 = 0x0BB8)
    uint8_t r14[14] = {0xB8, 0x0B, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    assert(sheng_pen_ble_decode_pressure_for_pid(SHENG_PEN_PID_FOCUS_M80P, 5, r14, sizeof(r14), &p, &raw) == 1);
    assert(raw == 3000u && p == 3000u);

    // 4. CRITICAL EDGE CASE: 14-byte unprefixed Report 5 where low byte == 0x05 (pressure = 0x0105 = 261)!
    // Must read data[0..1], NOT mistakenly treat data[0]==5 as a Report ID prefix!
    uint8_t r14_low5[14] = {0x05, 0x01, 0x99, 0x00, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    assert(sheng_pen_ble_decode_pressure_for_pid(SHENG_PEN_PID_FOCUS_M80P, 5, r14_low5, sizeof(r14_low5), &p, &raw) == 1);
    assert(raw == 261u && p == 261u);

    // 5. 2-byte unprefixed & 3-byte prefixed short payloads.
    uint8_t r2[2] = {0xFF, 0x1F}; // 8191
    assert(sheng_pen_ble_decode_pressure_for_pid(SHENG_PEN_PID_FOCUS_M80P, 5, r2, sizeof(r2), &p, &raw) == 1);
    assert(p == 8191u);

    uint8_t r3[3] = {0x05, 0xFF, 0x3F}; // 16383 -> clamped to 8191 for M80p
    assert(sheng_pen_ble_decode_pressure_for_pid(SHENG_PEN_PID_FOCUS_M80P, 5, r3, sizeof(r3), &p, &raw) == 1);
    assert(raw == 16383u && p == 8191u);

    // 6. P81c (16383 max) scales linearly to 0..8191 (8192 -> 4095)
    uint8_t rp81[15] = {0x05, 0x00, 0x20, 0}; // 8192
    assert(sheng_pen_ble_decode_pressure_for_pid(SHENG_PEN_PID_FOCUS_PRO_P81C, 5, rp81, sizeof(rp81), &p, &raw) == 1);
    assert(raw == 8192u && p == 4095u);

    // 7. Reject wrong report_id, NULL, or 1-byte buffers.
    assert(sheng_pen_ble_decode_pressure_for_pid(SHENG_PEN_PID_FOCUS_M80P, 2, r14, sizeof(r14), &p, &raw) == 0);
    assert(sheng_pen_ble_decode_pressure_for_pid(SHENG_PEN_PID_FOCUS_M80P, 5, r2, 1, &p, &raw) == 0);
    assert(sheng_pen_ble_decode_pressure_for_pid(SHENG_PEN_PID_FOCUS_M80P, 5, nullptr, 14, &p, &raw) == 0);

    // 8. Freshness helper.
    assert(sheng_pen_ble_fresh_pressure(4000, 1000, 1400, 500) == 4000u);
    assert(sheng_pen_ble_fresh_pressure(4000, 1000, 1500, 500) == 0u);
    assert(sheng_pen_ble_fresh_pressure(9999, 1000, 1100, 500) == 8191u);

    printf("[PASS] test_pen_ble_pressure\n");
}

static void test_pen_ble_report2() {
    uint32_t btns = 0, key = 0;

    // 1. Report-ID-prefixed [0x02, key] (macOS IOHIDUserDevice InputReportElements format)
    uint8_t rLower[2] = {0x02, 0x4e};
    assert(sheng_pen_ble_decode_report2(rLower, sizeof(rLower), &btns, &key) == 1);
    assert(btns == SHENG_PEN_BTN_LOWER && key == SHENG_PEN_KEY_LOWER);

    uint8_t rUpper[2] = {0x02, 0x4b};
    assert(sheng_pen_ble_decode_report2(rUpper, sizeof(rUpper), &btns, &key) == 1);
    assert(btns == SHENG_PEN_BTN_UPPER && key == SHENG_PEN_KEY_UPPER);

    uint8_t rFocus[2] = {0x02, 0x6e};
    assert(sheng_pen_ble_decode_report2(rFocus, sizeof(rFocus), &btns, &key) == 1);
    assert(btns == SHENG_PEN_BTN_FOCUS && key == SHENG_PEN_KEY_FOCUS);

    // 2. Release report [0x02, 0x00] -> valid decode with btns=0, key=0
    uint8_t rRel[2] = {0x02, 0x00};
    assert(sheng_pen_ble_decode_report2(rRel, sizeof(rRel), &btns, &key) == 1);
    assert(btns == 0u && key == 0u);

    // 3. Unprefixed 1-byte [0x4e]
    uint8_t rUnpref[1] = {0x4e};
    assert(sheng_pen_ble_decode_report2(rUnpref, sizeof(rUnpref), &btns, &key) == 1);
    assert(btns == SHENG_PEN_BTN_LOWER && key == SHENG_PEN_KEY_LOWER);

    // 4. Multi-key array report [0x02, 0x4e, 0x4b]
    uint8_t rMulti[3] = {0x02, 0x4e, 0x4b};
    assert(sheng_pen_ble_decode_report2(rMulti, sizeof(rMulti), &btns, &key) == 1);
    assert(btns == (SHENG_PEN_BTN_LOWER | SHENG_PEN_BTN_UPPER) && key == SHENG_PEN_KEY_LOWER);

    // 5. Invalid / empty / NULL buffers
    assert(sheng_pen_ble_decode_report2(nullptr, 2, &btns, &key) == 0);
    assert(sheng_pen_ble_decode_report2(rLower, 0, &btns, &key) == 0);
    assert(sheng_pen_ble_decode_report2(rLower, 2, nullptr, &key) == 0);

    printf("[PASS] test_pen_ble_report2\n");
}

static void test_sheng_pen_hid_core() {
    // Axis scaling 0..30479 -> 0..0x10000
    assert(sheng_pen_scale_axis_fixed(-10, SHENG_PEN_RAW_X_MAX) == 0);
    assert(sheng_pen_scale_axis_fixed(0, SHENG_PEN_RAW_X_MAX) == 0);
    assert(sheng_pen_scale_axis_fixed(SHENG_PEN_RAW_X_MAX, SHENG_PEN_RAW_X_MAX) == 0x10000);
    assert(sheng_pen_scale_axis_fixed(SHENG_PEN_RAW_X_MAX + 50, SHENG_PEN_RAW_X_MAX) == 0x10000);
    int32_t midX = sheng_pen_scale_axis_fixed(SHENG_PEN_RAW_X_MAX / 2, SHENG_PEN_RAW_X_MAX);
    assert(midX >= 0x7ff0 && midX <= 0x8010);

    // Pressure scaling 0..4095 -> 0..0x10000 (fixed) and 0..65535 (u16 integer mode)
    assert(sheng_pen_scale_pressure_fixed(0u, 4095u) == 0);
    assert(sheng_pen_scale_pressure_fixed(4095u, 4095u) == 0x10000);
    assert(sheng_pen_scale_pressure_fixed(6000u, 4095u) == 0x10000);
    int32_t halfP = sheng_pen_scale_pressure_fixed(2048u, 4095u);
    assert(halfP >= 0x7ff0 && halfP <= 0x8020);
    assert(sheng_pen_scale_pressure_u16(0u, 4095u) == 0u);
    assert(sheng_pen_scale_pressure_u16(4095u, 4095u) == 65535u);
    assert(sheng_pen_scale_pressure_u16(6000u, 4095u) == 65535u);
    assert(sheng_pen_scale_pressure_u16(100u, 0u) == 0u);
    uint32_t halfU16 = sheng_pen_scale_pressure_u16(2048u, 4095u);
    assert(halfU16 >= 32768u && halfU16 <= 32784u);
    assert(SHENG_PEN_PRESSURE_SCALE_NORM == 0u && SHENG_PEN_PRESSURE_SCALE_U16 == 1u);
    assert(SHENG_PEN_POINTER_RESOLUTION_FIXED == 26214400u);
    assert(SHENG_HID_USAGE_PAGE_DIGITIZER == 0x0du);
    assert(SHENG_HID_USAGE_DIG_PEN == 0x02u && SHENG_HID_USAGE_DIG_STYLUS == 0x20u);

    // Independent X/Y tilt scaling across all 3 tilt-scale modes
    // Mode 0 (normalized deg / 90.0 in 16.16 fixed): 45 deg -> 0.5 (0x8000), -45 deg -> -0x8000
    assert(sheng_pen_scale_tilt_fixed(45, SHENG_PEN_TILT_SCALE_NORM) == 32768);
    assert(sheng_pen_scale_tilt_fixed(-45, SHENG_PEN_TILT_SCALE_NORM) == -32768);
    // Clamping at +-70 deg
    assert(sheng_pen_scale_tilt_fixed(90, SHENG_PEN_TILT_SCALE_NORM) ==
           sheng_pen_scale_tilt_fixed(70, SHENG_PEN_TILT_SCALE_NORM));
    // Mode 1 (raw degrees in 16.16 fixed): 68 deg -> 68 << 16, -11 deg -> -11 << 16
    assert(sheng_pen_scale_tilt_fixed(68, SHENG_PEN_TILT_SCALE_DEG) == (68 * 65536));
    assert(sheng_pen_scale_tilt_fixed(-11, SHENG_PEN_TILT_SCALE_DEG) == (-11 * 65536));
    // Mode 2 (deg * 32767 / 90 in 16.16 fixed)
    assert(sheng_pen_scale_tilt_fixed(45, SHENG_PEN_TILT_SCALE_S16) == (16383 * 65536));
    // 16-bit HID descriptor tilt helper (tx * 32767 / 90)
    assert(sheng_pen_scale_tilt_s16(0) == 0);
    assert(sheng_pen_scale_tilt_s16(45) == 16383);
    assert(sheng_pen_scale_tilt_s16(-45) == -16383);
    assert(sheng_pen_scale_tilt_s16(70) == 25485);
    assert(sheng_pen_scale_tilt_s16(90) == 25485); // clamped to 70 deg

    // Button mask & event mask helpers (including barrel-button isolation)
    assert(sheng_pen_hid_button_mask(0x01u, 0) == 0u);
    assert(sheng_pen_hid_button_mask(0x03u, 1) == 1u);
    assert(sheng_pen_hid_button_mask(0x07u, 1) == 3u); // tip + lower barrel
    assert(sheng_pen_hid_button_mask(0x0du, 0) == 6u); // lower + upper barrel while hovering
    assert(sheng_pen_hid_button_mask_ex(0x0fu, 1, 0u) == 1u); // barrelBtns=0 keeps tip, suppresses barrels
    assert(sheng_pen_hid_button_mask_ex(0x0du, 0, 0u) == 0u); // barrelBtns=0 suppresses hover barrels
    assert(sheng_pen_hid_button_mask_ex(0x0fu, 1, 1u) == 7u); // barrelBtns=1 passes tip + both barrels
    // Full-scale pmax=8191 u16 pressure & s16 tilt scaling
    assert(sheng_pen_scale_pressure_u16(0u, 8191u) == 0u);
    assert(sheng_pen_scale_pressure_u16(8191u, 8191u) == 65535u);
    uint32_t half8191 = sheng_pen_scale_pressure_u16(4096u, 8191u);
    assert(half8191 >= 32768u && half8191 <= 32784u);
    uint32_t em = sheng_pen_hid_event_mask(1, 0, 1, 0, 1, 1);
    assert(em == (SHENG_HID_DIG_EVENT_RANGE | SHENG_HID_DIG_EVENT_TOUCH |
                  SHENG_HID_DIG_EVENT_POSITION | SHENG_HID_DIG_EVENT_ATTRIBUTE));

    // Deterministic UUID v5 formatting matching NativeLegacyDisplay / NativeHidInput / ShengAlsHidCore bit-for-bit
    auto ref_native_uuid = [](uint64_t seed, char out[37]) {
        static const char label[] = "builtin-display-container";
        static const char hex[] = "0123456789ABCDEF";
        uint8_t u[16];
        uint64_t h = 0xcbf29ce484222325ull;
        for (unsigned i = 0; i < 8u; ++i) h = (h ^ ((seed >> (8u * i)) & 0xffu)) * 0x100000001b3ull;
        for (unsigned half = 0; half < 2u; ++half) {
            for (const char *c = label; *c; ++c) h = (h ^ (uint8_t)*c) * 0x100000001b3ull;
            h = (h ^ (uint64_t)half) * 0x100000001b3ull;
            for (unsigned i = 0; i < 8u; ++i) u[half * 8u + i] = (uint8_t)(h >> (8u * i));
        }
        u[6] = (uint8_t)((u[6] & 0x0fu) | 0x50u);
        u[8] = (uint8_t)((u[8] & 0x3fu) | 0x80u);
        unsigned p = 0;
        for (unsigned i = 0; i < 16u; ++i) {
            if (i == 4u || i == 6u || i == 8u || i == 10u) out[p++] = '-';
            out[p++] = hex[(u[i] >> 4) & 0xfu];
            out[p++] = hex[u[i] & 0xfu];
        }
        out[36] = '\0';
    };
    const uint64_t seeds[] = {0ULL, 0x0123456789abcdefULL, 0xdeadbeefcafebabeULL};
    for (uint64_t s : seeds) {
        char u1[37], uref[37];
        sheng_pen_format_container_uuid(s, u1);
        ref_native_uuid(s, uref);
        assert(strlen(u1) == 36u && strcmp(u1, uref) == 0);
        assert(u1[8] == '-' && u1[13] == '-' && u1[14] == '5' && u1[18] == '-' && u1[23] == '-');
        assert(u1[19] == '8' || u1[19] == '9' || u1[19] == 'A' || u1[19] == 'B');
    }
    // Literal golden UUID v5 assertion for synthetic non-device seed (guards against shared-algorithm regressions).
    char golden[37];
    sheng_pen_format_container_uuid(0x0123456789abcdefULL, golden);
    assert(strcmp(golden, "5FD4E93C-DF05-537D-9E08-44E95FB34827") == 0);
    assert(SHENG_HID_TRANSDUCER_TYPE_STYLUS == 0u);
    assert(SHENG_HID_TRANSDUCER_TYPE_FINGER == 2u);
    assert(SHENG_HID_FIELD_DIG_IDENTITY == 0x000b0006u);
    assert(SHENG_HID_FIELD_DIG_DISPLAY_INT == 0x000b0019u);
    assert(SHENG_HID_SUPPORTED_EVENT_MASK_DIG == (1ULL << 11));

    printf("[PASS] test_sheng_pen_hid_core\n");
}

// Host mirror of ShengPenHidService::dispatchSample/dispatchSingleStep step execution:
// identical per-step button/pressure/tilt gating, event mask, and prev* bookkeeping minus
// IOHIDEvent construction, so the suite can assert the exact digitizer event masks each
// dispatch plan produces (AloneAtWar/UniXNU-sheng#2, AloneAtWar/UniXNU-sheng#3).
struct HidStepMirror {
    struct Step {
        bool inRange = false;
        bool touch = false;
        uint32_t buttons = 0u;
        int32_t pressure = 0;
        uint32_t eventMask = 0u;
    };
    Step steps[2] = {};
    uint8_t count = 0u;

    bool prevInRange = false;
    bool prevTouch = false;
    int32_t prevX = -1;
    int32_t prevY = -1;
    uint32_t prevButtons = 0u;
    int32_t prevPressure = -1;
    int32_t prevTiltX = 0;
    int32_t prevTiltY = 0;

    void dispatchSample(int hoverMove, int x, int y, unsigned pressure, unsigned flags, int tx, int ty) {
        const bool inRange = (flags & 1u) != 0u;
        const bool touch = inRange && ((flags & 2u) != 0u) && pressure > 0u;
        const ShengPenHidPlan plan = sheng_pen_hid_plan_dispatch(
            hoverMove, inRange ? 1 : 0, touch ? 1 : 0, prevInRange ? 1 : 0, prevTouch ? 1 : 0);
        count = plan.count;
        const int32_t fx = sheng_pen_scale_axis_fixed(x, SHENG_PEN_RAW_X_MAX);
        const int32_t fy = sheng_pen_scale_axis_fixed(y, SHENG_PEN_RAW_Y_MAX);
        const int32_t scaledPressure = touch ? (int32_t)sheng_pen_scale_pressure_u16(pressure, 4095u) : 0;
        const int32_t scaledTiltX = inRange ? (int32_t)sheng_pen_scale_tilt_s16(tx) : 0;
        const int32_t scaledTiltY = inRange ? (int32_t)sheng_pen_scale_tilt_s16(ty) : 0;
        for (uint8_t idx = 0u; idx < plan.count; ++idx) {
            const bool stepInRange = plan.steps[idx].in_range != 0u;
            const bool stepTouch = plan.steps[idx].touch != 0u;
            const uint32_t stepButtons = stepInRange
                ? sheng_pen_hid_button_mask_ex(flags, stepTouch ? 1 : 0, 1u)
                : 0u;
            const int32_t stepPressure = stepTouch ? scaledPressure : 0;
            const int32_t stepTiltX = stepInRange ? scaledTiltX : 0;
            const int32_t stepTiltY = stepInRange ? scaledTiltY : 0;
            const bool posChanged = (fx != prevX || fy != prevY);
            const bool attrChanged = (stepButtons != prevButtons || stepPressure != prevPressure ||
                                      stepTiltX != prevTiltX || stepTiltY != prevTiltY);
            uint32_t eventMask = sheng_pen_hid_event_mask(
                stepInRange ? 1 : 0, prevInRange ? 1 : 0,
                stepTouch ? 1 : 0, prevTouch ? 1 : 0,
                posChanged ? 1 : 0, attrChanged ? 1 : 0);
            if (!eventMask && stepInRange) eventMask = SHENG_HID_DIG_EVENT_POSITION;
            steps[idx] = {stepInRange, stepTouch, stepButtons, stepPressure, eventMask};
            prevInRange = stepInRange;
            prevTouch = stepTouch;
            prevX = fx;
            prevY = fy;
            prevButtons = stepButtons;
            prevPressure = stepPressure;
            prevTiltX = stepTiltX;
            prevTiltY = stepTiltY;
        }
    }
};

static void test_sheng_pen_hid_hover_move_dispatch() {
    constexpr uint32_t kRange = SHENG_HID_DIG_EVENT_RANGE;
    constexpr uint32_t kTouch = SHENG_HID_DIG_EVENT_TOUCH;
    constexpr uint32_t kPosition = SHENG_HID_DIG_EVENT_POSITION;
    constexpr uint32_t kAttribute = SHENG_HID_DIG_EVENT_ATTRIBUTE;

    // Exhaustive transition tables: prev (in_range, touch) -> sample (in_range, touch).
    struct Case { int pr, pt, r, t; uint8_t count, s0r, s0t, s1r, s1t; };
    // hover_move=1: only the two dual-edge transitions split; every single-edge transition
    // stays one step and (0,0)->(0,0) stays silent.
    const Case hm1[] = {
        {0, 0, 0, 0, 0, 0, 0, 0, 0},   // (0,0)->(0,0): nothing to emit
        {0, 0, 1, 0, 1, 1, 0, 0, 0},   // (0,0)->(1,0): proximity enter
        {0, 0, 1, 1, 2, 1, 0, 1, 1},   // (0,0)->(1,1): fast touch-down splits through (1,0)
        {1, 0, 0, 0, 1, 0, 0, 0, 0},   // (1,0)->(0,0): proximity exit
        {1, 0, 1, 0, 1, 1, 0, 0, 0},   // (1,0)->(1,0): hover move
        {1, 0, 1, 1, 1, 1, 1, 0, 0},   // (1,0)->(1,1): touch down
        {1, 1, 0, 0, 2, 1, 0, 0, 0},   // (1,1)->(0,0): fast lift splits through (1,0)
        {1, 1, 1, 0, 1, 1, 0, 0, 0},   // (1,1)->(1,0): touch up while hovering
        {1, 1, 1, 1, 1, 1, 1, 0, 0},   // (1,1)->(1,1): stroke
    };
    // hover_move=0 (tablet mode): must stay 100% intact, including its existing 2-step splits.
    const Case hm0[] = {
        {0, 0, 0, 0, 0, 0, 0, 0, 0},   // (0,0)->(0,0): nothing to emit
        {0, 0, 1, 0, 0, 0, 0, 0, 0},   // (0,0)->(1,0): hover suppressed
        {0, 0, 1, 1, 2, 1, 0, 1, 1},   // (0,0)->(1,1): proximity enter + touch down
        {1, 0, 0, 0, 1, 0, 0, 0, 0},   // (1,0)->(0,0): proximity exit
        {1, 0, 1, 0, 1, 0, 0, 0, 0},   // (1,0)->(1,0): hover suppressed -> exit
        {1, 0, 1, 1, 1, 1, 1, 0, 0},   // (1,0)->(1,1): touch down
        {1, 1, 0, 0, 2, 1, 0, 0, 0},   // (1,1)->(0,0): touch up + proximity exit
        {1, 1, 1, 0, 2, 1, 0, 0, 0},   // (1,1)->(1,0): touch up + exit (hover suppressed)
        {1, 1, 1, 1, 1, 1, 1, 0, 0},   // (1,1)->(1,1): stroke
    };
    // requireTarget: every emitted plan lands on the sample's state (true for hover_move=1;
    // tablet mode deliberately drops hover frames to a (0,0) exit instead).
    auto checkTable = [&](int hoverMove, const Case(&table)[9], bool requireTarget) {
        for (const Case &c : table) {
            const ShengPenHidPlan pl = sheng_pen_hid_plan_dispatch(hoverMove, c.r, c.t, c.pr, c.pt);
            assert(pl.count == c.count);
            if (c.count > 0u) assert(pl.steps[0].in_range == c.s0r && pl.steps[0].touch == c.s0t);
            if (c.count > 1u) assert(pl.steps[1].in_range == c.s1r && pl.steps[1].touch == c.s1t);
            if (c.count > 0u && requireTarget) {
                assert(pl.steps[c.count - 1u].in_range == (uint8_t)c.r);
                assert(pl.steps[c.count - 1u].touch == (uint8_t)c.t);
            }
            for (uint8_t i = 0u; i < c.count; ++i) assert(pl.steps[i].in_range || !pl.steps[i].touch);
        }
    };
    checkTable(1, hm1, true);
    checkTable(0, hm0, false);

    // Root-cause witness: an out-of-range event drops POSITION/ATTRIBUTE even when buttons and
    // pressure changed, so the collapsed (1,1)->(0,0) exit never flagged the tip button release.
    assert(sheng_pen_hid_event_mask(0, 1, 0, 1, 0, 1) == (kRange | kTouch));
    assert(sheng_pen_hid_event_mask(1, 1, 0, 1, 0, 1) == (kTouch | kAttribute));
    assert(sheng_pen_hid_event_mask(0, 1, 0, 0, 0, 0) == kRange);
    assert(sheng_pen_hid_event_mask(1, 0, 0, 0, 1, 0) == (kRange | kPosition));
    assert(sheng_pen_hid_event_mask(1, 1, 1, 0, 0, 1) == (kTouch | kAttribute));

    // 1. Fast flick-lift under hover_move=1: releasePen() reports flags=0 straight from (1,1).
    HidStepMirror m;
    m.dispatchSample(1, 10000, 8000, 0, 0x01u, 0, 0);          // (0,0)->(1,0) hover enter
    assert(m.count == 1u && m.steps[0].inRange && !m.steps[0].touch && m.steps[0].buttons == 0u);
    assert((m.steps[0].eventMask & (kRange | kPosition)) == (kRange | kPosition));
    assert(!(m.steps[0].eventMask & kTouch));
    m.dispatchSample(1, 10000, 8000, 1500, 0x03u, 0, 0);       // (1,0)->(1,1) touch down
    assert(m.count == 1u && m.steps[0].inRange && m.steps[0].touch);
    assert(m.steps[0].buttons == 1u && m.steps[0].pressure > 0);
    assert(m.steps[0].eventMask == (kTouch | kAttribute));
    m.dispatchSample(1, 10000, 8000, 2400, 0x03u, 0, 0);       // (1,1)->(1,1) stroke
    assert(m.count == 1u && m.steps[0].touch && m.steps[0].buttons == 1u);
    assert(m.steps[0].pressure > 0 && m.steps[0].eventMask == kAttribute);
    m.dispatchSample(1, 10000, 8000, 0, 0x00u, 0, 0);          // (1,1)->(0,0) fast lift
    assert(m.count == 2u);
    // Step 0: in-range Touch-Up with buttons 1->0 and pressure >0->0 flagged as ATTRIBUTE.
    assert(m.steps[0].inRange && !m.steps[0].touch);
    assert(m.steps[0].buttons == 0u && m.steps[0].pressure == 0);
    assert(m.steps[0].eventMask == (kTouch | kAttribute));
    // Step 1: proximity exit carries RANGE only; the tip is already up.
    assert(!m.steps[1].inRange && !m.steps[1].touch);
    assert(m.steps[1].buttons == 0u && m.steps[1].pressure == 0);
    assert(m.steps[1].eventMask == kRange);
    m.dispatchSample(1, 10000, 8000, 0, 0x00u, 0, 0);          // (0,0)->(0,0)
    assert(m.count == 0u);

    // 2. Fast touch-down under hover_move=1: a landing with pressure straight from (0,0).
    m.dispatchSample(1, 12000, 9000, 2000, 0x03u, 0, 0);       // (0,0)->(1,1) fast down
    assert(m.count == 2u);
    // Step 0: proximity enter at the landing position, no premature tip button/pressure.
    assert(m.steps[0].inRange && !m.steps[0].touch);
    assert(m.steps[0].buttons == 0u && m.steps[0].pressure == 0);
    assert(m.steps[0].eventMask == (kRange | kPosition));
    // Step 1: touch down carries the real scaled tip pressure.
    assert(m.steps[1].inRange && m.steps[1].touch && m.steps[1].buttons == 1u);
    assert(m.steps[1].pressure > 0);
    assert(m.steps[1].pressure == (int32_t)sheng_pen_scale_pressure_u16(2000u, 4095u));
    assert(m.steps[1].eventMask == (kTouch | kAttribute));
    // A tilted landing still enters in range, so its tilt is honoured as ATTRIBUTE.
    m.dispatchSample(1, 12000, 9000, 0, 0x00u, 0, 0);          // fast lift back out
    assert(m.count == 2u && m.steps[0].eventMask == (kTouch | kAttribute) && m.steps[1].eventMask == kRange);
    m.dispatchSample(1, 12500, 9300, 2000, 0x03u, 20, -10);    // (0,0)->(1,1) tilted fast down
    assert(m.count == 2u);
    assert(!m.steps[0].touch && m.steps[0].buttons == 0u && m.steps[0].pressure == 0);
    assert(m.steps[0].eventMask == (kRange | kPosition | kAttribute));
    assert(m.steps[1].touch && m.steps[1].eventMask == (kTouch | kAttribute));

    // 3. Normal hover & stroke sequence stays single-step per frame.
    HidStepMirror s;
    s.dispatchSample(1, 20000, 12000, 0, 0x01u, 0, 0);         // (0,0)->(1,0) hover enter
    assert(s.count == 1u && s.steps[0].inRange && !s.steps[0].touch);
    assert((s.steps[0].eventMask & (kRange | kPosition)) == (kRange | kPosition));
    assert(!(s.steps[0].eventMask & kTouch));
    s.dispatchSample(1, 20030, 12020, 0, 0x01u, 0, 0);         // (1,0)->(1,0) hover move
    assert(s.count == 1u && s.steps[0].inRange && !s.steps[0].touch && s.steps[0].eventMask == kPosition);
    s.dispatchSample(1, 20030, 12020, 900, 0x03u, 0, 0);       // (1,0)->(1,1) touch down
    assert(s.count == 1u && s.steps[0].inRange && s.steps[0].touch && s.steps[0].buttons == 1u);
    assert(s.steps[0].eventMask == (kTouch | kAttribute));
    s.dispatchSample(1, 20060, 12040, 950, 0x03u, 0, 0);       // (1,1)->(1,1) stroke
    assert(s.count == 1u && s.steps[0].inRange && s.steps[0].touch);
    assert(s.steps[0].eventMask == (kPosition | kAttribute));
    s.dispatchSample(1, 20060, 12040, 0, 0x01u, 0, 0);         // (1,1)->(1,0) touch up, still hovering
    assert(s.count == 1u && s.steps[0].inRange && !s.steps[0].touch && s.steps[0].buttons == 0u);
    assert(s.steps[0].eventMask == (kTouch | kAttribute));
    s.dispatchSample(1, 20060, 12040, 0, 0x00u, 0, 0);         // (1,0)->(0,0) proximity exit
    assert(s.count == 1u && !s.steps[0].inRange && !s.steps[0].touch && s.steps[0].eventMask == kRange);
    s.dispatchSample(1, 20060, 12040, 0, 0x00u, 0, 0);         // (0,0)->(0,0)
    assert(s.count == 0u);

    // 4. Dynamic sysctl toggles: hover_move=0 behaves exactly as before when it takes over
    //    mid-hover or mid-stroke, and hover_move=1 splits a lift it inherits from a touch.
    HidStepMirror t;
    t.dispatchSample(1, 30000, 18000, 0, 0x01u, 0, 0);         // hover enter under hover_move=1
    assert(t.count == 1u && t.steps[0].inRange && !t.steps[0].touch);
    t.dispatchSample(0, 30000, 18000, 0, 0x00u, 0, 0);         // 1 -> 0 while hovering, pen leaves
    assert(t.count == 1u && !t.steps[0].inRange && !t.steps[0].touch);
    assert(t.steps[0].buttons == 0u && t.steps[0].eventMask == kRange);
    t.dispatchSample(1, 31000, 18000, 0, 0x01u, 0, 0);         // hover enter under hover_move=1
    assert(t.count == 1u && t.steps[0].inRange && !t.steps[0].touch);
    t.dispatchSample(0, 31000, 18000, 0, 0x01u, 0, 0);         // 1 -> 0 while hovering, hover frame
    assert(t.count == 1u && !t.steps[0].inRange && !t.steps[0].touch);
    assert(t.steps[0].eventMask == kRange);                    // tablet mode drops hover -> clean exit
    t.dispatchSample(0, 32000, 18000, 1200, 0x03u, 0, 0);      // (0,0)->(1,1) under hover_move=0
    assert(t.count == 2u && t.steps[0].inRange && !t.steps[0].touch);
    assert(t.steps[1].inRange && t.steps[1].touch && t.steps[1].buttons == 1u);
    t.dispatchSample(1, 32000, 18000, 1300, 0x03u, 0, 0);      // 0 -> 1 mid-stroke: plain stroke step
    assert(t.count == 1u && t.steps[0].inRange && t.steps[0].touch && t.steps[0].eventMask == kAttribute);
    t.dispatchSample(0, 32000, 18000, 0, 0x00u, 0, 0);         // 1 -> 0 while touching, fast lift
    assert(t.count == 2u && t.steps[0].inRange && !t.steps[0].touch && !t.steps[1].inRange);
    assert(t.steps[0].eventMask == (kTouch | kAttribute) && t.steps[1].eventMask == kRange);
    t.dispatchSample(0, 33000, 18000, 1200, 0x03u, 0, 0);      // (0,0)->(1,1) under hover_move=0
    assert(t.count == 2u && t.steps[1].inRange && t.steps[1].touch);
    t.dispatchSample(1, 33000, 18000, 0, 0x00u, 0, 0);         // 0 -> 1 while touching, fast lift
    assert(t.count == 2u);
    assert(t.steps[0].inRange && !t.steps[0].touch && t.steps[0].buttons == 0u && t.steps[0].pressure == 0);
    assert(t.steps[0].eventMask == (kTouch | kAttribute));
    assert(!t.steps[1].inRange && !t.steps[1].touch && t.steps[1].eventMask == kRange);

    printf("[PASS] test_sheng_pen_hid_hover_move_dispatch\n");
}

static void test_pen_stroke_state_machine() {
    penStroke::StrokeState st = {};
    penStroke::Config cfg = {};
    cfg.tipStrengthMin = 0u;
    cfg.liftStrengthDropPct = 0u;
    cfg.preAnchorStr = 0u;
    cfg.filtMinMHz = 0u;
    cfg.tapSlopRaw = 60u;
    constexpr uint64_t ms = 1000000ull;

    // 1. Hover entry (pressure = 0)
    auto o = st.onFrame(100 * ms, 10000, 8000, 10, -5, 0, 95 * ms, true, 0, cfg);
    assert(o.action == penStroke::Action::Emit && o.inRange && !o.tipDown && o.pressure == 0);

    // 2. Contact onset with positive BLE pressure
    o = st.onFrame(110 * ms, 10100, 8050, 12, -4, 1500, 108 * ms, true, 0, cfg);
    assert(o.action == penStroke::Action::Emit && o.inRange && o.tipDown && o.pressure == 1500);

    // 3. Fast BLE cadence (< 60 ms x3) tightens maxAge from 500 ms -> 240 ms
    st.onFrame(125 * ms, 10200, 8100, 12, -4, 2200, 122 * ms, true, 0, cfg);
    st.onFrame(140 * ms, 10300, 8150, 12, -4, 2400, 136 * ms, true, 0, cfg);
    st.onFrame(155 * ms, 10400, 8200, 12, -4, 2600, 150 * ms, true, 0, cfg);
    assert(st.cadence.maxAgeNs == penStroke::pressureFastMaxAgeNs);

    // 4. Missed THP frame while BLE pressure is still fresh holds contact (no premature lift).
    o = st.onMissedFrame(170 * ms, 2600, 150 * ms, true, cfg);
    assert(o.action == penStroke::Action::None && st.tipDown && st.inRange);

    // 5. Explicit zero BLE pressure closes stroke cleanly at lastContactX/Y (10400, 8200) without drift!
    o = st.onFrame(180 * ms, 10999, 8999, 0, 0, 0, 178 * ms, true, 0, cfg);
    assert(o.action == penStroke::Action::Emit && o.inRange && !o.tipDown && o.lifting);
    assert(o.x == 10400 && o.y == 8200);

    // 6. Two hover misses release range cleanly.
    o = st.onMissedFrame(190 * ms, 0, 178 * ms, true, cfg);
    assert(o.action == penStroke::Action::None);
    o = st.onMissedFrame(200 * ms, 0, 178 * ms, true, cfg);
    assert(o.action == penStroke::Action::ReleaseRange && !o.inRange && !st.inRange);

    // 7. Edge-hold window: contact started near edge gets 300 ms limit when BLE is fresh.
    st.resetAll();
    st.onFrame(500 * ms, 100, 100, 0, 0, 1800, 498 * ms, true, 0, cfg);
    assert(st.edgeStarted);
    o = st.onTimeoutTick(720 * ms, 1800, 700 * ms, true, cfg); // 220 ms > 200 ms normal, < 300 ms edge
    assert(o.action == penStroke::Action::None && st.inRange && st.tipDown);
    o = st.onTimeoutTick(810 * ms, 1800, 800 * ms, true, cfg); // 310 ms >= 300 ms edge
    assert(o.action == penStroke::Action::ReleaseRange && !st.inRange);

    printf("[PASS] test_pen_stroke_state_machine\n");
}

static void test_pen_stroke_phase18_feel() {
    penStroke::StrokeState st = {};
    penStroke::Config cfg = {};
    cfg.tapSlopRaw = 60u;
    cfg.tipStrengthMin = 0u;
    cfg.liftStrengthDropPct = 0u;
    cfg.preAnchorStr = 0u;
    cfg.filtMinMHz = 0u;
    constexpr uint64_t ms = 1000000ull;

    // 1. Default hysteresis (180 down / 80 up) rejects M80p 0g hover noise 1..179.
    auto o = st.onFrame(100 * ms, 10000, 8000, 0, 0, 164, 98 * ms, true, 1200, cfg);
    assert(o.action == penStroke::Action::Emit && o.inRange && !o.tipDown && o.pressure == 0);
    o = st.onFrame(104 * ms, 10010, 8005, 0, 0, 179, 102 * ms, true, 1200, cfg);
    assert(!o.tipDown && o.pressure == 0);
    // Crosses >= 180 -> starts contact cleanly.
    o = st.onFrame(108 * ms, 10020, 8010, 0, 0, 180, 106 * ms, true, 1800, cfg);
    assert(o.tipDown && o.pressure == 180 && st.dragLatched);
    // Drops to 80 (still >= tipUpThresh) -> stays down.
    o = st.onFrame(112 * ms, 10025, 8012, 0, 0, 80, 110 * ms, true, 1800, cfg);
    assert(o.tipDown && o.pressure == 80);
    // Drops to 79 (< tipUpThresh) -> releases cleanly at exact anchor (10020, 8010)!
    o = st.onFrame(116 * ms, 10050, 8030, 0, 0, 79, 114 * ms, true, 900, cfg);
    assert(!o.tipDown && o.lifting && o.pressure == 0);
    assert(o.x == 10020 && o.y == 8010);

    // 2. releaseRange(nowNs) stamps liftNs so re-entering hover NEVER resurrects stale positive BLE!
    st.resetAll();
    o = st.onFrame(200 * ms, 12000, 9000, 0, 0, 1200, 198 * ms, true, 2000, cfg);
    assert(o.tipDown && st.inRange);
    auto rel = st.releaseRange(210 * ms);
    assert(rel.action == penStroke::Action::ReleaseRange && rel.lifting && !st.inRange);
    assert(st.liftNs >= 210 * ms);
    // Re-enter hover 20 ms later with STILL-cached BLE packet (bleTsNs=198ms, raw=1200): must stay hover!
    o = st.onFrame(230 * ms, 12500, 9500, 0, 0, 1200, 198 * ms, true, 1000, cfg);
    assert(o.inRange && !o.tipDown && o.pressure == 0);
    // A strictly newer BLE packet (bleTsNs=235ms, raw=500) starts a new stroke normally.
    o = st.onFrame(240 * ms, 12500, 9500, 0, 0, 500, 235 * ms, true, 2000, cfg);
    assert(o.inRange && o.tipDown && o.pressure == 500);

    // 3. 315 ms BLE reporting gap does NOT split a continuous stroke under default bleStaleMs=360,
    //    even after fast-cadence BLE updates (< 60 ms x3) previously shrank BleCadence to 240 ms.
    st.resetAll();
    st.onFrame(1000 * ms, 10000, 10000, 0, 0, 1500, 998 * ms, true, 2000, cfg);
    st.onFrame(1020 * ms, 10100, 10000, 0, 0, 1600, 1018 * ms, true, 2000, cfg);
    st.onFrame(1040 * ms, 10200, 10000, 0, 0, 1700, 1038 * ms, true, 2000, cfg);
    st.onFrame(1060 * ms, 10300, 10000, 0, 0, 1800, 1058 * ms, true, 2000, cfg);
    assert(st.cadence.maxAgeNs == penStroke::pressureFastMaxAgeNs);
    // 315 ms after 1058 ms -> 1373 ms (< 360 ms stale limit): must stay tipDown!
    o = st.onFrame(1373 * ms, 10800, 10000, 0, 0, 1800, 1058 * ms, true, 2000, cfg);
    assert(o.tipDown && o.pressure == 1800);
    // 365 ms after 1058 ms -> 1423 ms (>= 360 ms stale limit): lifts cleanly!
    o = st.onFrame(1423 * ms, 10900, 10000, 0, 0, 1800, 1058 * ms, true, 2000, cfg);
    assert(!o.tipDown && o.lifting && o.x == 10800 && o.y == 10000);

    // 4. Click-anchor / tap-slop stabilizer (tapSlopRaw=60 = 3.0 pt):
    //    micro-jitter < 60 raw holds exact anchor; lift emits 0.0 pt drift; >= 60 unlatches smoothly.
    st.resetAll();
    o = st.onFrame(2000 * ms, 15000, 10000, 0, 0, 900, 1998 * ms, true, 2000, cfg);
    assert(o.tipDown && o.x == 15000 && o.y == 10000 && st.dragLatched);
    // Move (40, 40) -> dist = 56.6 < 60 -> stays anchored at (15000, 10000)!
    o = st.onFrame(2010 * ms, 15040, 10040, 0, 0, 950, 2008 * ms, true, 2000, cfg);
    assert(o.tipDown && o.x == 15000 && o.y == 10000 && st.dragLatched);
    // Move (60, 0) -> dist = 60 >= 60 -> unlatches immediately to live (15060, 10000)!
    o = st.onFrame(2020 * ms, 15060, 10000, 0, 0, 950, 2018 * ms, true, 2000, cfg);
    assert(o.tipDown && o.x == 15060 && o.y == 10000 && !st.dragLatched);
    // Subsequent lift emits lastContact (15060, 10000).
    o = st.onFrame(2030 * ms, 15200, 10200, 0, 0, 0, 2028 * ms, true, 500, cfg);
    assert(!o.tipDown && o.lifting && o.x == 15060 && o.y == 10000);

    // 5. Optional 240 Hz capacitive tipStrengthMin onset gate & 2-frame liftStrengthDropPct fast-lift.
    st.resetAll();
    penStroke::Config capCfg = cfg;
    capCfg.tipStrengthMin = 1500u;
    capCfg.liftStrengthDropPct = 50u;
    // Hovering with BLE=500 but weak capacitive strength 1100 (< 1500) -> onset blocked!
    o = st.onFrame(3000 * ms, 10000, 10000, 0, 0, 500, 2998 * ms, true, 1100, capCfg);
    assert(!o.tipDown && o.pressure == 0);
    // Real touch with strength 2400 (>= 1500) -> starts contact, peak=2400.
    o = st.onFrame(3004 * ms, 10000, 10000, 0, 0, 500, 3002 * ms, true, 2400, capCfg);
    assert(o.tipDown && st.contactPeakStrength == 2400);
    // Single weak frame (1000 < 50% of 2400 = 1200) -> streak=1, does NOT lift yet (noise immunity).
    o = st.onFrame(3008 * ms, 10010, 10000, 0, 0, 500, 3002 * ms, true, 1000, capCfg);
    assert(o.tipDown && st.lowStrengthStreak == 1u);
    // Second consecutive weak frame (900 < 1200) while BLE STILL stale-positive -> immediate fast-lift!
    o = st.onFrame(3012 * ms, 10020, 10000, 0, 0, 500, 3002 * ms, true, 900, capCfg);
    assert(!o.tipDown && o.lifting && o.x == 10000 && o.y == 10000);
    // Next frame 4 ms later with SAME stale BLE packet (3002 ms) stays lifted due to liftNs barrier!
    o = st.onFrame(3016 * ms, 10030, 10000, 0, 0, 500, 3002 * ms, true, 2400, capCfg);
    assert(!o.tipDown && o.pressure == 0);

    printf("[PASS] test_pen_stroke_phase18_feel\n");
}

static void test_pen_stroke_phase18_1_stabilization() {
    constexpr uint64_t ms = 1000000ull;
    constexpr uint64_t dt240 = 4167000ull; // 240 Hz

    // Verify baked Phase 1.8.1 Config defaults
    penStroke::Config defCfg = {};
    assert(defCfg.tipDownThresh == 180u && defCfg.tipUpThresh == 80u);
    assert(defCfg.bleStaleMs == 360u && defCfg.tapSlopRaw == 90u);
    assert(defCfg.tipStrengthMin == 700u && defCfg.liftStrengthDropPct == 55u);
    assert(defCfg.preAnchorStr == 850u && defCfg.filtMinMHz == 2500u && defCfg.filtBeta == 150u);

    // 1. Pure-integer One-Euro filter: stationary +-80 raw (+-4pt) alternating jitter -> < 10 raw output!
    penStroke::StrokeState st = {};
    st.onFrame(100 * ms, 10000, 10000, 0, 0, 0, 95 * ms, true, 400, defCfg);
    int minOutX = 30479, maxOutX = 0;
    for (int i = 1; i <= 60; ++i) {
        const int jitter = (i & 1) ? 80 : -80;
        auto o = st.onFrame(100 * ms + static_cast<uint64_t>(i) * dt240,
                            10000 + jitter, 10000 - jitter, 0, 0, 0, 95 * ms, true, 400, defCfg);
        if (i >= 30) {
            if (o.x < minOutX) minOutX = o.x;
            if (o.x > maxOutX) maxOutX = o.x;
        }
    }
    assert((maxOutX - minOutX) < 10);

    // 2. One-Euro fast drawing stroke (2000 raw/frame ~= 24,000 pt/s): tracking lag < 3 ms (< 1500 raw behind)!
    st.resetAll();
    int rawPos = 5000;
    st.onFrame(500 * ms, rawPos, 10000, 0, 0, 1200, 498 * ms, true, 1200, defCfg);
    int lastOutX = 5000;
    for (int i = 1; i <= 10; ++i) {
        rawPos += 400; // 400 raw / 4.167 ms = 96,000 raw/s = 4800 pt/s fast drawing stroke
        auto o = st.onFrame(500 * ms + static_cast<uint64_t>(i) * dt240,
                            rawPos, 10000, 0, 0, 1200, 498 * ms + static_cast<uint64_t>(i) * dt240,
                            true, 1200, defCfg);
        lastOutX = o.x;
    }
    // 3 ms at 96,000 raw/s = 288 raw lag budget; verify output tracks tightly within < 288 raw!
    assert(rawPos - lastOutX >= 0 && rawPos - lastOutX < 288);

    // 3. Zero fly-in on fresh range entry (releaseRange resets filter cleanly).
    auto rel = st.releaseRange(600 * ms);
    assert(rel.action == penStroke::Action::ReleaseRange && !st.filterValid);
    auto reenter = st.onFrame(620 * ms, 25000, 15000, 0, 0, 0, 615 * ms, true, 400, defCfg);
    assert(reenter.x == 25000 && reenter.y == 15000);

    // 4. filtMinMHz == 0 bypasses One-Euro filter cleanly.
    penStroke::Config noFilt = defCfg;
    noFilt.filtMinMHz = 0u;
    auto rawJump = st.onFrame(624 * ms, 25050, 15040, 0, 0, 0, 615 * ms, true, 400, noFilt);
    assert(rawJump.x == 25050 && rawJump.y == 15040);

    // 5. Capacitive pre-anchor bridges 70 ms BLE lag + rescues fast tap even when str drops < 700 on lift!
    st.resetAll();
    penStroke::Config preCfg = defCfg;
    preCfg.filtMinMHz = 0u; // exact coordinate assertions
    // Approach in hover (str=400 -> no pre-anchor)
    auto o = st.onFrame(1000 * ms, 10000, 10000, 0, 0, 0, 990 * ms, true, 400, preCfg);
    assert(!st.preAnchorActive && !o.tipDown);
    // Physical glass contact at t=1004ms (str=1150 >= 850) at (10000, 10000); BLE still 0!
    o = st.onFrame(1004 * ms, 10000, 10000, 0, 0, 0, 990 * ms, true, 1150, preCfg);
    assert(st.preAnchorActive && st.preAnchorX == 10000 && st.preAnchorY == 10000 && !o.tipDown);
    // Over next 60 ms, nib flexes/wobbles +50 raw (< tapSlopRaw=90): hover stays frozen at (10000, 10000)!
    o = st.onFrame(1040 * ms, 10045, 10030, 0, 0, 0, 990 * ms, true, 1180, preCfg);
    assert(o.x == 10000 && o.y == 10000 && !o.tipDown);
    // At t=1074ms (70 ms after landing), nib is ALREADY lifting (str=550 < str_min=700!) when BLE raw=900 arrives!
    o = st.onFrame(1074 * ms, 10060, 10040, 0, 0, 900, 1072 * ms, true, 550, preCfg);
    // Click MUST NOT be dropped, MUST land at exact t=0ms glass spot (10000, 10000), and arms streak=1!
    assert(o.tipDown && o.pressure == 900 && o.x == 10000 && o.y == 10000);
    assert(st.lowStrengthStreak == 1u);
    // Next frame 4ms later while still lifting (str=400 < 55% of 1180) -> immediate 0.0 pt lift at (10000, 10000)!
    o = st.onFrame(1078 * ms, 10120, 10090, 0, 0, 900, 1072 * ms, true, 400, preCfg);
    assert(!o.tipDown && o.lifting && o.x == 10000 && o.y == 10000);

    // 6. Fast swipe before BLE arrives (>= tapSlopRaw) slides pre-anchor forward so swipe doesn't snap back.
    st.resetAll();
    st.onFrame(2000 * ms, 10000, 10000, 0, 0, 0, 1990 * ms, true, 1100, preCfg);
    assert(st.preAnchorX == 10000);
    st.onFrame(2012 * ms, 10200, 10000, 0, 0, 0, 1990 * ms, true, 1150, preCfg); // moved +200 >= 90
    assert(st.preAnchorX == 10200);
    o = st.onFrame(2020 * ms, 10210, 10000, 0, 0, 1200, 2018 * ms, true, 1150, preCfg);
    assert(o.tipDown && o.x == 10200);

    // 7. preAnchorStr == 0 bypasses pre-anchor cleanly; pure hover (< str_min) still blocked.
    st.resetAll();
    penStroke::Config noPreCfg = preCfg;
    noPreCfg.preAnchorStr = 0u;
    st.onFrame(2500 * ms, 10000, 10000, 0, 0, 0, 2490 * ms, true, 1150, noPreCfg);
    assert(!st.preAnchorActive);
    o = st.onFrame(2520 * ms, 10050, 10000, 0, 0, 900, 2518 * ms, true, 550, noPreCfg);
    assert(!o.tipDown); // without pre-anchor, str=550 < 700 blocks onset

    // 8. LOW-1 fix: handleAbsence simultaneous lift + range-release preserves out.lifting == true.
    st.resetAll();
    st.onFrame(3000 * ms, 12000, 9000, 0, 0, 1500, 2998 * ms, true, 1200, preCfg);
    assert(st.tipDown && st.inRange);
    // 110 ms after last coord (>= hoverPositionAgeNs=100ms) with BLE raw=0 -> lifts AND releases range!
    o = st.onTimeoutTick(3110 * ms, 0, 3108 * ms, true, preCfg);
    assert(o.action == penStroke::Action::ReleaseRange && !o.inRange && !o.tipDown && o.lifting);
    assert(o.x == 12000 && o.y == 9000);

    // 9. tipUpThresh > tipDownThresh clamping & tapSlopRaw == 0 bypass.
    penStroke::Config clampCfg = preCfg;
    clampCfg.tipDownThresh = 150u;
    clampCfg.tipUpThresh = 300u;
    clampCfg.tapSlopRaw = 0u;
    assert(clampCfg.effectiveTipUp() == 150u);
    st.resetAll();
    o = st.onFrame(4000 * ms, 8000, 8000, 0, 0, 200, 3998 * ms, true, 1100, clampCfg);
    assert(o.tipDown && !st.dragLatched);
    o = st.onFrame(4004 * ms, 8005, 8003, 0, 0, 200, 3998 * ms, true, 1100, clampCfg);
    assert(o.tipDown && o.x == 8005 && o.y == 8003);

    // 10. ShengPenHidCore 4-phase hover_move=0 vs hover_move=1 dispatch planner.
    // hover_move=0: mid-air hover -> 0 events
    auto pl = sheng_pen_hid_plan_dispatch(0, 1, 0, 0, 0);
    assert(pl.count == 0u);
    // hover_move=0: contact onset from !prevInRange -> 2 steps: (prox-enter) + (touch-down)
    pl = sheng_pen_hid_plan_dispatch(0, 1, 1, 0, 0);
    assert(pl.count == 2u && pl.steps[0].in_range == 1u && pl.steps[0].touch == 0u &&
           pl.steps[1].in_range == 1u && pl.steps[1].touch == 1u);
    // hover_move=0: active drag -> 1 step (in_range=1, touch=1)
    pl = sheng_pen_hid_plan_dispatch(0, 1, 1, 1, 1);
    assert(pl.count == 1u && pl.steps[0].in_range == 1u && pl.steps[0].touch == 1u);
    // hover_move=0: lift-off -> 2 steps: (touch-up) + (prox-exit)
    pl = sheng_pen_hid_plan_dispatch(0, 1, 0, 1, 1);
    assert(pl.count == 2u && pl.steps[0].in_range == 1u && pl.steps[0].touch == 0u &&
           pl.steps[1].in_range == 0u && pl.steps[1].touch == 0u);
    // hover_move=0: live sysctl flip 1->0 while hovering -> 1 clean prox-exit step
    pl = sheng_pen_hid_plan_dispatch(0, 1, 0, 1, 0);
    assert(pl.count == 1u && pl.steps[0].in_range == 0u && pl.steps[0].touch == 0u);
    // hover_move=1: hover -> 1 step (in_range=1, touch=0); idle -> 0 steps
    pl = sheng_pen_hid_plan_dispatch(1, 1, 0, 0, 0);
    assert(pl.count == 1u && pl.steps[0].in_range == 1u && pl.steps[0].touch == 0u);
    pl = sheng_pen_hid_plan_dispatch(1, 0, 0, 0, 0);
    assert(pl.count == 0u);

    printf("[PASS] test_pen_stroke_phase18_1_stabilization\n");
}

static void make_glink_reply(uint8_t out[24], uint32_t prop, uint32_t val, int32_t result) {
    pen_power_put(out + 0, 32778u);
    pen_power_put(out + 4, 1u);
    pen_power_put(out + 8, 0x50u);
    pen_power_put(out + 12, prop);
    pen_power_put(out + 16, val);
    pen_power_put(out + 20, static_cast<uint32_t>(result));
}

static void test_sheng_pen_power() {
    ShengPenPower pp;
    pen_power_init(&pp);
    pen_power_begin(&pp, 1000u);

    uint32_t expected_vals[PenPowerFields] = {
        0x11223344u, // PenMacLow
        0x00005566u, // PenMacHigh
        120u,        // PenIout
        5000u,       // PenVout
        85u,         // PenSoc
        1u,          // PenHall3
        0u,          // PenHall4
        2u,          // PenTxState
        0u           // PenPlaceError
    };

    uint8_t req[24], rsp[24];
    int rc = 0;
    for (unsigned step = 0; step < PenPowerFields + 2; ++step) {
        assert(pen_power_next(&pp, req) == 24u);
        assert(pen_power_u32(req) == 32778u);
        assert(pen_power_u32(req + 8) == 0x50u);
        uint32_t prop = pen_power_u32(req + 16);
        assert(prop >= 0x53u && prop < 0x53u + PenPowerFields);
        make_glink_reply(rsp, prop, expected_vals[prop - 0x53u], 0);
        rc = pen_power_receive(&pp, rsp, sizeof(rsp), 1000u + step * 10u);
        assert(rc == (step + 1 == PenPowerFields + 2 ? 2 : 1));
    }
    assert(pp.valid == ((1u << PenPowerFields) - 1u));
    assert(pp.value[PenMacLow] == 0x11223344u);
    assert(pp.value[PenMacHigh] == 0x00005566u);
    assert(pp.value[PenSoc] == 85u);
    assert(pp.value[PenHall3] == 1u);

    // Double-MAC mismatch mid-cycle must clear MAC valid bits (bits 0..1).
    pen_power_begin(&pp, 3000u);
    for (unsigned step = 0; step < PenPowerFields + 2; ++step) {
        assert(pen_power_next(&pp, req) == 24u);
        uint32_t prop = pen_power_u32(req + 16);
        uint32_t val = expected_vals[prop - 0x53u];
        if (step == PenPowerFields) val ^= 0xffu; // PenMacLow changed at end of cycle!
        make_glink_reply(rsp, prop, val, 0);
        rc = pen_power_receive(&pp, rsp, sizeof(rsp), 3000u + step * 10u);
    }
    assert(rc == 2);
    assert((pp.valid & 3u) == 0u);
    assert((pp.valid & (1u << PenSoc)) != 0u);

    // Timeout advances cursor and increments error count.
    pen_power_begin(&pp, 6000u);
    assert(pen_power_next(&pp, req) == 24u);
    assert(pen_power_timeout(&pp, 6500u) == 1);
    assert(pp.last_result == -60 && pp.errors >= 1u);

    printf("[PASS] test_sheng_pen_power\n");
}

// Byte-level HID report descriptor parser validating penDescriptor from NativeHidInput.cpp.
static void test_pen_hid_descriptor() {
    static const uint8_t penDescriptor[] = {
        0x05,0x0d,0x09,0x02,0xa1,0x01,0x85,0x04,
        0x09,0x20,0xa1,0x00,
        0x09,0x32,0x09,0x42,0x09,0x44,0x09,0x5a,
        0x15,0x00,0x25,0x01,0x75,0x01,0x95,0x04,0x81,0x02,
        0x75,0x04,0x95,0x01,0x81,0x03,
        0x05,0x01,0x09,0x30,0x55,0x0e,0x65,0x11,0x35,0x00,0x46,0x3d,0x0a,
        0x15,0x00,0x26,0xff,0x7f,0x75,0x10,0x95,0x01,0x81,0x02,
        0x09,0x31,0x46,0xd3,0x06,0x81,0x02,
        0x35,0x00,0x45,0x00,0x55,0x00,0x65,0x00,
        0x05,0x0d,0x09,0x30,0x15,0x00,0x26,0xff,0x0f,0x75,0x10,0x95,0x01,0x81,0x02,
        0x09,0x3d,0x09,0x3e,0x16,0x01,0x80,0x26,0xff,0x7f,0x35,0xa6,0x45,0x5a,0x65,0x14,
        0x75,0x10,0x95,0x02,0x81,0x02,
        0xc0,0xc0
    };

    uint32_t usagePage = 0, reportSize = 0, reportCount = 0, reportId = 0;
    int32_t logMin = 0, logMax = 0, physMin = 0, physMax = 0;
    uint32_t unit = 0, unitExp = 0;
    uint32_t totalInputBits = 0;
    int collectionDepth = 0;
    std::vector<uint32_t> localUsages;
    bool sawX = false, sawY = false, sawPressure = false, sawTiltX = false, sawTiltY = false;
    bool sawInRange = false, sawTip = false, sawBarrel = false, sawBarrel2 = false;

    size_t i = 0;
    while (i < sizeof(penDescriptor)) {
        uint8_t b = penDescriptor[i++];
        unsigned sizeCode = b & 3u;
        unsigned len = (sizeCode == 3u) ? 4u : sizeCode;
        unsigned type = (b >> 2) & 3u;
        unsigned tag  = (b >> 4) & 0x0fu;
        assert(i + len <= sizeof(penDescriptor));
        uint32_t uval = 0;
        for (unsigned k = 0; k < len; ++k) uval |= static_cast<uint32_t>(penDescriptor[i + k]) << (8u * k);
        int32_t sval = static_cast<int32_t>(uval);
        if (len == 1 && (uval & 0x80u)) sval = static_cast<int32_t>(uval | 0xffffff00u);
        else if (len == 2 && (uval & 0x8000u)) sval = static_cast<int32_t>(uval | 0xffff0000u);
        i += len;

        if (type == 1) { // Global
            if (tag == 0) usagePage = uval;
            else if (tag == 1) logMin = sval;
            else if (tag == 2) logMax = sval;
            else if (tag == 3) physMin = sval;
            else if (tag == 4) physMax = sval;
            else if (tag == 5) unitExp = uval;
            else if (tag == 6) unit = uval;
            else if (tag == 7) reportSize = uval;
            else if (tag == 8) reportId = uval;
            else if (tag == 9) reportCount = uval;
        } else if (type == 2) { // Local
            if (tag == 0) localUsages.push_back(uval);
        } else if (type == 0) { // Main
            if (tag == 0x0a) {
                ++collectionDepth;
            } else if (tag == 0x0c) {
                assert(collectionDepth > 0);
                --collectionDepth;
            } else if (tag == 0x08) { // Input
                totalInputBits += reportSize * reportCount;
                for (uint32_t u : localUsages) {
                    if (usagePage == 0x0d && u == 0x32) sawInRange = true;
                    if (usagePage == 0x0d && u == 0x42) sawTip = true;
                    if (usagePage == 0x0d && u == 0x44) sawBarrel = true;
                    if (usagePage == 0x0d && u == 0x5a) sawBarrel2 = true;
                    if (usagePage == 0x01 && u == 0x30) {
                        sawX = true;
                        assert(logMin == 0 && logMax == 32767);
                        assert(physMin == 0 && physMax == 2621 && unit == 0x11 && unitExp == 0x0e);
                    }
                    if (usagePage == 0x01 && u == 0x31) {
                        sawY = true;
                        assert(logMin == 0 && logMax == 32767);
                        assert(physMin == 0 && physMax == 1747 && unit == 0x11 && unitExp == 0x0e);
                    }
                    if (usagePage == 0x0d && u == 0x30) {
                        sawPressure = true;
                        assert(logMin == 0 && logMax == 4095 && unit == 0 && physMax == 0);
                    }
                    if (usagePage == 0x0d && u == 0x3d) {
                        sawTiltX = true;
                        assert(logMin == -32767 && logMax == 32767 && physMin == -90 && physMax == 90 && unit == 0x14);
                        assert(reportSize == 16u && reportCount == 2u);
                    }
                    if (usagePage == 0x0d && u == 0x3e) sawTiltY = true;
                }
            }
            localUsages.clear();
        }
    }

    assert(collectionDepth == 0);
    assert(reportId == 4u);
    assert(totalInputBits == 88u); // 11 payload bytes + 1 Report ID byte = 12-byte report
    assert(sawInRange && sawTip && sawBarrel && sawBarrel2);
    assert(sawX && sawY && sawPressure && sawTiltX && sawTiltY);

    printf("[PASS] test_pen_hid_descriptor (report_id=%u, payload=%u bytes + 1 ID = 12 bytes)\n",
           reportId, totalInputBits / 8u);
}

static void test_pen_ble_profile() {
    const PenBleProfile *m80p = pen_ble_profile_match(SHENG_PEN_VID_XIAOMI_BT, SHENG_PEN_PID_FOCUS_M80P);
    const PenBleProfile *p81c = pen_ble_profile_match(SHENG_PEN_VID_XIAOMI_BT, SHENG_PEN_PID_FOCUS_PRO_P81C);
    assert(m80p != nullptr && p81c != nullptr);
    assert(pen_ble_profile_match(0x1234u, 0x5678u) == nullptr);
    assert(pen_ble_profile_match_in(nullptr, 2u, SHENG_PEN_VID_XIAOMI_BT, SHENG_PEN_PID_FOCUS_M80P) == nullptr);

    // 1. M80p 14-byte unprefixed payload whose pressure low byte == 0x05 (261 = 0x0105)
    uint8_t r5_14[14] = {0x05, 0x01, 0x99, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    uint32_t p = 0, raw = 0;
    assert(pen_ble_profile_decode_pressure(m80p, 5u, r5_14, sizeof(r5_14), &p, &raw) == 1);
    assert(raw == 261u && p == 261u);

    // 2. M80p 15-byte prefixed payload & wrong prefix rejection
    uint8_t r5_15[15] = {0x05, 0xAB, 0x08, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    assert(pen_ble_profile_decode_pressure(m80p, 5u, r5_15, sizeof(r5_15), &p, &raw) == 1);
    assert(raw == 2219u && p == 2219u);
    r5_15[0] = 0x04;
    assert(pen_ble_profile_decode_pressure(m80p, 5u, r5_15, sizeof(r5_15), &p, &raw) == 0);

    // 3. P81c 15-byte max pressure (16383 -> 8191) & half pressure (8192 -> 4095)
    uint8_t p81_max[15] = {0x05, 0xff, 0x3f, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    assert(pen_ble_profile_decode_pressure(p81c, 5u, p81_max, sizeof(p81_max), &p, &raw) == 1);
    assert(raw == 16383u && p == 8191u);
    uint8_t p81_half[15] = {0x05, 0x00, 0x20, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    assert(pen_ble_profile_decode_pressure(p81c, 5u, p81_half, sizeof(p81_half), &p, &raw) == 1);
    assert(raw == 8192u && p == 4095u);

    // 4. Custom future stylus profile (4095 max, Report 7 pressure, Report 3 buttons)
    const PenBleProfile custom[2] = {
        kPenBleProfiles[0],
        {"Custom Pen 4096", 0x2717u, 0x9001u, 7u, 10u, 4095u, 3u, 0x4fu, 0x50u, 0u},
    };
    const PenBleProfile *cp = pen_ble_profile_match_in(custom, 2u, 0x2717u, 0x9001u);
    assert(cp != nullptr);
    uint8_t c_r7[3] = {0x07, 0xff, 0x0f};
    assert(pen_ble_profile_decode_pressure(cp, 7u, c_r7, sizeof(c_r7), &p, &raw) == 1);
    assert(raw == 4095u && p == 8191u);

    // Bare 3-byte profile where data[0] == report_id must still read data[0..1]
    PenBleProfile tiny = *cp;
    tiny.pressure_payload_bytes = 3u;
    uint8_t bare3[3] = {7u, 1u, 0u};
    assert(pen_ble_profile_decode_pressure(&tiny, 7u, bare3, 3u, &p, &raw) == 1 && raw == 263u);

    // Edge rejections: expected < 2, size < 2, wrong length, wrong report_id
    tiny.pressure_payload_bytes = 1u;
    assert(pen_ble_profile_decode_pressure(&tiny, 7u, bare3, 1u, &p, &raw) == 0);
    assert(pen_ble_profile_decode_pressure(cp, 7u, bare3, 1u, &p, &raw) == 0);
    assert(pen_ble_profile_decode_pressure(cp, 7u, p81_max, 15u, &p, &raw) == 0);
    assert(pen_ble_profile_decode_pressure(cp, 5u, c_r7, sizeof(c_r7), &p, &raw) == 0);

    // 5. Button decoding (prefixed & unprefixed, M80p & custom)
    uint32_t btns = 0, key = 0;
    uint8_t m_btn[2] = {0x02, 0x4e};
    assert(pen_ble_profile_decode_buttons(m80p, m_btn, sizeof(m_btn), &btns, &key) == 1);
    assert(btns == SHENG_PEN_BTN_LOWER && key == SHENG_PEN_KEY_LOWER);
    uint8_t c_r3[3] = {0x03, 0x4fu, 0x50u};
    assert(pen_ble_profile_decode_buttons(cp, c_r3, sizeof(c_r3), &btns, &key) == 1);
    assert(btns == (SHENG_PEN_BTN_LOWER | SHENG_PEN_BTN_UPPER) && key == 0x4fu);
    assert(pen_ble_profile_decode_buttons(nullptr, c_r3, sizeof(c_r3), &btns, &key) == 0);

    printf("[PASS] test_pen_ble_profile\n");
}

static void test_qbt_ble_adv_fixup_and_mac_endianness() {
    // 1. Verify ShengBattery gLatchedPenMac packing matches HCI little-endian wire order & OUI MSB order.
    // Display MAC: 02:05:04:03:40:01 -> PenMacHigh = 0x00000205, PenMacLow = 0x04034001.
    const uint32_t penMacHigh = 0x00000205u;
    const uint32_t penMacLow  = 0x04034001u;
    const uint64_t packed = (1ull << 48) | ((uint64_t)(penMacHigh & 0xffffu) << 32) | (uint64_t)penMacLow;
    uint8_t mac_le[6] = {
        (uint8_t)(packed & 0xffu),
        (uint8_t)((packed >> 8) & 0xffu),
        (uint8_t)((packed >> 16) & 0xffu),
        (uint8_t)((packed >> 24) & 0xffu),
        (uint8_t)((packed >> 32) & 0xffu),
        (uint8_t)((packed >> 40) & 0xffu),
    };
    const uint8_t expected_le[6] = {0x01, 0x40, 0x03, 0x04, 0x05, 0x02};
    assert(memcmp(mac_le, expected_le, 6u) == 0);
    const uint8_t expected_oui[3] = {0x02, 0x05, 0x04};
    assert(qbt_adv_oui_matches_le(mac_le, expected_oui));

    // 2. Board profile matching AloneAtWar/UniXNU-sheng#1 (BluetoothProbe.cpp).
    static const qbt_stylus_adv_profile kShengProfile[1] = {
        {
            "Xiaomi Focus Pen",
            0x03c2u,
            0x1812u,
            0x06u,
            QBT_STYLUS_ADDR_TYPE_ANY,
            {0u, 0u, 0u},
            "Xiaomi Focus Pen",
        },
    };

    // Legacy LE Advertising Report (0x02) ADV_IND matched by latched dock MAC.
    uint8_t in[64] = {};
    const uint8_t raw_ad[6] = {0x05, 0xff, 0x8f, 0x03, 0x01, 0x02};
    in[0] = 0x3e;
    in[1] = (uint8_t)(2 + 10 + sizeof(raw_ad));
    in[2] = 0x02; in[3] = 0x01; in[4] = 0x00; in[5] = 0x00;
    memcpy(in + 6, mac_le, 6u);
    in[12] = (uint8_t)sizeof(raw_ad);
    memcpy(in + 13, raw_ad, sizeof(raw_ad));
    in[13 + sizeof(raw_ad)] = 0xc4u;

    qbt_stylus_adv_target target = {};
    target.has_mac = true;
    target.profile_idx = 0u;
    memcpy(target.mac_le, mac_le, 6u);

    uint8_t out[260] = {};
    unsigned out_len = 0;

    // Default OFF (NULL/0 profiles) never rewrites.
    assert(!qbt_ble_adv_fixup_event(in, 2u + in[1], out, sizeof(out), nullptr, 0u, &target, nullptr, &out_len));

    // Enabled: rewrites ADV_IND to 29-byte discoverable HID payload (Flags 0x06, UUID 0x1812, Appearance 0x03C2, Name).
    assert(qbt_ble_adv_fixup_event(in, 2u + in[1], out, sizeof(out), kShengProfile, 1u, &target, nullptr, &out_len));
    assert(out[0] == 0x3e && out[2] == 0x02 && out[12] == 29u && out[1] + 2u == out_len);
    assert(out[13] == 0x02 && out[14] == 0x01 && out[15] == 0x06);
    assert(out[16] == 0x03 && out[17] == 0x03 && out[18] == 0x12 && out[19] == 0x18);
    assert(out[20] == 0x03 && out[21] == 0x19 && out[22] == 0xc2 && out[23] == 0x03);
    assert(out[24] == 0x11 && out[25] == 0x09 && memcmp(out + 26, "Xiaomi Focus Pen", 16) == 0);
    assert(out[13 + 29] == 0xc4u);

    // 3. Anonymous address (0xFF) must never match dock MAC or OUI or populate MAC cache.
    qbt_stylus_adv_cache cache = {};
    assert(qbt_adv_match_profile(kShengProfile, 1u, &target, &cache, 0xffu, mac_le, nullptr, 0u) == nullptr);
    assert(qbt_adv_match_profile(kShengProfile, 1u, &target, &cache, 0x00u, mac_le, nullptr, 0u) == &kShengProfile[0]);

    // 4. Oversized name length clamp (avail <= 254 -> AD length byte <= 255, no uint8_t wraparound).
    char longName[256];
    memset(longName, 'X', sizeof(longName));
    longName[255] = '\0';
    qbt_stylus_adv_profile longProf = {longName, 0u, 0u, 0u, QBT_STYLUS_ADDR_TYPE_ANY, {0u, 0u, 0u}, nullptr};
    uint8_t bigOut[300] = {};
    assert(qbt_adv_build_payload(&longProf, true, bigOut, sizeof(bigOut)) == 256u);
    assert(bigOut[0] == 255u && bigOut[1] == 0x08u);

    printf("[PASS] test_qbt_ble_adv_fixup_and_mac_endianness\n");
}

int main() {
    test_touch_pen_decode_and_tilt();
    test_palm_cooldown();
    test_pen_ble_pressure();
    test_pen_ble_report2();
    test_pen_ble_profile();
    test_qbt_ble_adv_fixup_and_mac_endianness();
    test_sheng_pen_hid_core();
    test_sheng_pen_hid_hover_move_dispatch();
    test_pen_stroke_state_machine();
    test_pen_stroke_phase18_feel();
    test_pen_stroke_phase18_1_stabilization();
    test_sheng_pen_power();
    test_pen_hid_descriptor();
    printf("ALL STYLUS M80P HOST TESTS PASSED (13/13)\n");
    return 0;
}
