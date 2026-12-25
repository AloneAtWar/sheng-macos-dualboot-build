// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure C/C++ button remapping, Focus Pen HID key correlation, AXRole/Bundle
// smart scroll bypass classifier, and tap-vs-drag + inertia scroll engine for
// ShengPenDock.app (Xiaomi Focus Pen 1st-Gen M80p on UniXNU-sheng macOS 27.3).
// Zero macOS framework dependencies; exhaustively host-tested under ASan/UBSan.
#ifndef SHENG_PEN_SETTINGS_CORE_H
#define SHENG_PEN_SETTINGS_CORE_H

#include <math.h>
#include <stddef.h>
#include <stdint.h>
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
#define SHENG_PEN_DRAG_THRESHOLD_MAX        15.0
#define SHENG_PEN_DRAG_THRESHOLD_DEFAULT    6.0

#define SHENG_PEN_INERTIA_DECAY_RATE        5.5     // 1/s exponential friction
#define SHENG_PEN_INERTIA_MIN_START_VEL     80.0    // px/s minimum lift velocity to glide
#define SHENG_PEN_INERTIA_STOP_VEL          15.0    // px/s velocity cutoff
#define SHENG_PEN_INERTIA_MAX_VEL           4500.0  // px/s velocity clamp
#define SHENG_PEN_STALE_MOVE_PAUSE_MS       120ull  // pause before lift suppresses fling
#define SHENG_PEN_SMOOTH_PAGE_IMPULSE_VEL   2200.0  // ~400 px smooth half-page glide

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
    SHENG_BTN_ACTION_COUNT     = 12
} ShengPenButtonAction;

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
    ShengPenScrollState state;
    uint8_t             holdHoverMode;
    double              downX;
    double              downY;
    double              lastX;
    double              lastY;
    uint64_t            lastMoveMs;
    uint64_t            lastInertiaMs;
    double              velX;
    double              velY;
    double              accumX;
    double              accumY;
} ShengPenScrollEngine;

typedef struct {
    uint8_t consumeEvent;
    uint8_t emitClick;
    double  clickX;
    double  clickY;
    uint8_t emitScroll;
    int32_t scrollDx;
    int32_t scrollDy;
    uint8_t startInertiaTimer;
    uint8_t stopInertiaTimer;
} ShengPenScrollOutput;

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

static inline void sheng_pen_config_apply_preset(ShengPenUserConfig *cfg, ShengPenPreset preset) {
    if (!cfg) return;
    if (preset == SHENG_PRESET_TABLET_BROWSE) {
        cfg->scrollMode = SHENG_SCROLL_SMART_GLOBAL;
        cfg->naturalScroll = 1u;
        cfg->inertiaEnabled = 1u;
        cfg->scrollSensitivity = SHENG_PEN_SENSITIVITY_DEFAULT;
        cfg->dragThresholdPx = SHENG_PEN_DRAG_THRESHOLD_DEFAULT;
        cfg->lowerKeyAction = SHENG_BTN_RIGHT_CLICK;
        cfg->upperKeyAction = SHENG_BTN_BROWSER_BACK;
        cfg->focusKeyAction = SHENG_BTN_SCREENSHOT;
    } else if (preset == SHENG_PRESET_CREATIVE) {
        cfg->scrollMode = SHENG_SCROLL_HOLD_BUTTON;
        cfg->naturalScroll = 1u;
        cfg->inertiaEnabled = 1u;
        cfg->scrollSensitivity = SHENG_PEN_SENSITIVITY_DEFAULT;
        cfg->dragThresholdPx = SHENG_PEN_DRAG_THRESHOLD_DEFAULT;
        cfg->lowerKeyAction = SHENG_BTN_HOLD_SCROLL;
        cfg->upperKeyAction = SHENG_BTN_UNDO;
        cfg->focusKeyAction = SHENG_BTN_REDO;
    } else {
        cfg->scrollMode = SHENG_SCROLL_OFF;
        cfg->naturalScroll = 1u;
        cfg->inertiaEnabled = 1u;
        cfg->scrollSensitivity = SHENG_PEN_SENSITIVITY_DEFAULT;
        cfg->dragThresholdPx = SHENG_PEN_DRAG_THRESHOLD_DEFAULT;
        cfg->lowerKeyAction = SHENG_BTN_NATIVE;
        cfg->upperKeyAction = SHENG_BTN_NATIVE;
        cfg->focusKeyAction = SHENG_BTN_NATIVE;
    }
    sheng_pen_config_sanitize(cfg);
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
// Pure Tap-vs-Drag & Smooth Inertia Scroll State Machine
// ============================================================================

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
    }
    if (out) *out = res;
}

static inline void sheng_pen_scroll_extract_pixels(ShengPenScrollEngine *eng,
                                                   ShengPenScrollOutput *out) {
    int32_t ix = (int32_t)trunc(eng->accumX);
    int32_t iy = (int32_t)trunc(eng->accumY);
    eng->accumX -= (double)ix;
    eng->accumY -= (double)iy;
    if (ix != 0 || iy != 0) {
        out->emitScroll = 1u;
        out->scrollDx = ix;
        out->scrollDy = iy;
    }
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
    }
    eng->velX = 0.0;
    eng->velY = 0.0;
    eng->accumX = 0.0;
    eng->accumY = 0.0;
    eng->holdHoverMode = 0u;

    if (decision == SHENG_DRAG_PASSTHROUGH) {
        eng->state = SHENG_SCROLL_STATE_IDLE;
        res.consumeEvent = 0u;
    } else if (decision == SHENG_DRAG_HOLD_SCROLL) {
        eng->state = SHENG_SCROLL_STATE_SCROLLING;
        eng->downX = x;
        eng->downY = y;
        eng->lastX = x;
        eng->lastY = y;
        eng->lastMoveMs = now_ms;
        res.consumeEvent = 1u;
    } else {
        eng->state = SHENG_SCROLL_STATE_PENDING;
        eng->downX = x;
        eng->downY = y;
        eng->lastX = x;
        eng->lastY = y;
        eng->lastMoveMs = now_ms;
        res.consumeEvent = 1u;
    }

    if (out) *out = res;
}

static inline void sheng_pen_scroll_enter_inertia_or_idle(ShengPenScrollEngine *eng,
                                                          const ShengPenUserConfig *cfg,
                                                          uint64_t now_ms,
                                                          ShengPenScrollOutput *res) {
    if (now_ms >= eng->lastMoveMs &&
        (now_ms - eng->lastMoveMs) > SHENG_PEN_STALE_MOVE_PAUSE_MS) {
        eng->velX = 0.0;
        eng->velY = 0.0;
    }
    const double speed = sqrt(eng->velX * eng->velX + eng->velY * eng->velY);
    if (cfg->inertiaEnabled && speed >= SHENG_PEN_INERTIA_MIN_START_VEL) {
        eng->state = SHENG_SCROLL_STATE_INERTIA;
        eng->lastInertiaMs = now_ms;
        eng->holdHoverMode = 0u;
        res->startInertiaTimer = 1u;
    } else {
        eng->state = SHENG_SCROLL_STATE_IDLE;
        eng->velX = 0.0;
        eng->velY = 0.0;
        eng->accumX = 0.0;
        eng->accumY = 0.0;
        eng->holdHoverMode = 0u;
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
            eng->lastMoveMs = now_ms;
            eng->velX = 0.0;
            eng->velY = 0.0;
            eng->accumX = 0.0;
            eng->accumY = 0.0;
        }
        if (out) *out = res;
        return;
    }

    if (eng->state == SHENG_SCROLL_STATE_INERTIA) {
        if (!is_dragged && hold_scroll_key_down) {
            res.stopInertiaTimer = 1u;
            eng->state = SHENG_SCROLL_STATE_SCROLLING;
            eng->holdHoverMode = 1u;
            eng->lastX = x;
            eng->lastY = y;
            eng->lastMoveMs = now_ms;
            eng->velX = 0.0;
            eng->velY = 0.0;
            eng->accumX = 0.0;
            eng->accumY = 0.0;
        }
        if (out) *out = res;
        return;
    }

    if (eng->state == SHENG_SCROLL_STATE_PENDING) {
        if (!is_dragged && !eng->holdHoverMode) {
            // Missed LeftMouseUp: left button is no longer down -> self-heal cleanly to IDLE.
            eng->state = SHENG_SCROLL_STATE_IDLE;
            eng->velX = 0.0;
            eng->velY = 0.0;
            eng->accumX = 0.0;
            eng->accumY = 0.0;
            if (out) *out = res;
            return;
        }
        res.consumeEvent = is_dragged ? 1u : 0u;
        const double total_dx = x - eng->downX;
        const double total_dy = y - eng->downY;
        const double dist = sqrt(total_dx * total_dx + total_dy * total_dy);
        const double thresh = sheng_pen_clamp_d(
            cfg->dragThresholdPx, SHENG_PEN_DRAG_THRESHOLD_MIN, SHENG_PEN_DRAG_THRESHOLD_MAX);
        if (dist < thresh) {
            if (out) *out = res;
            return;
        }
        // Crossed threshold -> enter active scrolling and emit initial displacement.
        eng->state = SHENG_SCROLL_STATE_SCROLLING;
        const double dt_ms = (now_ms > eng->lastMoveMs) ? (double)(now_ms - eng->lastMoveMs) : 8.0;
        const double dt_sec = sheng_pen_clamp_d(dt_ms / 1000.0, 0.002, 0.1);
        const double sdx = total_dx * sens * sign;
        const double sdy = total_dy * sens * sign;
        eng->accumX += sdx;
        eng->accumY += sdy;
        eng->velX = sheng_pen_clamp_d(sdx / dt_sec, -SHENG_PEN_INERTIA_MAX_VEL, SHENG_PEN_INERTIA_MAX_VEL);
        eng->velY = sheng_pen_clamp_d(sdy / dt_sec, -SHENG_PEN_INERTIA_MAX_VEL, SHENG_PEN_INERTIA_MAX_VEL);
        eng->lastX = x;
        eng->lastY = y;
        eng->lastMoveMs = now_ms;
        sheng_pen_scroll_extract_pixels(eng, &res);
        if (out) *out = res;
        return;
    }

    // SHENG_SCROLL_STATE_SCROLLING
    if (!is_dragged && !eng->holdHoverMode) {
        // Missed LeftMouseUp or interleaved plain MouseMoved -> self-heal cleanly to IDLE
        // without emitting any scroll deltas on mouse/trackpad hover.
        eng->state = SHENG_SCROLL_STATE_IDLE;
        eng->velX = 0.0;
        eng->velY = 0.0;
        eng->accumX = 0.0;
        eng->accumY = 0.0;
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
    const double dt_ms = (now_ms > eng->lastMoveMs) ? (double)(now_ms - eng->lastMoveMs) : 8.0;
    const double dt_sec = sheng_pen_clamp_d(dt_ms / 1000.0, 0.002, 0.1);
    const double sdx = dx * sens * sign;
    const double sdy = dy * sens * sign;

    eng->accumX += sdx;
    eng->accumY += sdy;

    const double inst_vx = sheng_pen_clamp_d(sdx / dt_sec, -SHENG_PEN_INERTIA_MAX_VEL, SHENG_PEN_INERTIA_MAX_VEL);
    const double inst_vy = sheng_pen_clamp_d(sdy / dt_sec, -SHENG_PEN_INERTIA_MAX_VEL, SHENG_PEN_INERTIA_MAX_VEL);
    eng->velX = 0.45 * inst_vx + 0.55 * eng->velX;
    eng->velY = 0.45 * inst_vy + 0.55 * eng->velY;

    eng->lastX = x;
    eng->lastY = y;
    eng->lastMoveMs = now_ms;
    sheng_pen_scroll_extract_pixels(eng, &res);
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
        // Released before dragThresholdPx -> synthesize crisp click at original point!
        res.consumeEvent = 1u;
        res.emitClick = 1u;
        res.clickX = eng->downX;
        res.clickY = eng->downY;
        eng->state = SHENG_SCROLL_STATE_IDLE;
        eng->velX = 0.0;
        eng->velY = 0.0;
        eng->accumX = 0.0;
        eng->accumY = 0.0;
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
    sheng_pen_scroll_extract_pixels(eng, &res);

    const double decay = exp(-SHENG_PEN_INERTIA_DECAY_RATE * dt_sec);
    eng->velX *= decay;
    eng->velY *= decay;

    const double speed = sqrt(eng->velX * eng->velX + eng->velY * eng->velY);
    if (speed < SHENG_PEN_INERTIA_STOP_VEL) {
        eng->state = SHENG_SCROLL_STATE_IDLE;
        eng->velX = 0.0;
        eng->velY = 0.0;
        eng->accumX = 0.0;
        eng->accumY = 0.0;
        res.stopInertiaTimer = 1u;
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

    const double sens = sheng_pen_clamp_d(
        cfg->scrollSensitivity, SHENG_PEN_SENSITIVITY_MIN, SHENG_PEN_SENSITIVITY_MAX);
    // Negative wheel1 scrolls viewport down (content moves up); positive scrolls up.
    const double dir = page_down ? -1.0 : 1.0;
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
    res.startInertiaTimer = 1u;
    if (out) *out = res;
}

#ifdef __cplusplus
}
#endif

#endif // SHENG_PEN_SETTINGS_CORE_H
