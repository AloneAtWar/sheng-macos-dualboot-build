#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Apply opt-in Xiaomi Focus Stylus 1st-Gen (M80p) patches to UniXNU-sheng.

Design constraints:
- 100% upstreamable, zero dual-boot coupling, zero private blobs.
- Opt-in default-off (`touch-pen=0` leaves v1.0.0 behavior untouched).
- Strict license boundaries:
  * ShengNovatekTouch: Apache-2.0
  * UniXNU-sheng / ShengHidInput / QcaBluetooth public API & adv fixup: BSD-2-Clause-Patent
  * QcaBluetooth core (`qbt_internal.h` / `qbt_core.c` / `qbt_linux.c`): GPL-2.0-only (calls clean-room BSD header)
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


def write_text_if_changed(dst: Path, content: str, label: str) -> None:
    dst.parent.mkdir(parents=True, exist_ok=True)
    if dst.is_file() and dst.read_text(encoding="utf-8") == content:
        print(f"[SKIP] {dst}: {label} unchanged")
        return
    dst.write_text(content, encoding="utf-8", newline="\n")
    print(f"[OK]   {dst}: wrote {label}")


def patch_novatek(device: Path) -> None:
    """Apache-2.0 updates to ShengNovatekTouch (NvtProtocol.h / NvtProtocol.c)."""
    nvt_h = device / "drivers/ShengNovatekTouch/NvtProtocol.h"
    nvt_c = device / "drivers/ShengNovatekTouch/NvtProtocol.c"

    replace_once(
        nvt_h,
        "int nvt_start_scanning(struct nvt_chip *c, struct nvt_fw_info *info);\n",
        "// Enable/disable active stylus scanning: model != 0 sends custom cmd 0x04=0x01 then {0x7b, model};\n"
        "// model == 0 sends {0x7b, 0x00} then restores finger-only THP mode (0x04=0x00).\n"
        "int nvt_set_pen_mode(struct nvt_chip *c, uint8_t model);\n"
        "// lock_finger_mode != 0 matches nvt_start_scanning(); 0 omits finger-lock 0x04=0x00 and standard doze 0x01=0x02.\n"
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
        "    if (model) {\n"
        "        int r = nvt_set_custom_cmd(c, 0x04, 0x01);       // enable THP active stylus scan before model select\n"
        "        if (r) return r;\n"
        "    }\n"
        "    const uint8_t cmd[2] = { 0x7bU, model };\n"
        "    const uint32_t addr = c->map->event_buf + NVT_EVENT_HOST_CMD;\n"
        "    int acked = 0;\n"
        "    for (int tries = 0; tries < 3; ++tries) {\n"
        "        int r = nvt_write(c, addr, cmd, sizeof(cmd));\n"
        "        if (r) return r;\n"
        "        delay(c, 11);\n"
        "        uint8_t st = 0xffU;\n"
        "        r = nvt_read(c, addr, &st, 1);\n"
        "        if (r) return r;\n"
        "        if (!st) {\n"
        "            acked = 1;\n"
        "            break;\n"
        "        }\n"
        "    }\n"
        "    if (!acked) return NVT_ERR_TIMEOUT;\n"
        "    if (!model) return nvt_set_custom_cmd(c, 0x04, 0x00); // restore finger-only THP matrix scan mode\n"
        "    return 0;\n"
        "}\n"
        "int nvt_start_scanning_ex(struct nvt_chip *c, struct nvt_fw_info *info, int lock_finger_mode) {\n"
        "    int r=nvt_get_fw_info(c,info);                 // a bad info block is reported but does not stop the sequence\n"
        "    int info_err=r;\n"
        "    if (r==NVT_ERR_BUS) return r;\n"
        "    if (lock_finger_mode && (r=nvt_set_custom_cmd(c,0x04,0x00))) return r;   // keep controller in finger THP matrix scan mode\n"
        "    if ((r=nvt_set_custom_cmd(c,0x19,0x00))) return r;   // idle baseline update\n"
        "    if ((r=nvt_set_doze_delay(c,120))) return r;\n"
        "    if (lock_finger_mode && (r=nvt_set_custom_cmd(c,0x01,0x02))) return r;   // doze mode (omit for active stylus scan)\n"
        "    return info_err;\n"
        "}\n"
        "int nvt_start_scanning(struct nvt_chip *c, struct nvt_fw_info *info) {\n"
        "    return nvt_start_scanning_ex(c, info, 1);\n"
        "}\n",
        "NvtProtocol.c implement nvt_set_pen_mode & nvt_start_scanning_ex",
    )

    nvt_test = device / "drivers/ShengNovatekTouch/Test/nvt-protocol.c"
    if nvt_test.is_file():
        replace_once(
            nvt_test,
            "static unsigned delays,cmd_busy_polls,seq_log_n;static uint32_t seq_log[8];\n",
            "static unsigned delays,cmd_busy_polls,pen_cmd_busy_polls,seq_log_n;static uint32_t seq_log[16],seq_val[16];\n",
            "Test/nvt-protocol.c extend seq_log/seq_val and pen_cmd_busy_polls",
        )
        replace_once(
            nvt_test,
            "    if(addr==0x11C400+0x50 && n==5 && d[0]==0xbf){mem[addr]=cmd_busy_polls?0xbf:0;if(!cmd_busy_polls&&seq_log_n<8)seq_log[seq_log_n++]=d[1];}\n"
            "    if(addr==0x113718&&seq_log_n<8)seq_log[seq_log_n++]=addr;\n",
            "    if(addr==0x11C400+0x50 && n==5 && d[0]==0xbf){mem[addr]=cmd_busy_polls?0xbf:0;if(!cmd_busy_polls&&seq_log_n<16){seq_log[seq_log_n]=d[1];seq_val[seq_log_n++]=(uint32_t)d[3]|((uint32_t)d[4]<<8);}}\n"
            "    if(addr==0x11C400+0x50 && n==2 && d[0]==0x7b){mem[addr]=pen_cmd_busy_polls?0x7b:0;if(!pen_cmd_busy_polls&&seq_log_n<16){seq_log[seq_log_n]=0x7b;seq_val[seq_log_n++]=d[1];}}\n"
            "    if(addr==0x113718&&seq_log_n<16){seq_log[seq_log_n]=addr;seq_val[seq_log_n++]=(uint32_t)d[0]|((uint32_t)(n>1?d[1]:0)<<8);}\n",
            "Test/nvt-protocol.c log custom cmd values & 0x7b pen mode",
        )
        replace_once(
            nvt_test,
            "        if(a==0x11C400+0x50 && v==0xbf){if(cmd_busy_polls){--cmd_busy_polls;}else{mem[a]=0;v=0;}}\n",
            "        if(a==0x11C400+0x50 && v==0xbf){if(cmd_busy_polls){--cmd_busy_polls;}else{mem[a]=0;v=0;}}\n"
            "        if(a==0x11C400+0x50 && v==0x7b){if(pen_cmd_busy_polls){--pen_cmd_busy_polls;}else{mem[a]=0;v=0;}}\n",
            "Test/nvt-protocol.c poll 0x7b pen mode ack",
        )
        replace_once(
            nvt_test,
            "        unsigned d0=delays;cmd_busy_polls=0;seq_log_n=0;assert(!nvt_start_scanning(&chip,&info));\n"
            "        assert(seq_log_n==4&&seq_log[0]==0x04&&seq_log[1]==0x19&&seq_log[2]==0x113718&&seq_log[3]==0x01&&delays>d0);\n",
            "        unsigned d0=delays;cmd_busy_polls=0;pen_cmd_busy_polls=0;seq_log_n=0;assert(!nvt_start_scanning(&chip,&info));\n"
            "        assert(seq_log_n==4&&seq_log[0]==0x04&&seq_val[0]==0x00&&seq_log[1]==0x19&&seq_val[1]==0x00&&seq_log[2]==0x113718&&seq_val[2]==120&&seq_log[3]==0x01&&seq_val[3]==0x02&&delays>d0);\n"
            "        cmd_busy_polls=0;pen_cmd_busy_polls=0;seq_log_n=0;assert(!nvt_start_scanning_ex(&chip,&info,1));\n"
            "        assert(seq_log_n==4&&seq_log[0]==0x04&&seq_val[0]==0x00&&seq_log[1]==0x19&&seq_val[1]==0x00&&seq_log[2]==0x113718&&seq_val[2]==120&&seq_log[3]==0x01&&seq_val[3]==0x02);\n"
            "        // Opt-in stylus scan start omits BOTH cmd 0x04 finger lock and standard doze 0x01=0x02 while preserving 0x19 and doze delay.\n"
            "        assert(NVT_DATA_TYPE_STYLUS==NVT_DATA_TYPE_AUX);\n"
            "        cmd_busy_polls=0;pen_cmd_busy_polls=0;seq_log_n=0;assert(!nvt_start_scanning_ex(&chip,&info,0));\n"
            "        assert(seq_log_n==2&&seq_log[0]==0x19&&seq_val[0]==0x00&&seq_log[1]==0x113718&&seq_val[1]==120);\n"
            "        // Active stylus pen-mode command: model != 0 emits 0x04=0x01 BEFORE {0x7b, model}; model == 0 emits {0x7b, 0x00} then restores 0x04=0x00.\n"
            "        assert(nvt_set_pen_mode(NULL,1)==NVT_ERR_PARAM);\n"
            "        {struct nvt_chip unmapped=chip;unmapped.map=NULL;assert(nvt_set_pen_mode(&unmapped,1)==NVT_ERR_PARAM);}\n"
            "        cmd_busy_polls=0;pen_cmd_busy_polls=0;seq_log_n=0;assert(!nvt_set_pen_mode(&chip,1));\n"
            "        assert(seq_log_n==2&&seq_log[0]==0x04&&seq_val[0]==0x01&&seq_log[1]==0x7b&&seq_val[1]==1&&mem[ev+0x51]==1);\n"
            "        // Disable pen mode (model == 0): {0x7b, 0x00} followed by 0x04=0x00 finger-only lock.\n"
            "        cmd_busy_polls=0;pen_cmd_busy_polls=0;seq_log_n=0;assert(!nvt_set_pen_mode(&chip,0));\n"
            "        assert(seq_log_n==2&&seq_log[0]==0x7b&&seq_val[0]==0&&seq_log[1]==0x04&&seq_val[1]==0x00);\n"
            "        // Retry/ACK on {0x7b, model} after 0x04=0x01 succeeds.\n"
            "        cmd_busy_polls=0;pen_cmd_busy_polls=1;seq_log_n=0;assert(!nvt_set_pen_mode(&chip,2));\n"
            "        assert(seq_log_n==2&&seq_log[0]==0x04&&seq_val[0]==0x01&&seq_log[1]==0x7b&&seq_val[1]==2&&mem[ev+0x51]==2);\n"
            "        // Timeout on {0x7b, model} after 0x04=0x01 succeeds.\n"
            "        cmd_busy_polls=0;pen_cmd_busy_polls=9;seq_log_n=0;assert(nvt_set_pen_mode(&chip,1)==NVT_ERR_TIMEOUT);\n"
            "        assert(seq_log_n==1&&seq_log[0]==0x04&&seq_val[0]==0x01);\n"
            "        // Timeout on 0x04=0x01 fails immediately without sending {0x7b, model}.\n"
            "        cmd_busy_polls=9;pen_cmd_busy_polls=0;seq_log_n=0;assert(nvt_set_pen_mode(&chip,1)==NVT_ERR_TIMEOUT);\n"
            "        assert(seq_log_n==0);\n"
            "        // Bus error during 0x04=0x01 propagates NVT_ERR_BUS without sending {0x7b, model}.\n"
            "        cmd_busy_polls=0;pen_cmd_busy_polls=0;seq_log_n=0;bus_fault_at=(int)bus_calls+1;\n"
            "        assert(nvt_set_pen_mode(&chip,1)==NVT_ERR_BUS&&seq_log_n==0);\n"
            "        bus_fault_at=-1;cmd_busy_polls=0;pen_cmd_busy_polls=0;\n",
            "Test/nvt-protocol.c add nvt_start_scanning_ex & nvt_set_pen_mode tests",
        )


def patch_sheng_hid_input(device: Path) -> None:
    """BSD-2-Clause-Patent updates to ShengHidInput (NativeHidInput.cpp + PenBlePressure.h + PenBleProfile.h)."""
    copy_asset(
        ASSETS / "PenBlePressure.h",
        device / "drivers/ShengHidInput/PenBlePressure.h",
        "PenBlePressure.h",
    )
    copy_asset(
        ASSETS / "PenBleProfile.h",
        device / "drivers/ShengHidInput/PenBleProfile.h",
        "PenBleProfile.h",
    )
    copy_asset(
        ASSETS / "ShengPenHidCore.h",
        device / "drivers/ShengHidInput/ShengPenHidCore.h",
        "ShengPenHidCore.h (for ShengHidInput)",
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
        "#include \"PenBleProfile.h\"\n"
        "#include \"ShengPenHidCore.h\"\n"
        "#if defined(NATIVE_HID_SOURCE_API) && NATIVE_HID_SOURCE_API\n"
        "#include <IOKit/hid/IOHIDElement.h>\n"
        "#endif\n"
        "#endif\n",
        "NativeHidInput.cpp includes for penBle, PenBlePressure.h & PenBleProfile.h",
    )

    pen_block = """#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
// Report 4: Digitizer / Pen / Stylus (12-byte report: ID + flags + X + Y + Pressure + TiltX16 + TiltY16).
// Physical dimensions match the 12.4" 3:2 panel (262.1 mm x 174.7 mm in 0.1 mm units).
// Tip Pressure LogicalMax=4095 matches M80p 4096-level range; X/Y Tilt use 16-bit
// signed Logical -32767..+32767 (Physical -90..+90 deg) for macOS NSEvent.tilt [-1..+1].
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
    0x05,0x0d,0x09,0x30,0x15,0x00,0x26,0xff,0x0f,0x75,0x10,0x95,0x01,0x81,0x02,
    0x09,0x3d,0x09,0x3e,0x16,0x01,0x80,0x26,0xff,0x7f,0x35,0xa6,0x45,0x5a,0x65,0x14,
    0x75,0x10,0x95,0x02,0x81,0x02,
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
// Pure-kernel observer for BLE stylus IOHIDUserDevice instances defined in
// kPenBleProfiles[] (PenBleProfile.h): workloop-serialized reads of live
// pressure and button input reports from kIOHIDInputReportElementsKey.
namespace penBle {
constexpr unsigned kMaxDevices = 4;
constexpr uint64_t kPressureTimeoutNs = 500000000ull;

struct Slot {
    IOHIDDevice *device;
    const PenBleProfile *profile;
    IOHIDElement *pressureReport;
    IOHIDElement *buttonReport;
    uint32_t vid;
    uint32_t pid;
};

struct ReadState {
    const PenBleProfile *profile;
    IOHIDElement *pressureReport;
    IOHIDElement *buttonReport;
    bool hasPressure;
    uint32_t pressure;
    uint32_t rawPressure;
    uint32_t r5Len;
    uint64_t timestamp;
    uint8_t r5Sample[8];
    bool hasReport2;
    uint32_t r2Len;
    uint64_t r2Timestamp;
    uint32_t buttons;
    uint32_t key;
};

static IOLock *gLock;
static IONotifier *gMatchNotifier;
static IONotifier *gTermNotifier;
static Slot gSlots[kMaxDevices];
static unsigned gSlotCount;
static uint64_t gTimeoutTicks;
static uint64_t gLastReportTs;
static uint64_t gLastReport2Ts;
static uint32_t gPrevButtons;
static ShengPenBleDiag gDiag;

static IOHIDElement *asElement(OSObject *obj) {
    return obj && obj->metaCast("IOHIDElement") ? static_cast<IOHIDElement *>(obj) : nullptr;
}
static IOHIDDevice *asHidDevice(IOService *svc) {
    return svc && svc->metaCast("IOHIDDevice") ? static_cast<IOHIDDevice *>(svc) : nullptr;
}
static const PenBleProfile *matchProfile(IOHIDDevice *device, uint32_t *vidOut, uint32_t *pidOut) {
    if (!device) return nullptr;
    OSObject *vidObj = device->copyProperty("VendorID");
    OSObject *pidObj = device->copyProperty("ProductID");
    OSObject *trObj  = device->copyProperty("Transport");
    OSNumber *vid = OSDynamicCast(OSNumber, vidObj);
    OSNumber *pid = OSDynamicCast(OSNumber, pidObj);
    OSString *tr  = OSDynamicCast(OSString, trObj);
    const PenBleProfile *profile = nullptr;
    uint32_t v = 0, p = 0;
    if (vid && pid && tr &&
        (tr->isEqualTo("Bluetooth") || tr->isEqualTo("Bluetooth Low Energy") ||
         tr->isEqualTo("BluetoothLowEnergy"))) {
        v = vid->unsigned32BitValue();
        p = pid->unsigned32BitValue();
        profile = pen_ble_profile_match(v, p);
    }
    if (profile) {
        if (vidOut) *vidOut = v;
        if (pidOut) *pidOut = p;
    }
    OSSafeReleaseNULL(trObj);
    OSSafeReleaseNULL(pidObj);
    OSSafeReleaseNULL(vidObj);
    return profile;
}
static void releaseSlot(Slot &slot) {
    OSSafeReleaseNULL(slot.pressureReport);
    OSSafeReleaseNULL(slot.buttonReport);
    OSSafeReleaseNULL(slot.device);
    slot.profile = nullptr;
    slot.vid = 0;
    slot.pid = 0;
}
static bool onMatched(void *, void *, IOService *service, IONotifier *) {
    IOHIDDevice *device = asHidDevice(service);
    uint32_t vid = 0, pid = 0;
    const PenBleProfile *profile = matchProfile(device, &vid, &pid);
    if (!profile) return true;
    IOHIDElement *pressureReport = nullptr;
    IOHIDElement *buttonReport = nullptr;
    if (OSObject *raw = device->copyProperty(kIOHIDInputReportElementsKey)) {
        if (OSArray *arr = OSDynamicCast(OSArray, raw)) {
            for (unsigned i = 0; i < arr->getCount(); ++i) {
                IOHIDElement *elem = asElement(arr->getObject(i));
                if (!elem) continue;
                const uint32_t rid = elem->getReportID();
                if (profile->pressure_report_id && rid == profile->pressure_report_id && !pressureReport) {
                    pressureReport = elem;
                    pressureReport->retain();
                } else if (profile->button_report_id && rid == profile->button_report_id && !buttonReport) {
                    buttonReport = elem;
                    buttonReport->retain();
                }
            }
        }
        raw->release();
    }
    IOLog("[sheng-pen-ble] matched %s vid=0x%x pid=0x%x p=%u b=%u\\n",
          profile->name, vid, pid, pressureReport ? 1u : 0u, buttonReport ? 1u : 0u);
    IOLockLock(gLock);
    ++gDiag.seen;
    gDiag.vid = vid;
    gDiag.pid = pid;
    if (pressureReport || buttonReport) {
        bool exists = false;
        for (unsigned i = 0; i < gSlotCount; ++i) {
            if (gSlots[i].device == device) { exists = true; break; }
        }
        if (!exists && gSlotCount < kMaxDevices) {
            device->retain();
            gSlots[gSlotCount++] = {device, profile, pressureReport, buttonReport, vid, pid};
            pressureReport = buttonReport = nullptr;
        }
        gDiag.attached = gSlotCount;
    }
    IOLockUnlock(gLock);
    OSSafeReleaseNULL(pressureReport);
    OSSafeReleaseNULL(buttonReport);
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
    if (!st || !st->profile) return kIOReturnBadArgument;
    if (st->pressureReport) {
        const uint64_t ts = st->pressureReport->getTimeStamp();
        if (OSData *data = st->pressureReport->getDataValue()) {
            const size_t len = data->getLength();
            const uint8_t *bytes = static_cast<const uint8_t *>(data->getBytesNoCopy());
            st->r5Len = static_cast<uint32_t>(len);
            if (bytes && len) {
                const size_t copyLen = len < 8u ? len : 8u;
                for (size_t k = 0; k < copyLen; ++k) st->r5Sample[k] = bytes[k];
                for (size_t k = copyLen; k < 8u; ++k) st->r5Sample[k] = 0u;
            }
            uint32_t pressure = 0, raw = 0;
            if (pen_ble_profile_decode_pressure(st->profile, st->profile->pressure_report_id,
                                                bytes, len, &pressure, &raw)) {
                st->hasPressure = true;
                st->pressure = pressure;
                st->rawPressure = raw;
                st->timestamp = ts;
            }
        }
    }
    if (st->buttonReport) {
        const uint64_t ts2 = st->buttonReport->getTimeStamp();
        if (OSData *data = st->buttonReport->getDataValue()) {
            const size_t len = data->getLength();
            st->r2Len = static_cast<uint32_t>(len);
            uint32_t btns = 0, key = 0;
            if (pen_ble_profile_decode_buttons(st->profile,
                                               static_cast<const uint8_t *>(data->getBytesNoCopy()),
                                               len, &btns, &key)) {
                st->hasReport2 = true;
                st->r2Timestamp = ts2;
                st->buttons = btns;
                st->key = key;
            }
        }
    }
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
        if (local[i].pressureReport) local[i].pressureReport->retain();
        if (local[i].buttonReport) local[i].buttonReport->retain();
    }
    IOLockUnlock(gLock);
    uint32_t pressure = 0, raw = 0, r5Len = 0, r2Len = 0, buttons = 0, key = 0;
    uint64_t bestTs = 0, bestR2Ts = 0;
    uint8_t r5Sample[8] = {};
    bool gotPressure = false, gotR2 = false;
    for (unsigned i = 0; i < count; ++i) {
        IOWorkLoop *wl = local[i].device ? local[i].device->getWorkLoop() : nullptr;
        if (!wl) continue;
        ReadState st = {};
        st.profile = local[i].profile;
        st.pressureReport = local[i].pressureReport;
        st.buttonReport = local[i].buttonReport;
        if (wl->runAction(&readDeviceAction, local[i].device, &st) == kIOReturnSuccess) {
            if (st.r5Len) r5Len = st.r5Len;
            if (st.r2Len) r2Len = st.r2Len;
            if (st.hasPressure && (!gotPressure || st.timestamp >= bestTs)) {
                gotPressure = true;
                pressure = st.pressure;
                raw = st.rawPressure;
                bestTs = st.timestamp;
                for (unsigned k = 0; k < 8u; ++k) r5Sample[k] = st.r5Sample[k];
            }
            if (st.hasReport2) {
                buttons |= st.buttons;
                if (!gotR2 || st.r2Timestamp >= bestR2Ts) {
                    gotR2 = true;
                    bestR2Ts = st.r2Timestamp;
                    if (st.key) key = st.key;
                }
            }
        }
    }
    IOLockLock(gLock);
    if (r5Len) gDiag.r5Len = r5Len;
    if (r2Len) gDiag.r2Len = r2Len;
    if (gotPressure) {
        gDiag.r5LastRaw = raw;
        gDiag.pressure = pressure;
        for (unsigned k = 0; k < 8u; ++k) gDiag.r5Sample[k] = r5Sample[k];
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
    if (gotR2 && bestR2Ts && bestR2Ts != gLastReport2Ts) {
        ++gDiag.r2Count;
        gLastReport2Ts = bestR2Ts;
        if (key) gDiag.lastKey = key;
    } else {
        const uint32_t rising = buttons & ~gPrevButtons;
        if (rising) {
            ++gDiag.r2Count;
            if (rising & SHENG_PEN_BTN_LOWER) gDiag.lastKey = SHENG_PEN_KEY_LOWER;
            else if (rising & SHENG_PEN_BTN_UPPER) gDiag.lastKey = SHENG_PEN_KEY_UPPER;
            else if (rising & SHENG_PEN_BTN_FOCUS) gDiag.lastKey = SHENG_PEN_KEY_FOCUS;
        }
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
        "        auto *buf=IOBufferMemoryDescriptor::withBytes(payload,12,kIODirectionNone);\n"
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
        "        if(pressure>4095u)pressure=4095u;\n"
        "        const uint16_t utx=static_cast<uint16_t>(sheng_pen_scale_tilt_s16(tx));\n"
        "        const uint16_t uty=static_cast<uint16_t>(sheng_pen_scale_tilt_s16(ty));\n"
        "        auto *pointer=(penMode==3u) ? __atomic_load_n(&penPointerDevice,__ATOMIC_ACQUIRE) : nullptr;\n"
        "        if(pointer && contact) {\n"
        "            PenPointerSample sample{hx,hy,true,true};\n"
        "            return pointer->inputLoop->runAction(&NativeHidInput::penPointerAction,pointer,&sample)==kIOReturnSuccess;\n"
        "        }\n"
        "        if(pointer) {\n"
        "            PenPointerSample sample{hx,hy,inRange,false};\n"
        "            pointer->inputLoop->runAction(&NativeHidInput::penPointerAction,pointer,&sample);\n"
        "        }\n"
        "        unsigned char report[12]={\n"
        "            4u, static_cast<unsigned char>(flags & 0x0fu),\n"
        "            static_cast<unsigned char>(hx), static_cast<unsigned char>(hx>>8),\n"
        "            static_cast<unsigned char>(hy), static_cast<unsigned char>(hy>>8),\n"
        "            static_cast<unsigned char>(pressure), static_cast<unsigned char>(pressure>>8),\n"
        "            static_cast<unsigned char>(utx), static_cast<unsigned char>(utx>>8),\n"
        "            static_cast<unsigned char>(uty), static_cast<unsigned char>(uty>>8)\n"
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
        "extern \"C\" void native_hid_pen_ble_start(void) {\n"
        "#if defined(NATIVE_HID_SOURCE_API) && NATIVE_HID_SOURCE_API\n"
        "    penBle::start();\n"
        "#endif\n"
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
    """Wire touch-pen=<1..6> allocation (NativeHidInput modes 1..3 & ShengPenHidService modes 4..6)."""
    hid_probe = device / "package/HidInputProbe.cpp"

    replace_once(
        hid_probe,
        "extern \"C\" IOService *native_hid_power_key_allocate(void) __attribute__((weak_import));\n",
        "extern \"C\" IOService *native_hid_power_key_allocate(void) __attribute__((weak_import));\n"
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "extern \"C\" IOService *native_hid_pen_allocate(unsigned) __attribute__((weak_import));\n"
        "extern \"C\" IOService *native_hid_pen_pointer_allocate(void) __attribute__((weak_import));\n"
        "extern \"C\" void native_hid_pen_ble_start(void) __attribute__((weak_import));\n"
        "extern \"C\" void sheng_pen_hid_static_init(void) __asm__(\"__GLOBAL__sub_I_ShengPenHidService.cpp\") __attribute__((weak_import));\n"
        "extern \"C\" IOService *sheng_pen_hid_allocate(unsigned, unsigned, unsigned, unsigned) __attribute__((weak_import));\n"
        "#endif\n",
        "HidInputProbe.cpp declare pen & ShengPenHidService allocators",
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

    replace_once(
        hid_probe,
        "        OSSafeReleaseNULL(resource);OSSafeReleaseNULL(match);\n",
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "        unsigned penSvcMode = 0;\n"
        "        if (resource && native_hid_class_sizes[2] == 200 &&\n"
        "            &sheng_pen_hid_static_init && &sheng_pen_hid_allocate &&\n"
        "            PE_parse_boot_argn(\"touch-pen\", &penSvcMode, sizeof(penSvcMode)) &&\n"
        "            (penSvcMode >= 4u && penSvcMode <= 6u)) {\n"
        "            unsigned penModel = 1u, penPmax = 0u, penTiltScale = 2u, penPscale = 1u;\n"
        "            PE_parse_boot_argn(\"touch-pen-model\", &penModel, sizeof(penModel));\n"
        "            PE_parse_boot_argn(\"touch-pen-pmax\", &penPmax, sizeof(penPmax));\n"
        "            PE_parse_boot_argn(\"touch-pen-tilt-scale\", &penTiltScale, sizeof(penTiltScale));\n"
        "            PE_parse_boot_argn(\"touch-pen-pscale\", &penPscale, sizeof(penPscale));\n"
        "            if (penPmax < 256u || penPmax > 65535u) penPmax = (penModel == 2u) ? 8191u : 4095u;\n"
        "            void *penHandle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);\n"
        "            if (penHandle) {\n"
        "                sheng_pen_hid_static_init();\n"
        "                if (OSMetaClass::postModLoad(penHandle) == 0) {\n"
        "                    IOService *penSvc = sheng_pen_hid_allocate(penSvcMode, penPmax, penTiltScale, penPscale);\n"
        "                    const bool penSvcAttached = penSvc && penSvc->metaCast(\"IOHIDEventService\") && penSvc->init() && penSvc->attach(resource);\n"
        "                    if (!penSvcAttached || !penSvc->start(resource)) {\n"
        "                        if (penSvcAttached) penSvc->detach(resource);\n"
        "                        OSSafeReleaseNULL(penSvc);\n"
        "                    } else if (&native_hid_pen_ble_start) {\n"
        "                        native_hid_pen_ble_start();\n"
        "                    }\n"
        "                }\n"
        "            }\n"
        "        }\n"
        "#endif\n"
        "        OSSafeReleaseNULL(resource);OSSafeReleaseNULL(match);\n",
        "HidInputProbe.cpp allocate ShengPenHidService (modes 4..6) and start penBle",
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
        "int sheng_pen_hid_report(int x,int y,unsigned pressure,unsigned flags,int tx,int ty) __attribute__((weak_import));\n"
        "int sheng_pen_hid_active(void) __attribute__((weak_import));\n"
        "uint32_t sheng_pen_hid_event_count(void) __attribute__((weak_import));\n"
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
        "extern \"C\" {\n"
        "volatile uint32_t sheng_pen_tip_down = 180u;\n"
        "volatile uint32_t sheng_pen_tip_up = 80u;\n"
        "volatile uint32_t sheng_pen_ble_stale_ms = 360u;\n"
        "volatile uint32_t sheng_pen_tap_slop = 90u;\n"
        "volatile uint32_t sheng_pen_str_min = 700u;\n"
        "volatile uint32_t sheng_pen_lift_drop = 55u;\n"
        "volatile uint32_t sheng_pen_pscale = 1u;\n"
        "volatile uint32_t sheng_pen_tilt_scale = 2u;\n"
        "volatile uint32_t sheng_pen_pmax = 4095u;\n"
        "volatile uint32_t sheng_pen_barrel_btns = 0u;\n"
        "volatile uint32_t sheng_pen_hover_move = 0u;\n"
        "volatile uint32_t sheng_pen_pre_anchor_str = 850u;\n"
        "volatile uint32_t sheng_pen_filt_min_mhz = 2500u;\n"
        "volatile uint32_t sheng_pen_filt_beta = 150u;\n"
        "volatile uint32_t sheng_pen_decode_min = static_cast<uint32_t>(shengPen::defaultDecodeMin);\n"
        "}\n"
        "namespace {\n"
        "struct PenDiagState {\n"
        "    volatile uint32_t mode, initMode, model, frames1d, decoded, inRange, contact, palmDrop;\n"
        "    volatile int32_t cmdRc, tipX, tipY, tiltX, tiltY, tipStr, tipStrPeak, rawShort, rawLong;\n"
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
        "    const uint32_t svcOn = (&sheng_pen_hid_active && sheng_pen_hid_active()) ? 1u : 0u;\n"
        "    const uint32_t svcEv = &sheng_pen_hid_event_count ? sheng_pen_hid_event_count() : 0u;\n"
        "    int n = snprintf(buf, cap,\n"
        "        \"mode=%u init=%u m=%u cmd=%d svc=%u ev=%u f1d=%u dec=%u rng=%u tip=%u xy=%d,%d tilt=%d,%d palm=%u \"\n"
        "        \"ble=%u/%u r5=%u len=%u raw=%u r2=%u r2len=%u key=0x%x p=%u pmax=%u dt=%ums \"\n"
        "        \"str=%d/%d r5hex=%02x%02x%02x%02x%02x%02x%02x%02x rstr=%d/%d dmin=%u\",\n"
        "        mode,\n"
        "        __atomic_load_n(&gPenDiag.initMode, __ATOMIC_RELAXED),\n"
        "        __atomic_load_n(&gPenDiag.model, __ATOMIC_RELAXED),\n"
        "        __atomic_load_n(&gPenDiag.cmdRc, __ATOMIC_RELAXED),\n"
        "        svcOn, svcEv,\n"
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
        "        ble.r2Count, ble.r2Len, ble.lastKey, ble.pressure, ble.pMax, ble.bleDtMs,\n"
        "        __atomic_load_n(&gPenDiag.tipStr, __ATOMIC_RELAXED),\n"
        "        __atomic_load_n(&gPenDiag.tipStrPeak, __ATOMIC_RELAXED),\n"
        "        ble.r5Sample[0], ble.r5Sample[1], ble.r5Sample[2], ble.r5Sample[3],\n"
        "        ble.r5Sample[4], ble.r5Sample[5], ble.r5Sample[6], ble.r5Sample[7],\n"
        "        __atomic_load_n(&gPenDiag.rawShort, __ATOMIC_RELAXED),\n"
        "        __atomic_load_n(&gPenDiag.rawLong, __ATOMIC_RELAXED),\n"
        "        __atomic_load_n(&sheng_pen_decode_min, __ATOMIC_RELAXED));\n"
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
        "        // touch-pen-init: 0 (default) = M80p active stylus init (0x04=0x01 + {0x7b, model}, skip 0x0f=1 Game Mode);\n"
        "        // 1 = optional A/B toggle that also enables Game Mode (0x0f=1) while awake (never locks 0x04=0x00).\n"
        "        unsigned penMode = 0, penInit = 0, penModel = 1;\n"
        "        int penInitRc = 0;\n"
        "        (void)penModel;\n"
        "        (void)penInitRc;\n"
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "        PE_parse_boot_argn(\"touch-pen\", &penMode, sizeof penMode);\n"
        "        if (penMode > 6u) penMode = 0u;\n"
        "        PE_parse_boot_argn(\"touch-pen-init\", &penInit, sizeof penInit);\n"
        "        if (penInit > 1u) penInit = 0u;\n"
        "        PE_parse_boot_argn(\"touch-pen-model\", &penModel, sizeof penModel);\n"
        "        if (penModel == 0u || penModel > 255u) penModel = 1u;\n"
        "        __atomic_store_n(&gPenDiag.mode, penMode, __ATOMIC_RELEASE);\n"
        "        __atomic_store_n(&gPenDiag.initMode, penInit, __ATOMIC_RELEASE);\n"
        "        __atomic_store_n(&gPenDiag.model, penModel, __ATOMIC_RELEASE);\n"
        "#endif\n"
        "        struct nvt_fw_info info;\n"
        "        r = nvt_start_scanning_ex(&s->chip, &info, penMode == 0u ? 1 : 0);\n"
        "        s->vals[18] = info.fw_ver;\n"
        "        s->vals[19] = info.pid;\n"
        "        s->vals[20] = info.x_num;\n"
        "        s->vals[21] = info.y_num;\n"
        "        if (r && r != NVT_ERR_FW) {fail(10, r); rows(*s); break;}\n"
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "        if (penMode != 0u) {\n"
        "            penInitRc = nvt_set_pen_mode(&s->chip, static_cast<uint8_t>(penModel));\n"
        "            __atomic_store_n(&gPenDiag.cmdRc, penInitRc, __ATOMIC_RELEASE);\n"
        "            IOLog(\"[sheng-pen] init mode=%u init=%u model=%u rc=%d\\n\", penMode, penInit, penModel, penInitRc);\n"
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
        "        unsigned penIdleBleDiv = 0;\n"
        "        const auto dispatchPenReport = [&](int x, int y, unsigned pressure, unsigned flags, int tx, int ty) -> bool {\n"
        "            if (penMode >= 4u) return &sheng_pen_hid_report && sheng_pen_hid_report(x, y, pressure, flags, tx, ty) != 0;\n"
        "            return &native_hid_pen_report && native_hid_pen_report(x, y, pressure, flags, tx, ty);\n"
        "        };\n"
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
        "                (void)dispatchPenReport(out.x, out.y, 0u, 0u, 0, 0);\n"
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
        "                const bool sent = dispatchPenReport(out.x, out.y, out.pressure, flags, out.tx, out.ty);\n"
        "                if (sent) touchTickleUserActivity();\n"
        "                if (!sent && !wasInRange) penStrokeState.inRange = false;\n"
        "            }\n"
        "        };\n"
        "        const auto loadPenStrokeConfig = [&]() -> penStroke::Config {\n"
        "            penStroke::Config cfg = {};\n"
        "            cfg.tipDownThresh = __atomic_load_n(&sheng_pen_tip_down, __ATOMIC_RELAXED);\n"
        "            cfg.tipUpThresh = __atomic_load_n(&sheng_pen_tip_up, __ATOMIC_RELAXED);\n"
        "            cfg.bleStaleMs = __atomic_load_n(&sheng_pen_ble_stale_ms, __ATOMIC_RELAXED);\n"
        "            cfg.tapSlopRaw = __atomic_load_n(&sheng_pen_tap_slop, __ATOMIC_RELAXED);\n"
        "            cfg.tipStrengthMin = __atomic_load_n(&sheng_pen_str_min, __ATOMIC_RELAXED);\n"
        "            cfg.liftStrengthDropPct = __atomic_load_n(&sheng_pen_lift_drop, __ATOMIC_RELAXED);\n"
        "            cfg.preAnchorStr = __atomic_load_n(&sheng_pen_pre_anchor_str, __ATOMIC_RELAXED);\n"
        "            cfg.filtMinMHz = __atomic_load_n(&sheng_pen_filt_min_mhz, __ATOMIC_RELAXED);\n"
        "            cfg.filtBeta = __atomic_load_n(&sheng_pen_filt_beta, __ATOMIC_RELAXED);\n"
        "            return cfg;\n"
        "        };\n"
        "        const auto releasePen = [&](uint64_t nowNs) {\n"
        "            const auto out = penStrokeState.releaseRange(nowNs);\n"
        "            if (out.action == penStroke::Action::ReleaseRange) {\n"
        "                (void)dispatchPenReport(out.x, out.y, 0u, 0u, 0, 0);\n"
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
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "        constexpr unsigned kMaxPenReapplyRetries = 4u;\n"
        "        uint64_t penReapplyBackoffTicks = 0;\n"
        "        nanoseconds_to_absolutetime(500000000ull, &penReapplyBackoffTicks);\n"
        "        bool penModeNeedsReapply = (penMode != 0u && penInitRc != 0);\n"
        "        bool penModeSyncedThisWake = false;\n"
        "        unsigned penReapplyFails = (penMode != 0u && penInitRc != 0) ? 1u : 0u;\n"
        "        uint64_t lastPenReapplyTicks = (penMode != 0u && penInitRc != 0) ? mach_absolute_time() : 0;\n"
        "        const auto armPenReapply = [&]() {\n"
        "            if (penMode != 0u) {\n"
        "                penModeNeedsReapply = true;\n"
        "                penReapplyFails = 0u;\n"
        "                penModeSyncedThisWake = false;\n"
        "            }\n"
        "        };\n"
        "#endif\n"
        "        const auto syncModes = [&]() {\n"
        "            const bool resting = touchResting();\n"
        "            if (penMode == 0u && !fingerModeConfirmed) {\n"
        "                const int rc = nvt_set_custom_cmd(&s->chip, 0x04, 0x00);\n"
        "                appliedCharger = appliedResponse = -1;\n"
        "                if (rc) return rc;\n"
        "                fingerModeConfirmed = true;\n"
        "            }\n"
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "            if (penMode != 0u && !resting && penModeNeedsReapply) {\n"
        "                const uint64_t nowTicks = mach_absolute_time();\n"
        "                const bool throttled = penReapplyFails > 0u &&\n"
        "                    nowTicks >= lastPenReapplyTicks &&\n"
        "                    (nowTicks - lastPenReapplyTicks) < penReapplyBackoffTicks;\n"
        "                if (!throttled) {\n"
        "                    lastPenReapplyTicks = nowTicks;\n"
        "                    const int prc = nvt_set_pen_mode(&s->chip, static_cast<uint8_t>(penModel));\n"
        "                    __atomic_store_n(&gPenDiag.cmdRc, prc, __ATOMIC_RELEASE);\n"
        "                    IOLog(\"[sheng-pen] wake reapply mode=%u init=%u model=%u rc=%d\\n\", penMode, penInit, penModel, prc);\n"
        "                    appliedCharger = appliedResponse = -1;\n"
        "                    if (!prc) {\n"
        "                        penModeNeedsReapply = false;\n"
        "                        penReapplyFails = 0u;\n"
        "                    } else if (++penReapplyFails >= kMaxPenReapplyRetries) {\n"
        "                        penModeNeedsReapply = false;\n"
        "                    }\n"
        "                }\n"
        "            }\n"
        "#endif\n"
        "            const int online = __atomic_load_n(&gTouchCharger, __ATOMIC_ACQUIRE);\n"
        "            if (!resting && online >= 0 && online != appliedCharger &&\n"
        "                !nvt_set_charger_mode(&s->chip, online)) appliedCharger = online;\n"
        "            const int active = highResponse && !resting;\n"
        "            if (active == appliedResponse) return 0;\n"
        "            int rc = nvt_set_custom_cmd(&s->chip, 0x01, active ? 1 : 2);\n"
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "            if (!rc && !active) armPenReapply();\n"
        "#endif\n"
        "            if (!rc && (penMode == 0u || penInit == 1u || !active))\n"
        "                rc = nvt_set_custom_cmd(&s->chip, 0x0f, active ? 1 : 0);\n"
        "            if (!rc) appliedResponse = active;\n"
        "            return rc;\n"
        "        };\n"
        "        const auto restoreScan = [&](bool reload) {\n"
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "            if (penMode != 0u) {\n"
        "                if (penStrokeState.inRange) releasePen(penTicksToNs(mach_absolute_time()));\n"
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
        "                rc = nvt_start_scanning_ex(&s->chip, &info, penMode == 0u ? 1 : 0);\n"
        "                if (rc == NVT_ERR_FW) rc = 0;\n"
        "            }\n"
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "            penModeNeedsReapply = false;\n"
        "            penReapplyFails = 0u;\n"
        "            penModeSyncedThisWake = false;\n"
        "            if (!rc && penMode != 0u) {\n"
        "                const int prc = nvt_set_pen_mode(&s->chip, static_cast<uint8_t>(penModel));\n"
        "                __atomic_store_n(&gPenDiag.cmdRc, prc, __ATOMIC_RELEASE);\n"
        "                penModeSyncedThisWake = lidFeed.lifted && !touchResting();\n"
        "                if (prc) {\n"
        "                    penModeNeedsReapply = true;\n"
        "                    penReapplyFails = 1u;\n"
        "                    lastPenReapplyTicks = mach_absolute_time();\n"
        "                }\n"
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
        "                    const penStroke::Config cfg = loadPenStrokeConfig();\n"
        "                    const auto out = penStrokeState.onTimeoutTick(afterNs, bp, bns, bconn, cfg);\n"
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
        "                } else {\n"
        "                    native_touch_wake_diag[1] = native_touch_wake_diag[1] + 1;\n"
        "                }\n"
        "                // The interrupt is edge-triggered: a line that is already high gives no further edge, so read that frame now.\n"
        "                if ((rd32(s->tlmmIrq.va, 4) & 1) != 0) queueTouchWork(TouchFrameReady);\n"
        "                appliedResponse = appliedCharger = -1;\n"
        "            }\n"
        "            const auto lidAction = touch_lid_feed_step(&lidFeed, touchResting());\n"
        "            if (lidAction == TouchLidLift) {\n"
        "                publish(0, kNoContacts);\n"
        "                hadContacts = false;\n"
        "                native_touch_contacts = 0;\n"
        "            } else if (lidAction == TouchLidRebuild) {\n"
        "                nvt_touch_rebuild(s->core, NVT_REBUILD_LID);\n"
        "                native_touch_filter[1] = native_touch_filter[1] + 1;\n"
        "                lastCounter = 0xffffffffu;\n"
        "                touch_doze_contact(&doze, mach_absolute_time());\n"
        "            }\n"
        "            if ((work & (TouchPowerChanged | TouchDisplayWake | TouchLidChanged)) ||\n"
        "                lidAction == TouchLidLift || lidAction == TouchLidRebuild) syncModes();\n",
        "                } else {\n"
        "                    native_touch_wake_diag[1] = native_touch_wake_diag[1] + 1;\n"
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "                    armPenReapply();\n"
        "#endif\n"
        "                }\n"
        "                // The interrupt is edge-triggered: a line that is already high gives no further edge, so read that frame now.\n"
        "                if ((rd32(s->tlmmIrq.va, 4) & 1) != 0) queueTouchWork(TouchFrameReady);\n"
        "                appliedResponse = appliedCharger = -1;\n"
        "            }\n"
        "            const auto lidAction = touch_lid_feed_step(&lidFeed, touchResting());\n"
        "            if (lidAction == TouchLidLift) {\n"
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "                if (penMode != 0u) {\n"
        "                    if (penStrokeState.inRange) releasePen(penTicksToNs(mach_absolute_time()));\n"
        "                    penStream = false;\n"
        "                    penModeSyncedThisWake = false;\n"
        "                }\n"
        "#endif\n"
        "                publish(0, kNoContacts);\n"
        "                hadContacts = false;\n"
        "                native_touch_contacts = 0;\n"
        "            }\n"
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "            else if (lidAction == TouchLidSkip) {\n"
        "                penModeSyncedThisWake = false;\n"
        "            }\n"
        "#endif\n"
        "            else if (lidAction == TouchLidRebuild) {\n"
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "                if (penMode != 0u) {\n"
        "                    if (penModeSyncedThisWake) penModeSyncedThisWake = false;\n"
        "                    else armPenReapply();\n"
        "                }\n"
        "#endif\n"
        "                nvt_touch_rebuild(s->core, NVT_REBUILD_LID);\n"
        "                native_touch_filter[1] = native_touch_filter[1] + 1;\n"
        "                lastCounter = 0xffffffffu;\n"
        "                touch_doze_contact(&doze, mach_absolute_time());\n"
        "            }\n"
        "            if ((work & (TouchPowerChanged | TouchDisplayWake | TouchLidChanged)) ||\n"
        "                lidAction == TouchLidLift || lidAction == TouchLidRebuild) syncModes();\n"
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "            if (penMode != 0u && penModeNeedsReapply && !touchResting()) {\n"
        "                const uint64_t nowTicks = mach_absolute_time();\n"
        "                if (penReapplyFails == 0u || !lastPenReapplyTicks ||\n"
        "                    (nowTicks >= lastPenReapplyTicks &&\n"
        "                     (nowTicks - lastPenReapplyTicks) >= penReapplyBackoffTicks)) {\n"
        "                    (void)syncModes();\n"
        "                }\n"
        "            }\n"
        "#endif\n",
        "TouchProbe.cpp release pen on lid/panel rest & re-apply pen mode on wake/lid-open",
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
        "                    const penStroke::Config cfg = loadPenStrokeConfig();\n"
        "                    int rawShort = 0, rawLong = 0;\n"
        "                    const int decodeMin = static_cast<int>(__atomic_load_n(&sheng_pen_decode_min, __ATOMIC_RELAXED));\n"
        "                    const bool decoded = shengPen::decode(s->frame + NVT_THP_HEADER_LEN, NVT_THP_PAYLOAD_LEN,\n"
        "                                                          wasInRange, pt, decodeMin, &rawShort, &rawLong);\n"
        "                    __atomic_store_n(&gPenDiag.rawShort, rawShort, __ATOMIC_RELAXED);\n"
        "                    __atomic_store_n(&gPenDiag.rawLong, rawLong, __ATOMIC_RELAXED);\n"
        "                    if (decoded) {\n"
        "                        __atomic_add_fetch(&gPenDiag.decoded, 1u, __ATOMIC_RELAXED);\n"
        "                        __atomic_store_n(&gPenDiag.tipStr, pt.tipStrength, __ATOMIC_RELAXED);\n"
        "                        const auto out = penStrokeState.onFrame(sampleNs, pt.x, pt.y, pt.tiltX, pt.tiltY, bp, bns, bconn, pt.tipStrength, cfg);\n"
        "                        if (penStrokeState.contactPeakStrength > 0) {\n"
        "                            __atomic_store_n(&gPenDiag.tipStrPeak, penStrokeState.contactPeakStrength, __ATOMIC_RELAXED);\n"
        "                        }\n"
        "                        emitPenOutput(out, bb, wasInRange);\n"
        "                    } else if (wasInRange) {\n"
        "                        const auto out = penStrokeState.onMissedFrame(sampleNs, bp, bns, bconn, cfg);\n"
        "                        if (out.action == penStroke::Action::ReleaseRange) penPalmCooldown.arm(sampleNs);\n"
        "                        emitPenOutput(out, bb, wasInRange);\n"
        "                    }\n"
        "                    break;\n"
        "                }\n"
        "                if (penMode != 0u && penStream) {\n"
        "                    const uint64_t exitNs = penTicksToNs(mach_absolute_time());\n"
        "                    if (penStrokeState.inRange) releasePen(exitNs);\n"
        "                    penStream = false;\n"
        "                    penPalmCooldown.arm(exitNs);\n"
        "                }\n"
        "                if (penMode != 0u && (++penIdleBleDiv & 15u) == 0u) {\n"
        "                    uint32_t bp = 0, bb = 0;\n"
        "                    uint64_t bns = 0;\n"
        "                    bool bconn = false;\n"
        "                    samplePenBle(bp, bns, bb, bconn);\n"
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

    replace_once(
        tp,
        "                } else if (action == TouchDozeAttempt) {\n"
        "                    lastDozeAsk = now;\n"
        "                    native_touch_doze[0] = native_touch_doze[0] + 1; native_touch_doze[2] = 0;\n"
        "                    const bool success = nvt_set_custom_cmd(&s->chip, 0x01, 0x02) == 0;\n"
        "                    touch_doze_result(&doze, now, success);\n"
        "                    if (!success) native_touch_doze[1] = native_touch_doze[1] + 1;\n"
        "                }\n"
        "                // Closed-lid and panel-off frames are never processed, so rate-limit doze retries while the controller streams.\n"
        "                if (lidFeed.lifted && now - lastDozeAsk >= dozeAfter) {\n"
        "                    lastDozeAsk = now;\n"
        "                    native_touch_doze[0] = native_touch_doze[0] + 1;\n"
        "                    const bool success = nvt_set_custom_cmd(&s->chip, 0x01, 0x02) == 0;\n"
        "                    touch_doze_result(&doze, now, success);\n"
        "                    if (!success) native_touch_doze[1] = native_touch_doze[1] + 1;\n"
        "                }\n",
        "                } else if (action == TouchDozeAttempt) {\n"
        "                    lastDozeAsk = now;\n"
        "                    native_touch_doze[0] = native_touch_doze[0] + 1; native_touch_doze[2] = 0;\n"
        "                    const bool success = nvt_set_custom_cmd(&s->chip, 0x01, 0x02) == 0;\n"
        "                    touch_doze_result(&doze, now, success);\n"
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "                    if (success) armPenReapply();\n"
        "#endif\n"
        "                    if (!success) native_touch_doze[1] = native_touch_doze[1] + 1;\n"
        "                }\n"
        "                // Closed-lid and panel-off frames are never processed, so rate-limit doze retries while the controller streams.\n"
        "                if (lidFeed.lifted && now - lastDozeAsk >= dozeAfter) {\n"
        "                    lastDozeAsk = now;\n"
        "                    native_touch_doze[0] = native_touch_doze[0] + 1;\n"
        "                    const bool success = nvt_set_custom_cmd(&s->chip, 0x01, 0x02) == 0;\n"
        "                    touch_doze_result(&doze, now, success);\n"
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n"
        "                    if (success) armPenReapply();\n"
        "#endif\n"
        "                    if (!success) native_touch_doze[1] = native_touch_doze[1] + 1;\n"
        "                }\n",
        "TouchProbe.cpp mark penModeNeedsReapply after rest doze retries",
    )


def patch_boot_diag(device: Path) -> None:
    """Export read-only [pen] row in kern.unixnu_disp_diag when touch-pen != 0."""
    bde = device / "package/BootDiagExport.c"

    replace_once(
        bde,
        "extern volatile uint32_t native_touch_wake_diag[6] __attribute__((weak_import));\n",
        "extern volatile uint32_t native_touch_wake_diag[6] __attribute__((weak_import));\n"
        "extern size_t sheng_pen_diag_format(char *buf, size_t cap) __attribute__((weak_import));\n"
        "extern volatile uint32_t sheng_pen_tip_down __attribute__((weak_import));\n"
        "extern volatile uint32_t sheng_pen_tip_up __attribute__((weak_import));\n"
        "extern volatile uint32_t sheng_pen_ble_stale_ms __attribute__((weak_import));\n"
        "extern volatile uint32_t sheng_pen_tap_slop __attribute__((weak_import));\n"
        "extern volatile uint32_t sheng_pen_str_min __attribute__((weak_import));\n"
        "extern volatile uint32_t sheng_pen_lift_drop __attribute__((weak_import));\n"
        "extern volatile uint32_t sheng_pen_pscale __attribute__((weak_import));\n"
        "extern volatile uint32_t sheng_pen_tilt_scale __attribute__((weak_import));\n"
        "extern volatile uint32_t sheng_pen_pmax __attribute__((weak_import));\n"
        "extern volatile uint32_t sheng_pen_barrel_btns __attribute__((weak_import));\n"
        "extern volatile uint32_t sheng_pen_hover_move __attribute__((weak_import));\n"
        "extern volatile uint32_t sheng_pen_pre_anchor_str __attribute__((weak_import));\n"
        "extern volatile uint32_t sheng_pen_filt_min_mhz __attribute__((weak_import));\n"
        "extern volatile uint32_t sheng_pen_filt_beta __attribute__((weak_import));\n"
        "extern volatile uint32_t sheng_pen_decode_min __attribute__((weak_import));\n",
        "BootDiagExport.c declare sheng_pen_diag_format & pen tuning globals",
    )

    replace_once(
        bde,
        "    static const char f_touch2[] BL_DC_STR = \"[touch state] off=%u lid=%u hit=%u ref=%u palm=%u skip=%u reb=%u/%u pin=%u\\n\";\n"
        "    DD_PUT(f_touch2, &native_legacy_panel_off ? native_legacy_panel_off : 0u,\n"
        "           &native_keyboard_lid_closed ? native_keyboard_lid_closed : 0u,\n"
        "           &native_touch_detect ? native_touch_detect[0] : 0u, &native_touch_detect ? native_touch_detect[1] : 0u,\n"
        "           &native_touch_detect ? native_touch_detect[2] : 0u, &native_touch_filter ? native_touch_filter[3] : 0u,\n"
        "           &native_touch_filter ? native_touch_filter[1] : 0u, &native_touch_filter ? native_touch_filter[2] : 0u,\n"
        "           native_touch_pin_level ? native_touch_pin_level() : 2u);\n"
        "  }\n",
        "    static const char f_touch2[] BL_DC_STR = \"[touch state] off=%u lid=%u hit=%u ref=%u palm=%u skip=%u reb=%u/%u pin=%u\\n\";\n"
        "    DD_PUT(f_touch2, &native_legacy_panel_off ? native_legacy_panel_off : 0u,\n"
        "           &native_keyboard_lid_closed ? native_keyboard_lid_closed : 0u,\n"
        "           &native_touch_detect ? native_touch_detect[0] : 0u, &native_touch_detect ? native_touch_detect[1] : 0u,\n"
        "           &native_touch_detect ? native_touch_detect[2] : 0u, &native_touch_filter ? native_touch_filter[3] : 0u,\n"
        "           &native_touch_filter ? native_touch_filter[1] : 0u, &native_touch_filter ? native_touch_filter[2] : 0u,\n"
        "           native_touch_pin_level ? native_touch_pin_level() : 2u);\n"
        "  }\n"
        "  if (&sheng_pen_diag_format) {\n"
        "    char prow[384];\n"
        "    prow[0] = '\\0';\n"
        "    if (sheng_pen_diag_format(prow, sizeof prow) && prow[0]) {\n"
        "      static const char f_pen[] BL_DC_STR = \"[pen] %s\\n\";\n"
        "      DD_PUT(f_pen, prow);\n"
        "    }\n"
        "  }\n",
        "BootDiagExport.c append [pen] row to kern.unixnu_disp_diag",
    )

    replace_once(
        bde,
        "static const char d_led_mode[] BDE_DC = \"Front privacy green LED mode (0=auto, 1=off, 2=on)\";\n"
        "SYSCTL_PROC(_kern, OID_AUTO, unixnu_led_mode, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0, unixnu_led_mode, \"I\",\n"
        "            d_led_mode);\n",
        "static const char d_led_mode[] BDE_DC = \"Front privacy green LED mode (0=auto, 1=off, 2=on)\";\n"
        "SYSCTL_PROC(_kern, OID_AUTO, unixnu_led_mode, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0, unixnu_led_mode, \"I\",\n"
        "            d_led_mode);\n"
        "\n"
        "static int unixnu_pen_sysctl_u32(struct sysctl_oid *oidp, struct sysctl_req *req,\n"
        "                                 volatile uint32_t *var, uint32_t minv, uint32_t maxv) {\n"
        "  if (!var) return ENOTSUP;\n"
        "  const int auth = unixnu_require_root(req);\n"
        "  if (auth) return auth;\n"
        "  int value = (int)__atomic_load_n(var, __ATOMIC_ACQUIRE);\n"
        "  const int error = sysctl_handle_int(oidp, &value, 0, req);\n"
        "  if (error || !req->newptr) return error;\n"
        "  if (value < (int)minv || value > (int)maxv) return EINVAL;\n"
        "  __atomic_store_n(var, (uint32_t)value, __ATOMIC_RELEASE);\n"
        "  return 0;\n"
        "}\n"
        "#define UNIXNU_PEN_SYSCTL(oidname, var, minv, maxv, desc) \\\n"
        "  static int oidname SYSCTL_HANDLER_ARGS { \\\n"
        "    (void)arg1; (void)arg2; \\\n"
        "    return unixnu_pen_sysctl_u32(oidp, req, &var, minv, maxv); \\\n"
        "  } \\\n"
        "  static const char d_##oidname[] BDE_DC = desc; \\\n"
        "  SYSCTL_PROC(_kern, OID_AUTO, oidname, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, \\\n"
        "              NULL, 0, oidname, \"I\", d_##oidname)\n"
        "UNIXNU_PEN_SYSCTL(unixnu_pen_tip_down, sheng_pen_tip_down, 0u, 4095u,\n"
        "                  \"Stylus BLE tip-down threshold (0..4095)\");\n"
        "UNIXNU_PEN_SYSCTL(unixnu_pen_tip_up, sheng_pen_tip_up, 0u, 4095u,\n"
        "                  \"Stylus BLE tip-up release hysteresis (0..4095)\");\n"
        "UNIXNU_PEN_SYSCTL(unixnu_pen_ble_stale_ms, sheng_pen_ble_stale_ms, 40u, 1000u,\n"
        "                  \"Stylus held-contact BLE stale timeout ms (40..1000)\");\n"
        "UNIXNU_PEN_SYSCTL(unixnu_pen_tap_slop, sheng_pen_tap_slop, 0u, 200u,\n"
        "                  \"Stylus click-anchor deadzone in 0.1-px units (0..200)\");\n"
        "UNIXNU_PEN_SYSCTL(unixnu_pen_str_min, sheng_pen_str_min, 0u, 10000u,\n"
        "                  \"Stylus capacitive tipStrength contact floor (0=off, 0..10000)\");\n"
        "UNIXNU_PEN_SYSCTL(unixnu_pen_lift_drop, sheng_pen_lift_drop, 0u, 90u,\n"
        "                  \"Stylus 2-frame fast-lift strength drop pct (0=off, 0..90)\");\n"
        "UNIXNU_PEN_SYSCTL(unixnu_pen_pscale, sheng_pen_pscale, 0u, 1u,\n"
        "                  \"Stylus pressure scale mode (0=0..1 fixed, 1=0..65535 u16)\");\n"
        "UNIXNU_PEN_SYSCTL(unixnu_pen_tilt_scale, sheng_pen_tilt_scale, 0u, 2u,\n"
        "                  \"Stylus tilt scale mode (0=norm, 1=deg, 2=s16)\");\n"
        "UNIXNU_PEN_SYSCTL(unixnu_pen_pmax, sheng_pen_pmax, 256u, 65535u,\n"
        "                  \"Stylus full-scale BLE pressure max (256..65535)\");\n"
        "UNIXNU_PEN_SYSCTL(unixnu_pen_barrel_btns, sheng_pen_barrel_btns, 0u, 1u,\n"
        "                  \"Stylus digitizer barrel button bits (0=off, 1=on)\");\n"
        "UNIXNU_PEN_SYSCTL(unixnu_pen_hover_move, sheng_pen_hover_move, 0u, 1u,\n"
        "                  \"Stylus mid-air hover cursor movement (0=off, 1=on)\");\n"
        "UNIXNU_PEN_SYSCTL(unixnu_pen_pre_anchor_str, sheng_pen_pre_anchor_str, 0u, 10000u,\n"
        "                  \"Stylus capacitive glass-contact pre-anchor floor (0=off, 0..10000)\");\n"
        "UNIXNU_PEN_SYSCTL(unixnu_pen_filt_min_mhz, sheng_pen_filt_min_mhz, 0u, 50000u,\n"
        "                  \"Stylus One-Euro filter min cutoff in mHz (0=off, 0..50000)\");\n"
        "UNIXNU_PEN_SYSCTL(unixnu_pen_filt_beta, sheng_pen_filt_beta, 0u, 10000u,\n"
        "                  \"Stylus One-Euro filter velocity slope beta (0..10000)\");\n"
        "UNIXNU_PEN_SYSCTL(unixnu_pen_decode_min, sheng_pen_decode_min, 60u, 1000u,\n"
        "                  \"Stylus 0x1d capacitive decode floor (60..1000, default 260)\");\n"
        "#undef UNIXNU_PEN_SYSCTL\n",
        "BootDiagExport.c register 15 runtime unixnu_pen_* tuning sysctls",
    )


def patch_qca_bluetooth(device: Path) -> None:
    """Wire opt-in BLE stylus ADV fixup (UniXNU/QcaBluetooth#13 @ d7c1e9fe6e) and LE 0x3E/0x06 interval floor (AloneAtWar/QcaBluetooth#2 @ a1f45dc0fc)."""
    qbt_dir = device / "drivers/QcaBluetooth"
    copy_asset(
        ASSETS / "qbt_ble_adv_fixup.h",
        qbt_dir / "include/qbt_ble_adv_fixup.h",
        "qbt_ble_adv_fixup.h",
    )

    qbt_h = qbt_dir / "include/qbt.h"
    replace_once(
        qbt_h,
        "#include <stdbool.h>\n"
        "#include <stddef.h>\n"
        "#include <stdint.h>\n",
        "#include <stdbool.h>\n"
        "#include <stddef.h>\n"
        "#include <stdint.h>\n"
        "#include \"qbt_ble_adv_fixup.h\"\n",
        "qbt.h include qbt_ble_adv_fixup.h",
    )
    replace_once(
        qbt_h,
        "    uint64_t coex_clamps, coex_restores;\n"
        "    struct qbt_discovery_stats discovery;\n",
        "    uint64_t coex_clamps, coex_restores;\n"
        "    uint64_t stylus_adv_rewrites;\n"
        "    /* le_conn_param_clamps: remote LE connection parameter requests rewritten to the floor. */\n"
        "    uint64_t le_conn_param_clamps;\n"
        "    struct qbt_discovery_stats discovery;\n",
        "qbt.h add stylus_adv_rewrites & le_conn_param_clamps stats",
    )
    replace_once(
        qbt_h,
        "bool qbt_coex_clamp_le_scan_cmd(uint8_t *cmd, size_t len, bool coex_active);\n"
        "#ifdef __cplusplus\n",
        "bool qbt_coex_clamp_le_scan_cmd(uint8_t *cmd, size_t len, bool coex_active);\n"
        "#define QBT_STYLUS_ADV_API 1\n"
        "/* Opt-in board registration for BLE stylus ADV discoverability fixup.\n"
        " * Register after every successful qbt_boot(), before enabling the service.\n"
        " * Default OFF: pass a static profile table (profiles, count) and an optional\n"
        " * dock-MAC callback (fn, ctx) to enable; pass NULL/0 to disable. */\n"
        "typedef int (*qbt_stylus_adv_target_fn)(void *ctx, uint8_t mac_le[6], uint32_t *profile_idx);\n"
        "void qbt_set_stylus_adv_config(struct qbt *, const qbt_stylus_adv_profile *profiles,\n"
        "                               unsigned count, qbt_stylus_adv_target_fn fn, void *ctx);\n"
        "#define QBT_LE_CONN_PARAM_API 1\n"
        "/* Opt-in floor for HCI_LE_Remote_Connection_Parameter_Request (0x3E/0x06) intervals in 1.25 ms\n"
        " * units. 0 (the qbt_create default) leaves requests untouched; nonzero values are kept within\n"
        " * 0x0006..0x0C80. A host rejecting requests below its own minimum instead of clamping them\n"
        " * leaves the peripheral in its slow power-save interval. The board may set, change or clear (0)\n"
        " * the floor at any time; it persists across qbt_boot, including Bluetooth off/on and recovery\n"
        " * from a controller fault. */\n"
        "void qbt_set_le_conn_param_min_interval(struct qbt *, uint16_t min_interval);\n"
        "/* Pure helper on the H4-stripped 13-byte request: raises Interval_Min to min_interval and\n"
        " * Interval_Max with it while keeping the supervision timeout invariant. Malformed requests\n"
        " * are left untouched. Returns true only when bytes were rewritten. */\n"
        "bool qbt_clamp_le_remote_conn_param_req(uint8_t *evt, size_t len, uint16_t min_interval);\n"
        "#ifdef __cplusplus\n",
        "qbt.h declare QBT_STYLUS_ADV_API & QBT_LE_CONN_PARAM_API",
    )

    qbt_int = qbt_dir / "src/qbt_internal.h"
    replace_once(
        qbt_int,
        "#include \"qbt.h\"\n"
        "#ifdef KERNEL\n",
        "#include \"qbt.h\"\n"
        "#include \"qbt_ble_adv_fixup.h\"\n"
        "#ifdef KERNEL\n",
        "qbt_internal.h include qbt_ble_adv_fixup.h",
    )
    replace_once(
        qbt_int,
        "    uint16_t coex_swallow_opcode;\n"
        "    uint8_t trace_command[258]; unsigned trace_command_length;\n",
        "    uint16_t coex_swallow_opcode;\n"
        "    uint16_t le_conn_param_min_interval;\n"
        "    const qbt_stylus_adv_profile *stylus_adv_profiles;\n"
        "    unsigned stylus_adv_profile_count;\n"
        "    qbt_stylus_adv_target_fn stylus_adv_target;\n"
        "    void *stylus_adv_ctx;\n"
        "    qbt_stylus_adv_cache stylus_adv_cache;\n"
        "    uint8_t trace_command[258]; unsigned trace_command_length;\n",
        "qbt_internal.h add le_conn_param_min_interval & stylus_adv_* fields to struct qbt",
    )

    qbt_core = qbt_dir / "src/qbt_core.c"
    replace_once(
        qbt_core,
        "#include \"qbt_internal.h\"\n"
        "#include <stdarg.h>\n",
        "#include \"qbt_internal.h\"\n"
        "#include \"qbt_ble_adv_fixup.h\"\n"
        "#include <stdarg.h>\n",
        "qbt_core.c include qbt_ble_adv_fixup.h",
    )
    replace_once(
        qbt_core,
        "    if (q->service && !q->drop) {\n"
        "        discovery_event(&q->stats.discovery, e, n);\n"
        "        q->forward[0] = 4; memcpy(q->forward + 1, e, n);\n"
        "        q->forward_length = n + 1;\n"
        "    } else q->stats.unmatched_events++;\n"
        "}\n"
        "struct qbt *qbt_create(const struct qbt_platform *p) {\n",
        "    if (q->service && !q->drop) {\n"
        "        discovery_event(&q->stats.discovery, e, n);\n"
        "        q->forward[0] = 4;\n"
        "        unsigned out_len = n;\n"
        "        bool rewrote = false;\n"
        "        if (q->stylus_adv_profiles && q->stylus_adv_profile_count &&\n"
        "            n >= 4u && e[0] == 0x3eu && (e[2] == 0x02u || e[2] == 0x0du)) {\n"
        "            qbt_stylus_adv_target target = {0};\n"
        "            if (q->stylus_adv_target) {\n"
        "                uint32_t pidx = 0;\n"
        "                if (q->stylus_adv_target(q->stylus_adv_ctx, target.mac_le, &pidx)) {\n"
        "                    target.has_mac = true;\n"
        "                    target.profile_idx = pidx;\n"
        "                }\n"
        "            }\n"
        "            unsigned fixed_len = 0;\n"
        "            if (qbt_ble_adv_fixup_event(e, n, q->forward + 1,\n"
        "                                        (unsigned)(sizeof(q->forward) - 1u),\n"
        "                                        q->stylus_adv_profiles, q->stylus_adv_profile_count,\n"
        "                                        &target, &q->stylus_adv_cache, &fixed_len)) {\n"
        "                out_len = fixed_len;\n"
        "                rewrote = true;\n"
        "                q->stats.stylus_adv_rewrites++;\n"
        "            }\n"
        "        }\n"
        "        if (!rewrote) memcpy(q->forward + 1, e, n);\n"
        "        /* Only the forwarded copy is rewritten; q->event keeps what the controller sent. */\n"
        "        if (qbt_clamp_le_remote_conn_param_req(q->forward + 1, out_len, q->le_conn_param_min_interval))\n"
        "            q->stats.le_conn_param_clamps++;\n"
        "        q->forward_length = out_len + 1u;\n"
        "    } else q->stats.unmatched_events++;\n"
        "}\n"
        "void qbt_set_stylus_adv_config(struct qbt *q, const qbt_stylus_adv_profile *profiles,\n"
        "                               unsigned count, qbt_stylus_adv_target_fn fn, void *ctx) {\n"
        "    if (!q) return;\n"
        "    q->stylus_adv_profiles = (profiles && count) ? profiles : NULL;\n"
        "    q->stylus_adv_profile_count = (profiles && count) ? count : 0u;\n"
        "    q->stylus_adv_target = fn;\n"
        "    q->stylus_adv_ctx = ctx;\n"
        "    memset(&q->stylus_adv_cache, 0, sizeof(q->stylus_adv_cache));\n"
        "}\n"
        "struct qbt *qbt_create(const struct qbt_platform *p) {\n",
        "qbt_core.c wire LE Meta 0x02/0x0D fixup & 0x3E/0x06 interval clamp in event()",
    )
    replace_once(
        qbt_core,
        "    } else {\n"
        "        q->stats.coex_restores++;\n"
        "    }\n"
        "}\n"
        "\n"
        "size_t qbt_transmit_capacity(const struct qbt *q) {\n",
        "    } else {\n"
        "        q->stats.coex_restores++;\n"
        "    }\n"
        "}\n"
        "\n"
        "/* HCI_LE_Remote_Connection_Parameter_Request, H4-stripped: [0x3E, 0x0B, 0x06, handle(2),\n"
        " * Interval_Min(2), Interval_Max(2), Max_Latency(2), Timeout(2)]. Parameter bounds are those of\n"
        " * Core Spec Vol 4 Part E 7.8.18. */\n"
        "#define QBT_LE_INTERVAL_MIN 0x0006u\n"
        "#define QBT_LE_INTERVAL_MAX 0x0C80u\n"
        "#define QBT_LE_LATENCY_MAX 0x01F3u\n"
        "#define QBT_LE_TIMEOUT_MIN 0x000Au\n"
        "#define QBT_LE_TIMEOUT_MAX 0x0C80u\n"
        "static uint16_t le_interval_floor(uint16_t min_interval) {\n"
        "    if (min_interval && min_interval < QBT_LE_INTERVAL_MIN) return QBT_LE_INTERVAL_MIN;\n"
        "    if (min_interval > QBT_LE_INTERVAL_MAX) return QBT_LE_INTERVAL_MAX;\n"
        "    return min_interval;\n"
        "}\n"
        "bool qbt_clamp_le_remote_conn_param_req(uint8_t *evt, size_t len, uint16_t min_interval) {\n"
        "    min_interval = le_interval_floor(min_interval);\n"
        "    if (!evt || !min_interval || len != 13u || evt[0] != 0x3e || evt[1] != 0x0b || evt[2] != 0x06)\n"
        "        return false;\n"
        "    uint32_t ivl_min = evt[5] | (uint32_t)evt[6] << 8, ivl_max = evt[7] | (uint32_t)evt[8] << 8;\n"
        "    uint32_t latency = evt[9] | (uint32_t)evt[10] << 8, timeout = evt[11] | (uint32_t)evt[12] << 8;\n"
        "    if (ivl_min < QBT_LE_INTERVAL_MIN || ivl_max < ivl_min || ivl_max > QBT_LE_INTERVAL_MAX ||\n"
        "        latency > QBT_LE_LATENCY_MAX || timeout < QBT_LE_TIMEOUT_MIN || timeout > QBT_LE_TIMEOUT_MAX) return false;\n"
        "    if (ivl_min >= min_interval) return false;\n"
        "    ivl_min = min_interval; if (ivl_max < ivl_min) ivl_max = ivl_min;\n"
        "    /* Vol 4 Part E 7.8.31: Timeout * 10 ms > (1 + Max_Latency) * Interval_Max * 2.5 ms, i.e.\n"
        "     * 4 * Timeout > (1 + latency) * Interval_Max. Raise the timeout; when no valid timeout covers\n"
        "     * the latency, keep 0x0C80 and the largest latency it does cover. */\n"
        "    if (4u * timeout <= (1u + latency) * ivl_max) {\n"
        "        timeout = (1u + latency) * ivl_max / 4u + 1u;\n"
        "        if (timeout < QBT_LE_TIMEOUT_MIN) timeout = QBT_LE_TIMEOUT_MIN;\n"
        "        if (timeout > QBT_LE_TIMEOUT_MAX) {\n"
        "            timeout = QBT_LE_TIMEOUT_MAX;\n"
        "            latency = (4u * QBT_LE_TIMEOUT_MAX - 1u) / ivl_max - 1u; /* at least 2: ivl_max <= 0x0C80 */\n"
        "        }\n"
        "    }\n"
        "    evt[5] = (uint8_t)ivl_min; evt[6] = (uint8_t)(ivl_min >> 8);\n"
        "    evt[7] = (uint8_t)ivl_max; evt[8] = (uint8_t)(ivl_max >> 8);\n"
        "    evt[9] = (uint8_t)latency; evt[10] = (uint8_t)(latency >> 8);\n"
        "    evt[11] = (uint8_t)timeout; evt[12] = (uint8_t)(timeout >> 8);\n"
        "    return true;\n"
        "}\n"
        "void qbt_set_le_conn_param_min_interval(struct qbt *q, uint16_t min_interval) {\n"
        "    if (q) q->le_conn_param_min_interval = le_interval_floor(min_interval);\n"
        "}\n"
        "\n"
        "size_t qbt_transmit_capacity(const struct qbt *q) {\n",
        "qbt_core.c implement qbt_clamp_le_remote_conn_param_req & qbt_set_le_conn_param_min_interval",
    )

    qbt_linux = qbt_dir / "src/qbt_linux.c"
    replace_once(
        qbt_linux,
        "    struct qbt_platform platform=q->ops;struct qbt_stats stats=q->stats;\n"
        "    memset(q,0,sizeof(*q));q->ops=platform;q->stats=stats;q->stats.tlv_sent=q->stats.tlv_acks=0;q->clock_on=true;q->info.baud=115200;q->info.state=1;\n",
        "    struct qbt_platform platform=q->ops;struct qbt_stats stats=q->stats;\n"
        "    uint16_t le_conn_param_min_interval=q->le_conn_param_min_interval; /* board policy outlives the reset */\n"
        "    memset(q,0,sizeof(*q));q->ops=platform;q->stats=stats;q->le_conn_param_min_interval=le_conn_param_min_interval;\n"
        "    q->stats.tlv_sent=q->stats.tlv_acks=0;q->clock_on=true;q->info.baud=115200;q->info.state=1;\n",
        "qbt_linux.c preserve le_conn_param_min_interval across qbt_boot()",
    )

    if (qbt_dir / "tests").is_dir():
        copy_asset(
            REPO_ROOT / "tests/ble_adv_fixup_test.c",
            qbt_dir / "tests/ble_adv_fixup_test.c",
            "QcaBluetooth tests/ble_adv_fixup_test.c",
        )
        copy_asset(
            REPO_ROOT / "tests/le_conn_param_test.c",
            qbt_dir / "tests/le_conn_param_test.c",
            "QcaBluetooth tests/le_conn_param_test.c",
        )
        runtime_c = qbt_dir / "tests/runtime.c"
        if runtime_c.is_file():
            replace_once(
                runtime_c,
                "int main(void){initialization();failures();progress_reports();speed_settle();receive_pressure();discovery();discovery_trace();sleep_and_wake();lost_wake();clock_failure();tx_ibs_boundaries();wake_during_clock_stop();refused_write();puts(\"PASS: original Linux WCN7850 setup, firmware/BID fallback, NVM edits, H4 fragmentation/backpressure, status failure, true timeout, partial DMA TX, IBS packet boundaries, clock/wake recovery, terminal clock faults, wake during a clock stop, refused writes and bounded discovery trace callbacks\");}\n",
                "/* The LE connection parameter floor is board policy, not link state: qbt_boot resets the core for\n"
                " * a first boot, a Bluetooth off/on cycle and recovery from a controller fault, and must keep it. */\n"
                "static void le_conn_param_floor_persists(void){\n"
                "    struct fixture *f=calloc(1,sizeof(*f));make(f,3);\n"
                "    uint8_t request[14]={4,0x3e,0x0b,0x06,1,0,6,0,8,0,5,0,0xf4,1};\n"
                "    uint8_t clamped[14]={4,0x3e,0x0b,0x06,1,0,12,0,12,0,5,0,0xf4,1};\n"
                "    assert(!f->q->le_conn_param_min_interval); /* qbt_create default */\n"
                "    qbt_set_le_conn_param_min_interval(f->q,12); /* chosen before the first boot */\n"
                "    for(unsigned cycle=0;cycle<3;cycle++){\n"
                "        if(cycle==1)assert(!qbt_shutdown(f->q)); /* Bluetooth off, then on */\n"
                "        if(cycle==2)qbt_fail(f->q,-EIO); /* controller fault, then recovery */\n"
                "        assert(!boot(f));qbt_set_service(f->q,true);\n"
                "        assert(f->q->le_conn_param_min_interval==12);\n"
                "        f->received_length=0;\n"
                "        assert(qbt_receive(f->q,request,sizeof(request))==sizeof(request));\n"
                "        assert(f->received_length==sizeof(clamped)&&!memcmp(f->received,clamped,sizeof(clamped)));\n"
                "        struct qbt_stats stats;qbt_get_stats(f->q,&stats);assert(stats.le_conn_param_clamps==cycle+1);\n"
                "    }\n"
                "    /* Cleared before a boot stays cleared after it. */\n"
                "    qbt_set_le_conn_param_min_interval(f->q,0);assert(!qbt_shutdown(f->q));assert(!boot(f));qbt_set_service(f->q,true);\n"
                "    f->received_length=0;assert(qbt_receive(f->q,request,sizeof(request))==sizeof(request));\n"
                "    assert(f->received_length==sizeof(request)&&!memcmp(f->received,request,sizeof(request)));\n"
                "    destroy(f);free(f);\n"
                "}\n"
                "int main(void){initialization();failures();progress_reports();speed_settle();receive_pressure();discovery();discovery_trace();sleep_and_wake();lost_wake();clock_failure();tx_ibs_boundaries();wake_during_clock_stop();refused_write();le_conn_param_floor_persists();puts(\"PASS: original Linux WCN7850 setup, firmware/BID fallback, NVM edits, H4 fragmentation/backpressure, status failure, true timeout, partial DMA TX, IBS packet boundaries, clock/wake recovery, terminal clock faults, wake during a clock stop, refused writes, bounded discovery trace callbacks and LE connection parameter floor across boot, off/on and fault recovery\");}\n",
                "QcaBluetooth tests/runtime.c add le_conn_param_floor_persists()",
            )

    if (qbt_dir / "tools").is_dir():
        write_text_if_changed(
            qbt_dir / "tools/test-ble-adv.py",
            "#!/usr/bin/env python3\n"
            "# SPDX-License-Identifier: BSD-2-Clause-Patent\n"
            '"""Exercise stylus discovery through the H4 receive path on the host."""\n'
            "from pathlib import Path\n"
            "import subprocess\n"
            "\n"
            "root = Path(__file__).resolve().parents[1]\n"
            'out = root / "out/ble-adv-test"\n'
            "out.mkdir(parents=True, exist_ok=True)\n"
            'exe = out / "ble-adv"\n'
            "subprocess.run([\n"
            '    "clang", "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror",\n'
            '    "-fsanitize=address,undefined", "-fno-sanitize-recover=all",\n'
            '    "-Iinclude", "-Isrc", "tests/ble_adv_fixup_test.c", "src/qbt_core.c",\n'
            '    "-o", str(exe),\n'
            "], cwd=root, check=True)\n"
            "subprocess.run([exe], check=True)\n",
            "QcaBluetooth tools/test-ble-adv.py",
        )
        write_text_if_changed(
            qbt_dir / "tools/test-le-conn-param.py",
            "#!/usr/bin/env python3\n"
            "# SPDX-License-Identifier: BSD-2-Clause-Patent\n"
            '"""Host ASan/UBSan test for the opt-in LE Remote Connection Parameter Request (0x3E/0x06) interval floor."""\n'
            "import hashlib\n"
            "import json\n"
            "import os\n"
            "import subprocess\n"
            "import sys\n"
            "from pathlib import Path\n"
            "\n"
            "root = Path(__file__).resolve().parents[1]\n"
            'out = root / "out/le-conn-param-test"\n'
            "out.mkdir(parents=True, exist_ok=True)\n"
            'sources = ["src/qbt_core.c", "tests/le_conn_param_test.c"]\n'
            "cmd = [\n"
            '    "clang", "-std=c11", "-O1", "-g",\n'
            '    "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter", "-Wno-sign-compare",\n'
            '    "-fsanitize=address,undefined", "-fno-omit-frame-pointer",\n'
            '    *["-I" + str(root / d) for d in ["include", "src"]],\n'
            "    *[str(root / s) for s in sources],\n"
            '    "-o", str(out / "le-conn-param"),\n'
            "]\n"
            "subprocess.run(cmd, check=True)\n"
            "res = subprocess.run(\n"
            '    [str(out / "le-conn-param")],\n'
            "    text=True, capture_output=True,\n"
            '    env={**os.environ, "UBSAN_OPTIONS": "halt_on_error=1", "ASAN_OPTIONS": "detect_leaks=0"},\n'
            ")\n"
            "if res.returncode != 0 or res.stderr:\n"
            "    sys.stderr.write(res.stdout + res.stderr)\n"
            '    raise SystemExit(f"FAIL: le_conn_param_test exited with {res.returncode}")\n'
            'print(res.stdout, end="")\n'
            '(out / "report.json").write_text(json.dumps({\n'
            '    "passed": True,\n'
            '    "hardware_verified": False,\n'
            '    "sanitizers": ["address", "undefined"],\n'
            '    "output": res.stdout.strip(),\n'
            '    "inputs": {s: hashlib.sha256((root / s).read_bytes()).hexdigest() for s in sources},\n'
            '}, indent=2) + "\\n")\n',
            "QcaBluetooth tools/test-le-conn-param.py",
        )


def patch_bluetooth_probe(device: Path) -> None:
    """Register Focus Pen BLE ADV profile after qbt_boot() when touch-pen=1..6 (AloneAtWar/UniXNU-sheng#1 @ 78c379e9a0)."""
    bt = device / "package/BluetoothProbe.cpp"

    replace_once(
        bt,
        "    e=stopEngine();if(e)return e;\n"
        "    return prepareEngine();\n"
        "}\n"
        "int powerOn() {\n",
        "    e=stopEngine();if(e)return e;\n"
        "    return prepareEngine();\n"
        "}\n"
        "#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX && defined(QBT_STYLUS_ADV_API) && QBT_STYLUS_ADV_API >= 1\n"
        "#define SHENG_STYLUS_ADV_ENABLED 1\n"
        "extern \"C\" int sheng_pen_ble_adv_target(uint8_t mac_le[6], uint32_t *profile_idx) __attribute__((weak_import));\n"
        "static const qbt_stylus_adv_profile kShengStylusAdvProfiles[] = {\n"
        "    /* [0] Xiaomi Focus Pen (M80p & Pro revisions) — matched by raw name prefix or docked MAC */\n"
        "    {\n"
        "        \"Xiaomi Focus Pen\",\n"
        "        0x03c2u,\n"
        "        0x1812u,\n"
        "        0x06u,\n"
        "        QBT_STYLUS_ADDR_TYPE_ANY,\n"
        "        {0u, 0u, 0u},\n"
        "        \"Xiaomi Focus Pen\",\n"
        "    },\n"
        "};\n"
        "static int shengStylusAdvTarget(void *, uint8_t mac_le[6], uint32_t *profile_idx) {\n"
        "    return &sheng_pen_ble_adv_target ? sheng_pen_ble_adv_target(mac_le, profile_idx) : 0;\n"
        "}\n"
        "#endif\n"
        "int powerOn() {\n",
        "BluetoothProbe.cpp define Focus Pen BLE ADV profile & dock-MAC bridge",
    )

    replace_once(
        bt,
        "    e=qbt_boot(bt.core,3200000,bt.address);bt.initializing=false;\n"
        "    if(bt.log>=2) {\n",
        "    e=qbt_boot(bt.core,3200000,bt.address);bt.initializing=false;\n"
        "    // qbt_boot clears board registrations on every controller startup.\n"
        "#ifdef SHENG_STYLUS_ADV_ENABLED\n"
        "    unsigned penAdvMode = 0;\n"
        "    if (!e && PE_parse_boot_argn(\"touch-pen\", &penAdvMode, sizeof(penAdvMode)) &&\n"
        "        penAdvMode >= 1u && penAdvMode <= 6u) {\n"
        "        qbt_set_stylus_adv_config(bt.core, kShengStylusAdvProfiles,\n"
        "                                  (unsigned)(sizeof(kShengStylusAdvProfiles) / sizeof(kShengStylusAdvProfiles[0])),\n"
        "                                  shengStylusAdvTarget, nullptr);\n"
        "    }\n"
        "#endif\n"
        "    if(bt.log>=2) {\n",
        "BluetoothProbe.cpp register Focus Pen ADV profile after qbt_boot()",
    )

    replace_once(
        bt,
        "    bt.core=qbt_create(&ops);if(!bt.core){native_bluetooth_stats[0]=3;return;}\n"
        "    struct qbt_transport_ops transport={nullptr,wake,requestPower};\n",
        "    bt.core=qbt_create(&ops);if(!bt.core){native_bluetooth_stats[0]=3;return;}\n"
        "#ifdef QBT_LE_CONN_PARAM_API\n"
        "    qbt_set_le_conn_param_min_interval(bt.core, 12);\n"
        "#endif\n"
        "    struct qbt_transport_ops transport={nullptr,wake,requestPower};\n",
        "BluetoothProbe.cpp enable sheng 15 ms LE connection interval floor (QcaBluetooth#2)",
    )


def patch_sheng_battery(device: Path) -> None:
    """Wire ShengPenPower.h (PMIC GLINK 0x53..0x5b -> ShengPenState IORegistry dict) & docked MAC latch into ShengBattery.cpp."""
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
        "volatile uint32_t gPanReenablePending = 0;\n",
        "volatile uint32_t gPanReenablePending = 0;\n"
        "// Latched 48-bit Focus Pen BLE MAC (low32 | (high16 << 32) | (1 << 48) valid).\n"
        "// Retained across undocking so QcaBluetooth's BLE ADV fixup still matches the\n"
        "// pen while lifted off the magnetic dock to advertise and pair.\n"
        "uint64_t gLatchedPenMac = 0;\n",
        "ShengBattery.cpp add atomic gLatchedPenMac state",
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
        "        const unsigned macMask = (1u << PenMacLow) | (1u << PenMacHigh);\n"
        "        if ((penPower.valid & macMask) == macMask) {\n"
        "            const uint64_t low = penPower.value[PenMacLow] & 0xffffffffull;\n"
        "            const uint64_t high = penPower.value[PenMacHigh] & 0xffffull;\n"
        "            if (low || high) {\n"
        "                __atomic_store_n(&gLatchedPenMac, (1ull << 48) | (high << 32) | low, __ATOMIC_RELEASE);\n"
        "            }\n"
        "        }\n"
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
        "ShengBattery.cpp add ShengPenPower members, publishPenState, MAC latch & penAction",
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
        "        penPowerEnabled = (penArg >= 1u && penArg <= 6u);\n"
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

    replace_once(
        bat,
        "extern \"C\" void sheng_battery_pan_reenable(void) {\n"
        "    __atomic_store_n(&gPanReenablePending, 1u, __ATOMIC_RELEASE);\n"
        "    IOInterruptEventSource *event = __atomic_load_n(&gKeyboardInbox, __ATOMIC_ACQUIRE);\n"
        "    if (event) event->interruptOccurred(nullptr, nullptr, 0);\n"
        "}\n",
        "extern \"C\" void sheng_battery_pan_reenable(void) {\n"
        "    __atomic_store_n(&gPanReenablePending, 1u, __ATOMIC_RELEASE);\n"
        "    IOInterruptEventSource *event = __atomic_load_n(&gKeyboardInbox, __ATOMIC_ACQUIRE);\n"
        "    if (event) event->interruptOccurred(nullptr, nullptr, 0);\n"
        "}\n"
        "\n"
        "// Returns the last valid docked Focus Pen BLE MAC in HCI little-endian wire order\n"
        "// for QcaBluetooth's kernel BLE advertising discoverability fixup.\n"
        "extern \"C\" int sheng_pen_ble_adv_target(uint8_t mac_le[6], uint32_t *profile_idx) {\n"
        "    const uint64_t packed = __atomic_load_n(&gLatchedPenMac, __ATOMIC_ACQUIRE);\n"
        "    if (!(packed & (1ull << 48))) return 0;\n"
        "    if (mac_le) {\n"
        "        mac_le[0] = (uint8_t)(packed & 0xffu);\n"
        "        mac_le[1] = (uint8_t)((packed >> 8) & 0xffu);\n"
        "        mac_le[2] = (uint8_t)((packed >> 16) & 0xffu);\n"
        "        mac_le[3] = (uint8_t)((packed >> 24) & 0xffu);\n"
        "        mac_le[4] = (uint8_t)((packed >> 32) & 0xffu);\n"
        "        mac_le[5] = (uint8_t)((packed >> 40) & 0xffu);\n"
        "    }\n"
        "    if (profile_idx) *profile_idx = 0u;\n"
        "    return 1;\n"
        "}\n",
        "ShengBattery.cpp export sheng_pen_ble_adv_target dock-MAC callback",
    )


def patch_build_scripts(device: Path) -> None:
    """Copy ShengPenHidService & wire PAC-verified compilation into build-gop-legacy-display-27.py."""
    copy_asset(ASSETS / "ShengPenHidCore.h", device / "package/ShengPenHidCore.h", "ShengPenHidCore.h")
    copy_asset(ASSETS / "ShengPenHidService.h", device / "package/ShengPenHidService.h", "ShengPenHidService.h")
    copy_asset(ASSETS / "ShengPenHidService.cpp", device / "package/ShengPenHidService.cpp", "ShengPenHidService.cpp")

    gop = device / "scripts/build-gop-legacy-display-27.py"
    replace_once(
        gop,
        "        'enum {\\n'\n"
        "        '    kIOHIDEventTypeNULL = 0,\\n'\n"
        "        '    kIOHIDEventTypeAmbientLightSensor = 12,\\n'\n"
        "        '};\\n'\n",
        "        'enum {\\n'\n"
        "        '    kIOHIDEventTypeNULL = 0,\\n'\n"
        "        '    kIOHIDEventTypeDigitizer = 11,\\n'\n"
        "        '    kIOHIDEventTypeAmbientLightSensor = 12,\\n'\n"
        "        '};\\n'\n",
        "build-gop-legacy-display-27.py add kIOHIDEventTypeDigitizer to IOHIDEventTypes.h",
    )
    replace_once(
        gop,
        "    als_hid_command += ['-Oz', '-I', str(ROOT / 'kits/sheng'), '-I', str(ALS_HID_DIR / 'include')]\n"
        "    run(als_hid_command, cwd=r['directory'])\n"
        "    als_hid_raw = (ALS_HID_DIR / 'ShengAlsHidService.o').read_bytes()\n"
        "    als_hid_found = object_symbols(als_hid_raw)\n"
        "    als_hid_vtables = [n for n, _, k in als_hid_found if n.startswith('__ZTV') and k != 1 and '9MetaClassE' not in n]\n"
        "    als_hid_bindings = {n: int(v, 16) + slide for n, v in als_hid_abi['bindings'].items()}\n"
        "    als_by_div = {}\n"
        "    for idx, (_, d) in enumerate(als_hid_slots):\n"
        "        als_by_div.setdefault(d, []).append(idx)\n"
        "    als_slot_of = {}\n"
        "    for vt_name in als_hid_vtables:\n"
        "        for idx, entry in enumerate(object_vtable(als_hid_raw, als_hid_found, vt_name, len(als_hid_slots))):\n"
        "            if entry and '17IOHIDEventService' in entry[0]:\n"
        "                require(als_slot_of.setdefault(entry[0], idx) == idx, f'{entry[0]}: one slot in ShengAlsHidService vtable')\n"
        "    for name in sorted({n for n, _, k in als_hid_found if k == 1 and ('17IOHIDEventService' in n)} - set(als_hid_bindings)):\n"
        "        if name in als_slot_of:\n"
        "            slot = als_slot_of[name]\n"
        "        else:\n"
        "            matches = als_by_div.get(discriminator(name[1:]), [])\n"
        "            require(len(matches) == 1, f'{name}: one original IOHIDEventService slot with its discriminator')\n"
        "            slot = matches[0]\n"
        "        require(slot not in als_hid_pure, f'{name}: not an abstract original slot')\n"
        "        als_hid_bindings[name] = als_hid_slots[slot][0] + slide\n"
        "    for vt_name in als_hid_vtables:\n"
        "        entries = object_vtable(als_hid_raw, als_hid_found, vt_name, len(als_hid_slots))\n"
        "        require(all(entries), f'{vt_name}: at least the {len(als_hid_slots)} IOHIDEventService entries')\n"
        "        for idx, (name, word) in enumerate(entries):\n"
        "            require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == als_hid_slots[idx][1],\n"
        "                    f'{vt_name} slot {idx} ({name}) signed with the original diversity {als_hid_slots[idx][1]:#x}')\n"
        "            if '17IOHIDEventService' in name:\n"
        "                require(als_hid_bindings.get(name) == als_hid_slots[idx][0] + slide, f'{vt_name} slot {idx} ({name}) is the original entry')\n"
        "    ALS_HID_DATA = {'__ZN17IOHIDEventService10gMetaClassE', '__ZTV17IOHIDEventService'}\n"
        "    als_text, als_addrs = '.text\\n.p2align 2\\n', ''\n"
        "    for name, va in sorted(als_hid_bindings.items()):\n"
        "        if name in hid_bindings:\n"
        "            continue\n"
        "        if name in ALS_HID_DATA:\n"
        "            als_addrs += f'.globl {name}\\n.set {name}, {va:#x}\\n'\n"
        "        else:\n"
        "            als_addrs += f'.globl {name}.original\\n.set {name}.original, {va:#x}\\n'\n"
        "            als_text += f'.globl {name}\\n{name}:\\n bti c\\n b {name}.original\\n'\n"
        "    (ALS_HID_DIR / 'als-hid-bindings.S').write_text(als_text)\n"
        "    (ALS_HID_DIR / 'als-hid-addresses.S').write_text(als_addrs)\n"
        "    for stem in ('als-hid-bindings', 'als-hid-addresses'):\n"
        "        run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', ALS_HID_DIR / (stem + '.S'), '-o', ALS_HID_DIR / (stem + '.o')])\n"
        "    als_hid_late = ALS_HID_DIR / 'ShengAlsHidService.late.o'\n"
        "    run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_ShengAlsHidService.cpp',\n"
        "         ALS_HID_DIR / 'ShengAlsHidService.o', als_hid_late])\n"
        "    input_objects += [als_hid_late, ALS_HID_DIR / 'als-hid-bindings.o', ALS_HID_DIR / 'als-hid-addresses.o']\n"
        "    print(f'HID ALS: {len(als_hid_bindings)} original IOHIDEventService bindings, vtables {als_hid_vtables} match the original diversities')\n",
        "    als_hid_command += ['-Oz', '-I', str(ROOT / 'kits/sheng'), '-I', str(ALS_HID_DIR / 'include')]\n"
        "    run(als_hid_command, cwd=r['directory'])\n"
        "    pen_hid_src = ROOT / 'kits/sheng/ShengPenHidService.cpp'\n"
        "    has_pen_hid = pen_hid_src.is_file()\n"
        "    if has_pen_hid:\n"
        "        pen_hid_command = [\n"
        "            str(pen_hid_src) if x == str(ROOT / 'kits/sheng/ShengAlsHidService.cpp') else\n"
        "            str(ALS_HID_DIR / 'ShengPenHidService.o') if x == str(ALS_HID_DIR / 'ShengAlsHidService.o') else\n"
        "            str(ALS_HID_DIR / 'ShengPenHidService.d') if x == str(ALS_HID_DIR / 'ShengAlsHidService.d') else x\n"
        "            for x in als_hid_command\n"
        "        ]\n"
        "        run(pen_hid_command, cwd=r['directory'])\n"
        "    als_hid_bindings = {n: int(v, 16) + slide for n, v in als_hid_abi['bindings'].items()}\n"
        "    if has_pen_hid and BUILD == '26C5035r':\n"
        "        # Verified 26C5035r com.apple.iokit.IOHIDFamily unslid exports for ShengPenHidService.\n"
        "        for _sym, _unslid in (\n"
        "            ('__ZN10IOHIDEvent14digitizerEventEyjjbjiiiiiij', 0xfffffe000ab65a74),\n"
        "            ('__ZN10IOHIDEvent15setIntegerValueEjij', 0xfffffe000ab6a83c),\n"
        "            ('__ZN10IOHIDEvent13setFixedValueEjij', 0xfffffe000ab6c0ac),\n"
        "            ('__ZN10IOHIDEvent11appendChildEPS_', 0xfffffe000ab6672c),\n"
        "        ):\n"
        "            als_hid_bindings.setdefault(_sym, _unslid + slide)\n"
        "    als_by_div = {}\n"
        "    for idx, (_, d) in enumerate(als_hid_slots):\n"
        "        als_by_div.setdefault(d, []).append(idx)\n"
        "    als_hid_vtables = []\n"
        "    ev_svc_objs = [('ShengAlsHidService', ALS_HID_DIR / 'ShengAlsHidService.o')]\n"
        "    if has_pen_hid:\n"
        "        ev_svc_objs.append(('ShengPenHidService', ALS_HID_DIR / 'ShengPenHidService.o'))\n"
        "    for svc_stem, obj_path in ev_svc_objs:\n"
        "        obj_raw = obj_path.read_bytes()\n"
        "        obj_found = object_symbols(obj_raw)\n"
        "        vtables = [n for n, _, k in obj_found if n.startswith('__ZTV') and k != 1 and '9MetaClassE' not in n]\n"
        "        als_slot_of = {}\n"
        "        for vt_name in vtables:\n"
        "            for idx, entry in enumerate(object_vtable(obj_raw, obj_found, vt_name, len(als_hid_slots))):\n"
        "                if entry and '17IOHIDEventService' in entry[0]:\n"
        "                    require(als_slot_of.setdefault(entry[0], idx) == idx, f'{entry[0]}: one slot in {svc_stem} vtable')\n"
        "        for name in sorted({n for n, _, k in obj_found if k == 1 and ('17IOHIDEventService' in n)} - set(als_hid_bindings)):\n"
        "            if name in als_slot_of:\n"
        "                slot = als_slot_of[name]\n"
        "            else:\n"
        "                matches = als_by_div.get(discriminator(name[1:]), [])\n"
        "                require(len(matches) == 1, f'{name}: one original IOHIDEventService slot with its discriminator')\n"
        "                slot = matches[0]\n"
        "            require(slot not in als_hid_pure, f'{name}: not an abstract original slot')\n"
        "            als_hid_bindings[name] = als_hid_slots[slot][0] + slide\n"
        "        for vt_name in vtables:\n"
        "            entries = object_vtable(obj_raw, obj_found, vt_name, len(als_hid_slots))\n"
        "            require(all(entries), f'{vt_name}: at least the {len(als_hid_slots)} IOHIDEventService entries')\n"
        "            for idx, (name, word) in enumerate(entries):\n"
        "                require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == als_hid_slots[idx][1],\n"
        "                        f'{vt_name} slot {idx} ({name}) signed with the original diversity {als_hid_slots[idx][1]:#x}')\n"
        "                if '17IOHIDEventService' in name:\n"
        "                    require(als_hid_bindings.get(name) == als_hid_slots[idx][0] + slide, f'{vt_name} slot {idx} ({name}) is the original entry')\n"
        "        als_hid_vtables += vtables\n"
        "    ALS_HID_DATA = {'__ZN17IOHIDEventService10gMetaClassE', '__ZTV17IOHIDEventService'}\n"
        "    als_text, als_addrs = '.text\\n.p2align 2\\n', ''\n"
        "    for name, va in sorted(als_hid_bindings.items()):\n"
        "        if name in hid_bindings:\n"
        "            continue\n"
        "        if name in ALS_HID_DATA:\n"
        "            als_addrs += f'.globl {name}\\n.set {name}, {va:#x}\\n'\n"
        "        else:\n"
        "            als_addrs += f'.globl {name}.original\\n.set {name}.original, {va:#x}\\n'\n"
        "            als_text += f'.globl {name}\\n{name}:\\n bti c\\n b {name}.original\\n'\n"
        "    (ALS_HID_DIR / 'als-hid-bindings.S').write_text(als_text)\n"
        "    (ALS_HID_DIR / 'als-hid-addresses.S').write_text(als_addrs)\n"
        "    for stem in ('als-hid-bindings', 'als-hid-addresses'):\n"
        "        run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', ALS_HID_DIR / (stem + '.S'), '-o', ALS_HID_DIR / (stem + '.o')])\n"
        "    als_hid_late = ALS_HID_DIR / 'ShengAlsHidService.late.o'\n"
        "    run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_ShengAlsHidService.cpp',\n"
        "         ALS_HID_DIR / 'ShengAlsHidService.o', als_hid_late])\n"
        "    input_objects += [als_hid_late, ALS_HID_DIR / 'als-hid-bindings.o', ALS_HID_DIR / 'als-hid-addresses.o']\n"
        "    if has_pen_hid:\n"
        "        pen_hid_late = ALS_HID_DIR / 'ShengPenHidService.late.o'\n"
        "        run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_ShengPenHidService.cpp',\n"
        "             ALS_HID_DIR / 'ShengPenHidService.o', pen_hid_late])\n"
        "        input_objects.append(pen_hid_late)\n"
        "    print(f'HID EventServices: {len(als_hid_bindings)} original bindings, vtables {als_hid_vtables} match the original diversities')\n",
        "build-gop-legacy-display-27.py compile & PAC-verify ShengPenHidService alongside ShengAlsHidService",
    )
    replace_once(
        gop,
        "            'ShengBattery.cpp', 'ShengBattmgr.c', 'ShengBattmgr.h', 'ShengAdc5Gen3.h', 'ShengChargeThermal.h',\n",
        "            'ShengBattery.cpp', 'ShengBattmgr.c', 'ShengBattmgr.h', 'ShengAdc5Gen3.h', 'ShengChargeThermal.h',\n"
        "            'ShengPenPower.h', 'TouchPen.h', 'TouchPenStroke.h',\n"
        "            'ShengPenHidCore.h', 'ShengPenHidService.h', 'ShengPenHidService.cpp',\n",
        "build-gop-legacy-display-27.py track stylus headers & ShengPenHidService in sources",
    )


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--device", type=Path, required=True, help="UniXNU-sheng checkout")
    ap.add_argument("--unixnu", type=Path, required=False, help="UniXNU checkout (reserved)")
    args = ap.parse_args()

    device = args.device.resolve()
    patch_novatek(device)
    patch_sheng_hid_input(device)
    patch_qca_bluetooth(device)
    patch_bluetooth_probe(device)
    patch_hid_probe(device)
    patch_touch_probe(device)
    patch_boot_diag(device)
    patch_sheng_battery(device)
    patch_build_scripts(device)
    print("[VERIFIED] Xiaomi Focus Stylus 1st-Gen (M80p) opt-in patches applied cleanly (default touch-pen=0).")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
