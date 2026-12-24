#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Apply opt-in Xiaomi Focus Stylus 1st-Gen (M80p) patches to UniXNU-sheng.

Design constraints:
- 100% upstreamable, zero dual-boot coupling, zero private blobs.
- Opt-in default-off (`touch-pen=0` leaves v1.0.0 behavior untouched).
- Strict license boundaries:
  * ShengNovatekTouch: Apache-2.0
  * UniXNU-sheng / ShengHidInput: BSD-2-Clause-Patent
"""
from __future__ import annotations

import argparse
from pathlib import Path
import shutil

REPO_ROOT = Path(__file__).resolve().parents[1]
ASSETS = REPO_ROOT / "assets/stylus-m80p"


def replace_once(path: Path, old: str, new: str, label: str) -> None:
    text = path.read_text(encoding="utf-8")
    if new in text:
        print(f"[SKIP] {path}: {label} already applied")
        return
    count = text.count(old)
    if count != 1:
        raise SystemExit(f"ERROR: {path}: expected exactly 1 match for {label}, found {count}")
    path.write_text(text.replace(old, new, 1), encoding="utf-8", newline="\n")
    print(f"[OK]   {path}: {label}")


def copy_asset(src: Path, dst: Path, label: str) -> None:
    if not src.is_file():
        raise SystemExit(f"ERROR: missing stylus asset {src}")
    dst.parent.mkdir(parents=True, exist_ok=True)
    if dst.is_file() and dst.read_bytes() == src.read_bytes():
        print(f"[SKIP] {dst}: {label} unchanged")
        return
    shutil.copyfile(src, dst)
    print(f"[OK]   {dst}: copied {label}")


def patch_novatek(device: Path) -> None:
    """Apache-2.0 updates to ShengNovatekTouch (NvtProtocol.h / NvtProtocol.c)."""
    nvt_h = device / "drivers/ShengNovatekTouch/NvtProtocol.h"
    nvt_c = device / "drivers/ShengNovatekTouch/NvtProtocol.c"

    replace_once(
        nvt_h,
        "int nvt_start_scanning(struct nvt_chip *c, struct nvt_fw_info *info);\n",
        "int nvt_set_pen_mode(struct nvt_chip *c, uint8_t model);\n"
        "int nvt_start_scanning_ex(struct nvt_chip *c, struct nvt_fw_info *info, int lock_finger_mode);\n"
        "int nvt_start_scanning(struct nvt_chip *c, struct nvt_fw_info *info);\n",
        "NvtProtocol.h declare nvt_set_pen_mode & nvt_start_scanning_ex",
    )
    replace_once(
        nvt_h,
        "#define NVT_DATA_TYPE_AUX 0x1d         // non-matrix 240 Hz auxiliary frame; not processed by finger-only THP\n",
        "#define NVT_DATA_TYPE_AUX 0x1d         // non-matrix 240 Hz auxiliary frame; not processed by finger-only THP\n"
        "#define NVT_DATA_TYPE_STYLUS NVT_DATA_TYPE_AUX\n",
        "NvtProtocol.h restore NVT_DATA_TYPE_STYLUS alias",
    )

    replace_once(
        nvt_c,
        "int nvt_start_scanning(struct nvt_chip *c, struct nvt_fw_info *info) {\n"
        "    int r=nvt_get_fw_info(c,info);                 // a bad info block is reported but does not stop the sequence\n"
        "    int info_err=r;\n"
        "    if (r==NVT_ERR_BUS) return r;\n"
        "    if ((r=nvt_set_custom_cmd(c,0x04,0x00))) return r;   // keep controller in finger THP matrix scan mode\n"
        "    if ((r=nvt_set_custom_cmd(c,0x19,0x00))) return r;   // idle baseline update\n"
        "    if ((r=nvt_set_doze_delay(c,120))) return r;\n"
        "    if ((r=nvt_set_custom_cmd(c,0x01,0x02))) return r;   // doze mode\n"
        "    return info_err;\n"
        "}\n",
        "int nvt_set_pen_mode(struct nvt_chip *c, uint8_t model) {\n"
        "    if (!c || !c->map) return NVT_ERR_PARAM;\n"
        "    const uint8_t cmd[2] = { 0x7bU, model };\n"
        "    const uint32_t addr = c->map->event_buf + NVT_EVENT_HOST_CMD;\n"
        "    for (int tries = 0; tries < 3; ++tries) {\n"
        "        int r = nvt_write(c, addr, cmd, sizeof(cmd));\n"
        "        if (r) return r;\n"
        "        delay(c, 11);\n"
        "        uint8_t st = 0xffU;\n"
        "        r = nvt_read(c, addr, &st, 1);\n"
        "        if (r) return r;\n"
        "        if (!st) return 0;\n"
        "    }\n"
        "    return NVT_ERR_TIMEOUT;\n"
        "}\n"
        "int nvt_start_scanning_ex(struct nvt_chip *c, struct nvt_fw_info *info, int lock_finger_mode) {\n"
        "    int r=nvt_get_fw_info(c,info);                 // a bad info block is reported but does not stop the sequence\n"
        "    int info_err=r;\n"
        "    if (r==NVT_ERR_BUS) return r;\n"
        "    if (lock_finger_mode && (r=nvt_set_custom_cmd(c,0x04,0x00))) return r;   // keep controller in finger THP matrix scan mode\n"
        "    if ((r=nvt_set_custom_cmd(c,0x19,0x00))) return r;   // idle baseline update\n"
        "    if ((r=nvt_set_doze_delay(c,120))) return r;\n"
        "    if ((r=nvt_set_custom_cmd(c,0x01,0x02))) return r;   // doze mode\n"
        "    return info_err;\n"
        "}\n"
        "int nvt_start_scanning(struct nvt_chip *c, struct nvt_fw_info *info) {\n"
        "    return nvt_start_scanning_ex(c, info, 1);\n"
        "}\n",
        "NvtProtocol.c implement nvt_set_pen_mode & nvt_start_scanning_ex",
    )


def patch_sheng_hid_input(device: Path) -> None:
    """BSD-2-Clause-Patent updates to ShengHidInput (NativeHidInput.cpp + PenBlePressure.h)."""
    copy_asset(
        ASSETS / "PenBlePressure.h",
        device / "drivers/ShengHidInput/PenBlePressure.h",
        "PenBlePressure.h",
    )

    hid_cpp = device / "drivers/ShengHidInput/NativeHidInput.cpp"

    replace_once(
        hid_cpp,
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "#include <IOKit/IODeviceTreeSupport.h>\n"
        "#include <IOKit/IONotifier.h>\n"
        "#include <libkern/c++/OSData.h>\n"
        "#endif\n",
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "#include <IOKit/IODeviceTreeSupport.h>\n"
        "#include <IOKit/IOLocks.h>\n"
        "#include <IOKit/IONotifier.h>\n"
        "#include <kern/clock.h>\n"
        "#include <libkern/c++/OSArray.h>\n"
        "#include <libkern/c++/OSData.h>\n"
        "#include \"PenBlePressure.h\"\n"
        "#if defined(NATIVE_HID_SOURCE_API) && NATIVE_HID_SOURCE_API\n"
        "#include <IOKit/hid/IOHIDElement.h>\n"
        "#endif\n"
        "#endif\n",
        "NativeHidInput.cpp includes for penBle & PenBlePressure.h",
    )

    pen_block = """#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
// Report 4: Digitizer / Pen / Stylus (10-byte report).
// Physical dimensions match the 12.4" 3:2 panel (262.1 mm x 174.7 mm in 0.1 mm units).
static const unsigned char penDescriptor[] = {
    0x05,0x0d,0x09,0x02,0xa1,0x01,0x85,0x04,
    0x09,0x20,0xa1,0x00,
    0x09,0x32,0x09,0x42,0x09,0x44,0x09,0x5a,
    0x15,0x00,0x25,0x01,0x75,0x01,0x95,0x04,0x81,0x02,
    0x75,0x04,0x95,0x01,0x81,0x03,
    0x05,0x01,0x09,0x30,0x55,0x0e,0x65,0x11,0x35,0x00,0x46,0x3d,0x0a,
    0x15,0x00,0x26,0xff,0x7f,0x75,0x10,0x95,0x01,0x81,0x02,
    0x09,0x31,0x46,0xd3,0x06,0x81,0x02,
    0x35,0x00,0x45,0x00,0x55,0x00,0x65,0x00,
    0x05,0x0d,0x09,0x30,0x15,0x00,0x26,0xff,0x1f,0x75,0x10,0x95,0x01,0x81,0x02,
    0x09,0x3d,0x09,0x3e,0x15,0xba,0x25,0x46,0x35,0xba,0x45,0x46,0x65,0x14,
    0x75,0x08,0x95,0x02,0x81,0x02,
    0xc0,0xc0
};
// Mode 3 companion absolute mouse for proven desktop click/drag fallback.
static const unsigned char penPointerDescriptor[] = {
    0x05,0x01,0x09,0x02,0xa1,0x01,0x09,0x01,0xa1,0x00,
    0x05,0x09,0x19,0x01,0x29,0x03,0x15,0x00,0x25,0x01,0x75,0x01,0x95,0x03,0x81,0x02,
    0x75,0x05,0x95,0x01,0x81,0x03,
    0x05,0x01,0x09,0x30,0x09,0x31,0x15,0x00,0x26,0xff,0x7f,0x75,0x10,0x95,0x02,0x81,0x02,
    0x09,0x38,0x15,0x81,0x25,0x7f,0x75,0x08,0x95,0x01,0x81,0x06,
    0xc0,0xc0
};
class NativeHidInput;
static NativeHidInput *penDevice;
static NativeHidInput *penPointerDevice;
struct PenPointerSample { unsigned x, y; bool range, contact; };

#if defined(NATIVE_HID_SOURCE_API) && NATIVE_HID_SOURCE_API
// Pure-kernel observer for Xiaomi Focus Pen (VID 0x0022 PID 0x4D80 / 0x4D81)
// BLE HID IOHIDUserDevice: workloop-serialized reads of Report 5 pressure and
// Report 2 physical keys (0x4E lower/PageDown, 0x4B upper/PageUp, 0x6E top/F19).
namespace penBle {
constexpr unsigned kMaxDevices = 4;
constexpr uint32_t kVendorId = SHENG_PEN_VID_XIAOMI_BT;
constexpr uint32_t kProductIdM80p = SHENG_PEN_PID_FOCUS_M80P;
constexpr uint32_t kProductIdP81c = SHENG_PEN_PID_FOCUS_PRO_P81C;
constexpr uint32_t kUsagePageKeyboard = 7u;
constexpr uint32_t kUsageSideLower = 0x4eu; // Page Down (near tip) -> Barrel Switch 0x44
constexpr uint32_t kUsageSideUpper = 0x4bu; // Page Up (middle)     -> Secondary Barrel 0x5A
constexpr uint32_t kUsageFocusKey  = 0x6eu; // F19 (top Focus key)  -> tracked/logged
constexpr uint64_t kPressureTimeoutNs = 500000000ull;

struct Slot {
    IOHIDDevice *device;
    IOHIDElement *report5;
    IOHIDElement *keyLower;
    IOHIDElement *keyUpper;
    IOHIDElement *keyFocus;
    uint32_t vid;
    uint32_t pid;
};

struct ReadState {
    IOHIDElement *report5;
    IOHIDElement *keyLower;
    IOHIDElement *keyUpper;
    IOHIDElement *keyFocus;
    uint32_t pid;
    bool hasPressure;
    uint32_t pressure;
    uint32_t rawPressure;
    uint32_t r5Len;
    uint64_t timestamp;
    uint32_t buttons;
};

static IOLock *gLock;
static IONotifier *gMatchNotifier;
static IONotifier *gTermNotifier;
static Slot gSlots[kMaxDevices];
static unsigned gSlotCount;
static uint64_t gTimeoutTicks;
static uint64_t gLastReportTs;
static uint32_t gPrevButtons;
static ShengPenBleDiag gDiag;

static IOHIDElement *asElement(OSObject *obj) {
    return obj && obj->metaCast("IOHIDElement") ? static_cast<IOHIDElement *>(obj) : nullptr;
}
static IOHIDDevice *asHidDevice(IOService *svc) {
    return svc && svc->metaCast("IOHIDDevice") ? static_cast<IOHIDDevice *>(svc) : nullptr;
}
static bool isFocusPenBle(IOHIDDevice *device, uint32_t *vidOut, uint32_t *pidOut) {
    if (!device) return false;
    OSObject *vidObj = device->copyProperty("VendorID");
    OSObject *pidObj = device->copyProperty("ProductID");
    OSObject *trObj  = device->copyProperty("Transport");
    OSNumber *vid = OSDynamicCast(OSNumber, vidObj);
    OSNumber *pid = OSDynamicCast(OSNumber, pidObj);
    OSString *tr  = OSDynamicCast(OSString, trObj);
    bool ok = false;
    uint32_t v = 0, p = 0;
    if (vid && pid && tr &&
        (tr->isEqualTo("Bluetooth") || tr->isEqualTo("Bluetooth Low Energy") ||
         tr->isEqualTo("BluetoothLowEnergy"))) {
        v = vid->unsigned32BitValue();
        p = pid->unsigned32BitValue();
        ok = (v == kVendorId && (p == kProductIdM80p || p == kProductIdP81c));
    }
    if (ok) {
        if (vidOut) *vidOut = v;
        if (pidOut) *pidOut = p;
    }
    OSSafeReleaseNULL(trObj);
    OSSafeReleaseNULL(pidObj);
    OSSafeReleaseNULL(vidObj);
    return ok;
}
static void findKeyboardKeys(OSArray *elements, unsigned depth,
                             IOHIDElement *&kLower, IOHIDElement *&kUpper, IOHIDElement *&kFocus) {
    if (!elements || depth > 8 || (kLower && kUpper && kFocus)) return;
    const unsigned count = elements->getCount();
    for (unsigned i = 0; i < count && !(kLower && kUpper && kFocus); ++i) {
        IOHIDElement *elem = asElement(elements->getObject(i));
        if (!elem) continue;
        if (elem->getUsagePage() == kUsagePageKeyboard) {
            const uint32_t u = elem->getUsage();
            if (u == kUsageSideLower && !kLower) { kLower = elem; kLower->retain(); }
            else if (u == kUsageSideUpper && !kUpper) { kUpper = elem; kUpper->retain(); }
            else if (u == kUsageFocusKey && !kFocus) { kFocus = elem; kFocus->retain(); }
        }
        if (OSArray *children = elem->getChildElements())
            findKeyboardKeys(children, depth + 1, kLower, kUpper, kFocus);
    }
}
static void releaseSlot(Slot &slot) {
    OSSafeReleaseNULL(slot.report5);
    OSSafeReleaseNULL(slot.keyLower);
    OSSafeReleaseNULL(slot.keyUpper);
    OSSafeReleaseNULL(slot.keyFocus);
    OSSafeReleaseNULL(slot.device);
    slot.vid = 0;
    slot.pid = 0;
}
static bool onMatched(void *, void *, IOService *service, IONotifier *) {
    IOHIDDevice *device = asHidDevice(service);
    uint32_t vid = 0, pid = 0;
    if (!isFocusPenBle(device, &vid, &pid)) return true;
    IOHIDElement *report5 = nullptr;
    IOHIDElement *kLower = nullptr, *kUpper = nullptr, *kFocus = nullptr;
    if (OSObject *raw = device->copyProperty(kIOHIDInputReportElementsKey)) {
        if (OSArray *arr = OSDynamicCast(OSArray, raw)) {
            for (unsigned i = 0; i < arr->getCount(); ++i) {
                IOHIDElement *elem = asElement(arr->getObject(i));
                if (elem && elem->getReportID() == 5u) {
                    report5 = elem;
                    report5->retain();
                    break;
                }
            }
        }
        raw->release();
    }
    if (OSObject *raw = device->copyProperty(kIOHIDElementKey)) {
        if (OSArray *arr = OSDynamicCast(OSArray, raw)) {
            findKeyboardKeys(arr, 0, kLower, kUpper, kFocus);
        }
        raw->release();
    }
    IOLog("[sheng-pen-ble] matched vid=0x%x pid=0x%x r5=%u keys=%u/%u/%u\\n",
          vid, pid, report5 ? 1u : 0u, kLower ? 1u : 0u, kUpper ? 1u : 0u, kFocus ? 1u : 0u);
    IOLockLock(gLock);
    ++gDiag.seen;
    gDiag.vid = vid;
    gDiag.pid = pid;
    if (report5 || kLower || kUpper || kFocus) {
        bool exists = false;
        for (unsigned i = 0; i < gSlotCount; ++i) {
            if (gSlots[i].device == device) { exists = true; break; }
        }
        if (!exists && gSlotCount < kMaxDevices) {
            device->retain();
            gSlots[gSlotCount++] = {device, report5, kLower, kUpper, kFocus, vid, pid};
            report5 = kLower = kUpper = kFocus = nullptr;
        }
        gDiag.attached = gSlotCount;
    }
    IOLockUnlock(gLock);
    OSSafeReleaseNULL(report5);
    OSSafeReleaseNULL(kLower);
    OSSafeReleaseNULL(kUpper);
    OSSafeReleaseNULL(kFocus);
    return true;
}
static bool onTerminated(void *, void *, IOService *service, IONotifier *) {
    IOHIDDevice *device = asHidDevice(service);
    if (!device || !gLock) return true;
    Slot removed = {};
    bool found = false;
    IOLockLock(gLock);
    for (unsigned i = 0; i < gSlotCount; ++i) {
        if (gSlots[i].device == device) {
            removed = gSlots[i];
            gSlots[i] = gSlots[--gSlotCount];
            gSlots[gSlotCount] = {};
            found = true;
            break;
        }
    }
    gDiag.attached = gSlotCount;
    if (!gSlotCount) {
        gDiag.pressure = 0;
        gPrevButtons = 0;
    }
    IOLockUnlock(gLock);
    if (found) releaseSlot(removed);
    return true;
}
static IOReturn readDeviceAction(OSObject *, void *arg0, void *, void *, void *) {
    auto *st = static_cast<ReadState *>(arg0);
    if (!st) return kIOReturnBadArgument;
    if (st->report5) {
        const uint64_t ts = st->report5->getTimeStamp();
        if (OSData *data = st->report5->getDataValue()) {
            const size_t len = data->getLength();
            st->r5Len = static_cast<uint32_t>(len);
            uint32_t pressure = 0, raw = 0;
            if (sheng_pen_ble_decode_pressure_for_pid(st->pid, 5u,
                                                      static_cast<const uint8_t *>(data->getBytesNoCopy()),
                                                      len, &pressure, &raw)) {
                st->hasPressure = true;
                st->pressure = pressure;
                st->rawPressure = raw;
                st->timestamp = ts;
            }
        }
    }
    if (st->keyLower && st->keyLower->getValue() != 0) st->buttons |= 1u;
    if (st->keyUpper && st->keyUpper->getValue() != 0) st->buttons |= 2u;
    if (st->keyFocus && st->keyFocus->getValue() != 0) st->buttons |= 4u;
    return kIOReturnSuccess;
}
static void start() {
    if (gLock) return;
    gLock = IOLockAlloc();
    if (!gLock) return;
    nanoseconds_to_absolutetime(kPressureTimeoutNs, &gTimeoutTicks);
    OSDictionary *matching = IOService::serviceMatching("IOHIDUserDevice");
    if (!matching) return;
    gMatchNotifier = IOService::addMatchingNotification(gIOMatchedNotification, matching, onMatched, nullptr, nullptr, 0);
    gTermNotifier = IOService::addMatchingNotification(gIOTerminatedNotification, matching, onTerminated, nullptr, nullptr, 0);
    matching->release();
}
static void stop() {
    if (gMatchNotifier) { gMatchNotifier->remove(); gMatchNotifier = nullptr; }
    if (gTermNotifier) { gTermNotifier->remove(); gTermNotifier = nullptr; }
    if (!gLock) return;
    Slot copy[kMaxDevices] = {};
    unsigned count = 0;
    IOLockLock(gLock);
    count = gSlotCount;
    for (unsigned i = 0; i < count; ++i) { copy[i] = gSlots[i]; gSlots[i] = {}; }
    gSlotCount = 0;
    gDiag.attached = 0;
    gDiag.pressure = 0;
    gPrevButtons = 0;
    IOLockUnlock(gLock);
    for (unsigned i = 0; i < count; ++i) releaseSlot(copy[i]);
}
static unsigned sample(uint32_t *outPressure, uint64_t *outTime, uint32_t *outButtons) {
    if (!gLock) {
        if (outPressure) *outPressure = 0;
        if (outTime) *outTime = 0;
        if (outButtons) *outButtons = 0;
        return 0;
    }
    Slot local[kMaxDevices] = {};
    unsigned count = 0;
    IOLockLock(gLock);
    count = gSlotCount;
    for (unsigned i = 0; i < count; ++i) {
        local[i] = gSlots[i];
        if (local[i].device) local[i].device->retain();
        if (local[i].report5) local[i].report5->retain();
        if (local[i].keyLower) local[i].keyLower->retain();
        if (local[i].keyUpper) local[i].keyUpper->retain();
        if (local[i].keyFocus) local[i].keyFocus->retain();
    }
    IOLockUnlock(gLock);
    uint32_t pressure = 0, raw = 0, r5Len = 0, buttons = 0;
    uint64_t bestTs = 0;
    bool gotPressure = false;
    for (unsigned i = 0; i < count; ++i) {
        IOWorkLoop *wl = local[i].device ? local[i].device->getWorkLoop() : nullptr;
        if (!wl) continue;
        ReadState st = {local[i].report5, local[i].keyLower, local[i].keyUpper, local[i].keyFocus,
                        local[i].pid, false, 0, 0, 0, 0, 0};
        if (wl->runAction(&readDeviceAction, local[i].device, &st) == kIOReturnSuccess) {
            buttons |= st.buttons;
            if (st.r5Len) r5Len = st.r5Len;
            if (st.hasPressure && (!gotPressure || st.timestamp >= bestTs)) {
                gotPressure = true;
                pressure = st.pressure;
                raw = st.rawPressure;
                bestTs = st.timestamp;
            }
        }
    }
    IOLockLock(gLock);
    if (r5Len) gDiag.r5Len = r5Len;
    if (gotPressure) {
        gDiag.r5LastRaw = raw;
        gDiag.pressure = pressure;
        if (pressure > gDiag.pMax) gDiag.pMax = pressure;
        if (bestTs && bestTs != gLastReportTs) {
            if (gLastReportTs && bestTs > gLastReportTs) {
                uint64_t dtNs = 0;
                absolutetime_to_nanoseconds(bestTs - gLastReportTs, &dtNs);
                gDiag.bleDtMs = static_cast<uint32_t>(dtNs / 1000000ull);
            }
            ++gDiag.r5Count;
            gLastReportTs = bestTs;
        }
    } else if (!count) {
        gDiag.pressure = 0;
    }
    const uint32_t rising = buttons & ~gPrevButtons;
    if (rising) {
        ++gDiag.r2Count;
        if (rising & 1u) gDiag.lastKey = kUsageSideLower;
        else if (rising & 2u) gDiag.lastKey = kUsageSideUpper;
        else if (rising & 4u) gDiag.lastKey = kUsageFocusKey;
    }
    gPrevButtons = count ? buttons : 0u;
    IOLockUnlock(gLock);
    for (unsigned i = 0; i < count; ++i) releaseSlot(local[i]);
    if (outPressure) *outPressure = gotPressure ? pressure : 0u;
    if (outTime) *outTime = gotPressure ? bestTs : 0ull;
    if (outButtons) *outButtons = count ? buttons : 0u;
    return count;
}
static void copyDiag(ShengPenBleDiag *out) {
    if (!out) return;
    *out = {};
    if (!gLock) return;
    // Refresh live state once if attached so sysctl sees latest BLE counters even while idle.
    (void)sample(nullptr, nullptr, nullptr);
    IOLockLock(gLock);
    *out = gDiag;
    IOLockUnlock(gLock);
}
} // namespace penBle
#endif
#endif
"""

    replace_once(
        hid_cpp,
        "}  // namespace edge\nclass NativeHidInput : public IOHIDDevice {\n",
        "}  // namespace edge\n" + pen_block + "class NativeHidInput : public IOHIDDevice {\n",
        "NativeHidInput.cpp add penDescriptor, penPointerDescriptor & penBle observer",
    )

    replace_once(
        hid_cpp,
        "    bool powerKeyOnly=false;\n    bool eventDriverFound=false;\n",
        "    bool powerKeyOnly=false;\n"
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "    bool penOnly=false;\n"
        "    bool penPointerOnly=false;\n"
        "    unsigned penMode=0;\n"
        "    uint8_t penPointerButtons=0;\n"
        "    bool penPointerPosValid=false;\n"
        "    unsigned penPointerX=0, penPointerY=0;\n"
        "    static IOReturn penPointerAction(OSObject *owner,void *payload,void *,void *,void *) {\n"
        "        auto *self=static_cast<NativeHidInput *>(owner);\n"
        "        const auto *s=static_cast<const PenPointerSample *>(payload);\n"
        "        const bool range=s && s->range;\n"
        "        const uint8_t mask=(range && s->contact) ? 1u : 0u;\n"
        "        const unsigned x=range ? s->x : self->penPointerX;\n"
        "        const unsigned y=range ? s->y : self->penPointerY;\n"
        "        if(!range && !self->penPointerButtons && !mask) return kIOReturnSuccess;\n"
        "        if(self->penPointerPosValid && mask==self->penPointerButtons && x==self->penPointerX && y==self->penPointerY) return kIOReturnSuccess;\n"
        "        unsigned char report[]={mask,static_cast<unsigned char>(x),static_cast<unsigned char>(x>>8),\n"
        "            static_cast<unsigned char>(y),static_cast<unsigned char>(y>>8),0};\n"
        "        auto *buf=IOBufferMemoryDescriptor::withBytes(report,sizeof report,kIODirectionNone);\n"
        "        const IOReturn res=buf ? self->submitReport(buf) : kIOReturnNoMemory;\n"
        "        OSSafeReleaseNULL(buf);\n"
        "        if(res==kIOReturnSuccess){self->penPointerButtons=mask;self->penPointerX=x;self->penPointerY=y;self->penPointerPosValid=true;}\n"
        "        return res;\n"
        "    }\n"
        "    static IOReturn penAction(OSObject *owner,void *payload,void *,void *,void *) {\n"
        "        auto *self=static_cast<NativeHidInput *>(owner);\n"
        "        if(!self->hasEventDriverCached())return kIOReturnNotReady;\n"
        "        auto *buf=IOBufferMemoryDescriptor::withBytes(payload,10,kIODirectionNone);\n"
        "        const IOReturn res=buf ? self->submitReport(buf) : kIOReturnNoMemory;\n"
        "        OSSafeReleaseNULL(buf);\n"
        "        return res;\n"
        "    }\n"
        "#endif\n"
        "    bool eventDriverFound=false;\n",
        "NativeHidInput.cpp add penOnly & penPointerOnly members/actions",
    )

    replace_once(
        hid_cpp,
        "    void setTouchOnly() {touchOnly=true;}\n    void setPowerKeyOnly() {powerKeyOnly=true;}\n",
        "    void setTouchOnly() {touchOnly=true;}\n"
        "    void setPowerKeyOnly() {powerKeyOnly=true;}\n"
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "    void setPenOnly(unsigned mode) {penOnly=true; penMode=mode;}\n"
        "    void setPenPointerOnly() {penPointerOnly=true;}\n"
        "    bool sendPen(int x,int y,unsigned pressure,unsigned flags,int tx,int ty) {\n"
        "        const unsigned hx=transformCoordinate(x,30480);\n"
        "        const unsigned hy=transformCoordinate(y,20320);\n"
        "        const bool inRange=(flags&1u)!=0u;\n"
        "        const bool contact=(flags&3u)==3u && pressure>0u;\n"
        "        if(pressure>8191u)pressure=8191u;\n"
        "        if(tx<-70)tx=-70; else if(tx>70)tx=70;\n"
        "        if(ty<-70)ty=-70; else if(ty>70)ty=70;\n"
        "        auto *pointer=(penMode==3u) ? __atomic_load_n(&penPointerDevice,__ATOMIC_ACQUIRE) : nullptr;\n"
        "        if(pointer && contact) {\n"
        "            PenPointerSample sample{hx,hy,true,true};\n"
        "            return pointer->inputLoop->runAction(&NativeHidInput::penPointerAction,pointer,&sample)==kIOReturnSuccess;\n"
        "        }\n"
        "        if(pointer) {\n"
        "            PenPointerSample sample{hx,hy,inRange,false};\n"
        "            pointer->inputLoop->runAction(&NativeHidInput::penPointerAction,pointer,&sample);\n"
        "        }\n"
        "        unsigned char report[10]={\n"
        "            4u, static_cast<unsigned char>(flags & 0x0fu),\n"
        "            static_cast<unsigned char>(hx), static_cast<unsigned char>(hx>>8),\n"
        "            static_cast<unsigned char>(hy), static_cast<unsigned char>(hy>>8),\n"
        "            static_cast<unsigned char>(pressure), static_cast<unsigned char>(pressure>>8),\n"
        "            static_cast<unsigned char>(static_cast<int8_t>(tx)),\n"
        "            static_cast<unsigned char>(static_cast<int8_t>(ty))\n"
        "        };\n"
        "        return inputLoop->runAction(&NativeHidInput::penAction,this,report)==kIOReturnSuccess;\n"
        "    }\n"
        "#endif\n",
        "NativeHidInput.cpp add setPenOnly, setPenPointerOnly & mode-aware sendPen",
    )

    replace_once(
        hid_cpp,
        "    OSString *newTransportString() const override {\n"
        "        if (powerKeyOnly) return OSString::withCString(\"SPMI\");\n"
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "        if (touchOnly) return OSString::withCString(\"Virtual\");\n"
        "#endif\n"
        "        return OSString::withCString(touchOnly?\"SPI\":\"Virtual\");\n"
        "    }\n"
        "    OSString *newProductString() const override {\n"
        "        if (powerKeyOnly) return OSString::withCString(\"Native Consumer Power/Volume Keys\");\n"
        "        return OSString::withCString(touchOnly?\"Offline touch digitizer\":\"Offline HID input probe\");\n"
        "    }\n",
        "    OSString *newTransportString() const override {\n"
        "        if (powerKeyOnly) return OSString::withCString(\"SPMI\");\n"
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "        if (penOnly || penPointerOnly) return OSString::withCString(\"SPI\");\n"
        "        if (touchOnly) return OSString::withCString(\"Virtual\");\n"
        "#endif\n"
        "        return OSString::withCString(touchOnly?\"SPI\":\"Virtual\");\n"
        "    }\n"
        "    OSString *newProductString() const override {\n"
        "        if (powerKeyOnly) return OSString::withCString(\"Native Consumer Power/Volume Keys\");\n"
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "        if (penOnly) return OSString::withCString(\"Sheng Focus Pen Digitizer\");\n"
        "        if (penPointerOnly) return OSString::withCString(\"Sheng Focus Pen Contact\");\n"
        "#endif\n"
        "        return OSString::withCString(touchOnly?\"Offline touch digitizer\":\"Offline HID input probe\");\n"
        "    }\n",
        "NativeHidInput.cpp transport & product strings for pen devices",
    )

    replace_once(
        hid_cpp,
        "        if (powerKeyOnly) {\n"
        "            *out = IOBufferMemoryDescriptor::withBytes(powerKeyDescriptor,sizeof powerKeyDescriptor,kIODirectionNone);\n"
        "            return *out ? kIOReturnSuccess : kIOReturnNoMemory;\n"
        "        }\n",
        "        if (powerKeyOnly) {\n"
        "            *out = IOBufferMemoryDescriptor::withBytes(powerKeyDescriptor,sizeof powerKeyDescriptor,kIODirectionNone);\n"
        "            return *out ? kIOReturnSuccess : kIOReturnNoMemory;\n"
        "        }\n"
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "        if (penPointerOnly) {\n"
        "            *out = IOBufferMemoryDescriptor::withBytes(penPointerDescriptor,sizeof penPointerDescriptor,kIODirectionNone);\n"
        "            return *out ? kIOReturnSuccess : kIOReturnNoMemory;\n"
        "        }\n"
        "        if (penOnly) {\n"
        "            *out = IOBufferMemoryDescriptor::withBytes(penDescriptor,sizeof penDescriptor,kIODirectionNone);\n"
        "            return *out ? kIOReturnSuccess : kIOReturnNoMemory;\n"
        "        }\n"
        "#endif\n",
        "NativeHidInput.cpp report descriptors for penOnly & penPointerOnly",
    )

    replace_once(
        hid_cpp,
        "        if (powerKeyOnly) {\n"
        "            // Dedicated Consumer Control (0x0C/0x01) service matching in-kernel\n"
        "            // IOHIDEventDriver (IOProbeScore = 50000) so physical Power/Volume\n"
        "            // single-press wake/lock works without DriverKit swallowing it.\n"
        "            if (!setProperty(\"Built-In\",true) ||\n"
        "                !setProperty(\"PrimaryUsagePage\",(unsigned long long)0x0c,32) ||\n"
        "                !setProperty(\"PrimaryUsage\",(unsigned long long)0x01,32) ||\n"
        "                !setProperty(\"IOProbeScore\",(unsigned long long)50000,32)) return false;\n"
        "            if (!IOHIDDevice::start(provider)) return false;\n"
        "            if (&native_buttons_set_sink) native_buttons_set_sink(&NativeHidInput::buttonsNotify,this);\n"
        "            return true;\n"
        "        }\n",
        "        if (powerKeyOnly) {\n"
        "            // Dedicated Consumer Control (0x0C/0x01) service matching in-kernel\n"
        "            // IOHIDEventDriver (IOProbeScore = 50000) so physical Power/Volume\n"
        "            // single-press wake/lock works without DriverKit swallowing it.\n"
        "            if (!setProperty(\"Built-In\",true) ||\n"
        "                !setProperty(\"PrimaryUsagePage\",(unsigned long long)0x0c,32) ||\n"
        "                !setProperty(\"PrimaryUsage\",(unsigned long long)0x01,32) ||\n"
        "                !setProperty(\"IOProbeScore\",(unsigned long long)50000,32)) return false;\n"
        "            if (!IOHIDDevice::start(provider)) return false;\n"
        "            if (&native_buttons_set_sink) native_buttons_set_sink(&NativeHidInput::buttonsNotify,this);\n"
        "            return true;\n"
        "        }\n"
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "        if (penPointerOnly) {\n"
        "            if (!setProperty(\"Built-In\",true) || !IOHIDDevice::start(provider)) return false;\n"
        "            retain();\n"
        "            __atomic_store_n(&penPointerDevice,this,__ATOMIC_RELEASE);\n"
        "            return true;\n"
        "        }\n"
        "        if (penOnly) {\n"
        "            setProperty(\"Built-In\",true);\n"
        "            setProperty(\"DisplayIntegrated\",true);\n"
        "            setProperty(\"PrimaryUsagePage\",(unsigned long long)0x0d,32);\n"
        "            setProperty(\"PrimaryUsage\",(unsigned long long)0x02,32);\n"
        "            if (!setProperty(\"DigitizerCollectionDispatch\",false)) return false;\n"
        "            if (!setProperty(\"DigitizerTipThreshold\",(unsigned long long)0,32)) return false;\n"
        "            if (penMode == 1u) {\n"
        "                if (!setProperty(\"IOProbeScore\",(unsigned long long)50000,32)) return false;\n"
        "            }\n"
        "            OSDictionary *penProps = OSDictionary::withCapacity(1);\n"
        "            OSNumber *thr = OSNumber::withNumber((unsigned long long)0,32);\n"
        "            if (!penProps || !thr) { OSSafeReleaseNULL(penProps); OSSafeReleaseNULL(thr); return false; }\n"
        "            penProps->setObject(\"DigitizerTipThreshold\",thr);\n"
        "            bool pub = setProperty(\"HIDEventServiceProperties\",penProps);\n"
        "            thr->release(); penProps->release();\n"
        "            if (!pub) return false;\n"
        "            publishContainerID();\n"
        "            if (!IOHIDDevice::start(provider)) return false;\n"
        "            retain();\n"
        "            __atomic_store_n(&penDevice,this,__ATOMIC_RELEASE);\n"
        "#if defined(NATIVE_HID_SOURCE_API) && NATIVE_HID_SOURCE_API\n"
        "            penBle::start();\n"
        "#endif\n"
        "            return true;\n"
        "        }\n"
        "#endif\n",
        "NativeHidInput.cpp start() for penOnly (modes 1/2/3) & penPointerOnly",
    )

    replace_once(
        hid_cpp,
        "        if (powerKeyOnly) {\n"
        "            if (&native_buttons_set_sink) native_buttons_set_sink(nullptr,nullptr);\n"
        "            IOHIDDevice::stop(provider);\n"
        "            return;\n"
        "        }\n",
        "        if (powerKeyOnly) {\n"
        "            if (&native_buttons_set_sink) native_buttons_set_sink(nullptr,nullptr);\n"
        "            IOHIDDevice::stop(provider);\n"
        "            return;\n"
        "        }\n"
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "        if (penOnly) {\n"
        "#if defined(NATIVE_HID_SOURCE_API) && NATIVE_HID_SOURCE_API\n"
        "            penBle::stop();\n"
        "#endif\n"
        "            __atomic_store_n(&penDevice,(NativeHidInput *)nullptr,__ATOMIC_RELEASE);\n"
        "            IOHIDDevice::stop(provider);\n"
        "            return;\n"
        "        }\n"
        "        if (penPointerOnly) {\n"
        "            inputLoop->runAction(&NativeHidInput::penPointerAction,this,nullptr);\n"
        "            __atomic_store_n(&penPointerDevice,(NativeHidInput *)nullptr,__ATOMIC_RELEASE);\n"
        "            IOHIDDevice::stop(provider);\n"
        "            return;\n"
        "        }\n"
        "#endif\n",
        "NativeHidInput.cpp stop() for penOnly & penPointerOnly",
    )

    replace_once(
        hid_cpp,
        "extern \"C\" IOService *native_hid_power_key_allocate(void) {NativeHidInput *device=new NativeHidInput;if(device)device->setPowerKeyOnly();return device;}\n",
        "extern \"C\" IOService *native_hid_power_key_allocate(void) {NativeHidInput *device=new NativeHidInput;if(device)device->setPowerKeyOnly();return device;}\n"
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "extern \"C\" IOService *native_hid_pen_allocate(unsigned mode) {\n"
        "    NativeHidInput *device = new NativeHidInput;\n"
        "    if (device) device->setPenOnly(mode);\n"
        "    return device;\n"
        "}\n"
        "extern \"C\" IOService *native_hid_pen_pointer_allocate(void) {\n"
        "    NativeHidInput *device = new NativeHidInput;\n"
        "    if (device) device->setPenPointerOnly();\n"
        "    return device;\n"
        "}\n"
        "extern \"C\" bool native_hid_pen_report(int x,int y,unsigned pressure,unsigned flags,int tx,int ty) {\n"
        "    auto *device = __atomic_load_n(&penDevice,__ATOMIC_ACQUIRE);\n"
        "    return device && device->sendPen(x,y,pressure,flags,tx,ty);\n"
        "}\n"
        "extern \"C\" bool native_hid_pen_ble_sample(uint32_t *pressure,uint64_t *pressureTime,uint32_t *buttons) {\n"
        "#if defined(NATIVE_HID_SOURCE_API) && NATIVE_HID_SOURCE_API\n"
        "    return penBle::sample(pressure,pressureTime,buttons) > 0u;\n"
        "#else\n"
        "    if (pressure) *pressure = 0u;\n"
        "    if (pressureTime) *pressureTime = 0ull;\n"
        "    if (buttons) *buttons = 0u;\n"
        "    return false;\n"
        "#endif\n"
        "}\n"
        "extern \"C\" void native_hid_pen_ble_diag(struct ShengPenBleDiag *out) {\n"
        "#if defined(NATIVE_HID_SOURCE_API) && NATIVE_HID_SOURCE_API\n"
        "    penBle::copyDiag(out);\n"
        "#else\n"
        "    if (out) *out = {};\n"
        "#endif\n"
        "}\n"
        "#endif\n",
        "NativeHidInput.cpp export pen C entrypoints & BLE telemetry",
    )


def patch_hid_probe(device: Path) -> None:
    """Wire touch-pen=<1|2|3> device allocation in HidInputProbe.cpp."""
    hid_probe = device / "package/HidInputProbe.cpp"

    replace_once(
        hid_probe,
        "extern \"C\" IOService *native_hid_power_key_allocate(void) __attribute__((weak_import));\n",
        "extern \"C\" IOService *native_hid_power_key_allocate(void) __attribute__((weak_import));\n"
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "extern \"C\" IOService *native_hid_pen_allocate(unsigned) __attribute__((weak_import));\n"
        "extern \"C\" IOService *native_hid_pen_pointer_allocate(void) __attribute__((weak_import));\n"
        "#endif\n",
        "HidInputProbe.cpp declare pen allocators",
    )

    replace_once(
        hid_probe,
        "                    if(started && split==1 && PE_parse_boot_argn(\"touch-hid\",&touchHid,sizeof(touchHid)) && touchHid==1) {\n"
        "                        // Separate digitizer service (primary usage Digitizer/Touch Screen, Built-In).\n"
        "                        IOService *touch=native_hid_touch_allocate();\n"
        "                        bool touchStarted=touch && touch->metaCast(\"IOHIDDevice\") && touch->init() && touch->attach(resource) && touch->start(resource);\n"
        "                        if(!touchStarted && touch){touch->detach(resource);OSSafeReleaseNULL(touch);}\n"
        "                    }\n",
        "                    if(started && split==1 && PE_parse_boot_argn(\"touch-hid\",&touchHid,sizeof(touchHid)) && touchHid==1) {\n"
        "                        // Separate digitizer service (primary usage Digitizer/Touch Screen, Built-In).\n"
        "                        IOService *touch=native_hid_touch_allocate();\n"
        "                        bool touchStarted=touch && touch->metaCast(\"IOHIDDevice\") && touch->init() && touch->attach(resource) && touch->start(resource);\n"
        "                        if(!touchStarted && touch){touch->detach(resource);OSSafeReleaseNULL(touch);}\n"
        "                    }\n"
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "                    unsigned penMode=0;\n"
        "                    if(started && &native_hid_pen_allocate && PE_parse_boot_argn(\"touch-pen\",&penMode,sizeof(penMode)) && penMode>=1u && penMode<=3u) {\n"
        "                        IOService *pen=native_hid_pen_allocate(penMode);\n"
        "                        const bool penAttached=pen && pen->metaCast(\"IOHIDDevice\") && pen->init() && pen->attach(resource);\n"
        "                        if(!penAttached || !pen->start(resource)) {\n"
        "                            if(penAttached)pen->detach(resource);\n"
        "                            OSSafeReleaseNULL(pen);\n"
        "                        }\n"
        "                        if(penMode==3u && &native_hid_pen_pointer_allocate) {\n"
        "                            IOService *ptr=native_hid_pen_pointer_allocate();\n"
        "                            const bool ptrAttached=ptr && ptr->metaCast(\"IOHIDDevice\") && ptr->init() && ptr->attach(resource);\n"
        "                            if(!ptrAttached || !ptr->start(resource)) {\n"
        "                                if(ptrAttached)ptr->detach(resource);\n"
        "                                OSSafeReleaseNULL(ptr);\n"
        "                            }\n"
        "                        }\n"
        "                    }\n"
        "#endif\n",
        "HidInputProbe.cpp allocate penOnly (modes 1/2/3) & penPointerOnly (mode 3)",
    )


def patch_touch_probe(device: Path) -> None:
    """Wire opt-in M80p 0x1d decoder, stroke machine, palm cooldown & diag into TouchProbe.cpp."""
    copy_asset(ASSETS / "TouchPen.h", device / "package/TouchPen.h", "TouchPen.h")
    copy_asset(ASSETS / "TouchPenStroke.h", device / "package/TouchPenStroke.h", "TouchPenStroke.h")

    tp = device / "package/TouchProbe.cpp"

    replace_once(
        tp,
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "#include <IOKit/pwr_mgt/RootDomain.h>\n"
        "#endif\n",
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "#include <IOKit/pwr_mgt/RootDomain.h>\n"
        "#include \"TouchPen.h\"\n"
        "#include \"TouchPenStroke.h\"\n"
        "#include \"../drivers/ShengHidInput/PenBlePressure.h\"\n"
        "extern \"C\" {\n"
        "bool native_hid_pen_report(int x,int y,unsigned pressure,unsigned flags,int tx,int ty) __attribute__((weak_import));\n"
        "bool native_hid_pen_ble_sample(uint32_t *pressure,uint64_t *pressureTime,uint32_t *buttons) __attribute__((weak_import));\n"
        "void native_hid_pen_ble_diag(struct ShengPenBleDiag *out) __attribute__((weak_import));\n"
        "}\n"
        "#endif\n",
        "TouchProbe.cpp include TouchPen.h, TouchPenStroke.h & PenBlePressure.h",
    )

    replace_once(
        tp,
        "extern \"C\" { volatile uint32_t native_touch_wake_diag[6]; }\n",
        "extern \"C\" { volatile uint32_t native_touch_wake_diag[6]; }\n"
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "namespace {\n"
        "struct PenDiagState {\n"
        "    volatile uint32_t mode, initMode, model, frames1d, decoded, inRange, contact, palmDrop;\n"
        "    volatile int32_t cmdRc, tipX, tipY, tiltX, tiltY;\n"
        "} gPenDiag;\n"
        "static inline uint64_t penTicksToNs(uint64_t ticks) {\n"
        "    uint64_t ns = 0;\n"
        "    if (ticks) absolutetime_to_nanoseconds(ticks, &ns);\n"
        "    return ns;\n"
        "}\n"
        "}\n"
        "extern \"C\" size_t sheng_pen_diag_format(char *buf, size_t cap) {\n"
        "    if (!buf || !cap) return 0;\n"
        "    const uint32_t mode = __atomic_load_n(&gPenDiag.mode, __ATOMIC_RELAXED);\n"
        "    if (!mode) { buf[0] = '\\0'; return 0; }\n"
        "    ShengPenBleDiag ble = {};\n"
        "    if (&native_hid_pen_ble_diag) native_hid_pen_ble_diag(&ble);\n"
        "    int n = snprintf(buf, cap,\n"
        "        \"mode=%u init=%u m=%u cmd=%d f1d=%u dec=%u rng=%u tip=%u xy=%d,%d tilt=%d,%d palm=%u \"\n"
        "        \"ble=%u/%u r5=%u len=%u raw=%u r2=%u key=0x%x p=%u pmax=%u dt=%ums\",\n"
        "        mode,\n"
        "        __atomic_load_n(&gPenDiag.initMode, __ATOMIC_RELAXED),\n"
        "        __atomic_load_n(&gPenDiag.model, __ATOMIC_RELAXED),\n"
        "        __atomic_load_n(&gPenDiag.cmdRc, __ATOMIC_RELAXED),\n"
        "        __atomic_load_n(&gPenDiag.frames1d, __ATOMIC_RELAXED),\n"
        "        __atomic_load_n(&gPenDiag.decoded, __ATOMIC_RELAXED),\n"
        "        __atomic_load_n(&gPenDiag.inRange, __ATOMIC_RELAXED),\n"
        "        __atomic_load_n(&gPenDiag.contact, __ATOMIC_RELAXED),\n"
        "        __atomic_load_n(&gPenDiag.tipX, __ATOMIC_RELAXED),\n"
        "        __atomic_load_n(&gPenDiag.tipY, __ATOMIC_RELAXED),\n"
        "        __atomic_load_n(&gPenDiag.tiltX, __ATOMIC_RELAXED),\n"
        "        __atomic_load_n(&gPenDiag.tiltY, __ATOMIC_RELAXED),\n"
        "        __atomic_load_n(&gPenDiag.palmDrop, __ATOMIC_RELAXED),\n"
        "        ble.seen, ble.attached, ble.r5Count, ble.r5Len, ble.r5LastRaw,\n"
        "        ble.r2Count, ble.lastKey, ble.pressure, ble.pMax, ble.bleDtMs);\n"
        "    if (n <= 0) { buf[0] = '\\0'; return 0; }\n"
        "    return (size_t)n < cap ? (size_t)n : cap - 1u;\n"
        "}\n"
        "#endif\n",
        "TouchProbe.cpp add PenDiagState & sheng_pen_diag_format",
    )

    replace_once(
        tp,
        "        mark(*s, 10);\n"
        "        struct nvt_fw_info info;\n"
        "        r = nvt_start_scanning(&s->chip, &info);\n"
        "        s->vals[18] = info.fw_ver;\n"
        "        s->vals[19] = info.pid;\n"
        "        s->vals[20] = info.x_num;\n"
        "        s->vals[21] = info.y_num;\n"
        "        if (r && r != NVT_ERR_FW) {fail(10, r); rows(*s); break;}\n",
        "        mark(*s, 10);\n"
        "        unsigned penMode = 0, penInit = 0, penModel = 1;\n"
        "        (void)penModel;\n"
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "        PE_parse_boot_argn(\"touch-pen\", &penMode, sizeof penMode);\n"
        "        if (penMode > 3u) penMode = 0u;\n"
        "        PE_parse_boot_argn(\"touch-pen-init\", &penInit, sizeof penInit);\n"
        "        if (penInit > 1u) penInit = 0u;\n"
        "        PE_parse_boot_argn(\"touch-pen-model\", &penModel, sizeof penModel);\n"
        "        if (penModel == 0u || penModel > 255u) penModel = 1u;\n"
        "        __atomic_store_n(&gPenDiag.mode, penMode, __ATOMIC_RELEASE);\n"
        "        __atomic_store_n(&gPenDiag.initMode, penInit, __ATOMIC_RELEASE);\n"
        "        __atomic_store_n(&gPenDiag.model, penModel, __ATOMIC_RELEASE);\n"
        "#endif\n"
        "        struct nvt_fw_info info;\n"
        "        r = nvt_start_scanning_ex(&s->chip, &info, (penMode == 0u || penInit == 1u) ? 1 : 0);\n"
        "        s->vals[18] = info.fw_ver;\n"
        "        s->vals[19] = info.pid;\n"
        "        s->vals[20] = info.x_num;\n"
        "        s->vals[21] = info.y_num;\n"
        "        if (r && r != NVT_ERR_FW) {fail(10, r); rows(*s); break;}\n"
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "        if (penMode != 0u) {\n"
        "            const int prc = nvt_set_pen_mode(&s->chip, static_cast<uint8_t>(penModel));\n"
        "            __atomic_store_n(&gPenDiag.cmdRc, prc, __ATOMIC_RELEASE);\n"
        "            IOLog(\"[sheng-pen] init mode=%u init=%u model=%u rc=%d\\n\", penMode, penInit, penModel, prc);\n"
        "        }\n"
        "#endif\n",
        "TouchProbe.cpp parse touch-pen boot-args & initial nvt_set_pen_mode",
    )

    replace_once(
        tp,
        "        int appliedCharger = -1;\n"
        "        int appliedResponse = -1;\n"
        "        bool fingerModeConfirmed = false;\n"
        "        unsigned busErrors = 0, badHeaders = 0, auxFrameRun = 0;\n"
        "        uint64_t lastAuxResetTicks = 0;\n"
        "        const auto syncModes = [&]() {\n"
        "            const bool resting = touchResting();\n"
        "            if (!fingerModeConfirmed) {\n"
        "                const int rc = nvt_set_custom_cmd(&s->chip, 0x04, 0x00);\n"
        "                appliedCharger = appliedResponse = -1;\n"
        "                if (rc) return rc;\n"
        "                fingerModeConfirmed = true;\n"
        "            }\n"
        "            const int online = __atomic_load_n(&gTouchCharger, __ATOMIC_ACQUIRE);\n"
        "            if (!resting && online >= 0 && online != appliedCharger &&\n"
        "                !nvt_set_charger_mode(&s->chip, online)) appliedCharger = online;\n"
        "            const int active = highResponse && !resting;\n"
        "            if (active == appliedResponse) return 0;\n"
        "            int rc = nvt_set_custom_cmd(&s->chip, 0x01, active ? 1 : 2);\n"
        "            if (!rc) rc = nvt_set_custom_cmd(&s->chip, 0x0f, active ? 1 : 0);\n"
        "            if (!rc) appliedResponse = active;\n"
        "            return rc;\n"
        "        };\n"
        "        const auto restoreScan = [&](bool reload) {\n"
        "            if (hadContacts) {\n"
        "                publish(0, kNoContacts);\n"
        "                hadContacts = false;\n"
        "                native_touch_contacts = 0;\n"
        "            }\n"
        "            int rc = reload ? nvt_download_firmware(&s->chip, &fw) : 0;\n"
        "            if (!rc) {\n"
        "                if (reload) native_touch_wake_diag[3] = native_touch_wake_diag[3] + 1;\n"
        "                rc = nvt_start_scanning(&s->chip, &info);\n"
        "                if (rc == NVT_ERR_FW) rc = 0;\n"
        "            }\n"
        "            lastCounter = 0xffffffffu;\n"
        "            busErrors = badHeaders = auxFrameRun = 0;\n"
        "            fingerModeConfirmed = false;\n"
        "            appliedCharger = appliedResponse = -1;\n"
        "            nvt_touch_reset(s->core);\n"
        "            touch_doze_contact(&doze, mach_absolute_time());\n"
        "            if (!rc) rc = syncModes();\n"
        "            IOLog(\"sheng touch: scan recovery reload=%u rc=%d\\n\", unsigned(reload), rc);\n"
        "            return rc;\n"
        "        };\n",
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "        bool penStream = false;\n"
        "        penStroke::StrokeState penStrokeState = {};\n"
        "        shengPen::PalmCooldown penPalmCooldown = {};\n"
        "        uint64_t lastPenPollNs = 0;\n"
        "        const auto samplePenBle = [&](uint32_t &outP, uint64_t &outNs, uint32_t &outBtns, bool &outConn) {\n"
        "            uint32_t bp = 0, bb = 0;\n"
        "            uint64_t bticks = 0;\n"
        "            outConn = &native_hid_pen_ble_sample && native_hid_pen_ble_sample(&bp, &bticks, &bb);\n"
        "            outP = outConn ? bp : 0u;\n"
        "            outBtns = outConn ? bb : 0u;\n"
        "            outNs = outConn ? penTicksToNs(bticks) : 0ull;\n"
        "        };\n"
        "        const auto emitPenOutput = [&](const penStroke::Output &out, uint32_t btns, bool wasInRange) {\n"
        "            if (out.action == penStroke::Action::ReleaseRange) {\n"
        "                if (&native_hid_pen_report) native_hid_pen_report(out.x, out.y, 0u, 0u, 0, 0);\n"
        "                __atomic_store_n(&gPenDiag.inRange, 0u, __ATOMIC_RELAXED);\n"
        "                __atomic_store_n(&gPenDiag.contact, 0u, __ATOMIC_RELAXED);\n"
        "            } else if (out.action == penStroke::Action::Emit) {\n"
        "                const unsigned flags = (out.inRange ? shengPen::inRange : 0u) |\n"
        "                    (out.tipDown ? shengPen::tip : 0u) | ((btns & 3u) << 2);\n"
        "                __atomic_store_n(&gPenDiag.inRange, out.inRange ? 1u : 0u, __ATOMIC_RELAXED);\n"
        "                __atomic_store_n(&gPenDiag.contact, out.tipDown ? 1u : 0u, __ATOMIC_RELAXED);\n"
        "                __atomic_store_n(&gPenDiag.tipX, out.x, __ATOMIC_RELAXED);\n"
        "                __atomic_store_n(&gPenDiag.tipY, out.y, __ATOMIC_RELAXED);\n"
        "                __atomic_store_n(&gPenDiag.tiltX, out.tx, __ATOMIC_RELAXED);\n"
        "                __atomic_store_n(&gPenDiag.tiltY, out.ty, __ATOMIC_RELAXED);\n"
        "                const bool sent = &native_hid_pen_report &&\n"
        "                    native_hid_pen_report(out.x, out.y, out.pressure, flags, out.tx, out.ty);\n"
        "                if (sent) touchTickleUserActivity();\n"
        "                if (!sent && !wasInRange) penStrokeState.inRange = false;\n"
        "            }\n"
        "        };\n"
        "        const auto releasePen = [&]() {\n"
        "            const auto out = penStrokeState.releaseRange();\n"
        "            if (out.action == penStroke::Action::ReleaseRange) {\n"
        "                if (&native_hid_pen_report) native_hid_pen_report(out.x, out.y, 0u, 0u, 0, 0);\n"
        "                __atomic_store_n(&gPenDiag.inRange, 0u, __ATOMIC_RELAXED);\n"
        "                __atomic_store_n(&gPenDiag.contact, 0u, __ATOMIC_RELAXED);\n"
        "            }\n"
        "        };\n"
        "#endif\n"
        "        int appliedCharger = -1;\n"
        "        int appliedResponse = -1;\n"
        "        bool fingerModeConfirmed = (penMode != 0u);\n"
        "        unsigned busErrors = 0, badHeaders = 0, auxFrameRun = 0;\n"
        "        uint64_t lastAuxResetTicks = 0;\n"
        "        const auto syncModes = [&]() {\n"
        "            const bool resting = touchResting();\n"
        "            if (penMode == 0u && !fingerModeConfirmed) {\n"
        "                const int rc = nvt_set_custom_cmd(&s->chip, 0x04, 0x00);\n"
        "                appliedCharger = appliedResponse = -1;\n"
        "                if (rc) return rc;\n"
        "                fingerModeConfirmed = true;\n"
        "            }\n"
        "            const int online = __atomic_load_n(&gTouchCharger, __ATOMIC_ACQUIRE);\n"
        "            if (!resting && online >= 0 && online != appliedCharger &&\n"
        "                !nvt_set_charger_mode(&s->chip, online)) appliedCharger = online;\n"
        "            const int active = highResponse && !resting;\n"
        "            if (active == appliedResponse) return 0;\n"
        "            int rc = nvt_set_custom_cmd(&s->chip, 0x01, active ? 1 : 2);\n"
        "            if (!rc) rc = nvt_set_custom_cmd(&s->chip, 0x0f, active ? 1 : 0);\n"
        "            if (!rc) appliedResponse = active;\n"
        "            return rc;\n"
        "        };\n"
        "        const auto restoreScan = [&](bool reload) {\n"
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "            if (penMode != 0u) {\n"
        "                if (penStrokeState.inRange) releasePen();\n"
        "                penStream = false;\n"
        "                penPalmCooldown.reset();\n"
        "            }\n"
        "#endif\n"
        "            if (hadContacts) {\n"
        "                publish(0, kNoContacts);\n"
        "                hadContacts = false;\n"
        "                native_touch_contacts = 0;\n"
        "            }\n"
        "            int rc = reload ? nvt_download_firmware(&s->chip, &fw) : 0;\n"
        "            if (!rc) {\n"
        "                if (reload) native_touch_wake_diag[3] = native_touch_wake_diag[3] + 1;\n"
        "                rc = nvt_start_scanning_ex(&s->chip, &info, (penMode == 0u || penInit == 1u) ? 1 : 0);\n"
        "                if (rc == NVT_ERR_FW) rc = 0;\n"
        "            }\n"
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "            if (!rc && penMode != 0u) {\n"
        "                const int prc = nvt_set_pen_mode(&s->chip, static_cast<uint8_t>(penModel));\n"
        "                __atomic_store_n(&gPenDiag.cmdRc, prc, __ATOMIC_RELEASE);\n"
        "                IOLog(\"[sheng-pen] wake recovery mode=%u model=%u rc=%d\\n\", penMode, penModel, prc);\n"
        "            }\n"
        "#endif\n"
        "            lastCounter = 0xffffffffu;\n"
        "            busErrors = badHeaders = auxFrameRun = 0;\n"
        "            fingerModeConfirmed = (penMode != 0u);\n"
        "            appliedCharger = appliedResponse = -1;\n"
        "            nvt_touch_reset(s->core);\n"
        "            touch_doze_contact(&doze, mach_absolute_time());\n"
        "            if (!rc) rc = syncModes();\n"
        "            IOLog(\"sheng touch: scan recovery reload=%u rc=%d\\n\", unsigned(reload), rc);\n"
        "            return rc;\n"
        "        };\n",
        "TouchProbe.cpp add pen helpers, gate syncModes cmd 0x04, re-send 0x7b in restoreScan",
    )

    replace_once(
        tp,
        "            // Pure IRQ wait: consume a pending event once; an IRQ arriving during SPI transfer\n"
        "            // sets the bit for the next iteration. Zero polling.\n"
        "            if (!__atomic_load_n(&gTouchWork, __ATOMIC_ACQUIRE)) {\n"
        "                assert_wait((event_t)&gTouchWork, THREAD_UNINT);\n"
        "                if (__atomic_load_n(&gTouchWork, __ATOMIC_ACQUIRE))\n"
        "                    clear_wait(current_thread(), THREAD_AWAKENED);\n"
        "                else thread_block(THREAD_CONTINUE_NULL);\n"
        "            }\n",
        "            // Pure IRQ wait when idle; deadline wait only while active stylus is in range.\n"
        "            if (!__atomic_load_n(&gTouchWork, __ATOMIC_ACQUIRE)) {\n"
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "                if (penMode != 0u && penStrokeState.inRange) {\n"
        "                    const uint64_t nowTicks = mach_absolute_time();\n"
        "                    const uint64_t waitNs = penStrokeState.nextWaitNs(penTicksToNs(nowTicks));\n"
        "                    uint64_t waitTicks = 0;\n"
        "                    nanoseconds_to_absolutetime(waitNs ? waitNs : 1000000ull, &waitTicks);\n"
        "                    assert_wait_deadline((event_t)&gTouchWork, THREAD_UNINT, nowTicks + waitTicks);\n"
        "                } else\n"
        "#endif\n"
        "                assert_wait((event_t)&gTouchWork, THREAD_UNINT);\n"
        "                if (__atomic_load_n(&gTouchWork, __ATOMIC_ACQUIRE))\n"
        "                    clear_wait(current_thread(), THREAD_AWAKENED);\n"
        "                else thread_block(THREAD_CONTINUE_NULL);\n"
        "            }\n"
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "            if (penMode != 0u && penStrokeState.inRange) {\n"
        "                const uint64_t wakeNs = penTicksToNs(mach_absolute_time());\n"
        "                const uint64_t coordAge = wakeNs >= penStrokeState.lastCoordNs ? wakeNs - penStrokeState.lastCoordNs : 0;\n"
        "                const bool checkNow = penStrokeState.tipDown\n"
        "                    ? (coordAge >= penStroke::pressedWakePollNs &&\n"
        "                       (wakeNs < lastPenPollNs || wakeNs - lastPenPollNs >= 20000000ull))\n"
        "                    : (coordAge >= penStroke::hoverPositionAgeNs);\n"
        "                if (checkNow) {\n"
        "                    uint32_t bp = 0, bb = 0;\n"
        "                    uint64_t bns = 0;\n"
        "                    bool bconn = false;\n"
        "                    samplePenBle(bp, bns, bb, bconn);\n"
        "                    const uint64_t afterNs = penTicksToNs(mach_absolute_time());\n"
        "                    lastPenPollNs = afterNs;\n"
        "                    const auto out = penStrokeState.onTimeoutTick(afterNs, bp, bns, bconn);\n"
        "                    if (out.action == penStroke::Action::ReleaseRange) {\n"
        "                        penStream = false;\n"
        "                        penPalmCooldown.arm(afterNs);\n"
        "                    }\n"
        "                    emitPenOutput(out, bb, true);\n"
        "                }\n"
        "            }\n"
        "#endif\n",
        "TouchProbe.cpp add in-range deadline wait & timeout tick",
    )

    replace_once(
        tp,
        "            const auto lidAction = touch_lid_feed_step(&lidFeed, touchResting());\n"
        "            if (lidAction == TouchLidLift) {\n"
        "                publish(0, kNoContacts);\n"
        "                hadContacts = false;\n"
        "                native_touch_contacts = 0;\n"
        "            }",
        "            const auto lidAction = touch_lid_feed_step(&lidFeed, touchResting());\n"
        "            if (lidAction == TouchLidLift) {\n"
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "                if (penMode != 0u) {\n"
        "                    if (penStrokeState.inRange) releasePen();\n"
        "                    penStream = false;\n"
        "                }\n"
        "#endif\n"
        "                publish(0, kNoContacts);\n"
        "                hadContacts = false;\n"
        "                native_touch_contacts = 0;\n"
        "            }",
        "TouchProbe.cpp release pen on lid/panel rest",
    )

    replace_once(
        tp,
        "                if (lidFeed.lifted || peekDataType == NVT_DATA_TYPE_AUX) {\n"
        "                    busErrors = badHeaders = 0;\n"
        "                    lastCounter = nvt_peek_counter(pk);\n"
        "                    const unsigned filter = lidFeed.lifted ? 3 : 0;\n"
        "                    native_touch_filter[filter] = native_touch_filter[filter] + 1;\n"
        "                    if (lidFeed.lifted && peekDataType == NVT_DATA_TYPE_AUX) {\n"
        "                        native_touch_filter[4] = native_touch_filter[4] + 1;\n"
        "                    } else if (!lidFeed.lifted && ++auxFrameRun >= 4) {\n"
        "                        // Controller entered non-matrix 240 Hz auxiliary scan mode: force cmd 0x04=0\n"
        "                        // (rate-limited to at most once per 500 ms) so finger frames immediately resume.\n"
        "                        uint64_t nowTicks = mach_absolute_time(), minGap = 0;\n"
        "                        nanoseconds_to_absolutetime(500000000ull, &minGap);\n"
        "                        if (!lastAuxResetTicks || nowTicks - lastAuxResetTicks >= minGap) {\n"
        "                            lastAuxResetTicks = nowTicks;\n"
        "                            auxFrameRun = 0;\n"
        "                            fingerModeConfirmed = false;\n"
        "                            (void)syncModes();\n"
        "                        }\n"
        "                    }\n"
        "                    break;\n"
        "                }\n",
        "                if (lidFeed.lifted || (peekDataType == NVT_DATA_TYPE_AUX && penMode == 0u)) {\n"
        "                    busErrors = badHeaders = 0;\n"
        "                    lastCounter = nvt_peek_counter(pk);\n"
        "                    const unsigned filter = lidFeed.lifted ? 3 : 0;\n"
        "                    native_touch_filter[filter] = native_touch_filter[filter] + 1;\n"
        "                    if (lidFeed.lifted && peekDataType == NVT_DATA_TYPE_AUX) {\n"
        "                        native_touch_filter[4] = native_touch_filter[4] + 1;\n"
        "                    } else if (!lidFeed.lifted && penMode == 0u && ++auxFrameRun >= 4) {\n"
        "                        // Controller entered non-matrix 240 Hz auxiliary scan mode: force cmd 0x04=0\n"
        "                        // (rate-limited to at most once per 500 ms) so finger frames immediately resume.\n"
        "                        uint64_t nowTicks = mach_absolute_time(), minGap = 0;\n"
        "                        nanoseconds_to_absolutetime(500000000ull, &minGap);\n"
        "                        if (!lastAuxResetTicks || nowTicks - lastAuxResetTicks >= minGap) {\n"
        "                            lastAuxResetTicks = nowTicks;\n"
        "                            auxFrameRun = 0;\n"
        "                            fingerModeConfirmed = false;\n"
        "                            (void)syncModes();\n"
        "                        }\n"
        "                    }\n"
        "                    break;\n"
        "                }\n",
        "TouchProbe.cpp gate auxFrameRun reset off when touch-pen != 0",
    )

    replace_once(
        tp,
        "                if (type != 2 && type != 4) break;\n"
        "                if (nvt_frame_data_type(s->frame) == NVT_DATA_TYPE_AUX) {\n"
        "                    native_touch_filter[0] = native_touch_filter[0] + 1;\n"
        "                    fingerModeConfirmed = false;\n"
        "                    break;\n"
        "                }\n",
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "                if (penMode != 0u && nvt_frame_data_type(s->frame) == NVT_DATA_TYPE_STYLUS) {\n"
        "                    __atomic_add_fetch(&gPenDiag.frames1d, 1u, __ATOMIC_RELAXED);\n"
        "                    if (!penStream) {\n"
        "                        penStream = true;\n"
        "                        if (hadContacts) {\n"
        "                            publish(0, kNoContacts);\n"
        "                            hadContacts = false;\n"
        "                            native_touch_contacts = 0;\n"
        "                        }\n"
        "                    }\n"
        "                    const uint64_t nowNs = penTicksToNs(mach_absolute_time());\n"
        "                    penPalmCooldown.arm(nowNs);\n"
        "                    uint32_t bp = 0, bb = 0;\n"
        "                    uint64_t bns = 0;\n"
        "                    bool bconn = false;\n"
        "                    samplePenBle(bp, bns, bb, bconn);\n"
        "                    const uint64_t sampleNs = penTicksToNs(mach_absolute_time());\n"
        "                    shengPen::Point pt = {};\n"
        "                    const bool wasInRange = penStrokeState.inRange;\n"
        "                    if (shengPen::decode(s->frame + NVT_THP_HEADER_LEN, NVT_THP_PAYLOAD_LEN, wasInRange, pt)) {\n"
        "                        __atomic_add_fetch(&gPenDiag.decoded, 1u, __ATOMIC_RELAXED);\n"
        "                        const auto out = penStrokeState.onFrame(sampleNs, pt.x, pt.y, pt.tiltX, pt.tiltY, bp, bns, bconn);\n"
        "                        emitPenOutput(out, bb, wasInRange);\n"
        "                    } else if (wasInRange) {\n"
        "                        const auto out = penStrokeState.onMissedFrame(sampleNs, bp, bns, bconn);\n"
        "                        if (out.action == penStroke::Action::ReleaseRange) penPalmCooldown.arm(sampleNs);\n"
        "                        emitPenOutput(out, bb, wasInRange);\n"
        "                    }\n"
        "                    break;\n"
        "                }\n"
        "                if (penMode != 0u && penStream) {\n"
        "                    const uint64_t exitNs = penTicksToNs(mach_absolute_time());\n"
        "                    if (penStrokeState.inRange) releasePen();\n"
        "                    penStream = false;\n"
        "                    penPalmCooldown.arm(exitNs);\n"
        "                }\n"
        "#endif\n"
        "                if (type != 2 && type != 4) break;\n"
        "                if (nvt_frame_data_type(s->frame) == NVT_DATA_TYPE_AUX) {\n"
        "                    native_touch_filter[0] = native_touch_filter[0] + 1;\n"
        "                    if (penMode == 0u) fingerModeConfirmed = false;\n"
        "                    break;\n"
        "                }\n",
        "TouchProbe.cpp decode 0x1d stylus frames & lift fingers on penStream entry",
    )

    replace_once(
        tp,
        "                if (n > 0 || (n == 0 && !gScriptedDown)) {\n"
        "                    native_touch_contacts = static_cast<uint32_t>(n);\n",
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "                if (penMode != 0u && !gScriptedDown) {\n"
        "                    const uint64_t fNs = penTicksToNs(mach_absolute_time());\n"
        "                    if (penPalmCooldown.shouldDropFingerFrame(fNs, n, NVT_SLOTS)) {\n"
        "                        __atomic_store_n(&gPenDiag.palmDrop, penPalmCooldown.dropped, __ATOMIC_RELAXED);\n"
        "                        if (hadContacts) {\n"
        "                            publish(0, kNoContacts);\n"
        "                            hadContacts = false;\n"
        "                            native_touch_contacts = 0;\n"
        "                        }\n"
        "                        n = 0;\n"
        "                    }\n"
        "                }\n"
        "#endif\n"
        "                if (n > 0 || (n == 0 && !gScriptedDown)) {\n"
        "                    native_touch_contacts = static_cast<uint32_t>(n);\n",
        "TouchProbe.cpp post-pen-lift palm cooldown & full-slot burst guard",
    )


def patch_boot_diag(device: Path) -> None:
    """Export read-only [pen] row in kern.unixnu_disp_diag when touch-pen != 0."""
    bde = device / "package/BootDiagExport.c"

    replace_once(
        bde,
        "extern volatile uint32_t native_touch_wake_diag[6] __attribute__((weak_import));\n",
        "extern volatile uint32_t native_touch_wake_diag[6] __attribute__((weak_import));\n"
        "extern size_t sheng_pen_diag_format(char *buf, size_t cap) __attribute__((weak_import));\n",
        "BootDiagExport.c declare sheng_pen_diag_format",
    )

    replace_once(
        bde,
        "    DD_PUT(f_touch, native_touch_stage_done, &native_touch_frames ? native_touch_frames : 0u,\n"
        "           &native_touch_error ? native_touch_error : 0, i0, i1, i2, w0, w1, w2, w3, w4, w5);\n"
        "  }\n",
        "    DD_PUT(f_touch, native_touch_stage_done, &native_touch_frames ? native_touch_frames : 0u,\n"
        "           &native_touch_error ? native_touch_error : 0, i0, i1, i2, w0, w1, w2, w3, w4, w5);\n"
        "  }\n"
        "  if (&sheng_pen_diag_format) {\n"
        "    char prow[256];\n"
        "    prow[0] = '\\0';\n"
        "    if (sheng_pen_diag_format(prow, sizeof prow) && prow[0]) {\n"
        "      static const char f_pen[] BL_DC_STR = \"[pen] %s\\n\";\n"
        "      DD_PUT(f_pen, prow);\n"
        "    }\n"
        "  }\n",
        "BootDiagExport.c append [pen] row to kern.unixnu_disp_diag",
    )


def patch_sheng_battery(device: Path) -> None:
    """Wire ShengPenPower.h (PMIC GLINK 0x53..0x5b -> ShengPenState IORegistry dict) into ShengBattery.cpp."""
    copy_asset(ASSETS / "ShengPenPower.h", device / "package/ShengPenPower.h", "ShengPenPower.h")

    bat = device / "package/ShengBattery.cpp"

    replace_once(
        bat,
        "#include \"ShengPowerPolicy.h\"\n",
        "#include \"ShengPowerPolicy.h\"\n"
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "#include \"ShengPenPower.h\"\n"
        "#endif\n",
        "ShengBattery.cpp include ShengPenPower.h",
    )

    replace_once(
        bat,
        "    int rootAcSent = -1;    // the AC state last sent to IOPMrootDomain, -1 until first known reading\n",
        "    int rootAcSent = -1;    // the AC state last sent to IOPMrootDomain, -1 until first known reading\n"
        "    ShengPenPower penPower = {};\n"
        "    IOTimerEventSource *penTimer = nullptr;\n"
        "    bool penPowerEnabled = false;\n"
        "    uint32_t penLastHall = 0xffffffffu;\n"
        "    static constexpr uint32_t kPenPollMs = 2000u, kPenRequestMs = 500u;\n"
        "    void publishPenState() {\n"
        "        OSDictionary *dict = OSDictionary::withCapacity(16);\n"
        "        if (!dict) return;\n"
        "        const auto putU32 = [&](const char *k, uint32_t v) {\n"
        "            OSNumber *n = OSNumber::withNumber((unsigned long long)v, 32);\n"
        "            if (n) { dict->setObject(k, n); n->release(); }\n"
        "        };\n"
        "        const auto putU64 = [&](const char *k, uint64_t v) {\n"
        "            OSNumber *n = OSNumber::withNumber((unsigned long long)v, 64);\n"
        "            if (n) { dict->setObject(k, n); n->release(); }\n"
        "        };\n"
        "        putU32(\"Version\", 1u);\n"
        "        putU32(\"Sequence\", penPower.sequence);\n"
        "        putU64(\"SampleTimeMs\", penPower.sampled_ms);\n"
        "        putU32(\"ValidMask\", penPower.valid);\n"
        "        putU32(\"Errors\", penPower.errors);\n"
        "        putU32(\"LastResult\", (uint32_t)penPower.last_result);\n"
        "        static const char *const kPenNames[PenPowerFields] = {\n"
        "            \"PenMacLow\", \"PenMacHigh\", \"TxIout\", \"TxVout\", \"Soc\",\n"
        "            \"Hall3\", \"Hall4\", \"TxState\", \"PlaceError\"\n"
        "        };\n"
        "        for (unsigned i = 0; i < PenPowerFields; ++i) {\n"
        "            if ((penPower.valid >> i) & 1u) putU32(kPenNames[i], penPower.value[i]);\n"
        "        }\n"
        "        setProperty(\"ShengPenState\", dict);\n"
        "        dict->release();\n"
        "        const uint32_t hallBits = (((penPower.valid >> PenHall3) & 1u) ? (penPower.value[PenHall3] & 0xffffu) : 0xffffu) |\n"
        "            ((((penPower.valid >> PenHall4) & 1u) ? (penPower.value[PenHall4] & 0xffffu) : 0xffffu) << 16);\n"
        "        if (hallBits != penLastHall) {\n"
        "            penLastHall = hallBits;\n"
        "            messageClients(kIOMessageServicePropertyChange);\n"
        "        }\n"
        "    }\n"
        "    static void penAction(OSObject *owner, IOTimerEventSource *sender) {\n"
        "        ShengBattery *self = OSDynamicCast(ShengBattery, owner);\n"
        "        if (!self || !self->wasUp || !self->penPowerEnabled) return;\n"
        "        if (!self->systemSleeping) {\n"
        "            pen_power_begin(&self->penPower, chargeNowMs());\n"
        "            self->pump();\n"
        "        }\n"
        "        sender->setTimeoutMS(kPenPollMs);\n"
        "    }\n",
        "ShengBattery.cpp add ShengPenPower members, publishPenState & penAction",
    )

    replace_once(
        bat,
        "        if (auth.pending || bm.in_flight || bm.limit_in_flight || bm.keyboard_in_flight >= 0 ||\n"
        "            bm.suspend_in_flight >= 0 || bm.thermal_in_flight >= 0 || bm.fcc_in_flight != 0u) return;\n",
        "        if (auth.pending || bm.in_flight || bm.limit_in_flight || bm.keyboard_in_flight >= 0 ||\n"
        "            bm.suspend_in_flight >= 0 || bm.thermal_in_flight >= 0 || bm.fcc_in_flight != 0u) return;\n"
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "        if (penPowerEnabled && penPower.in_flight) return;\n"
        "#endif\n",
        "ShengBattery.cpp guard pump() while penPower request is in flight",
    )

    replace_once(
        bat,
        "        if (!n) {\n"
        "            const uint32_t delay = sheng_charge_auth_wait_ms(&auth, chargeNowMs());\n"
        "            if (delay) authTimer->setTimeoutMS(delay);\n"
        "        }\n"
        "        if (!n) return;\n",
        "        if (!n) {\n"
        "            const uint32_t delay = sheng_charge_auth_wait_ms(&auth, chargeNowMs());\n"
        "            if (delay) authTimer->setTimeoutMS(delay);\n"
        "        }\n"
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "        if (!n && penPowerEnabled) {\n"
        "            n = pen_power_next(&penPower, out);\n"
        "            if (n) {\n"
        "                if (sheng_adsp_send(channel, out, n)) native_battery_stats[15] = native_battery_stats[15] + 1;\n"
        "                request->setTimeoutMS(kPenRequestMs);\n"
        "                return;\n"
        "            }\n"
        "        }\n"
        "#endif\n"
        "        if (!n) return;\n",
        "ShengBattery.cpp send penPower GLINK requests below battery/auth in pump()",
    )

    replace_once(
        bat,
        "                sheng_battmgr_init(&self->bm);\n"
        "                sheng_charge_auth_init(&self->auth, self->chargeAuthEnabled ? &kChargeCrypto : nullptr);\n",
        "                sheng_battmgr_init(&self->bm);\n"
        "                sheng_charge_auth_init(&self->auth, self->chargeAuthEnabled ? &kChargeCrypto : nullptr);\n"
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "                if (self->penTimer) self->penTimer->cancelTimeout();\n"
        "                if (self->penPowerEnabled) { pen_power_invalidate(&self->penPower); self->publishPenState(); }\n"
        "#endif\n",
        "ShengBattery.cpp invalidate penPower on channelLost",
    )

    replace_once(
        bat,
        "                sheng_battmgr_refresh(&self->bm, 1);\n"
        "                self->pump();\n"
        "                self->refresh->setTimeoutMS(kRefreshMs);\n",
        "                sheng_battmgr_refresh(&self->bm, 1);\n"
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "                if (self->penPowerEnabled && self->penTimer) {\n"
        "                    pen_power_begin(&self->penPower, chargeNowMs());\n"
        "                    self->penTimer->setTimeoutMS(kPenPollMs);\n"
        "                }\n"
        "#endif\n"
        "                self->pump();\n"
        "                self->refresh->setTimeoutMS(kRefreshMs);\n",
        "ShengBattery.cpp start penPower polling when PMIC GLINK comes up",
    )

    replace_once(
        bat,
        "                sheng_battmgr_init(&self->bm); self->bm.sdp_limit_ua = self->sdpLimit;\n"
        "                sheng_charge_auth_init(&self->auth, self->chargeAuthEnabled ? &kChargeCrypto : nullptr);\n",
        "                sheng_battmgr_init(&self->bm); self->bm.sdp_limit_ua = self->sdpLimit;\n"
        "                sheng_charge_auth_init(&self->auth, self->chargeAuthEnabled ? &kChargeCrypto : nullptr);\n"
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "                if (self->penTimer) self->penTimer->cancelTimeout();\n"
        "                if (self->penPowerEnabled) { pen_power_invalidate(&self->penPower); self->publishPenState(); }\n"
        "#endif\n",
        "ShengBattery.cpp invalidate penPower on channel down",
    )

    replace_once(
        bat,
        "            if (sheng_charge_auth_receive(&self->auth, data, length, chargeNowMs())) {\n"
        "                self->request->cancelTimeout();\n"
        "                if (self->auth.state == ChargeDiagnostics && !self->auth.diagnostic_cursor)\n"
        "                    sheng_battmgr_refresh(&self->bm, 1);\n"
        "                self->handle(BmAnswer);\n"
        "                continue;\n"
        "            }\n",
        "            if (sheng_charge_auth_receive(&self->auth, data, length, chargeNowMs())) {\n"
        "                self->request->cancelTimeout();\n"
        "                if (self->auth.state == ChargeDiagnostics && !self->auth.diagnostic_cursor)\n"
        "                    sheng_battmgr_refresh(&self->bm, 1);\n"
        "                self->handle(BmAnswer);\n"
        "                continue;\n"
        "            }\n"
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "            if (self->penPowerEnabled && self->penPower.in_flight) {\n"
        "                const int pr = pen_power_receive(&self->penPower, data, length, chargeNowMs());\n"
        "                if (pr) {\n"
        "                    self->request->cancelTimeout();\n"
        "                    if (pr == 2) self->publishPenState();\n"
        "                    self->pump();\n"
        "                    continue;\n"
        "                }\n"
        "            }\n"
        "#endif\n",
        "ShengBattery.cpp receive penPower GLINK replies",
    )

    replace_once(
        bat,
        "        if (self->auth.pending) {\n"
        "            sheng_charge_auth_timeout(&self->auth, chargeNowMs()); self->handle(BmAnswer); return;\n"
        "        }\n",
        "        if (self->auth.pending) {\n"
        "            sheng_charge_auth_timeout(&self->auth, chargeNowMs()); self->handle(BmAnswer); return;\n"
        "        }\n"
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "        if (self->penPowerEnabled && self->penPower.in_flight) {\n"
        "            if (pen_power_timeout(&self->penPower, chargeNowMs()) == 2) self->publishPenState();\n"
        "            self->pump();\n"
        "            return;\n"
        "        }\n"
        "#endif\n",
        "ShengBattery.cpp handle penPower request timeout",
    )

    replace_once(
        bat,
        "        chargeThermalTimer = IOTimerEventSource::timerEventSource(this, &ShengBattery::chargeThermalAction);\n",
        "        chargeThermalTimer = IOTimerEventSource::timerEventSource(this, &ShengBattery::chargeThermalAction);\n"
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "        pen_power_init(&penPower);\n"
        "        uint32_t penArg = 0;\n"
        "        PE_parse_boot_argn(\"touch-pen\", &penArg, sizeof penArg);\n"
        "        penPowerEnabled = (penArg >= 1u && penArg <= 3u);\n"
        "        if (penPowerEnabled) {\n"
        "            penTimer = IOTimerEventSource::timerEventSource(this, &ShengBattery::penAction);\n"
        "            if (!penTimer || loop->addEventSource(penTimer) != kIOReturnSuccess) {\n"
        "                OSSafeReleaseNULL(penTimer);\n"
        "                penPowerEnabled = false;\n"
        "            }\n"
        "        }\n"
        "#endif\n",
        "ShengBattery.cpp initialize penTimer when touch-pen != 0",
    )


def patch_build_scripts(device: Path) -> None:
    """Register new stylus headers in build-gop-legacy-display-27.py source tracking."""
    gop = device / "scripts/build-gop-legacy-display-27.py"
    replace_once(
        gop,
        "            'ShengBattery.cpp', 'ShengBattmgr.c', 'ShengBattmgr.h', 'ShengAdc5Gen3.h', 'ShengChargeThermal.h',\n",
        "            'ShengBattery.cpp', 'ShengBattmgr.c', 'ShengBattmgr.h', 'ShengAdc5Gen3.h', 'ShengChargeThermal.h',\n"
        "            'ShengPenPower.h', 'TouchPen.h', 'TouchPenStroke.h',\n",
        "build-gop-legacy-display-27.py track stylus headers in sources",
    )


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--device", type=Path, required=True, help="UniXNU-sheng checkout")
    ap.add_argument("--unixnu", type=Path, required=False, help="UniXNU checkout (reserved)")
    args = ap.parse_args()

    device = args.device.resolve()
    patch_novatek(device)
    patch_sheng_hid_input(device)
    patch_hid_probe(device)
    patch_touch_probe(device)
    patch_boot_diag(device)
    patch_sheng_battery(device)
    patch_build_scripts(device)
    print("[VERIFIED] Xiaomi Focus Stylus 1st-Gen (M80p) opt-in patches applied cleanly (default touch-pen=0).")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
