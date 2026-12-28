// SPDX-License-Identifier: BSD-2-Clause-Patent
// Extensible table-driven BLE stylus HID profile registry for ShengHidInput.
// Pure C/C++ with zero OS/XNU dependencies: shared between NativeHidInput.cpp
// and host unit tests.
#ifndef SHENG_PEN_BLE_PROFILE_H
#define SHENG_PEN_BLE_PROFILE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "PenBlePressure.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * To add support for another BLE stylus model or hardware revision:
 *   1. Append a new entry to kPenBleProfiles[] below with its VendorID,
 *      ProductID, BLE pressure input report ID / unprefixed payload size /
 *      raw pressure max, button input report ID, and Keyboard Usage Page (0x07)
 *      usages for Lower / Upper / Focus buttons (set unused usages to 0).
 *   2. If the pen's raw BLE advertising packets do not show up in macOS
 *      System Settings -> Bluetooth, also append a matching entry in
 *      the device's BluetoothProbe.cpp board profile table.
 */
typedef struct {
    const char *name;
    uint32_t vendor_id;
    uint32_t product_id;
    uint8_t  pressure_report_id;     // 0 if the pen does not send BLE pressure reports
    uint8_t  pressure_payload_bytes; // Expected unprefixed report size (e.g. 14 for M80p/P81c)
    uint32_t pressure_max;           // Raw max pressure (normalized to 0..SHENG_PEN_PRESSURE_MAX)
    uint8_t  button_report_id;       // 0 if the pen has no BLE keyboard button report
    uint8_t  key_lower_usage;        // Usage Page 0x07 usage for Lower side key (0 = unused)
    uint8_t  key_upper_usage;        // Usage Page 0x07 usage for Upper side key (0 = unused)
    uint8_t  key_focus_usage;        // Usage Page 0x07 usage for Top/Focus key (0 = unused)
} PenBleProfile;

static const PenBleProfile kPenBleProfiles[] = {
    {
        "Xiaomi Focus Pen (M80p)",
        SHENG_PEN_VID_XIAOMI_BT,
        SHENG_PEN_PID_FOCUS_M80P,
        5u,
        14u,
        SHENG_PEN_PRESSURE_MAX,
        2u,
        SHENG_PEN_KEY_LOWER,
        SHENG_PEN_KEY_UPPER,
        SHENG_PEN_KEY_FOCUS,
    },
    {
        "Xiaomi Focus Pen Pro (P81c)",
        SHENG_PEN_VID_XIAOMI_BT,
        SHENG_PEN_PID_FOCUS_PRO_P81C,
        5u,
        14u,
        SHENG_PEN_PRESSURE_MAX_P81C,
        2u,
        SHENG_PEN_KEY_LOWER,
        SHENG_PEN_KEY_UPPER,
        SHENG_PEN_KEY_FOCUS,
    },
};

#define PEN_BLE_PROFILE_COUNT \
    ((unsigned)(sizeof(kPenBleProfiles) / sizeof(kPenBleProfiles[0])))

static inline const PenBleProfile *pen_ble_profile_match_in(
    const PenBleProfile *profiles, unsigned count,
    uint32_t vendor_id, uint32_t product_id) {
    if (!profiles) return NULL;
    for (unsigned i = 0; i < count; ++i) {
        if (profiles[i].vendor_id == vendor_id &&
            profiles[i].product_id == product_id) {
            return &profiles[i];
        }
    }
    return NULL;
}

static inline const PenBleProfile *pen_ble_profile_match(uint32_t vendor_id,
                                                         uint32_t product_id) {
    return pen_ble_profile_match_in(kPenBleProfiles, PEN_BLE_PROFILE_COUNT,
                                    vendor_id, product_id);
}

static inline int pen_ble_profile_decode_pressure(const PenBleProfile *profile,
                                                  uint8_t report_id,
                                                  const uint8_t *data,
                                                  size_t size,
                                                  uint32_t *out_pressure,
                                                  uint32_t *out_raw) {
    if (!profile || !profile->pressure_report_id || report_id != profile->pressure_report_id ||
        !data || !out_pressure) {
        return 0;
    }
    const size_t expected = profile->pressure_payload_bytes ? (size_t)profile->pressure_payload_bytes : 2u;
    // The supported layouts start with a little-endian 16-bit pressure.
    // Prefer the configured bare length even when byte zero equals the ID.
    if (expected < 2u || size < 2u) return 0;
    size_t offset = 0u;
    if (size != expected && size != 2u) {
        if ((size != expected + 1u && size != 3u) || data[0] != report_id) return 0;
        offset = 1u;
    }
    const uint32_t raw = (uint32_t)data[offset] | ((uint32_t)data[offset + 1u] << 8);

    if (out_raw) *out_raw = raw;
    const uint32_t pmax = profile->pressure_max ? profile->pressure_max : SHENG_PEN_PRESSURE_MAX;
    uint32_t scaled = raw > pmax ? pmax : raw;
    if (pmax != SHENG_PEN_PRESSURE_MAX) {
        scaled = (uint32_t)(((uint64_t)scaled * SHENG_PEN_PRESSURE_MAX) / pmax);
    }
    *out_pressure = scaled;
    return 1;
}

static inline int pen_ble_profile_decode_buttons(const PenBleProfile *profile,
                                                 const uint8_t *data,
                                                 size_t size,
                                                 uint32_t *out_buttons,
                                                 uint32_t *out_key) {
    if (!profile || !profile->button_report_id || !data || size == 0u || !out_buttons) {
        return 0;
    }
    size_t start = 0u;
    if (size >= 2u && data[0] == profile->button_report_id) {
        start = 1u;
    }
    uint32_t buttons = 0u;
    uint32_t key = 0u;
    for (size_t i = start; i < size; ++i) {
        const uint8_t u = data[i];
        if (!u) continue;
        if (profile->key_lower_usage && u == profile->key_lower_usage) {
            buttons |= SHENG_PEN_BTN_LOWER;
            key = u;
        } else if (profile->key_upper_usage && u == profile->key_upper_usage) {
            buttons |= SHENG_PEN_BTN_UPPER;
            if (!key) key = u;
        } else if (profile->key_focus_usage && u == profile->key_focus_usage) {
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

#ifdef __cplusplus
}
#endif

#endif
