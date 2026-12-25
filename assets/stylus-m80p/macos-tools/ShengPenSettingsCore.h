// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure C/C++ button remapping, Focus Pen HID key correlation, AXRole/Bundle
// smart scroll bypass classifier, continuous scroll/momentum phase state
// machine, sliding-window velocity estimator, post-scroll refractory filter,
// proximity-leave recovery, double-click tracker, button smooth-scroll glide,
// Focus key short/long press state machine, and kernel sysctl allowlist
// sanitizer for ShengPenDock.app v2.2 (Xiaomi Focus Pen 1st-Gen M80p on
// UniXNU-sheng macOS 27.3).
// Zero macOS framework dependencies; exhaustively host-tested under ASan/UBSan.
#ifndef SHENG_PEN_SETTINGS_CORE_H
#define SHENG_PEN_SETTINGS_CORE_H

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

// Magic tag placed in kCGEventSourceUserData on all self-synthesized CGEvents
// ('SHPN') so our CGEventTap passes them straight through with zero recursion.
#define SHENG_PEN_EVENT_MAGIC               0x5348504Ell

// Focus Pen M80p HID Keyboard usages (Usage Page 0x07) & macOS virtual keycodes
#define SHENG_PEN_HID_KEY_LOWER             0x4Eu // PageDown
#define SHENG_PEN_HID_KEY_UPPER             0x4Bu // PageUp
#define SHENG_PEN_HID_KEY_FOCUS             0x6Eu // F19

#define SHENG_PEN_VK_LOWER                  121   // kVK_PageDown
#define SHENG_PEN_VK_UPPER                  116   // kVK_PageUp
#define SHENG_PEN_VK_FOCUS                  80    // kVK_F19

// Maximum correlation window (ms) between Focus Pen IOHIDManager / kernel r2
// report and the corresponding CGEventTap key event.
#define SHENG_PEN_KEY_CORRELATE_WINDOW_MS   80ull

// Scroll engine tuning bounds & inertia physics constants
#define SHENG_PEN_SENSITIVITY_MIN           0.5
#define SHENG_PEN_SENSITIVITY_MAX           3.0
#define SHENG_PEN_SENSITIVITY_DEFAULT       1.2

#define SHENG_PEN_DRAG_THRESHOLD_MIN        3.0
#define SHENG_PEN_DRAG_THRESHOLD_MAX        24.0
#define SHENG_PEN_DRAG_THRESHOLD_DEFAULT    10.0

#define SHENG_PEN_INERTIA_DECAY_RATE        5.5     // 1/s exponential friction
#define SHENG_PEN_INERTIA_MIN_START_VEL     260.0   // px/s minimum lift velocity to glide
#define SHENG_PEN_INERTIA_STOP_VEL          15.0    // px/s velocity cutoff
#define SHENG_PEN_INERTIA_MAX_VEL           2200.0  // px/s launch velocity cap
#define SHENG_PEN_STALE_MOVE_PAUSE_MS       120ull  // pause before lift suppresses fling
#define SHENG_PEN_SMOOTH_PAGE_IMPULSE_VEL   2000.0  // smooth half-page glide impulse

// Sliding-window velocity estimator & post-scroll refractory constants
#define SHENG_PEN_VEL_HISTORY_CAP           12u
#define SHENG_PEN_VEL_WINDOW_MS             36ull
#define SHENG_PEN_VEL_MIN_SPAN_MS           16ull
#define SHENG_PEN_REFRACTORY_WINDOW_MS      140ull
#define SHENG_PEN_REFRACTORY_MIN_THRESH_PX  16.0

// Synthetic click double-click tracker constants
#define SHENG_PEN_DBLCLICK_WINDOW_MS        450ull
#define SHENG_PEN_DBLCLICK_MAX_DIST_PX      6.0

// Button-triggered smooth scroll glide constants (SCROLL_DOWN / SCROLL_UP)
// Sign convention for macOS CGEventCreateScrollWheelEvent2(kCGScrollEventUnitPixel):
//   dy < 0 moves content up (viewport scrolls DOWN to reveal lower content)
//   dy > 0 moves content down (viewport scrolls UP to reveal higher content)
#define SHENG_PEN_BTN_GLIDE_TOTAL_PT        360.0
#define SHENG_PEN_BTN_GLIDE_DURATION_MS     144ull
#define SHENG_PEN_BTN_GLIDE_STEP_MS         8ull

// Focus key (0x6E) short-vs-long press threshold (ms)
#define SHENG_PEN_LONG_PRESS_MS             450ull

// Live kernel feel sysctl parameter bounds (kern.unixnu_pen_*)
#define SHENG_PEN_SYSCTL_HOVER_MOVE_MIN     0
#define SHENG_PEN_SYSCTL_HOVER_MOVE_MAX     1
#define SHENG_PEN_SYSCTL_LIFT_DROP_MIN      0
#define SHENG_PEN_SYSCTL_LIFT_DROP_MAX      100
#define SHENG_PEN_SYSCTL_LIFT_DROP_ON       55
#define SHENG_PEN_SYSCTL_TAP_SLOP_MIN       0
#define SHENG_PEN_SYSCTL_TAP_SLOP_MAX       200
#define SHENG_PEN_SYSCTL_PMAX_MIN           1024
#define SHENG_PEN_SYSCTL_PMAX_MAX           8191
#define SHENG_PEN_SYSCTL_PMAX_SOFT          3000
#define SHENG_PEN_SYSCTL_PMAX_STD           4095
#define SHENG_PEN_SYSCTL_PMAX_FIRM          6000

#define SHENG_PEN_BYPASS_BUNDLES_CAP        1024u

#define SHENG_PEN_DEFAULT_BYPASS_BUNDLES \
    "com.apple.freeform,com.apple.Preview,com.apple.Notes," \
    "com.adobe.Photoshop,com.adobe.illustrator,org.kde.krita," \
    "com.seriflabs.affinityphoto2,com.seriflabs.affinitydesigner2," \
    "com.figma.Desktop,org.blenderfoundation.blender,com.bohemiancoding.sketch3"

typedef enum {
    SHENG_PEN_KEY_NONE  = 0,
    SHENG_PEN_KEY_LOWER = 1,
    SHENG_PEN_KEY_UPPER = 2,
    SHENG_PEN_KEY_FOCUS = 3,
    SHENG_PEN_KEY_SLOTS = 4
} ShengPenKeySlot;

typedef enum {
    SHENG_BTN_NATIVE           = 0,  // Pass through original key unchanged
    SHENG_BTN_RIGHT_CLICK      = 1,  // Secondary click at cursor
    SHENG_BTN_MIDDLE_CLICK     = 2,  // Middle click at cursor
    SHENG_BTN_UNDO             = 3,  // Cmd+Z
    SHENG_BTN_REDO             = 4,  // Shift+Cmd+Z
    SHENG_BTN_SCREENSHOT       = 5,  // Shift+Cmd+4
    SHENG_BTN_BROWSER_BACK     = 6,  // Cmd+[
    SHENG_BTN_BROWSER_FORWARD  = 7,  // Cmd+]
    SHENG_BTN_SMOOTH_PAGE_DOWN = 8,  // Smooth half-page scroll down
    SHENG_BTN_SMOOTH_PAGE_UP   = 9,  // Smooth half-page scroll up
    SHENG_BTN_HOLD_SCROLL      = 10, // Hold key + move/drag pen to scroll anywhere
    SHENG_BTN_DISABLED         = 11, // Suppress accidental press
    SHENG_BTN_SCROLL_DOWN      = 12, // Smooth continuous scroll down (~360 pt / ~144 ms)
    SHENG_BTN_SCROLL_UP        = 13, // Smooth continuous scroll up (~360 pt / ~144 ms)
    SHENG_BTN_FOCUS_SMART      = 14, // Short press: toggle Tablet/Drawing mode; Long press: Screenshot
    SHENG_BTN_ACTION_COUNT     = 15
} ShengPenButtonAction;

#define SHENG_BTN_COUNT SHENG_BTN_ACTION_COUNT

typedef enum {
    SHENG_FOCUS_ACT_NONE        = 0,
    SHENG_FOCUS_ACT_TOGGLE_MODE = 1,
    SHENG_FOCUS_ACT_SCREENSHOT  = 2
} ShengPenFocusAction;

typedef enum {
    SHENG_SYSCTL_NONE       = 0,
    SHENG_SYSCTL_HOVER_MOVE = 1,
    SHENG_SYSCTL_LIFT_DROP  = 2,
    SHENG_SYSCTL_TAP_SLOP   = 3,
    SHENG_SYSCTL_PMAX       = 4
} ShengPenKernelSysctlId;

typedef enum {
    SHENG_SCROLL_OFF          = 0, // Native desktop mode (zero drag intervention)
    SHENG_SCROLL_HOLD_BUTTON  = 1, // Zero-false-positive hold-button global scroll
    SHENG_SCROLL_SMART_GLOBAL = 2  // iPad-like smart global stylus scroll
} ShengPenScrollMode;

typedef enum {
    SHENG_PRESET_DEFAULT       = 0,
    SHENG_PRESET_TABLET_BROWSE = 1,
    SHENG_PRESET_CREATIVE      = 2
} ShengPenPreset;

typedef enum {
    SHENG_DRAG_PASSTHROUGH  = 0,
    SHENG_DRAG_HOLD_SCROLL  = 1,
    SHENG_DRAG_SMART_SCROLL = 2
} ShengPenDragDecision;

typedef enum {
    SHENG_SCROLL_STATE_IDLE      = 0,
    SHENG_SCROLL_STATE_PENDING   = 1,
    SHENG_SCROLL_STATE_SCROLLING = 2,
    SHENG_SCROLL_STATE_INERTIA   = 3
} ShengPenScrollState;

// Exact macOS CGScrollPhase / CGMomentumScrollPhase integer values
typedef enum {
    SHENG_SCROLL_PHASE_NONE      = 0,
    SHENG_SCROLL_PHASE_BEGAN     = 1,
    SHENG_SCROLL_PHASE_CHANGED   = 2,
    SHENG_SCROLL_PHASE_ENDED     = 4,
    SHENG_SCROLL_PHASE_CANCELLED = 8
} ShengPenScrollPhase;

typedef enum {
    SHENG_MOMENTUM_NONE     = 0,
    SHENG_MOMENTUM_BEGIN    = 1,
    SHENG_MOMENTUM_CONTINUE = 2,
    SHENG_MOMENTUM_END      = 3
} ShengPenMomentumPhase;

typedef struct {
    ShengPenScrollMode   scrollMode;
    uint8_t              naturalScroll;
    uint8_t              inertiaEnabled;
    double               scrollSensitivity;
    double               dragThresholdPx;
    ShengPenButtonAction lowerKeyAction;
    ShengPenButtonAction upperKeyAction;
    ShengPenButtonAction focusKeyAction;
    char                 bypassBundles[SHENG_PEN_BYPASS_BUNDLES_CAP];
} ShengPenUserConfig;

typedef struct {
    uint8_t  hidPressed[SHENG_PEN_KEY_SLOTS];
    uint8_t  hasHidDown[SHENG_PEN_KEY_SLOTS];
    uint64_t lastHidDownMs[SHENG_PEN_KEY_SLOTS];
    uint8_t  downClaimed[SHENG_PEN_KEY_SLOTS];
    uint8_t  hasHidUp[SHENG_PEN_KEY_SLOTS];
    uint64_t lastHidUpMs[SHENG_PEN_KEY_SLOTS];
    uint8_t  cgInterceptedActive[SHENG_PEN_KEY_SLOTS];
} ShengPenKeyCorrelator;

typedef struct {
    uint64_t tsMs;
    double   dx;
    double   dy;
} ShengPenScrollSample;

typedef struct {
    ShengPenScrollState  state;
    uint8_t              holdHoverMode;
    uint8_t              scrollPhaseOpen;
    uint8_t              momentumPhaseOpen;
    double               downX;
    double               downY;
    double               lastX;
    double               lastY;
    double               activeDragThresholdPx;
    uint64_t             scrollStartMs;
    uint64_t             lastMoveMs;
    uint64_t             lastScrollEndMs;
    uint64_t             lastInertiaMs;
    double               velX;
    double               velY;
    double               accumX;
    double               accumY;
    ShengPenScrollSample velHist[SHENG_PEN_VEL_HISTORY_CAP];
    uint32_t             velHistHead;
    uint32_t             velHistCount;
} ShengPenScrollEngine;

typedef struct {
    uint8_t               consumeEvent;
    uint8_t               emitClick;
    double                clickX;
    double                clickY;
    uint8_t               emitScroll;
    int32_t               scrollDx;
    int32_t               scrollDy;
    ShengPenScrollPhase   scrollPhase;
    ShengPenMomentumPhase momentumPhase;
    uint8_t               startInertiaTimer;
    uint8_t               stopInertiaTimer;
} ShengPenScrollOutput;

typedef struct {
    uint64_t lastClickMs;
    double   lastClickX;
    double   lastClickY;
    int32_t  clickCount;
} ShengPenClickTracker;

typedef struct {
    uint8_t  active;
    uint8_t  phaseOpen;
    uint64_t startMs;
    uint64_t durationMs;
    int32_t  targetDy;
    int32_t  emittedDy;
} ShengPenButtonGlide;

typedef struct {
    uint8_t             emitCancelPrev;
    ShengPenScrollPhase prevClosePhase;
    uint8_t             emitScroll;
    int32_t             scrollDy;
    ShengPenScrollPhase scrollPhase;
    uint8_t             startTimer;
    uint8_t             stopTimer;
} ShengPenButtonGlideOutput;

typedef struct {
    uint8_t  active;
    uint8_t  longFired;
    uint64_t downMs;
    uint64_t generation;
} ShengPenFocusPress;

typedef struct {
    uint8_t             startTimer;
    uint8_t             cancelTimer;
    uint64_t            timerGeneration;
    ShengPenFocusAction action;
} ShengPenFocusPressOutput;

// ============================================================================
// Configuration Helpers
// ============================================================================

static inline void sheng_pen_copy_str(char *dst, size_t dst_cap, const char *src) {
    if (!dst || dst_cap == 0u) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t len = strlen(src);
    if (len >= dst_cap) len = dst_cap - 1u;
    memcpy(dst, src, len);
    dst[len] = '\0';
}

static inline ShengPenButtonAction sheng_pen_sanitize_action(int raw) {
    if (raw < 0 || raw >= (int)SHENG_BTN_ACTION_COUNT) return SHENG_BTN_NATIVE;
    return (ShengPenButtonAction)raw;
}

static inline ShengPenScrollMode sheng_pen_sanitize_scroll_mode(int raw) {
    if (raw < (int)SHENG_SCROLL_OFF || raw > (int)SHENG_SCROLL_SMART_GLOBAL) {
        return SHENG_SCROLL_OFF;
    }
    return (ShengPenScrollMode)raw;
}

static inline double sheng_pen_clamp_d(double v, double lo, double hi) {
    if (v != v) return lo; // NaN guard
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static inline void sheng_pen_config_sanitize(ShengPenUserConfig *cfg) {
    if (!cfg) return;
    cfg->scrollMode = sheng_pen_sanitize_scroll_mode((int)cfg->scrollMode);
    cfg->naturalScroll = cfg->naturalScroll ? 1u : 0u;
    cfg->inertiaEnabled = cfg->inertiaEnabled ? 1u : 0u;
    cfg->scrollSensitivity = sheng_pen_clamp_d(
        cfg->scrollSensitivity, SHENG_PEN_SENSITIVITY_MIN, SHENG_PEN_SENSITIVITY_MAX);
    cfg->dragThresholdPx = sheng_pen_clamp_d(
        cfg->dragThresholdPx, SHENG_PEN_DRAG_THRESHOLD_MIN, SHENG_PEN_DRAG_THRESHOLD_MAX);
    cfg->lowerKeyAction = sheng_pen_sanitize_action((int)cfg->lowerKeyAction);
    cfg->upperKeyAction = sheng_pen_sanitize_action((int)cfg->upperKeyAction);
    cfg->focusKeyAction = sheng_pen_sanitize_action((int)cfg->focusKeyAction);
    cfg->bypassBundles[SHENG_PEN_BYPASS_BUNDLES_CAP - 1u] = '\0';
}

static inline void sheng_pen_config_init_default(ShengPenUserConfig *cfg) {
    if (!cfg) return;
    memset(cfg, 0, sizeof(*cfg));
    cfg->scrollMode = SHENG_SCROLL_OFF;
    cfg->naturalScroll = 1u;
    cfg->inertiaEnabled = 1u;
    cfg->scrollSensitivity = SHENG_PEN_SENSITIVITY_DEFAULT;
    cfg->dragThresholdPx = SHENG_PEN_DRAG_THRESHOLD_DEFAULT;
    cfg->lowerKeyAction = SHENG_BTN_NATIVE;
    cfg->upperKeyAction = SHENG_BTN_NATIVE;
    cfg->focusKeyAction = SHENG_BTN_NATIVE;
    sheng_pen_copy_str(cfg->bypassBundles, sizeof(cfg->bypassBundles),
                       SHENG_PEN_DEFAULT_BYPASS_BUNDLES);
}

static inline void sheng_pen_preset_tablet(ShengPenUserConfig *cfg) {
    if (!cfg) return;
    cfg->scrollMode = SHENG_SCROLL_SMART_GLOBAL;
    cfg->naturalScroll = 1u;
    cfg->inertiaEnabled = 1u;
    cfg->scrollSensitivity = SHENG_PEN_SENSITIVITY_DEFAULT;
    cfg->dragThresholdPx = SHENG_PEN_DRAG_THRESHOLD_DEFAULT;
    cfg->lowerKeyAction = SHENG_BTN_SCROLL_DOWN;
    cfg->upperKeyAction = SHENG_BTN_SCROLL_UP;
    cfg->focusKeyAction = SHENG_BTN_FOCUS_SMART;
    sheng_pen_config_sanitize(cfg);
}

static inline void sheng_pen_preset_drawing(ShengPenUserConfig *cfg) {
    if (!cfg) return;
    cfg->scrollMode = SHENG_SCROLL_OFF;
    cfg->naturalScroll = 1u;
    cfg->inertiaEnabled = 1u;
    cfg->scrollSensitivity = SHENG_PEN_SENSITIVITY_DEFAULT;
    cfg->dragThresholdPx = SHENG_PEN_DRAG_THRESHOLD_DEFAULT;
    cfg->lowerKeyAction = SHENG_BTN_UNDO;
    cfg->upperKeyAction = SHENG_BTN_REDO;
    cfg->focusKeyAction = SHENG_BTN_FOCUS_SMART;
    sheng_pen_config_sanitize(cfg);
}

static inline int sheng_pen_config_is_drawing_mode(const ShengPenUserConfig *cfg) {
    if (!cfg) return 0;
    return (cfg->scrollMode == SHENG_SCROLL_OFF &&
            cfg->lowerKeyAction == SHENG_BTN_UNDO) ? 1 : 0;
}

// Toggle between Tablet Browse and Drawing presets.
// Returns 1 if the resulting active mode is Tablet, 0 if Drawing.
static inline int sheng_pen_config_toggle_tablet_drawing(ShengPenUserConfig *cfg) {
    if (!cfg) return 0;
    if (sheng_pen_config_is_drawing_mode(cfg)) {
        sheng_pen_preset_tablet(cfg);
        return 1;
    }
    sheng_pen_preset_drawing(cfg);
    return 0;
}

static inline void sheng_pen_config_apply_preset(ShengPenUserConfig *cfg, ShengPenPreset preset) {
    if (!cfg) return;
    if (preset == SHENG_PRESET_TABLET_BROWSE) {
        sheng_pen_preset_tablet(cfg);
    } else if (preset == SHENG_PRESET_CREATIVE) {
        sheng_pen_preset_drawing(cfg);
    } else {
        cfg->scrollMode = SHENG_SCROLL_OFF;
        cfg->naturalScroll = 1u;
        cfg->inertiaEnabled = 1u;
        cfg->scrollSensitivity = SHENG_PEN_SENSITIVITY_DEFAULT;
        cfg->dragThresholdPx = SHENG_PEN_DRAG_THRESHOLD_DEFAULT;
        cfg->lowerKeyAction = SHENG_BTN_NATIVE;
        cfg->upperKeyAction = SHENG_BTN_NATIVE;
        cfg->focusKeyAction = SHENG_BTN_NATIVE;
        sheng_pen_config_sanitize(cfg);
    }
}

static inline ShengPenButtonAction sheng_pen_config_action_for_slot(const ShengPenUserConfig *cfg,
                                                                    ShengPenKeySlot slot) {
    if (!cfg) return SHENG_BTN_NATIVE;
    if (slot == SHENG_PEN_KEY_LOWER) return cfg->lowerKeyAction;
    if (slot == SHENG_PEN_KEY_UPPER) return cfg->upperKeyAction;
    if (slot == SHENG_PEN_KEY_FOCUS) return cfg->focusKeyAction;
    return SHENG_BTN_NATIVE;
}

static inline int sheng_pen_config_has_hold_scroll_button(const ShengPenUserConfig *cfg) {
    if (!cfg) return 0;
    return (cfg->lowerKeyAction == SHENG_BTN_HOLD_SCROLL ||
            cfg->upperKeyAction == SHENG_BTN_HOLD_SCROLL ||
            cfg->focusKeyAction == SHENG_BTN_HOLD_SCROLL) ? 1 : 0;
}

static inline int sheng_pen_config_needs_event_tap(const ShengPenUserConfig *cfg) {
    if (!cfg) return 0;
    if (cfg->scrollMode != SHENG_SCROLL_OFF) return 1;
    if (cfg->lowerKeyAction != SHENG_BTN_NATIVE) return 1;
    if (cfg->upperKeyAction != SHENG_BTN_NATIVE) return 1;
    if (cfg->focusKeyAction != SHENG_BTN_NATIVE) return 1;
    return 0;
}

// ============================================================================
// Focus Pen Key Mapping & Correlation (Zero False Positives on Main Keyboard)
// ============================================================================

static inline ShengPenKeySlot sheng_pen_key_slot_from_hid_usage(uint32_t usage) {
    if (usage == SHENG_PEN_HID_KEY_LOWER) return SHENG_PEN_KEY_LOWER;
    if (usage == SHENG_PEN_HID_KEY_UPPER) return SHENG_PEN_KEY_UPPER;
    if (usage == SHENG_PEN_HID_KEY_FOCUS) return SHENG_PEN_KEY_FOCUS;
    return SHENG_PEN_KEY_NONE;
}

static inline ShengPenKeySlot sheng_pen_key_slot_from_vk(int64_t vk) {
    if (vk == SHENG_PEN_VK_LOWER) return SHENG_PEN_KEY_LOWER;
    if (vk == SHENG_PEN_VK_UPPER) return SHENG_PEN_KEY_UPPER;
    if (vk == SHENG_PEN_VK_FOCUS) return SHENG_PEN_KEY_FOCUS;
    return SHENG_PEN_KEY_NONE;
}

static inline uint32_t sheng_pen_hid_usage_for_slot(ShengPenKeySlot slot) {
    if (slot == SHENG_PEN_KEY_LOWER) return SHENG_PEN_HID_KEY_LOWER;
    if (slot == SHENG_PEN_KEY_UPPER) return SHENG_PEN_HID_KEY_UPPER;
    if (slot == SHENG_PEN_KEY_FOCUS) return SHENG_PEN_HID_KEY_FOCUS;
    return 0u;
}

static inline void sheng_pen_key_correlator_init(ShengPenKeyCorrelator *corr) {
    if (!corr) return;
    memset(corr, 0, sizeof(*corr));
}

static inline void sheng_pen_key_correlator_record_hid(ShengPenKeyCorrelator *corr,
                                                       ShengPenKeySlot slot,
                                                       int pressed,
                                                       uint64_t now_ms) {
    if (!corr || slot <= SHENG_PEN_KEY_NONE || slot >= SHENG_PEN_KEY_SLOTS) return;
    if (pressed) {
        corr->hidPressed[slot] = 1u;
        corr->hasHidDown[slot] = 1u;
        corr->lastHidDownMs[slot] = now_ms;
        corr->downClaimed[slot] = 0u;
    } else {
        corr->hidPressed[slot] = 0u;
        corr->hasHidUp[slot] = 1u;
        corr->lastHidUpMs[slot] = now_ms;
    }
}

// Determine whether a CGEventTap KeyDown/KeyUp originated from the Focus Pen
// (matched within SHENG_PEN_KEY_CORRELATE_WINDOW_MS of a 0022:4D80/4D81 HID
// report, or paired with an already-intercepted Focus Pen KeyDown).
// Non-pen keyboards (such as Xiaomi Magnetic Keyboard Cover PageUp/PageDown)
// will not have a recent Focus Pen HID timestamp and therefore return 0.
static inline int sheng_pen_key_correlator_match_cg_event(ShengPenKeyCorrelator *corr,
                                                          ShengPenKeySlot slot,
                                                          int is_key_down,
                                                          int is_auto_repeat,
                                                          uint64_t now_ms) {
    if (!corr || slot <= SHENG_PEN_KEY_NONE || slot >= SHENG_PEN_KEY_SLOTS) return 0;

    if (is_key_down) {
        if (is_auto_repeat) {
            return corr->cgInterceptedActive[slot] ? 1 : 0;
        }
        if (corr->hasHidDown[slot] &&
            !corr->downClaimed[slot] &&
            now_ms >= corr->lastHidDownMs[slot] &&
            (now_ms - corr->lastHidDownMs[slot]) <= SHENG_PEN_KEY_CORRELATE_WINDOW_MS) {
            corr->downClaimed[slot] = 1u;
            corr->cgInterceptedActive[slot] = 1u;
            return 1;
        }
        return 0;
    }

    // KeyUp: ONLY match if we intercepted the paired KeyDown. Never consume an
    // unpaired KeyUp whose KeyDown was passed through (prevents stuck key repeat).
    if (corr->cgInterceptedActive[slot]) {
        corr->cgInterceptedActive[slot] = 0u;
        corr->hidPressed[slot] = 0u;
        corr->hasHidDown[slot] = 0u;
        corr->hasHidUp[slot] = 0u;
        return 1;
    }
    corr->hasHidUp[slot] = 0u;
    return 0;
}

static inline int sheng_pen_key_correlator_is_hold_scroll_active(const ShengPenKeyCorrelator *corr,
                                                                 const ShengPenUserConfig *cfg) {
    if (!corr || !cfg) return 0;
    for (int s = (int)SHENG_PEN_KEY_LOWER; s < (int)SHENG_PEN_KEY_SLOTS; ++s) {
        if (sheng_pen_config_action_for_slot(cfg, (ShengPenKeySlot)s) == SHENG_BTN_HOLD_SCROLL) {
            if (corr->hidPressed[s] || corr->cgInterceptedActive[s]) return 1;
        }
    }
    return 0;
}

// ============================================================================
// Bundle ID CSV & AXRole Bypass Classifiers
// ============================================================================

static inline char sheng_pen_ascii_lower(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static inline int sheng_pen_str_ieq_n(const char *a, size_t alen, const char *b) {
    if (!a || !b) return 0;
    size_t blen = strlen(b);
    if (alen != blen) return 0;
    for (size_t i = 0; i < alen; ++i) {
        if (sheng_pen_ascii_lower(a[i]) != sheng_pen_ascii_lower(b[i])) return 0;
    }
    return 1;
}

static inline int sheng_pen_bundle_in_csv(const char *csv, const char *bundle_id) {
    if (!csv || !bundle_id || !bundle_id[0]) return 0;
    const char *p = csv;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == ',' || *p == ';' || *p == '\r' || *p == '\n') ++p;
        if (!*p) break;
        const char *start = p;
        while (*p && *p != ',' && *p != ';' && *p != '\r' && *p != '\n') ++p;
        const char *end = p;
        while (end > start && (end[-1] == ' ' || end[-1] == '\t')) --end;
        if (end > start && sheng_pen_str_ieq_n(start, (size_t)(end - start), bundle_id)) {
            return 1;
        }
    }
    return 0;
}

static inline int sheng_pen_ax_role_is_interactive_bypass(const char *ax_role) {
    static const char *const kBypassRoles[] = {
        "AXSlider",
        "AXScrollBar",
        "AXValueIndicator",
        "AXSplitter",
        "AXTitleBar",
        "AXCloseButton",
        "AXMinimizeButton",
        "AXZoomButton",
        "AXFullScreenButton",
        "AXToolbar",
        "AXMenuBar",
        "AXMenuBarItem",
        "AXMenu",
        "AXMenuItem",
        "AXDockItem",
        "AXTab",
        "AXRadioButton",
        "AXPopUpButton",
        "AXComboBox",
        "AXCheckBox",
        "AXColorWell",
        "AXIncrementor",
        "AXTextField",
        "AXSearchField",
        "AXSecureTextField",
        "AXGrowArea",
        "AXHandle",
        "AXRulerMarker"
    };
    if (!ax_role || !ax_role[0]) return 0;
    const size_t n = sizeof(kBypassRoles) / sizeof(kBypassRoles[0]);
    for (size_t i = 0; i < n; ++i) {
        if (strcmp(ax_role, kBypassRoles[i]) == 0) return 1;
    }
    return 0;
}

static inline ShengPenDragDecision sheng_pen_should_intercept_drag(
    const ShengPenUserConfig *cfg,
    int is_stylus_event,
    int hold_scroll_key_down,
    int modifier_bypass,
    const char *target_bundle_id,
    const char *ax_role,
    int ax_is_editable_text) {
    if (!cfg) return SHENG_DRAG_PASSTHROUGH;

    // 1. Explicit hold-scroll side button always takes priority (even in creative apps
    //    when the user deliberately holds the designated pan/scroll side button).
    if (hold_scroll_key_down &&
        (cfg->scrollMode == SHENG_SCROLL_HOLD_BUTTON ||
         cfg->scrollMode == SHENG_SCROLL_SMART_GLOBAL ||
         sheng_pen_config_has_hold_scroll_button(cfg))) {
        return SHENG_DRAG_HOLD_SCROLL;
    }

    // 2. Smart Global Stylus Scroll mode only; never touch trackpad/mouse events.
    if (cfg->scrollMode != SHENG_SCROLL_SMART_GLOBAL) return SHENG_DRAG_PASSTHROUGH;
    if (!is_stylus_event) return SHENG_DRAG_PASSTHROUGH;
    if (modifier_bypass) return SHENG_DRAG_PASSTHROUGH;
    if (sheng_pen_bundle_in_csv(cfg->bypassBundles, target_bundle_id)) return SHENG_DRAG_PASSTHROUGH;
    if (ax_is_editable_text) return SHENG_DRAG_PASSTHROUGH;
    if (sheng_pen_ax_role_is_interactive_bypass(ax_role)) return SHENG_DRAG_PASSTHROUGH;

    return SHENG_DRAG_SMART_SCROLL;
}

// ============================================================================
// Synthetic Double-Click Tracker (450 ms, <= 6 pt)
// ============================================================================

static inline void sheng_pen_click_tracker_init(ShengPenClickTracker *ct) {
    if (!ct) return;
    memset(ct, 0, sizeof(*ct));
}

static inline int32_t sheng_pen_click_tracker_next(ShengPenClickTracker *ct,
                                                   double x,
                                                   double y,
                                                   uint64_t now_ms) {
    if (!ct) return 1;
    const double dist = hypot(x - ct->lastClickX, y - ct->lastClickY);
    if (ct->lastClickMs > 0ull &&
        now_ms >= ct->lastClickMs &&
        (now_ms - ct->lastClickMs) <= SHENG_PEN_DBLCLICK_WINDOW_MS &&
        dist <= SHENG_PEN_DBLCLICK_MAX_DIST_PX) {
        ct->clickCount = (ct->clickCount < 3) ? (ct->clickCount + 1) : 1;
    } else {
        ct->clickCount = 1;
    }
    ct->lastClickMs = now_ms;
    ct->lastClickX = x;
    ct->lastClickY = y;
    return ct->clickCount;
}

// ============================================================================
// Pure Tap-vs-Drag, Continuous Scroll Phases & Sliding-Window Inertia Engine
// ============================================================================

static inline void sheng_pen_scroll_vel_reset(ShengPenScrollEngine *eng) {
    if (!eng) return;
    eng->velHistHead = 0u;
    eng->velHistCount = 0u;
    eng->velX = 0.0;
    eng->velY = 0.0;
}

static inline void sheng_pen_scroll_vel_push(ShengPenScrollEngine *eng,
                                             uint64_t ts_ms,
                                             double dx,
                                             double dy) {
    if (!eng) return;
    eng->velHist[eng->velHistHead].tsMs = ts_ms;
    eng->velHist[eng->velHistHead].dx = dx;
    eng->velHist[eng->velHistHead].dy = dy;
    eng->velHistHead = (eng->velHistHead + 1u) % SHENG_PEN_VEL_HISTORY_CAP;
    if (eng->velHistCount < SHENG_PEN_VEL_HISTORY_CAP) {
        eng->velHistCount++;
    }
}

// Compute smooth net displacement / elapsed window velocity over the last
// SHENG_PEN_VEL_WINDOW_MS (~36 ms) with minimum denominator SHENG_PEN_VEL_MIN_SPAN_MS
// (16 ms) so 2 ms / 6 ms paired BackBoard LDrag frames never spike launch velocity.
static inline void sheng_pen_scroll_compute_launch_velocity(const ShengPenScrollEngine *eng,
                                                            uint64_t now_ms,
                                                            double *out_vx,
                                                            double *out_vy) {
    double vx = 0.0;
    double vy = 0.0;
    if (!eng || eng->velHistCount == 0u ||
        (now_ms >= eng->lastMoveMs &&
         (now_ms - eng->lastMoveMs) > SHENG_PEN_STALE_MOVE_PAUSE_MS)) {
        if (out_vx) *out_vx = 0.0;
        if (out_vy) *out_vy = 0.0;
        return;
    }

    const uint32_t newest_idx =
        (eng->velHistHead + SHENG_PEN_VEL_HISTORY_CAP - 1u) % SHENG_PEN_VEL_HISTORY_CAP;
    const uint64_t newest_ts = eng->velHist[newest_idx].tsMs;

    double sum_dx = 0.0;
    double sum_dy = 0.0;
    uint64_t span_start_ts = eng->scrollStartMs;

    for (uint32_t k = 0u; k < eng->velHistCount; ++k) {
        const uint32_t idx =
            (eng->velHistHead + SHENG_PEN_VEL_HISTORY_CAP - 1u - k) % SHENG_PEN_VEL_HISTORY_CAP;
        const ShengPenScrollSample *s = &eng->velHist[idx];
        if (s->tsMs > newest_ts) continue;
        if ((newest_ts - s->tsMs) > SHENG_PEN_VEL_WINDOW_MS) {
            span_start_ts = s->tsMs;
            break;
        }
        sum_dx += s->dx;
        sum_dy += s->dy;
        if (k + 1u == eng->velHistCount && eng->velHistCount == SHENG_PEN_VEL_HISTORY_CAP) {
            // Buffer full: fall back to oldest sample's timestamp if scrollStartMs is older
            if (s->tsMs > span_start_ts && s->tsMs < newest_ts) {
                span_start_ts = s->tsMs;
            }
        }
    }

    uint64_t span_ms = (newest_ts > span_start_ts) ? (newest_ts - span_start_ts) : 0ull;
    if (span_ms < SHENG_PEN_VEL_MIN_SPAN_MS) {
        span_ms = SHENG_PEN_VEL_MIN_SPAN_MS;
    }
    const double span_sec = sheng_pen_clamp_d((double)span_ms / 1000.0,
                                              (double)SHENG_PEN_VEL_MIN_SPAN_MS / 1000.0,
                                              0.120);
    vx = sum_dx / span_sec;
    vy = sum_dy / span_sec;

    const double speed = hypot(vx, vy);
    if (speed > SHENG_PEN_INERTIA_MAX_VEL && speed > 0.0) {
        const double scale = SHENG_PEN_INERTIA_MAX_VEL / speed;
        vx *= scale;
        vy *= scale;
    }

    if (out_vx) *out_vx = vx;
    if (out_vy) *out_vy = vy;
}

static inline void sheng_pen_scroll_engine_init(ShengPenScrollEngine *eng) {
    if (!eng) return;
    memset(eng, 0, sizeof(*eng));
    eng->state = SHENG_SCROLL_STATE_IDLE;
}

static inline void sheng_pen_scroll_cancel_inertia(ShengPenScrollEngine *eng,
                                                   ShengPenScrollOutput *out) {
    ShengPenScrollOutput res;
    memset(&res, 0, sizeof(res));
    if (eng && eng->state == SHENG_SCROLL_STATE_INERTIA) {
        eng->state = SHENG_SCROLL_STATE_IDLE;
        eng->velX = 0.0;
        eng->velY = 0.0;
        eng->accumX = 0.0;
        eng->accumY = 0.0;
        res.stopInertiaTimer = 1u;
        if (eng->momentumPhaseOpen) {
            eng->momentumPhaseOpen = 0u;
            res.emitScroll = 1u;
            res.scrollDx = 0;
            res.scrollDy = 0;
            res.scrollPhase = SHENG_SCROLL_PHASE_NONE;
            res.momentumPhase = SHENG_MOMENTUM_END;
        }
    }
    if (out) *out = res;
}

// Cancel active PENDING/SCROLLING states when the stylus leaves proximity
// (kCGTabletProximityEventEnterProximity == 0) WITHOUT killing natural inertia
// coasting and WITHOUT firing a phantom synthetic click.
static inline void sheng_pen_scroll_on_proximity_leave(ShengPenScrollEngine *eng,
                                                       uint64_t now_ms,
                                                       ShengPenScrollOutput *out) {
    ShengPenScrollOutput res;
    memset(&res, 0, sizeof(res));
    if (!eng) {
        if (out) *out = res;
        return;
    }

    if (eng->state == SHENG_SCROLL_STATE_PENDING) {
        eng->state = SHENG_SCROLL_STATE_IDLE;
        eng->holdHoverMode = 0u;
        eng->accumX = 0.0;
        eng->accumY = 0.0;
        sheng_pen_scroll_vel_reset(eng);
    } else if (eng->state == SHENG_SCROLL_STATE_SCROLLING) {
        eng->state = SHENG_SCROLL_STATE_IDLE;
        eng->holdHoverMode = 0u;
        eng->lastScrollEndMs = now_ms;
        eng->accumX = 0.0;
        eng->accumY = 0.0;
        sheng_pen_scroll_vel_reset(eng);
        if (eng->scrollPhaseOpen) {
            eng->scrollPhaseOpen = 0u;
            res.emitScroll = 1u;
            res.scrollDx = 0;
            res.scrollDy = 0;
            res.scrollPhase = SHENG_SCROLL_PHASE_CANCELLED;
            res.momentumPhase = SHENG_MOMENTUM_NONE;
        }
    }
    // SHENG_SCROLL_STATE_INERTIA is intentionally preserved so a flick-and-lift
    // far away from the tablet coasts smoothly to a natural stop.

    if (out) *out = res;
}

// Full reset on tap timeout / engine stop / mode change: cleanly closes any open
// scroll phase (CANCELLED) or open momentum phase (MOMENTUM_END).
static inline void sheng_pen_scroll_on_cancel_all(ShengPenScrollEngine *eng,
                                                  ShengPenScrollOutput *out) {
    ShengPenScrollOutput res;
    memset(&res, 0, sizeof(res));
    if (!eng) {
        if (out) *out = res;
        return;
    }

    if (eng->state == SHENG_SCROLL_STATE_INERTIA) {
        res.stopInertiaTimer = 1u;
    }
    if (eng->scrollPhaseOpen) {
        eng->scrollPhaseOpen = 0u;
        res.emitScroll = 1u;
        res.scrollDx = 0;
        res.scrollDy = 0;
        res.scrollPhase = SHENG_SCROLL_PHASE_CANCELLED;
        res.momentumPhase = SHENG_MOMENTUM_NONE;
    } else if (eng->momentumPhaseOpen) {
        eng->momentumPhaseOpen = 0u;
        res.emitScroll = 1u;
        res.scrollDx = 0;
        res.scrollDy = 0;
        res.scrollPhase = SHENG_SCROLL_PHASE_NONE;
        res.momentumPhase = SHENG_MOMENTUM_END;
    }

    eng->state = SHENG_SCROLL_STATE_IDLE;
    eng->holdHoverMode = 0u;
    eng->accumX = 0.0;
    eng->accumY = 0.0;
    sheng_pen_scroll_vel_reset(eng);

    if (out) *out = res;
}

static inline void sheng_pen_scroll_extract_drag_pixels(ShengPenScrollEngine *eng,
                                                        ShengPenScrollOutput *out) {
    int32_t ix = (int32_t)trunc(eng->accumX);
    int32_t iy = (int32_t)trunc(eng->accumY);
    eng->accumX -= (double)ix;
    eng->accumY -= (double)iy;
    if (ix != 0 || iy != 0) {
        out->emitScroll = 1u;
        out->scrollDx = ix;
        out->scrollDy = iy;
        if (!eng->scrollPhaseOpen) {
            eng->scrollPhaseOpen = 1u;
            out->scrollPhase = SHENG_SCROLL_PHASE_BEGAN;
        } else {
            out->scrollPhase = SHENG_SCROLL_PHASE_CHANGED;
        }
        out->momentumPhase = SHENG_MOMENTUM_NONE;
    }
}

static inline void sheng_pen_scroll_extract_pixels_raw(ShengPenScrollEngine *eng,
                                                       int32_t *out_ix,
                                                       int32_t *out_iy) {
    int32_t ix = (int32_t)trunc(eng->accumX);
    int32_t iy = (int32_t)trunc(eng->accumY);
    eng->accumX -= (double)ix;
    eng->accumY -= (double)iy;
    if (out_ix) *out_ix = ix;
    if (out_iy) *out_iy = iy;
}

static inline void sheng_pen_scroll_on_down(ShengPenScrollEngine *eng,
                                            const ShengPenUserConfig *cfg,
                                            double x,
                                            double y,
                                            uint64_t now_ms,
                                            ShengPenDragDecision decision,
                                            ShengPenScrollOutput *out) {
    ShengPenScrollOutput res;
    memset(&res, 0, sizeof(res));
    if (!eng || !cfg) {
        if (out) *out = res;
        return;
    }

    if (eng->state == SHENG_SCROLL_STATE_INERTIA) {
        res.stopInertiaTimer = 1u;
        if (eng->momentumPhaseOpen) {
            eng->momentumPhaseOpen = 0u;
            res.emitScroll = 1u;
            res.scrollDx = 0;
            res.scrollDy = 0;
            res.scrollPhase = SHENG_SCROLL_PHASE_NONE;
            res.momentumPhase = SHENG_MOMENTUM_END;
        }
    } else if (eng->scrollPhaseOpen) {
        eng->scrollPhaseOpen = 0u;
        res.emitScroll = 1u;
        res.scrollDx = 0;
        res.scrollDy = 0;
        res.scrollPhase = SHENG_SCROLL_PHASE_CANCELLED;
        res.momentumPhase = SHENG_MOMENTUM_NONE;
    }

    sheng_pen_scroll_vel_reset(eng);
    eng->accumX = 0.0;
    eng->accumY = 0.0;
    eng->holdHoverMode = 0u;

    double eff_thresh = sheng_pen_clamp_d(
        cfg->dragThresholdPx, SHENG_PEN_DRAG_THRESHOLD_MIN, SHENG_PEN_DRAG_THRESHOLD_MAX);
    if (decision == SHENG_DRAG_SMART_SCROLL &&
        eng->lastScrollEndMs > 0ull &&
        now_ms >= eng->lastScrollEndMs &&
        (now_ms - eng->lastScrollEndMs) <= SHENG_PEN_REFRACTORY_WINDOW_MS &&
        eff_thresh < SHENG_PEN_REFRACTORY_MIN_THRESH_PX) {
        eff_thresh = SHENG_PEN_REFRACTORY_MIN_THRESH_PX;
    }
    eng->activeDragThresholdPx = eff_thresh;

    if (decision == SHENG_DRAG_PASSTHROUGH) {
        eng->state = SHENG_SCROLL_STATE_IDLE;
        res.consumeEvent = 0u;
    } else if (decision == SHENG_DRAG_HOLD_SCROLL) {
        eng->state = SHENG_SCROLL_STATE_SCROLLING;
        eng->downX = x;
        eng->downY = y;
        eng->lastX = x;
        eng->lastY = y;
        eng->scrollStartMs = now_ms;
        eng->lastMoveMs = now_ms;
        res.consumeEvent = 1u;
    } else {
        eng->state = SHENG_SCROLL_STATE_PENDING;
        eng->downX = x;
        eng->downY = y;
        eng->lastX = x;
        eng->lastY = y;
        eng->scrollStartMs = now_ms;
        eng->lastMoveMs = now_ms;
        res.consumeEvent = 1u;
    }

    if (out) *out = res;
}

static inline void sheng_pen_scroll_enter_inertia_or_idle(ShengPenScrollEngine *eng,
                                                          const ShengPenUserConfig *cfg,
                                                          uint64_t now_ms,
                                                          ShengPenScrollOutput *res) {
    eng->lastScrollEndMs = now_ms;
    eng->holdHoverMode = 0u;

    if (eng->scrollPhaseOpen) {
        eng->scrollPhaseOpen = 0u;
        res->emitScroll = 1u;
        res->scrollDx = 0;
        res->scrollDy = 0;
        res->scrollPhase = SHENG_SCROLL_PHASE_ENDED;
        res->momentumPhase = SHENG_MOMENTUM_NONE;
    }

    double vx = 0.0, vy = 0.0;
    sheng_pen_scroll_compute_launch_velocity(eng, now_ms, &vx, &vy);
    const double speed = hypot(vx, vy);
    if (cfg->inertiaEnabled && speed >= SHENG_PEN_INERTIA_MIN_START_VEL) {
        eng->state = SHENG_SCROLL_STATE_INERTIA;
        eng->velX = vx;
        eng->velY = vy;
        eng->lastInertiaMs = now_ms;
        eng->momentumPhaseOpen = 0u;
        res->startInertiaTimer = 1u;
    } else {
        eng->state = SHENG_SCROLL_STATE_IDLE;
        eng->accumX = 0.0;
        eng->accumY = 0.0;
        sheng_pen_scroll_vel_reset(eng);
    }
}

static inline void sheng_pen_scroll_on_move(ShengPenScrollEngine *eng,
                                            const ShengPenUserConfig *cfg,
                                            double x,
                                            double y,
                                            uint64_t now_ms,
                                            int is_dragged,
                                            int hold_scroll_key_down,
                                            ShengPenScrollOutput *out) {
    ShengPenScrollOutput res;
    memset(&res, 0, sizeof(res));
    if (!eng || !cfg) {
        if (out) *out = res;
        return;
    }

    const double sens = sheng_pen_clamp_d(
        cfg->scrollSensitivity, SHENG_PEN_SENSITIVITY_MIN, SHENG_PEN_SENSITIVITY_MAX);
    const double sign = cfg->naturalScroll ? 1.0 : -1.0;

    if (eng->state == SHENG_SCROLL_STATE_IDLE) {
        if (!is_dragged && hold_scroll_key_down &&
            (cfg->scrollMode == SHENG_SCROLL_HOLD_BUTTON ||
             cfg->scrollMode == SHENG_SCROLL_SMART_GLOBAL ||
             sheng_pen_config_has_hold_scroll_button(cfg))) {
            eng->state = SHENG_SCROLL_STATE_SCROLLING;
            eng->holdHoverMode = 1u;
            eng->downX = x;
            eng->downY = y;
            eng->lastX = x;
            eng->lastY = y;
            eng->scrollStartMs = now_ms;
            eng->lastMoveMs = now_ms;
            eng->accumX = 0.0;
            eng->accumY = 0.0;
            sheng_pen_scroll_vel_reset(eng);
        }
        if (out) *out = res;
        return;
    }

    if (eng->state == SHENG_SCROLL_STATE_INERTIA) {
        if (!is_dragged && hold_scroll_key_down) {
            res.stopInertiaTimer = 1u;
            if (eng->momentumPhaseOpen) {
                eng->momentumPhaseOpen = 0u;
                res.emitScroll = 1u;
                res.scrollDx = 0;
                res.scrollDy = 0;
                res.scrollPhase = SHENG_SCROLL_PHASE_NONE;
                res.momentumPhase = SHENG_MOMENTUM_END;
            }
            eng->state = SHENG_SCROLL_STATE_SCROLLING;
            eng->holdHoverMode = 1u;
            eng->downX = x;
            eng->downY = y;
            eng->lastX = x;
            eng->lastY = y;
            eng->scrollStartMs = now_ms;
            eng->lastMoveMs = now_ms;
            eng->accumX = 0.0;
            eng->accumY = 0.0;
            sheng_pen_scroll_vel_reset(eng);
        }
        if (out) *out = res;
        return;
    }

    if (eng->state == SHENG_SCROLL_STATE_PENDING) {
        if (!is_dragged && !eng->holdHoverMode) {
            // Missed LeftMouseUp: left button is no longer down -> self-heal cleanly to IDLE.
            eng->state = SHENG_SCROLL_STATE_IDLE;
            eng->accumX = 0.0;
            eng->accumY = 0.0;
            sheng_pen_scroll_vel_reset(eng);
            if (out) *out = res;
            return;
        }
        res.consumeEvent = is_dragged ? 1u : 0u;
        const double total_dx = x - eng->downX;
        const double total_dy = y - eng->downY;
        const double dist = hypot(total_dx, total_dy);
        const double thresh = (eng->activeDragThresholdPx >= SHENG_PEN_DRAG_THRESHOLD_MIN)
            ? eng->activeDragThresholdPx
            : sheng_pen_clamp_d(cfg->dragThresholdPx,
                                SHENG_PEN_DRAG_THRESHOLD_MIN,
                                SHENG_PEN_DRAG_THRESHOLD_MAX);
        if (dist < thresh) {
            if (out) *out = res;
            return;
        }
        // Crossed threshold -> enter active scrolling and emit initial BEGAN displacement.
        eng->state = SHENG_SCROLL_STATE_SCROLLING;
        const double sdx = total_dx * sens * sign;
        const double sdy = total_dy * sens * sign;
        eng->accumX += sdx;
        eng->accumY += sdy;
        sheng_pen_scroll_vel_reset(eng);
        sheng_pen_scroll_vel_push(eng, now_ms, sdx, sdy);
        eng->lastX = x;
        eng->lastY = y;
        eng->lastMoveMs = now_ms;
        sheng_pen_scroll_extract_drag_pixels(eng, &res);
        if (out) *out = res;
        return;
    }

    // SHENG_SCROLL_STATE_SCROLLING
    if (!is_dragged && !eng->holdHoverMode) {
        // Missed LeftMouseUp or interleaved plain MouseMoved -> self-heal cleanly to IDLE
        // and close any open scroll phase with CANCELLED (0,0) without scrolling on hover.
        eng->state = SHENG_SCROLL_STATE_IDLE;
        eng->lastScrollEndMs = now_ms;
        eng->accumX = 0.0;
        eng->accumY = 0.0;
        sheng_pen_scroll_vel_reset(eng);
        if (eng->scrollPhaseOpen) {
            eng->scrollPhaseOpen = 0u;
            res.emitScroll = 1u;
            res.scrollDx = 0;
            res.scrollDy = 0;
            res.scrollPhase = SHENG_SCROLL_PHASE_CANCELLED;
            res.momentumPhase = SHENG_MOMENTUM_NONE;
        }
        if (out) *out = res;
        return;
    }
    if (eng->holdHoverMode && !hold_scroll_key_down) {
        sheng_pen_scroll_enter_inertia_or_idle(eng, cfg, now_ms, &res);
        if (out) *out = res;
        return;
    }

    res.consumeEvent = is_dragged ? 1u : 0u;
    const double dx = x - eng->lastX;
    const double dy = y - eng->lastY;
    const double sdx = dx * sens * sign;
    const double sdy = dy * sens * sign;

    eng->accumX += sdx;
    eng->accumY += sdy;
    sheng_pen_scroll_vel_push(eng, now_ms, sdx, sdy);

    eng->lastX = x;
    eng->lastY = y;
    eng->lastMoveMs = now_ms;
    sheng_pen_scroll_extract_drag_pixels(eng, &res);
    if (out) *out = res;
}

static inline void sheng_pen_scroll_on_up(ShengPenScrollEngine *eng,
                                          const ShengPenUserConfig *cfg,
                                          uint64_t now_ms,
                                          ShengPenScrollOutput *out) {
    ShengPenScrollOutput res;
    memset(&res, 0, sizeof(res));
    if (!eng || !cfg) {
        if (out) *out = res;
        return;
    }

    if (eng->state == SHENG_SCROLL_STATE_PENDING) {
        // Released before activeDragThresholdPx -> synthesize crisp click at original point!
        res.consumeEvent = 1u;
        res.emitClick = 1u;
        res.clickX = eng->downX;
        res.clickY = eng->downY;
        eng->state = SHENG_SCROLL_STATE_IDLE;
        eng->accumX = 0.0;
        eng->accumY = 0.0;
        sheng_pen_scroll_vel_reset(eng);
    } else if (eng->state == SHENG_SCROLL_STATE_SCROLLING) {
        res.consumeEvent = eng->holdHoverMode ? 0u : 1u;
        sheng_pen_scroll_enter_inertia_or_idle(eng, cfg, now_ms, &res);
    }

    if (out) *out = res;
}

static inline void sheng_pen_scroll_on_hold_key_released(ShengPenScrollEngine *eng,
                                                         const ShengPenUserConfig *cfg,
                                                         uint64_t now_ms,
                                                         ShengPenScrollOutput *out) {
    ShengPenScrollOutput res;
    memset(&res, 0, sizeof(res));
    if (eng && cfg && eng->state == SHENG_SCROLL_STATE_SCROLLING && eng->holdHoverMode) {
        sheng_pen_scroll_enter_inertia_or_idle(eng, cfg, now_ms, &res);
    }
    if (out) *out = res;
}

static inline void sheng_pen_scroll_on_inertia_tick(ShengPenScrollEngine *eng,
                                                    uint64_t now_ms,
                                                    ShengPenScrollOutput *out) {
    ShengPenScrollOutput res;
    memset(&res, 0, sizeof(res));
    if (!eng || eng->state != SHENG_SCROLL_STATE_INERTIA) {
        res.stopInertiaTimer = 1u;
        if (out) *out = res;
        return;
    }

    const double dt_ms = (now_ms > eng->lastInertiaMs) ? (double)(now_ms - eng->lastInertiaMs) : 8.0;
    const double dt_sec = sheng_pen_clamp_d(dt_ms / 1000.0, 0.001, 0.05);
    eng->lastInertiaMs = now_ms;

    eng->accumX += eng->velX * dt_sec;
    eng->accumY += eng->velY * dt_sec;
    int32_t ix = 0, iy = 0;
    sheng_pen_scroll_extract_pixels_raw(eng, &ix, &iy);

    const double decay = exp(-SHENG_PEN_INERTIA_DECAY_RATE * dt_sec);
    eng->velX *= decay;
    eng->velY *= decay;

    const double speed = hypot(eng->velX, eng->velY);
    if (speed < SHENG_PEN_INERTIA_STOP_VEL) {
        eng->state = SHENG_SCROLL_STATE_IDLE;
        eng->accumX = 0.0;
        eng->accumY = 0.0;
        sheng_pen_scroll_vel_reset(eng);
        res.stopInertiaTimer = 1u;
        if (eng->momentumPhaseOpen) {
            eng->momentumPhaseOpen = 0u;
            res.emitScroll = 1u;
            res.scrollDx = 0;
            res.scrollDy = 0;
            res.scrollPhase = SHENG_SCROLL_PHASE_NONE;
            res.momentumPhase = SHENG_MOMENTUM_END;
        }
    } else if (ix != 0 || iy != 0) {
        res.emitScroll = 1u;
        res.scrollDx = ix;
        res.scrollDy = iy;
        res.scrollPhase = SHENG_SCROLL_PHASE_NONE;
        if (!eng->momentumPhaseOpen) {
            eng->momentumPhaseOpen = 1u;
            res.momentumPhase = SHENG_MOMENTUM_BEGIN;
        } else {
            res.momentumPhase = SHENG_MOMENTUM_CONTINUE;
        }
    }

    if (out) *out = res;
}

static inline void sheng_pen_scroll_trigger_smooth_page(ShengPenScrollEngine *eng,
                                                        const ShengPenUserConfig *cfg,
                                                        int page_down,
                                                        uint64_t now_ms,
                                                        ShengPenScrollOutput *out) {
    ShengPenScrollOutput res;
    memset(&res, 0, sizeof(res));
    if (!eng || !cfg) {
        if (out) *out = res;
        return;
    }

    if (eng->scrollPhaseOpen) {
        eng->scrollPhaseOpen = 0u;
        res.emitScroll = 1u;
        res.scrollDx = 0;
        res.scrollDy = 0;
        res.scrollPhase = SHENG_SCROLL_PHASE_CANCELLED;
        res.momentumPhase = SHENG_MOMENTUM_NONE;
    }

    const double sens = sheng_pen_clamp_d(
        cfg->scrollSensitivity, SHENG_PEN_SENSITIVITY_MIN, SHENG_PEN_SENSITIVITY_MAX);
    // Negative wheel1 scrolls viewport down (content moves up); positive scrolls up.
    const double dir = page_down ? -1.0 : 1.0;
    const uint8_t already_in_momentum = (eng->state == SHENG_SCROLL_STATE_INERTIA && eng->momentumPhaseOpen) ? 1u : 0u;
    eng->state = SHENG_SCROLL_STATE_INERTIA;
    eng->holdHoverMode = 0u;
    eng->velX = 0.0;
    eng->velY = sheng_pen_clamp_d(
        dir * SHENG_PEN_SMOOTH_PAGE_IMPULSE_VEL * (sens / SHENG_PEN_SENSITIVITY_DEFAULT),
        -SHENG_PEN_INERTIA_MAX_VEL,
        SHENG_PEN_INERTIA_MAX_VEL);
    eng->accumX = 0.0;
    eng->accumY = 0.0;
    eng->lastInertiaMs = now_ms;
    eng->momentumPhaseOpen = already_in_momentum;
    res.startInertiaTimer = 1u;
    if (out) *out = res;
}

// ============================================================================
// Pure-C Button-Triggered Smooth Continuous Scroll Glide (SCROLL_DOWN / UP)
// ============================================================================

static inline void sheng_pen_btn_glide_init(ShengPenButtonGlide *g) {
    if (!g) return;
    memset(g, 0, sizeof(*g));
}

static inline void sheng_pen_btn_glide_cancel(ShengPenButtonGlide *g,
                                              ShengPenButtonGlideOutput *out) {
    ShengPenButtonGlideOutput res;
    memset(&res, 0, sizeof(res));
    if (g) {
        if (g->active) {
            res.stopTimer = 1u;
        }
        if (g->phaseOpen) {
            g->phaseOpen = 0u;
            res.emitScroll = 1u;
            res.scrollDy = 0;
            res.scrollPhase = SHENG_SCROLL_PHASE_CANCELLED;
        }
        g->active = 0u;
        g->startMs = 0ull;
        g->durationMs = 0ull;
        g->targetDy = 0;
        g->emittedDy = 0;
    }
    if (out) *out = res;
}

// Start a smooth ease-out cubic continuous scroll glide (~360 pt over ~144 ms).
// scroll_down != 0 -> targetDy = -360 (moves viewport DOWN to reveal lower content).
// scroll_down == 0 -> targetDy = +360 (moves viewport UP to reveal higher content).
static inline void sheng_pen_btn_glide_start(ShengPenButtonGlide *g,
                                             int scroll_down,
                                             uint64_t now_ms,
                                             ShengPenButtonGlideOutput *out) {
    ShengPenButtonGlideOutput res;
    memset(&res, 0, sizeof(res));
    if (!g) {
        if (out) *out = res;
        return;
    }

    if (g->phaseOpen) {
        g->phaseOpen = 0u;
        res.emitCancelPrev = 1u;
        res.prevClosePhase = SHENG_SCROLL_PHASE_CANCELLED;
    }

    g->active = 1u;
    g->phaseOpen = 0u;
    g->startMs = now_ms;
    g->durationMs = SHENG_PEN_BTN_GLIDE_DURATION_MS;
    g->targetDy = scroll_down ? -(int32_t)SHENG_PEN_BTN_GLIDE_TOTAL_PT
                              :  (int32_t)SHENG_PEN_BTN_GLIDE_TOTAL_PT;
    g->emittedDy = 0;
    res.startTimer = 1u;

    if (out) *out = res;
}

static inline void sheng_pen_btn_glide_tick(ShengPenButtonGlide *g,
                                            uint64_t now_ms,
                                            ShengPenButtonGlideOutput *out) {
    ShengPenButtonGlideOutput res;
    memset(&res, 0, sizeof(res));
    if (!g || !g->active) {
        res.stopTimer = 1u;
        if (out) *out = res;
        return;
    }

    const uint64_t dur = (g->durationMs > 0ull) ? g->durationMs : SHENG_PEN_BTN_GLIDE_DURATION_MS;
    const uint64_t elapsed = (now_ms >= g->startMs) ? (now_ms - g->startMs) : 0ull;

    if (elapsed >= dur) {
        if (g->emittedDy != g->targetDy) {
            const int32_t rem = g->targetDy - g->emittedDy;
            g->emittedDy = g->targetDy;
            res.emitScroll = 1u;
            res.scrollDy = rem;
            if (!g->phaseOpen) {
                g->phaseOpen = 1u;
                res.scrollPhase = SHENG_SCROLL_PHASE_BEGAN;
            } else {
                res.scrollPhase = SHENG_SCROLL_PHASE_CHANGED;
            }
        } else {
            g->active = 0u;
            res.stopTimer = 1u;
            if (g->phaseOpen) {
                g->phaseOpen = 0u;
                res.emitScroll = 1u;
                res.scrollDy = 0;
                res.scrollPhase = SHENG_SCROLL_PHASE_ENDED;
            }
        }
        if (out) *out = res;
        return;
    }

    const double u = (double)elapsed / (double)dur;
    const double inv = 1.0 - u;
    const double eased = 1.0 - inv * inv * inv; // smooth ease-out cubic
    const int32_t desired = (int32_t)llround((double)g->targetDy * eased);
    const int32_t delta = desired - g->emittedDy;
    if (delta != 0) {
        g->emittedDy += delta;
        res.emitScroll = 1u;
        res.scrollDy = delta;
        if (!g->phaseOpen) {
            g->phaseOpen = 1u;
            res.scrollPhase = SHENG_SCROLL_PHASE_BEGAN;
        } else {
            res.scrollPhase = SHENG_SCROLL_PHASE_CHANGED;
        }
    }

    if (out) *out = res;
}

// ============================================================================
// Focus Key Short-vs-Long Press State Machine (450 ms threshold)
// ============================================================================

static inline void sheng_pen_focus_press_init(ShengPenFocusPress *fp) {
    if (!fp) return;
    memset(fp, 0, sizeof(*fp));
}

static inline void sheng_pen_focus_press_on_down(ShengPenFocusPress *fp,
                                                 int is_auto_repeat,
                                                 uint64_t now_ms,
                                                 ShengPenFocusPressOutput *out) {
    ShengPenFocusPressOutput res;
    memset(&res, 0, sizeof(res));
    if (!fp || is_auto_repeat || fp->active) {
        if (out) *out = res;
        return;
    }
    fp->active = 1u;
    fp->longFired = 0u;
    fp->downMs = now_ms;
    fp->generation++;
    res.startTimer = 1u;
    res.timerGeneration = fp->generation;
    if (out) *out = res;
}

static inline void sheng_pen_focus_press_on_timer(ShengPenFocusPress *fp,
                                                  uint64_t generation,
                                                  ShengPenFocusPressOutput *out) {
    ShengPenFocusPressOutput res;
    memset(&res, 0, sizeof(res));
    if (fp && fp->active && !fp->longFired && fp->generation == generation) {
        fp->longFired = 1u;
        res.action = SHENG_FOCUS_ACT_SCREENSHOT;
    }
    if (out) *out = res;
}

static inline void sheng_pen_focus_press_on_up(ShengPenFocusPress *fp,
                                               uint64_t now_ms,
                                               ShengPenFocusPressOutput *out) {
    ShengPenFocusPressOutput res;
    memset(&res, 0, sizeof(res));
    if (!fp || !fp->active) {
        if (out) *out = res;
        return;
    }
    const uint8_t already_long = fp->longFired;
    const uint64_t held_ms = (now_ms >= fp->downMs) ? (now_ms - fp->downMs) : 0ull;
    fp->active = 0u;
    fp->longFired = 0u;
    fp->generation++;
    res.cancelTimer = 1u;
    if (!already_long) {
        res.action = (held_ms >= SHENG_PEN_LONG_PRESS_MS)
            ? SHENG_FOCUS_ACT_SCREENSHOT
            : SHENG_FOCUS_ACT_TOGGLE_MODE;
    }
    if (out) *out = res;
}

static inline void sheng_pen_focus_press_reset(ShengPenFocusPress *fp,
                                               ShengPenFocusPressOutput *out) {
    ShengPenFocusPressOutput res;
    memset(&res, 0, sizeof(res));
    if (fp) {
        if (fp->active) {
            res.cancelTimer = 1u;
        }
        fp->active = 0u;
        fp->longFired = 0u;
        fp->downMs = 0ull;
        fp->generation++;
    }
    if (out) *out = res;
}

// ============================================================================
// Live Kernel Feel Sysctl Allowlist & Range Validator (Zero Shell Injection)
// ============================================================================

static inline const char *sheng_pen_sysctl_canonical_name(ShengPenKernelSysctlId id) {
    switch (id) {
        case SHENG_SYSCTL_HOVER_MOVE: return "kern.unixnu_pen_hover_move";
        case SHENG_SYSCTL_LIFT_DROP:  return "kern.unixnu_pen_lift_drop";
        case SHENG_SYSCTL_TAP_SLOP:   return "kern.unixnu_pen_tap_slop";
        case SHENG_SYSCTL_PMAX:       return "kern.unixnu_pen_pmax";
        case SHENG_SYSCTL_NONE:
        default:                      return NULL;
    }
}

static inline int32_t sheng_pen_clamp_i32(int32_t v, int32_t lo, int32_t hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static inline ShengPenKernelSysctlId sheng_pen_sysctl_lookup(const char *key,
                                                             int32_t *out_min,
                                                             int32_t *out_max) {
    if (out_min) *out_min = 0;
    if (out_max) *out_max = 0;
    if (!key || !key[0]) return SHENG_SYSCTL_NONE;

    if (strcmp(key, "kern.unixnu_pen_hover_move") == 0) {
        if (out_min) *out_min = SHENG_PEN_SYSCTL_HOVER_MOVE_MIN;
        if (out_max) *out_max = SHENG_PEN_SYSCTL_HOVER_MOVE_MAX;
        return SHENG_SYSCTL_HOVER_MOVE;
    }
    if (strcmp(key, "kern.unixnu_pen_lift_drop") == 0) {
        if (out_min) *out_min = SHENG_PEN_SYSCTL_LIFT_DROP_MIN;
        if (out_max) *out_max = SHENG_PEN_SYSCTL_LIFT_DROP_MAX;
        return SHENG_SYSCTL_LIFT_DROP;
    }
    if (strcmp(key, "kern.unixnu_pen_tap_slop") == 0) {
        if (out_min) *out_min = SHENG_PEN_SYSCTL_TAP_SLOP_MIN;
        if (out_max) *out_max = SHENG_PEN_SYSCTL_TAP_SLOP_MAX;
        return SHENG_SYSCTL_TAP_SLOP;
    }
    if (strcmp(key, "kern.unixnu_pen_pmax") == 0) {
        if (out_min) *out_min = SHENG_PEN_SYSCTL_PMAX_MIN;
        if (out_max) *out_max = SHENG_PEN_SYSCTL_PMAX_MAX;
        return SHENG_SYSCTL_PMAX;
    }
    return SHENG_SYSCTL_NONE;
}

// Strictly validate a kernel sysctl key against the 4 allowlisted kern.unixnu_pen_*
// OIDs and validate/clamp the integer value to exact kernel bounds.
// Returns 1 if key is allowlisted AND value is within valid range, 0 otherwise.
// When out_clamped is provided, also writes the clamped integer for allowlisted keys.
static inline int sheng_pen_sysctl_validate(const char *key,
                                            int32_t raw_val,
                                            ShengPenKernelSysctlId *out_id,
                                            int32_t *out_clamped) {
    if (out_id) *out_id = SHENG_SYSCTL_NONE;
    if (out_clamped) *out_clamped = 0;

    int32_t lo = 0, hi = 0;
    ShengPenKernelSysctlId id = sheng_pen_sysctl_lookup(key, &lo, &hi);
    if (id == SHENG_SYSCTL_NONE) return 0;

    if (out_id) *out_id = id;
    if (out_clamped) *out_clamped = sheng_pen_clamp_i32(raw_val, lo, hi);
    return (raw_val >= lo && raw_val <= hi) ? 1 : 0;
}

// Format a strictly validated "<canonical_oid>=<int>" argument for `sysctl -w`.
// Uses only the compile-time canonical OID string (never copies caller input),
// guaranteeing zero shell/AppleScript metacharacters. Returns 1 on success.
static inline int sheng_pen_sysctl_format_assignment(const char *key,
                                                     int32_t raw_val,
                                                     char *out_buf,
                                                     size_t out_cap) {
    if (!out_buf || out_cap == 0u) return 0;
    out_buf[0] = '\0';

    ShengPenKernelSysctlId id = SHENG_SYSCTL_NONE;
    int32_t clamped = 0;
    if (!sheng_pen_sysctl_validate(key, raw_val, &id, &clamped)) {
        return 0;
    }
    const char *canonical = sheng_pen_sysctl_canonical_name(id);
    if (!canonical) return 0;

    int n = snprintf(out_buf, out_cap, "%s=%d", canonical, (int)clamped);
    if (n <= 0 || (size_t)n >= out_cap) {
        out_buf[0] = '\0';
        return 0;
    }
    return 1;
}

// Map live kern.unixnu_pen_pmax value to pressure sensitivity PopUp index:
//   0 = Soft (3000), 1 = Standard (4095), 2 = Firm (6000)
static inline int sheng_pen_sysctl_pmax_to_preset_index(int32_t pmax) {
    if (pmax <= 3547) return 0;
    if (pmax <= 5047) return 1;
    return 2;
}

static inline int32_t sheng_pen_sysctl_preset_index_to_pmax(int index) {
    if (index <= 0) return SHENG_PEN_SYSCTL_PMAX_SOFT;
    if (index == 1) return SHENG_PEN_SYSCTL_PMAX_STD;
    return SHENG_PEN_SYSCTL_PMAX_FIRM;
}

#ifdef __cplusplus
}
#endif

#endif // SHENG_PEN_SETTINGS_CORE_H
