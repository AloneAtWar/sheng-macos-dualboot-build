// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure C/C++ state machine, battery resolver, auto-pair backoff, notification
// edge-trigger logic, MAC codec, and kernel diag parser for ShengPenDock.app
// (Xiaomi Focus Pen 1st-Gen M80p on UniXNU-sheng macOS 27.3).
// Zero macOS framework dependencies; host-tested under ASan/UBSan.
#ifndef SHENG_PEN_DOCK_CORE_H
#define SHENG_PEN_DOCK_CORE_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

// Exact ValidMask bit positions published by ShengBattery.cpp / ShengPenPower.h
#define SHENG_PEN_VALID_MAC_LOW      (1u << 0)
#define SHENG_PEN_VALID_MAC_HIGH     (1u << 1)
#define SHENG_PEN_VALID_TX_IOUT      (1u << 2)
#define SHENG_PEN_VALID_TX_VOUT      (1u << 3)
#define SHENG_PEN_VALID_SOC          (1u << 4)
#define SHENG_PEN_VALID_HALL3        (1u << 5)
#define SHENG_PEN_VALID_HALL4        (1u << 6)
#define SHENG_PEN_VALID_TX_STATE     (1u << 7)
#define SHENG_PEN_VALID_PLACE_ERROR  (1u << 8)

// Timing constants (milliseconds)
#define SHENG_PEN_DOCK_STEADY_MS        1500ull
#define SHENG_PEN_MISALIGN_NOTIFY_MS    2000ull
#define SHENG_PEN_CACHE_MAX_AGE_MS      (30ull * 60ull * 1000ull)
#define SHENG_PEN_POLL_ACTIVE_MS        2000u
#define SHENG_PEN_POLL_IDLE_MS          5000u
#define SHENG_PEN_LOW_BATT_TRIGGER      20
#define SHENG_PEN_LOW_BATT_RESET        25
#define SHENG_PEN_AUTO_PAIR_MAX_FAILS   4u

typedef enum {
    SHENG_PEN_UI_DISCONNECTED = 0,
    SHENG_PEN_UI_PAIRING      = 1,
    SHENG_PEN_UI_CONNECTED    = 2,
    SHENG_PEN_UI_DOCKED_IDLE  = 3,
    SHENG_PEN_UI_CHARGING     = 4,
    SHENG_PEN_UI_MISALIGNED   = 5
} ShengPenUiStatus;

typedef enum {
    SHENG_PEN_BATT_SRC_NONE   = 0,
    SHENG_PEN_BATT_SRC_DOCK   = 1,
    SHENG_PEN_BATT_SRC_BLE    = 2,
    SHENG_PEN_BATT_SRC_CACHED = 3
} ShengPenBatterySource;

#define SHENG_PEN_NOTIFY_NONE              0u
#define SHENG_PEN_NOTIFY_CHARGING_STARTED  (1u << 0)
#define SHENG_PEN_NOTIFY_MISALIGNED        (1u << 1)
#define SHENG_PEN_NOTIFY_LOW_BATTERY       (1u << 2)
#define SHENG_PEN_NOTIFY_PAIRED_CONNECTED  (1u << 3)

typedef struct {
    uint8_t  present;
    uint32_t mode;
    uint32_t initMode;
    uint32_t model;
    int32_t  cmdRc;
    uint32_t svcActive;
    uint32_t svcEvents;
    uint32_t frames1d;
    uint32_t decoded;
    uint32_t inRange;
    uint32_t tip;
    uint32_t palmDrops;
    uint32_t bleSeen;
    uint32_t bleAttached;
    uint32_t r5Count;
    uint32_t r2Count;
    uint32_t lastKey;
    uint32_t pressure;
    uint32_t pMax;
    uint32_t bleDtMs;
} ShengPenKernelDiag;

typedef struct {
    // Magnetic dock IOKit telemetry (ShengBattery / ShengPenState)
    uint8_t  dockFound;
    uint32_t validMask;
    uint32_t sequence;
    uint64_t sampleTimeMs;
    uint32_t errors;
    int32_t  lastResult;
    uint32_t hall3;
    uint32_t hall4;
    int32_t  soc;           // 0..100 when valid, -1 if unavailable
    uint32_t txState;
    uint32_t placeErr;
    uint32_t voutMv;
    uint32_t ioutMa;
    uint8_t  macValid;
    uint8_t  macBytes[6];   // canonical MSB-first
    uint32_t macLow;
    uint32_t macHigh;

    // Bluetooth HID telemetry (IOHIDUserDevice 0022:4D80 / 4D81)
    uint8_t  bleConnected;
    uint32_t bleVid;
    uint32_t blePid;
    int32_t  bleBattery;    // 0..100 when valid, -1 if unavailable
    char     bleProduct[128];
    char     bleSerial[64];
    char     bleTransport[64];

    // Runtime context
    uint8_t  btPoweredOn;
    uint8_t  pairingInProgress;
    uint64_t nowMs;

    // Optional read-only kernel diag ([pen] line from kern.unixnu_disp_diag)
    ShengPenKernelDiag diag;
} ShengPenDockSnapshot;

typedef struct {
    ShengPenUiStatus      status;
    uint8_t               dockPresent;
    int32_t               bestBattery;   // -1 if unknown, else 0..100
    ShengPenBatterySource batterySource;
    uint32_t              powerMw;
    uint8_t               canManualPair;
    uint32_t              pollIntervalMs;
} ShengPenDockViewState;

typedef struct {
    uint8_t          initialized;
    ShengPenUiStatus prevStatus;
    uint8_t          prevDockPresent;
    uint8_t          wasPairing;

    // Last-known fresh battery cache (< 30 min)
    int32_t          cachedBattery;
    uint64_t         cachedBatteryMs;

    // Auto-pair debounce & exponential backoff (10s -> 30s -> 60s -> stop after 4 failures)
    uint64_t         dockSteadySinceMs;
    uint64_t         lastAutoPairMs;
    uint32_t         consecutiveFailures;
    uint8_t          autoPairExhausted;

    // Notification edge triggers
    uint64_t         misalignedSinceMs;
    uint8_t          misalignedNotified;
    uint8_t          lowBatteryNotified;
} ShengPenDockStateMachine;

static inline void sheng_pen_dock_sm_init(ShengPenDockStateMachine *sm) {
    if (!sm) return;
    memset(sm, 0, sizeof(*sm));
    sm->cachedBattery = -1;
}

static inline void sheng_pen_dock_reset_backoff(ShengPenDockStateMachine *sm) {
    if (!sm) return;
    sm->consecutiveFailures = 0u;
    sm->autoPairExhausted = 0u;
    sm->lastAutoPairMs = 0ull;
}

static inline uint32_t sheng_pen_dock_backoff_ms(uint32_t failures) {
    if (failures == 0u) return 0u;
    if (failures == 1u) return 10000u;
    if (failures == 2u) return 30000u;
    return 60000u;
}

static inline void sheng_pen_dock_record_pair_result(ShengPenDockStateMachine *sm,
                                                     int succeeded,
                                                     uint64_t now_ms) {
    if (!sm) return;
    if (succeeded) {
        sheng_pen_dock_reset_backoff(sm);
        return;
    }
    sm->wasPairing = 0u;
    sm->lastAutoPairMs = now_ms;
    if (sm->consecutiveFailures < SHENG_PEN_AUTO_PAIR_MAX_FAILS) {
        sm->consecutiveFailures++;
    }
    if (sm->consecutiveFailures >= SHENG_PEN_AUTO_PAIR_MAX_FAILS) {
        sm->autoPairExhausted = 1u;
    }
}

// Convert PMIC GLINK PenMacLow / PenMacHigh words into canonical MSB and LSB 6-byte MACs.
static inline int sheng_pen_dock_mac_from_words(uint32_t valid_mask,
                                                uint32_t mac_low,
                                                uint32_t mac_high,
                                                uint8_t out_msb[6],
                                                uint8_t out_lsb[6]) {
    if ((valid_mask & (SHENG_PEN_VALID_MAC_LOW | SHENG_PEN_VALID_MAC_HIGH)) !=
        (SHENG_PEN_VALID_MAC_LOW | SHENG_PEN_VALID_MAC_HIGH)) {
        return 0;
    }
    const uint32_t hi16 = mac_high & 0xffffu;
    if (mac_low == 0u && hi16 == 0u) return 0;
    if (out_msb) {
        out_msb[0] = (uint8_t)((hi16 >> 8) & 0xffu);
        out_msb[1] = (uint8_t)(hi16 & 0xffu);
        out_msb[2] = (uint8_t)((mac_low >> 24) & 0xffu);
        out_msb[3] = (uint8_t)((mac_low >> 16) & 0xffu);
        out_msb[4] = (uint8_t)((mac_low >> 8) & 0xffu);
        out_msb[5] = (uint8_t)(mac_low & 0xffu);
    }
    if (out_lsb) {
        out_lsb[0] = (uint8_t)(mac_low & 0xffu);
        out_lsb[1] = (uint8_t)((mac_low >> 8) & 0xffu);
        out_lsb[2] = (uint8_t)((mac_low >> 16) & 0xffu);
        out_lsb[3] = (uint8_t)((mac_low >> 24) & 0xffu);
        out_lsb[4] = (uint8_t)(hi16 & 0xffu);
        out_lsb[5] = (uint8_t)((hi16 >> 8) & 0xffu);
    }
    return 1;
}

static inline void sheng_pen_dock_format_mac(const uint8_t mac[6], char out[18]) {
    static const char kHex[] = "0123456789ABCDEF";
    if (!mac || !out) return;
    unsigned pos = 0u;
    for (unsigned i = 0; i < 6u; ++i) {
        if (i > 0u) out[pos++] = ':';
        out[pos++] = kHex[(mac[i] >> 4) & 0xfu];
        out[pos++] = kHex[mac[i] & 0xfu];
    }
    out[pos] = '\0';
}

static inline int sheng_pen_dock_hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

static inline int sheng_pen_dock_parse_mac(const char *str, uint8_t out[6]) {
    if (!str || !out) return 0;
    while (*str == ' ' || *str == '\t' || *str == '\r' || *str == '\n') ++str;
    uint8_t tmp[6];
    for (unsigned i = 0; i < 6u; ++i) {
        int hi = sheng_pen_dock_hex_nibble(str[0]);
        if (hi < 0) return 0;
        int val = hi;
        ++str;
        int lo = sheng_pen_dock_hex_nibble(str[0]);
        if (lo >= 0) {
            val = (hi << 4) | lo;
            ++str;
        }
        tmp[i] = (uint8_t)val;
        if (i < 5u) {
            if (*str != ':' && *str != '-') return 0;
            ++str;
        }
    }
    while (*str == ' ' || *str == '\t' || *str == '\r' || *str == '\n') ++str;
    if (*str != '\0') return 0;
    memcpy(out, tmp, 6u);
    return 1;
}

static inline int sheng_pen_dock_parse_u32_bounded(const char *s, size_t len, uint32_t *out) {
    if (!s || len == 0u || !out) return 0;
    size_t i = 0u;
    uint32_t base = 10u;
    if (len >= 2u && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        base = 16u;
        i = 2u;
        if (i >= len) return 0;
    }
    uint64_t acc = 0ull;
    for (; i < len; ++i) {
        int d = sheng_pen_dock_hex_nibble(s[i]);
        if (d < 0 || (uint32_t)d >= base) return 0;
        acc = acc * base + (uint64_t)d;
        if (acc > 0xffffffffull) return 0;
    }
    *out = (uint32_t)acc;
    return 1;
}

static inline int sheng_pen_dock_parse_i32_bounded(const char *s, size_t len, int32_t *out) {
    if (!s || len == 0u || !out) return 0;
    int neg = 0;
    size_t i = 0u;
    if (s[0] == '-') {
        neg = 1;
        i = 1u;
    } else if (s[0] == '+') {
        i = 1u;
    }
    if (i >= len) return 0;
    uint64_t acc = 0ull;
    for (; i < len; ++i) {
        if (s[i] < '0' || s[i] > '9') return 0;
        acc = acc * 10ull + (uint64_t)(s[i] - '0');
        if (acc > 2147483648ull) return 0;
    }
    if (neg) {
        if (acc == 2147483648ull) {
            *out = (int32_t)(-2147483647 - 1);
            return 1;
        }
        *out = -(int32_t)acc;
        return 1;
    }
    if (acc > 2147483647ull) return 0;
    *out = (int32_t)acc;
    return 1;
}

// Safely parse the `[pen] ...` line out of `kern.unixnu_disp_diag`.
// Bounded against arbitrary input length, tolerates missing/reordered tokens.
static inline int sheng_pen_dock_parse_kernel_diag(const char *diag_text,
                                                   ShengPenKernelDiag *out) {
    if (!out) return 0;
    memset(out, 0, sizeof(*out));
    if (!diag_text || !diag_text[0]) return 0;

    // Locate a line beginning with "[pen] " (either at start of buffer or after '\n').
    const char *p = diag_text;
    const char *line = NULL;
    while (*p) {
        if (p[0] == '[' && p[1] == 'p' && p[2] == 'e' && p[3] == 'n' && p[4] == ']' &&
            (p[5] == ' ' || p[5] == '\t')) {
            line = p + 6;
            break;
        }
        while (*p && *p != '\n') ++p;
        if (*p == '\n') ++p;
    }
    if (!line) return 0;

    out->present = 1u;
    const char *cur = line;
    size_t guard = 0u;
    while (*cur && *cur != '\n' && *cur != '\r' && guard < 64u) {
        while (*cur == ' ' || *cur == '\t') ++cur;
        if (!*cur || *cur == '\n' || *cur == '\r') break;
        const char *tok = cur;
        while (*cur && *cur != ' ' && *cur != '\t' && *cur != '\n' && *cur != '\r') ++cur;
        const size_t tok_len = (size_t)(cur - tok);
        ++guard;

        const char *eq = NULL;
        for (size_t i = 0; i < tok_len; ++i) {
            if (tok[i] == '=') { eq = tok + i; break; }
        }
        if (!eq) continue;
        const size_t klen = (size_t)(eq - tok);
        const char *val = eq + 1;
        const size_t vlen = tok_len - klen - 1u;
        if (klen == 0u || vlen == 0u) continue;

        uint32_t u = 0u;
        int32_t s = 0;
        if (klen == 4u && memcmp(tok, "mode", 4u) == 0 && sheng_pen_dock_parse_u32_bounded(val, vlen, &u)) {
            out->mode = u;
        } else if (klen == 4u && memcmp(tok, "init", 4u) == 0 && sheng_pen_dock_parse_u32_bounded(val, vlen, &u)) {
            out->initMode = u;
        } else if (klen == 1u && tok[0] == 'm' && sheng_pen_dock_parse_u32_bounded(val, vlen, &u)) {
            out->model = u;
        } else if (klen == 3u && memcmp(tok, "cmd", 3u) == 0 && sheng_pen_dock_parse_i32_bounded(val, vlen, &s)) {
            out->cmdRc = s;
        } else if (klen == 3u && memcmp(tok, "svc", 3u) == 0 && sheng_pen_dock_parse_u32_bounded(val, vlen, &u)) {
            out->svcActive = u;
        } else if (klen == 2u && memcmp(tok, "ev", 2u) == 0 && sheng_pen_dock_parse_u32_bounded(val, vlen, &u)) {
            out->svcEvents = u;
        } else if (klen == 3u && memcmp(tok, "f1d", 3u) == 0 && sheng_pen_dock_parse_u32_bounded(val, vlen, &u)) {
            out->frames1d = u;
        } else if (klen == 3u && memcmp(tok, "dec", 3u) == 0 && sheng_pen_dock_parse_u32_bounded(val, vlen, &u)) {
            out->decoded = u;
        } else if (klen == 3u && memcmp(tok, "rng", 3u) == 0 && sheng_pen_dock_parse_u32_bounded(val, vlen, &u)) {
            out->inRange = u;
        } else if (klen == 3u && memcmp(tok, "tip", 3u) == 0 && sheng_pen_dock_parse_u32_bounded(val, vlen, &u)) {
            out->tip = u;
        } else if (klen == 4u && memcmp(tok, "palm", 4u) == 0 && sheng_pen_dock_parse_u32_bounded(val, vlen, &u)) {
            out->palmDrops = u;
        } else if (klen == 3u && memcmp(tok, "ble", 3u) == 0) {
            const char *slash = NULL;
            for (size_t i = 0; i < vlen; ++i) {
                if (val[i] == '/') { slash = val + i; break; }
            }
            if (slash) {
                uint32_t seen = 0u, att = 0u;
                if (sheng_pen_dock_parse_u32_bounded(val, (size_t)(slash - val), &seen) &&
                    sheng_pen_dock_parse_u32_bounded(slash + 1, vlen - (size_t)(slash - val) - 1u, &att)) {
                    out->bleSeen = seen;
                    out->bleAttached = att;
                }
            }
        } else if (klen == 2u && memcmp(tok, "r5", 2u) == 0 && sheng_pen_dock_parse_u32_bounded(val, vlen, &u)) {
            out->r5Count = u;
        } else if (klen == 2u && memcmp(tok, "r2", 2u) == 0 && sheng_pen_dock_parse_u32_bounded(val, vlen, &u)) {
            out->r2Count = u;
        } else if (klen == 3u && memcmp(tok, "key", 3u) == 0 && sheng_pen_dock_parse_u32_bounded(val, vlen, &u)) {
            out->lastKey = u;
        } else if (klen == 1u && tok[0] == 'p' && sheng_pen_dock_parse_u32_bounded(val, vlen, &u)) {
            out->pressure = u;
        } else if (klen == 4u && memcmp(tok, "pmax", 4u) == 0 && sheng_pen_dock_parse_u32_bounded(val, vlen, &u)) {
            out->pMax = u;
        } else if (klen == 2u && memcmp(tok, "dt", 2u) == 0) {
            size_t num_len = vlen;
            if (num_len >= 2u && val[num_len - 2u] == 'm' && val[num_len - 1u] == 's') {
                num_len -= 2u;
            }
            if (sheng_pen_dock_parse_u32_bounded(val, num_len, &u)) {
                out->bleDtMs = u;
            }
        }
    }
    return 1;
}

static inline uint32_t sheng_pen_dock_poll_interval_ms(const ShengPenDockViewState *v) {
    if (!v) return SHENG_PEN_POLL_IDLE_MS;
    if (v->status == SHENG_PEN_UI_DISCONNECTED) {
        return SHENG_PEN_POLL_IDLE_MS;
    }
    return SHENG_PEN_POLL_ACTIVE_MS;
}

// Advance the unified view + notification + auto-pair state machine by one snapshot.
static inline void sheng_pen_dock_step(ShengPenDockStateMachine *sm,
                                       const ShengPenDockSnapshot *snap,
                                       ShengPenDockViewState *out_view,
                                       uint32_t *out_notify_mask,
                                       int *out_trigger_auto_pair) {
    ShengPenDockViewState view;
    memset(&view, 0, sizeof(view));
    view.bestBattery = -1;
    uint32_t notify = SHENG_PEN_NOTIFY_NONE;
    int trigger_pair = 0;

    if (!sm || !snap) {
        if (out_view) *out_view = view;
        if (out_notify_mask) *out_notify_mask = notify;
        if (out_trigger_auto_pair) *out_trigger_auto_pair = 0;
        return;
    }

    // Real Xiaomi Pad 6S Pro hardware telemetry: hall3 and hall4 are ACTIVE-LOW
    // (0 = magnet present, 1 = no magnet). Gate every field strictly by validMask
    // so validMask == 0 never falsely reports docked.
    const uint8_t hall3_ok = (snap->validMask & SHENG_PEN_VALID_HALL3) ? 1u : 0u;
    const uint8_t hall4_ok = (snap->validMask & SHENG_PEN_VALID_HALL4) ? 1u : 0u;
    const uint8_t hall_active = (snap->dockFound &&
        ((hall3_ok && snap->hall3 == 0u) || (hall4_ok && snap->hall4 == 0u))) ? 1u : 0u;
    const uint32_t tx_state = (snap->dockFound && (snap->validMask & SHENG_PEN_VALID_TX_STATE))
        ? snap->txState : 0u;
    const uint32_t vout_mv  = (snap->dockFound && (snap->validMask & SHENG_PEN_VALID_TX_VOUT))
        ? snap->voutMv  : 0u;
    const uint32_t iout_ma  = (snap->dockFound && (snap->validMask & SHENG_PEN_VALID_TX_IOUT))
        ? snap->ioutMa  : 0u;
    const uint8_t tx_active = (snap->dockFound &&
        (tx_state != 0u || vout_mv > 3000u || iout_ma > 0u)) ? 1u : 0u;
    const uint8_t place_err = (snap->dockFound && (snap->validMask & SHENG_PEN_VALID_PLACE_ERROR) &&
        snap->placeErr != 0u) ? 1u : 0u;
    const uint8_t dock_present = (hall_active || tx_active || place_err) ? 1u : 0u;
    const int32_t  dock_soc = (snap->dockFound && (snap->validMask & SHENG_PEN_VALID_SOC) &&
        snap->soc >= 0 && snap->soc <= 100) ? snap->soc : -1;
    const int32_t  ble_batt = (snap->bleConnected && snap->bleBattery >= 0 && snap->bleBattery <= 100)
        ? snap->bleBattery : -1;

    view.dockPresent = dock_present;

    // 1. Compute UI status priority order
    if (dock_present && place_err) {
        view.status = SHENG_PEN_UI_MISALIGNED;
    } else if (dock_present && tx_active) {
        view.status = SHENG_PEN_UI_CHARGING;
        view.powerMw = (uint32_t)(((uint64_t)vout_mv * (uint64_t)iout_ma + 500ull) / 1000ull);
    } else if (dock_present) {
        view.status = SHENG_PEN_UI_DOCKED_IDLE;
    } else if (snap->bleConnected) {
        view.status = SHENG_PEN_UI_CONNECTED;
    } else if (snap->pairingInProgress) {
        view.status = SHENG_PEN_UI_PAIRING;
    } else {
        view.status = SHENG_PEN_UI_DISCONNECTED;
    }

    // 2. Best battery resolver: dock SOC when docked & valid > BLE battery > fresh cache (< 30 min)
    if (dock_present && dock_soc >= 0) {
        view.bestBattery = dock_soc;
        view.batterySource = SHENG_PEN_BATT_SRC_DOCK;
        sm->cachedBattery = dock_soc;
        sm->cachedBatteryMs = snap->nowMs;
    } else if (ble_batt >= 0) {
        view.bestBattery = ble_batt;
        view.batterySource = SHENG_PEN_BATT_SRC_BLE;
        sm->cachedBattery = ble_batt;
        sm->cachedBatteryMs = snap->nowMs;
    } else if (sm->cachedBattery >= 0 &&
               snap->nowMs >= sm->cachedBatteryMs &&
               (snap->nowMs - sm->cachedBatteryMs) < SHENG_PEN_CACHE_MAX_AGE_MS) {
        view.bestBattery = sm->cachedBattery;
        view.batterySource = SHENG_PEN_BATT_SRC_CACHED;
    } else {
        view.bestBattery = -1;
        view.batterySource = SHENG_PEN_BATT_SRC_NONE;
    }

    view.canManualPair = (snap->btPoweredOn && !snap->pairingInProgress) ? 1u : 0u;
    view.pollIntervalMs = sheng_pen_dock_poll_interval_ms(&view);

    // 3. Auto-pair debounce & exponential backoff
    if (!dock_present) {
        // Undock resets steady-dock timer & backoff so redocking always retries cleanly.
        sm->dockSteadySinceMs = 0ull;
        if (sm->prevDockPresent) {
            sheng_pen_dock_reset_backoff(sm);
        }
    } else if (place_err || !snap->macValid) {
        sm->dockSteadySinceMs = 0ull;
    } else if (snap->bleConnected) {
        sm->dockSteadySinceMs = 0ull;
        sheng_pen_dock_reset_backoff(sm);
    } else if (snap->btPoweredOn && !snap->pairingInProgress && !sm->autoPairExhausted) {
        if (sm->dockSteadySinceMs == 0ull) {
            sm->dockSteadySinceMs = snap->nowMs;
        }
        const uint64_t steady_ms = (snap->nowMs >= sm->dockSteadySinceMs)
            ? (snap->nowMs - sm->dockSteadySinceMs) : 0ull;
        const uint32_t need_backoff = sheng_pen_dock_backoff_ms(sm->consecutiveFailures);
        const int backoff_ok = (sm->lastAutoPairMs == 0ull) ||
            (snap->nowMs >= sm->lastAutoPairMs && (snap->nowMs - sm->lastAutoPairMs) >= need_backoff);
        if (steady_ms >= SHENG_PEN_DOCK_STEADY_MS && backoff_ok) {
            trigger_pair = 1;
            sm->lastAutoPairMs = snap->nowMs;
        }
    }

    // 4. Notification edge-trigger state machine
    if (sm->initialized) {
        // 4a. Charging started (clean transition from non-charging -> CHARGING)
        if (view.status == SHENG_PEN_UI_CHARGING && sm->prevStatus != SHENG_PEN_UI_CHARGING) {
            notify |= SHENG_PEN_NOTIFY_CHARGING_STARTED;
        }

        // 4b. Misaligned persisted >= 2s
        if (view.status == SHENG_PEN_UI_MISALIGNED) {
            if (sm->misalignedSinceMs == 0ull) {
                sm->misalignedSinceMs = snap->nowMs;
            }
            if (!sm->misalignedNotified &&
                snap->nowMs >= sm->misalignedSinceMs &&
                (snap->nowMs - sm->misalignedSinceMs) >= SHENG_PEN_MISALIGN_NOTIFY_MS) {
                notify |= SHENG_PEN_NOTIFY_MISALIGNED;
                sm->misalignedNotified = 1u;
            }
        } else {
            sm->misalignedSinceMs = 0ull;
            sm->misalignedNotified = 0u;
        }

        // 4c. Low battery (<= 20% while undocked & connected, once per cycle, resets > 25% or on dock)
        if (dock_present || view.status == SHENG_PEN_UI_CHARGING ||
            (view.bestBattery > SHENG_PEN_LOW_BATT_RESET)) {
            sm->lowBatteryNotified = 0u;
        } else if (!dock_present && snap->bleConnected &&
                   view.bestBattery >= 0 && view.bestBattery <= SHENG_PEN_LOW_BATT_TRIGGER &&
                   !sm->lowBatteryNotified) {
            notify |= SHENG_PEN_NOTIFY_LOW_BATTERY;
            sm->lowBatteryNotified = 1u;
        }

        // 4d. Pairing -> BLE connected transition
        if (sm->wasPairing && snap->bleConnected) {
            notify |= SHENG_PEN_NOTIFY_PAIRED_CONNECTED;
            sm->wasPairing = 0u;
        }
    } else {
        // On initial sample, arm misalignment timer cleanly without firing stale startup notifications.
        if (view.status == SHENG_PEN_UI_MISALIGNED) {
            sm->misalignedSinceMs = snap->nowMs;
        }
        sm->initialized = 1u;
    }

    if (snap->pairingInProgress || trigger_pair) {
        sm->wasPairing = 1u;
    } else if (!snap->bleConnected && !dock_present) {
        sm->wasPairing = 0u;
    }

    sm->prevStatus = view.status;
    sm->prevDockPresent = dock_present;

    if (out_view) *out_view = view;
    if (out_notify_mask) *out_notify_mask = notify;
    if (out_trigger_auto_pair) *out_trigger_auto_pair = trigger_pair;
}

#ifdef __cplusplus
}
#endif

#endif // SHENG_PEN_DOCK_CORE_H
