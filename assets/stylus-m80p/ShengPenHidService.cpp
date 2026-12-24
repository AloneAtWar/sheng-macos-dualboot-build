// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure-kernel macOS IOHIDEventService for Xiaomi Focus Stylus 1st-Gen (M80p).
// Modeled after ShengAlsHidService.cpp and PAC-verified against
// scripts/hid-event-service-26C5035r.json so hidd/WindowServer consume Stylus
// IOHIDEvents directly with ZERO AppleUserHIDEventDriver DEXT in the stack:
//   - Eliminates forced DigitizerTipThreshold = 75% (which blocked clicks)
//   - Eliminates forced collectionDispatch pressure stripping
//   - Avoids Apple's shipping 26C5035r IOHIDEvent::digitizerEventWithTiltOrientation
//     bug (which overwrites tilt.y with tilt.x) by setting TiltX and TiltY
//     independently via direct non-virtual IOHIDEvent::setFixedValue bindings.
#include <IOKit/hid/IOHIDEventService.h>
#include <IOKit/hid/IOHIDEvent.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <mach/mach_time.h>
#include <string.h>
#include "ShengPenHidCore.h"
#include "ShengPenHidService.h"

// Direct non-virtual bindings into com.apple.iokit.IOHIDFamily (26C5035r) so
// mutating IOHIDEvent never depends on IOHIDEvent's C++ vtable slot order/PAC.
extern "C" {
void sheng_iohid_event_set_int(IOHIDEvent *ev, uint32_t field, int32_t value, uint32_t options)
    __asm__("__ZN10IOHIDEvent15setIntegerValueEjij");
void sheng_iohid_event_set_fixed(IOHIDEvent *ev, uint32_t field, int32_t value, uint32_t options)
    __asm__("__ZN10IOHIDEvent13setFixedValueEjij");
void sheng_iohid_event_append_child(IOHIDEvent *parent, IOHIDEvent *child)
    __asm__("__ZN10IOHIDEvent11appendChildEPS_");
}

class ShengPenHidService;
static ShengPenHidService *volatile gPenHidService = nullptr;
static volatile uint32_t gPenHidEventCount = 0u;

struct ShengPenSample {
    int x;
    int y;
    unsigned pressure;
    unsigned flags;
    int tx;
    int ty;
};

class ShengPenHidService : public IOHIDEventService {
    OSDeclareDefaultStructors(ShengPenHidService)

    IOWorkLoop *workLoop = nullptr;
    OSString *transportStr = nullptr;
    OSString *manufacturerStr = nullptr;
    OSString *productStr = nullptr;

    unsigned penMode = 4u;      // 4 = flat stylus IOHIDEvent, 5 = collection parent + stylus child
    unsigned pressureMax = 4095u;
    unsigned tiltScale = SHENG_PEN_TILT_SCALE_NORM;

    bool prevInRange = false;
    bool prevTouch = false;
    int32_t prevX = -1;
    int32_t prevY = -1;
    uint32_t prevButtons = 0u;
    int32_t prevPressure = -1;
    int32_t prevTiltX = 0;
    int32_t prevTiltY = 0;

    void publishDisplayIdentity() {
        uint64_t seed = 0;
        if (IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane)) {
            OSData *id = OSDynamicCast(OSData, chosen->getProperty("unique-chip-id"));
            if (id && id->getLength() >= sizeof(seed)) {
                memcpy(&seed, id->getBytesNoCopy(), sizeof(seed));
            }
            chosen->release();
        }
        char uuid[37];
        sheng_pen_format_container_uuid(seed, uuid);
        setProperty("kUSBContainerID", uuid);
        setProperty("displayUUID", uuid);
    }

    void publishUsagePairs() {
        OSArray *pairs = OSArray::withCapacity(1);
        OSDictionary *pair = OSDictionary::withCapacity(2);
        OSNumber *page = OSNumber::withNumber(0x0dULL, 32);
        OSNumber *usage = OSNumber::withNumber(0x02ULL, 32);
        if (pairs && pair && page && usage) {
            pair->setObject("DeviceUsagePage", page);
            pair->setObject("DeviceUsage", usage);
            pairs->setObject(pair);
            setProperty("DeviceUsagePairs", pairs);
        }
        OSSafeReleaseNULL(usage);
        OSSafeReleaseNULL(page);
        OSSafeReleaseNULL(pair);
        OSSafeReleaseNULL(pairs);
    }

    void publishSurfaceAndThresholds() {
        OSDictionary *dims = OSDictionary::withCapacity(2);
        OSNumber *w = OSNumber::withNumber((unsigned long long)SHENG_PEN_WIDTH_MM_FIXED, 32);
        OSNumber *h = OSNumber::withNumber((unsigned long long)SHENG_PEN_HEIGHT_MM_FIXED, 32);
        if (dims && w && h) {
            dims->setObject("Width", w);
            dims->setObject("Height", h);
            setProperty("SurfaceDimensions", dims);
        }
        OSSafeReleaseNULL(h);
        OSSafeReleaseNULL(w);
        OSSafeReleaseNULL(dims);

        setProperty("DigitizerTipThreshold", 0ULL, 32);
        setProperty("DigitizerCollectionDispatch", penMode == 5u);

        OSDictionary *svcProps = OSDictionary::withCapacity(2);
        OSNumber *thr = OSNumber::withNumber(0ULL, 32);
        if (svcProps && thr) {
            svcProps->setObject("DigitizerTipThreshold", thr);
            setProperty("HIDEventServiceProperties", svcProps);
        }
        OSSafeReleaseNULL(thr);
        OSSafeReleaseNULL(svcProps);
    }

    IOHIDEvent *buildStylusEvent(uint64_t ts, uint32_t transducerId, uint32_t type,
                                 bool inRange, bool touch, uint32_t buttons,
                                 IOFixed fx, IOFixed fy, IOFixed fpressure,
                                 IOFixed ftiltX, IOFixed ftiltY,
                                 uint32_t eventMask, bool isCollection) {
        const IOOptionBits opts = SHENG_HID_TRANSDUCER_OPT_DISPLAY_INT |
            (inRange ? SHENG_HID_TRANSDUCER_OPT_RANGE : 0u) |
            (touch ? SHENG_HID_TRANSDUCER_OPT_TOUCH : 0u);
        IOHIDEvent *ev = IOHIDEvent::digitizerEvent(
            ts, transducerId, type, inRange, buttons,
            fx, fy, 0, fpressure, 0, 0, opts);
        if (!ev) return nullptr;
        sheng_iohid_event_set_int(ev, SHENG_HID_FIELD_DIG_RANGE, inRange ? 1 : 0, 0u);
        sheng_iohid_event_set_int(ev, SHENG_HID_FIELD_DIG_TOUCH, touch ? 1 : 0, 0u);
        sheng_iohid_event_set_int(ev, SHENG_HID_FIELD_DIG_EVENT_MASK, (int32_t)eventMask, 0u);
        sheng_iohid_event_set_int(ev, SHENG_HID_FIELD_DIG_BUTTON_MASK, (int32_t)buttons, 0u);
        sheng_iohid_event_set_fixed(ev, SHENG_HID_FIELD_DIG_PRESSURE, fpressure, 0u);
        if (isCollection) {
            sheng_iohid_event_set_int(ev, SHENG_HID_FIELD_DIG_COLLECTION, 1, 0u);
        }
        // Always set TiltX and TiltY independently (26C5035r orientationType is
        // already 0 = Tilt for Stylus; avoids Apple's digitizerEventWithTiltOrientation bug).
        sheng_iohid_event_set_fixed(ev, SHENG_HID_FIELD_DIG_TILT_X, ftiltX, 0u);
        sheng_iohid_event_set_fixed(ev, SHENG_HID_FIELD_DIG_TILT_Y, ftiltY, 0u);
        return ev;
    }

    static IOReturn reportAction(OSObject *owner, void *arg0, void *, void *, void *) {
        ShengPenHidService *self = OSDynamicCast(ShengPenHidService, owner);
        const auto *s = static_cast<const ShengPenSample *>(arg0);
        if (!self || !s) return kIOReturnBadArgument;
        return self->dispatchSample(*s);
    }

    IOReturn dispatchSample(const ShengPenSample &s) {
        const bool inRange = (s.flags & 1u) != 0u;
        const bool touch = inRange && ((s.flags & 2u) != 0u) && s.pressure > 0u;
        const uint32_t buttons = inRange ? sheng_pen_hid_button_mask(s.flags, touch ? 1 : 0) : 0u;
        const IOFixed fx = sheng_pen_scale_axis_fixed(s.x, SHENG_PEN_RAW_X_MAX);
        const IOFixed fy = sheng_pen_scale_axis_fixed(s.y, SHENG_PEN_RAW_Y_MAX);
        const IOFixed fp = touch ? sheng_pen_scale_pressure_fixed(s.pressure, pressureMax) : 0;
        const IOFixed ftx = inRange ? sheng_pen_scale_tilt_fixed(s.tx, tiltScale) : 0;
        const IOFixed fty = inRange ? sheng_pen_scale_tilt_fixed(s.ty, tiltScale) : 0;

        if (!inRange && !prevInRange) {
            return kIOReturnSuccess;
        }

        const bool posChanged = (fx != prevX || fy != prevY);
        const bool attrChanged = (buttons != prevButtons || fp != prevPressure ||
                                  ftx != prevTiltX || fty != prevTiltY);
        uint32_t eventMask = sheng_pen_hid_event_mask(
            inRange ? 1 : 0, prevInRange ? 1 : 0,
            touch ? 1 : 0, prevTouch ? 1 : 0,
            posChanged ? 1 : 0, attrChanged ? 1 : 0);
        if (!eventMask && inRange) {
            eventMask = SHENG_HID_DIG_EVENT_POSITION;
        }

        const uint64_t ts = mach_absolute_time();
        IOHIDEvent *root = nullptr;
        if (penMode == 5u) {
            root = buildStylusEvent(ts, 0u, SHENG_HID_TRANSDUCER_TYPE_STYLUS,
                                    inRange, touch, buttons, fx, fy, fp, ftx, fty,
                                    eventMask, true);
            if (root) {
                IOHIDEvent *child = buildStylusEvent(ts, 1u, SHENG_HID_TRANSDUCER_TYPE_STYLUS,
                                                     inRange, touch, buttons, fx, fy, fp, ftx, fty,
                                                     eventMask, false);
                if (child) {
                    sheng_iohid_event_append_child(root, child);
                    child->release();
                }
            }
        } else {
            root = buildStylusEvent(ts, 1u, SHENG_HID_TRANSDUCER_TYPE_STYLUS,
                                    inRange, touch, buttons, fx, fy, fp, ftx, fty,
                                    eventMask, false);
        }

        if (!root) return kIOReturnNoMemory;
        dispatchEvent(root, 0u);
        root->release();

        prevInRange = inRange;
        prevTouch = touch;
        prevX = fx;
        prevY = fy;
        prevButtons = buttons;
        prevPressure = fp;
        prevTiltX = ftx;
        prevTiltY = fty;
        __atomic_add_fetch(&gPenHidEventCount, 1u, __ATOMIC_RELAXED);
        return kIOReturnSuccess;
    }

public:
    void configure(unsigned mode, unsigned pmax, unsigned tscale) {
        penMode = (mode == 5u) ? 5u : 4u;
        pressureMax = (pmax >= 256u && pmax <= 65535u) ? pmax : 4095u;
        tiltScale = (tscale <= SHENG_PEN_TILT_SCALE_S16) ? tscale : SHENG_PEN_TILT_SCALE_NORM;
    }

    IOWorkLoop *getWorkLoop() const override {
        return workLoop;
    }

    bool handleStart(IOService *provider) override {
        if (!IOHIDEventService::handleStart(provider)) return false;

        workLoop = IOWorkLoop::workLoop();
        transportStr = OSString::withCString("SPI");
        manufacturerStr = OSString::withCString("Xiaomi");
        productStr = OSString::withCString("Sheng Focus Pen Service");
        if (!workLoop || !transportStr || !manufacturerStr || !productStr) return false;

        setProperty("Built-In", true);
        setProperty("DisplayIntegrated", true);
        setProperty("HIDServiceSupport", true);
        setProperty("HIDDefaultBehavior", true);
        setProperty("PrimaryUsagePage", 0x0dULL, 32);
        setProperty("PrimaryUsage", 0x02ULL, 32);
        publishUsagePairs();
        publishDisplayIdentity();
        publishSurfaceAndThresholds();

        __atomic_store_n(&gPenHidService, this, __ATOMIC_RELEASE);
        IOLog("[sheng-pen-svc] started mode=%u pmax=%u tiltScale=%u\n",
              penMode, pressureMax, tiltScale);
        return true;
    }

    void handleStop(IOService *provider) override {
        ShengPenHidService *expected = this;
        (void)__atomic_compare_exchange_n(&gPenHidService, &expected, nullptr, false,
                                          __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
        IOHIDEventService::handleStop(provider);
    }

    void free() override {
        ShengPenHidService *expected = this;
        (void)__atomic_compare_exchange_n(&gPenHidService, &expected, nullptr, false,
                                          __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
        OSSafeReleaseNULL(transportStr);
        OSSafeReleaseNULL(manufacturerStr);
        OSSafeReleaseNULL(productStr);
        OSSafeReleaseNULL(workLoop);
        IOHIDEventService::free();
    }

    OSString *getTransport() override { return transportStr; }
    OSString *getManufacturer() override { return manufacturerStr; }
    OSString *getProduct() override { return productStr; }
    UInt32 getLocationID() override { return 6u; }
    UInt32 getVendorID() override { return 0x0022u; }
    UInt32 getProductID() override { return 0x4d80u; }
    UInt32 getPrimaryUsagePage() override { return 0x0du; }
    UInt32 getPrimaryUsage() override { return 0x02u; }

    bool submitSample(const ShengPenSample &sample) {
        if (!workLoop) return false;
        ShengPenSample copy = sample;
        return workLoop->runAction(&ShengPenHidService::reportAction, this, &copy) == kIOReturnSuccess;
    }
};

OSDefineMetaClassAndStructors(ShengPenHidService, IOHIDEventService)

extern "C" IOService *sheng_pen_hid_allocate(unsigned mode, unsigned pmax, unsigned tilt_scale) {
    ShengPenHidService *svc = new ShengPenHidService;
    if (svc) svc->configure(mode, pmax, tilt_scale);
    return svc;
}

extern "C" int sheng_pen_hid_active(void) {
    return __atomic_load_n(&gPenHidService, __ATOMIC_ACQUIRE) != nullptr ? 1 : 0;
}

extern "C" uint32_t sheng_pen_hid_event_count(void) {
    return __atomic_load_n(&gPenHidEventCount, __ATOMIC_RELAXED);
}

extern "C" int sheng_pen_hid_report(int x, int y, unsigned pressure, unsigned flags, int tx, int ty) {
    ShengPenHidService *svc = __atomic_load_n(&gPenHidService, __ATOMIC_ACQUIRE);
    if (!svc) return 0;
    ShengPenSample sample = { x, y, pressure, flags, tx, ty };
    return svc->submitSample(sample) ? 1 : 0;
}
