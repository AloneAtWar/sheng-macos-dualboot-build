// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure C/C++ BLE HID Report 5 pressure and Report 2 key decoders + diagnostic
// telemetry for Xiaomi Focus Pen 1st-Gen (M80p, VID 0x0022 PID 0x4D80) and
// Focus Pen Pro (P81c, VID 0x0022 PID 0x4D81).
//
// Real M80p HID report descriptor declares:
//   - Report ID 5 (14 bytes: 4x uint16 + 6x uint8). Depending on delivery path,
//     getDataValue() supplies either:
//       * 15 bytes prefixed with Report ID 0x05 (pressure LE u16 at bytes 1..2)
//       * 14 bytes unprefixed (pressure LE u16 at bytes 0..1)
//       *  3 bytes prefixed with Report ID 0x05 (short 2B payload at bytes 1..2)
//       *  2 bytes unprefixed (short 2B payload at bytes 0..1)
//     Handling exact lengths avoids misinterpreting an unprefixed 14-byte
//     payload whose pressure low byte happens to equal 0x05 (e.g. 5, 261, 517).
//   - Report ID 2 (Keyboard Array, UsagePage 7, UsageMin 0x4B..UsageMax 0x6E).
//     getDataValue() supplies either [0x02, usage, ...] (ID-prefixed) or
//     [usage, ...] (unprefixed):
//       * 0x4E (78, Page Down) -> Lower side key (near tip)  -> Barrel Switch
//       * 0x4B (75, Page Up)   -> Upper side key (middle)    -> Secondary Barrel
//       * 0x6E (110, F19)      -> Top Focus / Spotlight key  -> tracked/logged
#ifndef SHENG_PEN_BLE_PRESSURE_H
#define SHENG_PEN_BLE_PRESSURE_H

#include <stddef.h>
#include <stdint.h>

#define SHENG_PEN_VID_XIAOMI_BT      0x0022u
#define SHENG_PEN_PID_FOCUS_M80P     0x4d80u
#define SHENG_PEN_PID_FOCUS_PRO_P81C 0x4d81u
#define SHENG_PEN_PRESSURE_MAX_M80P  4095u
#define SHENG_PEN_PRESSURE_MAX       8191u
#define SHENG_PEN_PRESSURE_MAX_P81C  16383u

#define SHENG_PEN_KEY_LOWER          0x4eu
#define SHENG_PEN_KEY_UPPER          0x4bu
#define SHENG_PEN_KEY_FOCUS          0x6eu
#define SHENG_PEN_BTN_LOWER          1u
#define SHENG_PEN_BTN_UPPER          2u
#define SHENG_PEN_BTN_FOCUS          4u

struct ShengPenBleDiag {
    uint32_t seen;
    uint32_t attached;
    uint32_t vid;
    uint32_t pid;
    uint32_t r5Count;
    uint32_t r5Len;
    uint32_t r5LastRaw;
    uint32_t r2Count;
    uint32_t r2Len;
    uint32_t lastKey;
    uint32_t pressure;
    uint32_t pMax;
    uint32_t bleDtMs;
    uint8_t  r5Sample[8];
};

static inline int sheng_pen_ble_decode_pressure_for_pid(uint32_t pid,
                                                        uint8_t report_id,
                                                        const uint8_t *data,
                                                        size_t size,
                                                        uint32_t *out_pressure,
                                                        uint32_t *out_raw)
{
    if (!data || !out_pressure || report_id != 5u) return 0;

    uint32_t raw = 0;
    if (size == 15u || size == 3u) {
        if (data[0] != 5u) return 0;
        raw = (uint32_t)data[1] | ((uint32_t)data[2] << 8);
    } else if (size == 14u || size == 2u) {
        raw = (uint32_t)data[0] | ((uint32_t)data[1] << 8);
    } else if (size > 3u && data[0] == 5u) {
        raw = (uint32_t)data[1] | ((uint32_t)data[2] << 8);
    } else {
        return 0;
    }

    if (out_raw) *out_raw = raw;

    uint32_t scaled = raw;
    if (pid == SHENG_PEN_PID_FOCUS_PRO_P81C) {
        if (scaled > SHENG_PEN_PRESSURE_MAX_P81C) scaled = SHENG_PEN_PRESSURE_MAX_P81C;
        scaled = (scaled * SHENG_PEN_PRESSURE_MAX) / SHENG_PEN_PRESSURE_MAX_P81C;
    } else {
        if (scaled > SHENG_PEN_PRESSURE_MAX) scaled = SHENG_PEN_PRESSURE_MAX;
    }
    *out_pressure = scaled;
    return 1;
}

static inline int sheng_pen_ble_decode_report2(const uint8_t *data,
                                               size_t size,
                                               uint32_t *out_buttons,
                                               uint32_t *out_key)
{
    if (!data || size == 0u || !out_buttons) return 0;
    size_t start = 0u;
    if (size >= 2u && data[0] == 2u) {
        start = 1u;
    }
    uint32_t buttons = 0u;
    uint32_t key = 0u;
    for (size_t i = start; i < size; ++i) {
        const uint8_t u = data[i];
        if (!u) continue;
        if (u == SHENG_PEN_KEY_LOWER) {
            buttons |= SHENG_PEN_BTN_LOWER;
            key = u;
        } else if (u == SHENG_PEN_KEY_UPPER) {
            buttons |= SHENG_PEN_BTN_UPPER;
            if (!key) key = u;
        } else if (u == SHENG_PEN_KEY_FOCUS) {
            buttons |= SHENG_PEN_BTN_FOCUS;
            if (!key) key = u;
        } else if (!key) {
            key = u;
        }
    }
    *out_buttons = buttons;
    if (out_key) *out_key = key;
    return 1;
}

static inline uint32_t sheng_pen_ble_fresh_pressure(uint32_t pressure,
                                                    uint64_t timestamp,
                                                    uint64_t now,
                                                    uint64_t max_age)
{
    if (!pressure || !timestamp || now < timestamp) return 0u;
    if (now - timestamp >= max_age) return 0u;
    return pressure > SHENG_PEN_PRESSURE_MAX ? SHENG_PEN_PRESSURE_MAX : pressure;
}

#endif
