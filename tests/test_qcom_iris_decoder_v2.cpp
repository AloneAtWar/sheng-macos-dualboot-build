// SPDX-License-Identifier: BSD-2-Clause-Patent
// Full-stack ASan+UBSan regression suite for the QcomIris decoder/VPU v2 bundle on top of Plan A, compiled with
// production sheng defaults (QCOM_IRIS_ENABLE_ENCODER OFF, QCOM_IRIS_HEAP_TABLES OFF):
//
//   1. 3769fa53: dsta refuses interlaced H.264 (frame_mbs_only_flag 0 from the avcC SPS) and 9-bit / mismatched HEVC with
//      -12910; accepts progressive H.264, 8/10-bit HEVC and the Moonlight sizes (3048x2032, 1920x1080). The SPS bit-reader
//      is fuzzed through dsta with truncated, malformed and adversarial avcC records (every truncation of built SPSs,
//      long zero runs, emulation-prevention bytes, all-ones, scaling lists, a cycle count declared and not given, random
//      bytes): every answer is 0 or -12910, never a fault. IrisMedia's per-codec frame limits through the V4L2 ioctls:
//      H.264/HEVC/AV1 take 96..8192 and MBPF 138240 (4320x7680, 8K portrait), VP9 96..4096 and MBPF 36864.
//   2. 4fb6f545: a source change in the middle of a stream (size, bit depth, full-range flag) is followed: frames come out
//      again on the re-set-up CAPTURE queue, the device session stays open, every per-frame dfin is answered well inside
//      FinishMs, nothing is dropped, the full-range Dpba is re-evaluated, and the device memory map is clean at close.
//      Both LAST deliveries: the buffer's PSC_LAST flag, and the PSC_LAST info packet then a buffer the firmware gives
//      back. An upsizing change in copy mode is cropped by copyFrame, never out of bounds.
//   3. f6c11cee: VtHost.cpp compiles the three weak_import IOSurface calls only with QCOM_IRIS_SURFACE_SEED_HOOKS (the
//      kernel link cannot leave a weak import undefined, and sheng v1.0.0 binds none). Built without it (production) the
//      frames flow untouched and the object has no reference to the calls. Built with it (TEST_SURFACE_HOOKS_WIRED, in
//      TEST_VT_DIRECT 0 or 1): in copy mode each frame's copy is bracketed by device_lock / device_unlock on the same
//      surface; in direct mode (the default on device) a pool surface is locked when a CAPTURE slot takes it and released
//      when its frame goes out -- or, a surface the device never finished with, when the slot lets go of it (the close, a
//      source change) before the pool is told to forget it. A refused lookup is reported, with nothing left to release.
//   4. QcomIris#13's core semantics are tests/core_host.c's (run by tools/check.sh); the sheng waitInit ordering it needs
//      is tests/test_qcom_iris_init_glue.c's.

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <kern/thread.h>
#include <libkern/c++/OSString.h>
#include <pexpert/pexpert.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <random>
#include <string>
#include <vector>

#include "IrisMedia.h"
#include "QcomIrisDevice.h"
#include "VtWire.h"

extern "C" {
#include "QcomIrisBuffers.h"
#include "QcomIrisCore.h"
#include "QcomIrisHfi.h"
#include "QcomIrisSession.h"
}

#ifdef QCOM_IRIS_ENABLE_ENCODER
#error "test_qcom_iris_decoder_v2.cpp must be built with default production flags (QCOM_IRIS_ENABLE_ENCODER OFF)"
#endif
#ifdef QCOM_IRIS_HEAP_TABLES
#error "test_qcom_iris_decoder_v2.cpp must be built with default production flags (QCOM_IRIS_HEAP_TABLES OFF)"
#endif

// The surface seed hooks (f6c11cee) exist in VtHost.cpp only when it is compiled with QCOM_IRIS_SURFACE_SEED_HOOKS: the two
// builds of this test must agree with the object they link, or the hooks are either undefined or unused.
#if defined(TEST_SURFACE_HOOKS_WIRED) && !defined(QCOM_IRIS_SURFACE_SEED_HOOKS)
#error "TEST_SURFACE_HOOKS_WIRED needs VtHost.cpp compiled with -DQCOM_IRIS_SURFACE_SEED_HOOKS=1 (pass it here too)"
#endif
#if defined(QCOM_IRIS_SURFACE_SEED_HOOKS) && !defined(TEST_SURFACE_HOOKS_WIRED)
#error "VtHost.cpp with QCOM_IRIS_SURFACE_SEED_HOOKS refers to the hooks this test defines only with TEST_SURFACE_HOOKS_WIRED"
#endif

// TEST_VT_DIRECT=1: the kernel's default mode on device (vt-direct=1), each CAPTURE slot a pool surface the device decodes
// into; the test then runs the surface seed cases alone (the mode is read once per process). 0 (default): copy mode, the
// full suite.
#ifndef TEST_VT_DIRECT
#define TEST_VT_DIRECT 0
#endif

using namespace vtwire;

static int gChecks = 0;
#define CHECK(cond)                                                                           \
    do {                                                                                      \
        ++gChecks;                                                                            \
        if (!(cond)) {                                                                        \
            fprintf(stderr, "test_qcom_iris_decoder_v2: FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
            fflush(stderr);                                                                   \
            abort();                                                                          \
        }                                                                                     \
    } while (0)

extern "C" {
void *vt_host_client_open(void *transport, bool (*send)(void *, const uint8_t *, uint32_t),
                          task_t task, int pid);
bool vt_host_available(void);
void vt_host_client_close(void *host);
int vt_host_message(void *host, const uint8_t *m, uint32_t n, const uint32_t *surfaces,
                    unsigned surfaceCount);
extern volatile uint32_t vt_host_sessions, vt_host_frames_in, vt_host_frames_out,
    vt_host_frames_dropped, vt_host_errors, vt_host_error_stage, vt_host_trace_count;
extern volatile int32_t vt_host_error_value;
extern char vt_host_trace[64][112];
extern volatile uint32_t iris_media_stats[14];
}

// ---- Kernel / IOKit runtime stubs ----
task_t kernel_task = reinterpret_cast<task_t>(0x1);
task_t current_task(void) { return reinterpret_cast<task_t>(0x2); }
extern "C" int proc_selfpid(void) { return 7002; }
extern "C" ipc_space_t get_task_ipcspace(task_t) { return reinterpret_cast<ipc_space_t>(0x3); }
extern "C" kern_return_t mach_port_deallocate(ipc_space_t, mach_port_name_t) { return 0; }

bool PE_parse_boot_argn(const char *arg, void *ptr, int max_len) {
    if (!strcmp(arg, "vt-direct") && max_len >= 4) {
        int v = TEST_VT_DIRECT;
        memcpy(ptr, &v, 4);
        return true;
    }
    return false;
}

// ---- f6c11cee: the board's IOSurface calls, where bound ----
// VtHost.cpp refers to the three weak_import only when compiled with QCOM_IRIS_SURFACE_SEED_HOOKS; a build of this test with
// TEST_SURFACE_HOOKS_WIRED (and that define) binds them, as a board that wired them would and as tests/vthost_host.cpp does;
// a build without compiles VtHost.cpp without the define (production: sheng v1.0.0 binds none, the object has no reference).
#ifdef TEST_SURFACE_HOOKS_WIRED
struct HookSurface : OSObject {
    uint32_t id;
    explicit HookSurface(uint32_t surfaceId) : id(surfaceId) {}
};
static std::atomic<uint32_t> gLookups{0}, gLocks{0}, gUnlocks{0};
static std::atomic<bool> gRefuseLookup{false};
// Every lock paired on its own surface and released before the pool is told to forget it. The events in call order, as
// (code, surface id): 0 = device_lock (about to be written), 1 = device_unlock (written), 2 = the guest is told to forget
// pending surfaces (Dfub); gHeld: the surfaces whose lock is on.
using HookEvent = std::pair<uint32_t, uint32_t>;
static std::vector<HookEvent> gOrder;
static std::map<uint32_t, bool> gHeld;
static std::mutex gOrderMu;
static void hookEvent(uint32_t code, uint32_t id) {
    std::lock_guard<std::mutex> lk(gOrderMu);
    if (code == 0) {
        CHECK(!gHeld[id]);   // never locked twice
        gHeld[id] = true;
    } else if (code == 1) {
        CHECK(gHeld[id]);    // never unlocked unheld
        gHeld[id] = false;
    } else {
        for (const auto &held : gHeld) CHECK(!held.second);   // nothing held once the pool forgets
    }
    gOrder.emplace_back(code, id);
}
extern "C" OSObject *native_legacy_surface_lookup(OSObject *root, uint32_t id, task_t task) {
    (void)task;
    ++gLookups;
    CHECK(root != nullptr && id != 0);   // surfaceRoot() was found, and the id is the surface's
    if (gRefuseLookup) return nullptr;
    return new HookSurface{id};
}
extern "C" IOReturn native_legacy_surface_device_lock(OSObject *surface, uint32_t options) {
    CHECK(surface != nullptr && options == 0);
    ++gLocks;
    hookEvent(0, static_cast<HookSurface *>(surface)->id);
    return kIOReturnSuccess;
}
extern "C" IOReturn native_legacy_surface_device_unlock(OSObject *surface, uint32_t options) {
    CHECK(surface != nullptr && options == 0);
    ++gUnlocks;
    hookEvent(1, static_cast<HookSurface *>(surface)->id);
    return kIOReturnSuccess;
}
static void hookForget() { hookEvent(2, 0); }
static size_t hookCount(uint32_t code) {
    std::lock_guard<std::mutex> lk(gOrderMu);
    return size_t(std::count_if(gOrder.begin(), gOrder.end(), [code](const HookEvent &e) { return e.first == code; }));
}
static void hookReset() {
    gLookups = gLocks = gUnlocks = 0;
    gRefuseLookup = false;
    std::lock_guard<std::mutex> lk(gOrderMu);
    gOrder.clear();
    gHeld.clear();
}
#else
static void hookReset() {}
static void hookForget() {}
static size_t hookCount(uint32_t) { return 0; }
#endif

// ---- Simulated IOSurfaceRoot & IOSurfaceRootUserClient ----
struct SimSurface {
    uint32_t id = 0;
    uint32_t format = 0;
    uint32_t width = 0, height = 0;
    uint32_t stride = 0;
    uint32_t plane0Off = 0, plane1Off = 0;
    uint8_t *mem = nullptr;
    size_t size = 0;
};

static std::mutex gSurfMu;
static std::map<uint32_t, SimSurface> gSurfaces;

static uint32_t surfaceBpp(uint32_t format) {
    return (format == cc("x420") || format == cc("xf20")) ? 2u : 1u;
}

static SimSurface *allocSurface(uint32_t id, uint32_t format, uint32_t w, uint32_t h) {
    const uint32_t bpp = surfaceBpp(format);
    const uint32_t stride = ((w * bpp) + 255u) & ~255u;
    const uint32_t hAlign = (h + 31u) & ~31u;
    const uint32_t p0 = 4096u;
    const uint32_t p1 = p0 + stride * hAlign;
    const size_t total = ((p1 + stride * (hAlign / 2u)) + 4095u) & ~size_t(4095);
    void *mem = nullptr;
    CHECK(posix_memalign(&mem, 4096, total) == 0);
    memset(mem, 0, total);
    SimSurface s{id, format, w, h, stride, p0, p1, static_cast<uint8_t *>(mem), total};
    std::lock_guard<std::mutex> lk(gSurfMu);
    gSurfaces[id] = s;
    return &gSurfaces[id];
}

static void freeAllSurfaces() {
    std::lock_guard<std::mutex> lk(gSurfMu);
    for (auto &kv : gSurfaces) free(kv.second.mem);
    gSurfaces.clear();
}

// What IOSurfaceRootUserClient's lookup hands back (LockResultBytes), as VtHost.cpp's lookupSurface reads it: the surface's
// base, id, size, format and plane count, then a plane every 0x98 bytes from 0x88: width, height, offset, bytes per row.
static void fillSurfaceLock(const SimSurface &s, void *out) {
    uint8_t *r = static_cast<uint8_t *>(out);
    memset(r, 0, 0xc68);
    auto wr64 = [&](uint32_t off, uint64_t v) { memcpy(r + off, &v, 8); };
    auto wr32 = [&](uint32_t off, uint32_t v) { memcpy(r + off, &v, 4); };
    wr64(0x00, uint64_t(uintptr_t(s.mem)));
    wr32(0x18, s.id);
    wr64(0x20, s.size);
    wr32(0x48, s.format);
    wr32(0x58, 2u);
    wr64(0x88 + 0x00, s.width);
    wr64(0x88 + 0x08, s.height);
    wr64(0x88 + 0x18, s.plane0Off);
    wr64(0x88 + 0x20, s.stride);
    wr64(0x88 + 0x98 + 0x00, s.width / 2u);
    wr64(0x88 + 0x98 + 0x08, s.height / 2u);
    wr64(0x88 + 0x98 + 0x18, s.plane1Off);
    wr64(0x88 + 0x98 + 0x20, s.stride);
}

class SimSurfaceClient : public IOUserClient2022 {
public:
    const OSMetaClass *getMetaClass() const override {
        static const OSMetaClass m{"IOSurfaceRootUserClient"};
        return &m;
    }
    IOReturn externalMethod(uint32_t selector, IOExternalMethodArgumentsOpaque *opaque) override {
        auto *a = reinterpret_cast<IOExternalMethodArguments *>(opaque);
        if (selector == 4 && a->scalarInputCount >= 1 && a->structureOutput &&
            a->structureOutputSize >= 0xc68) {
            const uint32_t id = uint32_t(a->scalarInput[0]);
            std::lock_guard<std::mutex> lk(gSurfMu);
            auto it = gSurfaces.find(id);
            if (it == gSurfaces.end()) return kIOReturnBadArgument;
            fillSurfaceLock(it->second, a->structureOutput);
            return kIOReturnSuccess;
        }
        if (selector == 1) return kIOReturnSuccess;
        return kIOReturnBadArgument;
    }
};

class SimSurfaceRoot : public IOService {
public:
    IOReturn newUserClient(task_t, task_t, uint32_t, OSDictionary *,
                           IOUserClient **handler) override {
        *handler = new SimSurfaceClient();
        return kIOReturnSuccess;
    }
};

static SimSurfaceRoot gSurfaceRoot;
OSDictionary *IOService::serviceMatching(const char *name) {
    return (name && !strcmp(name, "IOSurfaceRoot")) ? new OSDictionary() : nullptr;
}
IOService *IOService::waitForMatchingService(OSDictionary *, uint64_t) {
    gSurfaceRoot.retain();
    return &gSurfaceRoot;
}

// ---- Simulated SM8550 Iris HFI Gen2 VPU firmware, with a sequence change in the middle of a stream ----
struct IovaSpan {
    uint8_t *cpu;
    uint32_t len;
};

static IOLock gDeviceLock;
static struct qcom_iris_core gCore;
static uint32_t gNextIova = 0x20000000u;
static std::map<uint32_t, IovaSpan> gIovaMap;

struct FwBuf {
    uint32_t index;
    uint64_t addr;
    uint32_t size;
    uint32_t dataSize;
    uint64_t ts;
};

// How the firmware ends the old sequence at a source change.
enum DrcLast { NoDrc, PscOnBuffer, PscInfoThenBuffer };

struct FwSession {
    uint32_t id = 0;
    uint32_t codec = 0;
    uint32_t width = 1280, height = 720;
    uint32_t bitDepth = (8u << 16) | 8u;
    uint32_t colorInfo = 0;
    bool emitNoshowOnce = false;
    bool inputStarted = false, outputStarted = false;
    bool sentSettingsChange = false;
    bool sawUbwcStride = false;
    bool sawFilmGrainEnum = false;
    bool sawSuperBlockEnum = false;
    uint32_t decodedCount = 0;
    uint32_t inputsSeen = 0;
    std::vector<uint8_t> firstInputBytes;
    std::vector<FwBuf> pendingIn;
    std::vector<FwBuf> freeOut;
    // The sequence change: armed by the test, fired when input #drcAtInput arrives (the frame carrying new parameter sets).
    DrcLast drcLast = NoDrc;
    uint32_t drcAtInput = 0;
    uint32_t drcWidth = 0, drcHeight = 0, drcBitDepth = 0, drcColorInfo = 0;
    bool drcFired = false, pscDelivered = false, restarted = false;
    bool drainPending = false;   // a drain asked while the change is pending ends after the pending frame is decoded
    uint32_t settingsChanges = 0;
    uint32_t rawStops = 0, rawStarts = 0, drainLasts = 0;
    uint32_t drainLastAfterChangeAtDecoded = 0;   // decodedCount when the deferred drain's last buffer went out
};

static std::map<uint32_t, FwSession> gFwSessions;
static std::atomic<uint32_t> gFwTotalOpens{0};
static std::atomic<uint32_t> gFwTotalCloses{0};
static uint32_t gNextBitDepth = (8u << 16) | 8u;
static uint32_t gNextColorInfo = 0;
static bool gNextEmitNoshowOnce = false;
static DrcLast gNextDrcLast = NoDrc;
static uint32_t gNextDrcAtInput = 0;
static uint32_t gNextDrcWidth = 0, gNextDrcHeight = 0, gNextDrcBitDepth = 0, gNextDrcColorInfo = 0;

static uint8_t *iovaToCpu(uint64_t iova) {
    auto it = gIovaMap.find(uint32_t(iova));
    return it == gIovaMap.end() ? nullptr : it->second.cpu;
}

static struct qcom_iris_session *findCoreSession(uint32_t sid) {
    for (unsigned i = 0; i < QcomIrisMaxSessions; ++i)
        if (gCore.sessions[i] && gCore.sessions[i]->session_id == sid) return gCore.sessions[i];
    return nullptr;
}

static void fwDeliver(struct qcom_iris_session *s, const void *msg, uint32_t size) {
    CHECK(qcom_iris_hfi_valid(msg, size));
    qcom_iris_session_handle(s, msg);
}

static void fwDeliverBufDone(struct qcom_iris_session *s, uint32_t hfiType, uint32_t port,
                             uint32_t index, uint64_t addr, uint32_t dataSize, uint32_t flags,
                             uint64_t ts, uint32_t picType) {
    uint8_t msg[512];
    struct qcom_iris_hfi_writer w;
    qcom_iris_hfi_begin(&w, msg, sizeof msg, s->session_id, 1);
    if (picType)
        qcom_iris_hfi_add(&w, HFI_PROP_PICTURE_TYPE, 0, HFI_PAYLOAD_U32, port, 0, &picType, 4);
    struct qcom_iris_hfi_buffer b = {};
    b.type = hfiType;
    b.index = index;
    b.base_address = addr;
    b.data_size = dataSize;
    b.flags = flags;
    b.timestamp = ts;
    qcom_iris_hfi_add(&w, HFI_CMD_BUFFER, HFI_FW_FLAGS_SUCCESS, HFI_PAYLOAD_STRUCTURE, port, 0, &b,
                      sizeof b);
    fwDeliver(s, msg, qcom_iris_hfi_size(&w));
}

static void fwSettingsChange(struct qcom_iris_session *s, FwSession &fw, uint32_t width, uint32_t height,
                             uint32_t bitDepth, uint32_t colorInfo) {
    uint8_t msg[512];
    struct qcom_iris_hfi_writer w;
    qcom_iris_hfi_begin(&w, msg, sizeof msg, s->session_id, 1);
    const uint32_t res = (width << 16) | height;
    const uint32_t crop[2] = {0, 0};
    const uint32_t frames = HFI_BITMASK_FRAME_MBS_ONLY_FLAG;
    const uint32_t minOut = 4;
    const uint32_t one = 1;
    qcom_iris_hfi_add(&w, HFI_PROP_BITSTREAM_RESOLUTION, 0, HFI_PAYLOAD_U32, HFI_PORT_BITSTREAM,
                      0, &res, 4);
    qcom_iris_hfi_add(&w, HFI_PROP_CROP_OFFSETS, 0, HFI_PAYLOAD_64_PACKED, HFI_PORT_BITSTREAM,
                      0, crop, 8);
    qcom_iris_hfi_add(&w, HFI_PROP_LUMA_CHROMA_BIT_DEPTH, 0, HFI_PAYLOAD_U32, HFI_PORT_BITSTREAM,
                      0, &bitDepth, 4);
    qcom_iris_hfi_add(&w, HFI_PROP_CODED_FRAMES, 0, HFI_PAYLOAD_U32, HFI_PORT_BITSTREAM, 0,
                      &frames, 4);
    qcom_iris_hfi_add(&w, HFI_PROP_BUFFER_FW_MIN_OUTPUT_COUNT, 0, HFI_PAYLOAD_U32,
                      HFI_PORT_BITSTREAM, 0, &minOut, 4);
    if (colorInfo) {
        qcom_iris_hfi_add(&w, HFI_PROP_SIGNAL_COLOR_INFO, 0, HFI_PAYLOAD_32_PACKED,
                          HFI_PORT_BITSTREAM, 0, &colorInfo, 4);
    }
    if (fw.codec == HFI_CODEC_DECODE_AV1) {
        qcom_iris_hfi_add(&w, HFI_PROP_AV1_FILM_GRAIN_PRESENT, 0, HFI_PAYLOAD_U32_ENUM,
                          HFI_PORT_BITSTREAM, 0, &one, 4);
        qcom_iris_hfi_add(&w, HFI_PROP_AV1_SUPER_BLOCK_ENABLED, 0, HFI_PAYLOAD_U32_ENUM,
                          HFI_PORT_BITSTREAM, 0, &one, 4);
    }
    qcom_iris_hfi_add(&w, HFI_CMD_SETTINGS_CHANGE, 0, HFI_PAYLOAD_NONE, HFI_PORT_BITSTREAM, 0,
                      nullptr, 0);
    fwDeliver(s, msg, qcom_iris_hfi_size(&w));
    fw.settingsChanges++;
}

// The firmware's PSC_LAST as an information packet (no buffer carried it): iris_hfi_gen2_handle_psc_last's other form.
static void fwPscInfo(struct qcom_iris_session *s) {
    uint8_t msg[128];
    struct qcom_iris_hfi_writer w;
    qcom_iris_hfi_begin(&w, msg, sizeof msg, s->session_id, 1);
    qcom_iris_hfi_add(&w, HFI_INFO_HFI_FLAG_PSC_LAST, HFI_FW_FLAGS_INFORMATION, HFI_PAYLOAD_NONE,
                      HFI_PORT_RAW, 0, nullptr, 0);
    fwDeliver(s, msg, qcom_iris_hfi_size(&w));
}

static void fwProcessPending(struct qcom_iris_session *s, FwSession &fw) {
    if (!fw.sentSettingsChange && !fw.pendingIn.empty()) {
        fw.sentSettingsChange = true;
        fwSettingsChange(s, fw, fw.width, fw.height, fw.bitDepth, fw.colorInfo);
        return;
    }
    if (fw.drcFired && !fw.restarted) return;   // the old sequence is over; the input waits for the queue's restart
    while (fw.inputStarted && fw.outputStarted && !fw.pendingIn.empty() && !fw.freeOut.empty()) {
        if (fw.emitNoshowOnce && fw.freeOut.size() < 2) break;
        FwBuf in = fw.pendingIn.front();
        fw.pendingIn.erase(fw.pendingIn.begin());
        FwBuf out = fw.freeOut.front();
        fw.freeOut.erase(fw.freeOut.begin());
        fwDeliverBufDone(s, HFI_BUFFER_BITSTREAM, HFI_PORT_BITSTREAM, in.index, in.addr, in.dataSize,
                         0, in.ts, 0);
        if (fw.emitNoshowOnce) {
            fw.emitNoshowOnce = false;
            fwDeliverBufDone(s, HFI_BUFFER_RAW, HFI_PORT_RAW, out.index, out.addr, 0, 0, in.ts,
                             HFI_GEN2_PICTURE_NOSHOW);
            if (!fw.freeOut.empty()) {
                FwBuf out2 = fw.freeOut.front();
                fw.freeOut.erase(fw.freeOut.begin());
                if (uint8_t *dst = iovaToCpu(out2.addr)) memset(dst, 0x5A, out2.size);
                fw.decodedCount++;
                fwDeliverBufDone(s, HFI_BUFFER_RAW, HFI_PORT_RAW, out2.index, out2.addr, out2.size,
                                 0, in.ts, HFI_GEN2_PICTURE_I);
            }
            continue;
        }
        if (uint8_t *dst = iovaToCpu(out.addr)) memset(dst, 0x5A, out.size);
        fw.decodedCount++;
        fwDeliverBufDone(s, HFI_BUFFER_RAW, HFI_PORT_RAW, out.index, out.addr, out.size, 0, in.ts,
                         HFI_GEN2_PICTURE_I);
    }
    // A drain asked while the source change was pending ends with its own last buffer once every input is decoded:
    // after the source change's, as the firmware's does.
    if (fw.drainPending && fw.pendingIn.empty() && !fw.freeOut.empty()) {
        FwBuf ob = fw.freeOut.front();
        fw.freeOut.erase(fw.freeOut.begin());
        fw.drainPending = false;
        fw.drainLasts++;
        fw.drainLastAfterChangeAtDecoded = fw.decodedCount;
        fwDeliverBufDone(s, HFI_BUFFER_RAW, HFI_PORT_RAW, ob.index, ob.addr, 0, HFI_BUF_FW_FLAG_LAST, 0, 0);
    }
}

static std::mutex gFwMu;
static std::condition_variable gFwCv;
static std::vector<std::vector<uint8_t>> gFwQueue;
static bool gFwRunning = false;
static bool gFwStop = false;
static pthread_t gFwThread;

static void fwHandleCmd(const void *message, uint32_t size) {
    (void)size;
    const auto *hdr = static_cast<const struct qcom_iris_hfi_header *>(message);
    for (const struct qcom_iris_hfi_packet *p = qcom_iris_hfi_next(message, nullptr); p;
         p = qcom_iris_hfi_next(message, p)) {
        if (p->type == HFI_CMD_OPEN) {
            const uint32_t sid = p->payload[0];
            FwSession fw;
            fw.id = sid;
            fw.bitDepth = gNextBitDepth;
            fw.colorInfo = gNextColorInfo;
            fw.emitNoshowOnce = gNextEmitNoshowOnce;
            fw.drcLast = gNextDrcLast;
            fw.drcAtInput = gNextDrcAtInput;
            fw.drcWidth = gNextDrcWidth;
            fw.drcHeight = gNextDrcHeight;
            fw.drcBitDepth = gNextDrcBitDepth;
            fw.drcColorInfo = gNextDrcColorInfo;
            gFwSessions[sid] = fw;
            gFwTotalOpens++;
            continue;
        }
        auto it = gFwSessions.find(hdr->session_id);
        if (it == gFwSessions.end()) continue;
        FwSession &fw = it->second;
        struct qcom_iris_session *s = findCoreSession(hdr->session_id);
        if (!s) continue;
        switch (p->type) {
        case HFI_PROP_CODEC:
            fw.codec = p->payload[0];
            break;
        case HFI_PROP_BITSTREAM_RESOLUTION:
            fw.width = p->payload[0] >> 16;
            fw.height = p->payload[0] & 0xffff;
            break;
        case HFI_PROP_UBWC_STRIDE_SCANLINE:
            fw.sawUbwcStride = true;
            break;
        case HFI_PROP_AV1_FILM_GRAIN_PRESENT:
            if (p->port == HFI_PORT_BITSTREAM && p->payload_info == HFI_PAYLOAD_U32_ENUM)
                fw.sawFilmGrainEnum = true;
            break;
        case HFI_PROP_AV1_SUPER_BLOCK_ENABLED:
            if (p->port == HFI_PORT_BITSTREAM && p->payload_info == HFI_PAYLOAD_U32_ENUM)
                fw.sawSuperBlockEnum = true;
            break;
        case HFI_CMD_START:
            if (p->port == HFI_PORT_BITSTREAM) fw.inputStarted = true;
            else {
                fw.outputStarted = true;
                fw.rawStarts++;
                if (fw.drcFired && !fw.restarted) {
                    // The queue streams again for the new sequence: its size, bit depth and colour.
                    fw.restarted = true;
                    if (fw.drcWidth) { fw.width = fw.drcWidth; fw.height = fw.drcHeight; }
                    fw.bitDepth = fw.drcBitDepth;
                    fw.colorInfo = fw.drcColorInfo;
                }
            }
            fwProcessPending(s, fw);
            break;
        case HFI_CMD_RESUME:
            fwProcessPending(s, fw);
            break;
        case HFI_CMD_STOP: {
            if (p->port == HFI_PORT_BITSTREAM) fw.inputStarted = false;
            else if (p->port == HFI_PORT_RAW) {
                fw.outputStarted = false;
                fw.rawStops++;
                fw.freeOut.clear();   // every RAW buffer the firmware held went back to the client
            }
            uint8_t msg[128];
            struct qcom_iris_hfi_writer w;
            qcom_iris_hfi_begin(&w, msg, sizeof msg, s->session_id, 1);
            qcom_iris_hfi_add(&w, HFI_CMD_STOP, HFI_FW_FLAGS_SUCCESS, HFI_PAYLOAD_NONE, p->port, 0,
                              nullptr, 0);
            fwDeliver(s, msg, qcom_iris_hfi_size(&w));
            break;
        }
        case HFI_CMD_CLOSE: {
            uint8_t msg[128];
            struct qcom_iris_hfi_writer w;
            qcom_iris_hfi_begin(&w, msg, sizeof msg, s->session_id, 1);
            qcom_iris_hfi_add(&w, HFI_CMD_CLOSE, HFI_FW_FLAGS_SUCCESS, HFI_PAYLOAD_NONE,
                              HFI_PORT_NONE, 0, nullptr, 0);
            fwDeliver(s, msg, qcom_iris_hfi_size(&w));
            gFwSessions.erase(it);
            gFwTotalCloses++;
            break;
        }
        case HFI_CMD_DRAIN: {
            uint8_t msg[256];
            struct qcom_iris_hfi_writer w;
            qcom_iris_hfi_begin(&w, msg, sizeof msg, s->session_id, 1);
            qcom_iris_hfi_add(&w, HFI_CMD_DRAIN, HFI_FW_FLAGS_SUCCESS, HFI_PAYLOAD_NONE, p->port, 0,
                              nullptr, 0);
            fwDeliver(s, msg, qcom_iris_hfi_size(&w));
            if (fw.drcFired && !fw.restarted) {
                // The source change's last buffer (nothing of the old sequence is left decoded). The drain's own last buffer
                // comes after the frame that carries the change is decoded on the restarted queue (fwProcessPending).
                if (fw.drcLast == PscOnBuffer && !fw.pscDelivered && !fw.freeOut.empty()) {
                    FwBuf ob = fw.freeOut.front();
                    fw.freeOut.erase(fw.freeOut.begin());
                    fw.pscDelivered = true;
                    fwDeliverBufDone(s, HFI_BUFFER_RAW, HFI_PORT_RAW, ob.index, ob.addr, 0,
                                     HFI_BUF_FW_FLAG_PSC_LAST, 0, 0);
                }
                fw.drainPending = true;
                break;
            }
            fwProcessPending(s, fw);
            if (!fw.drainPending && !fw.freeOut.empty()) {
                FwBuf ob = fw.freeOut.front();
                fw.freeOut.erase(fw.freeOut.begin());
                fw.drainLasts++;
                fwDeliverBufDone(s, HFI_BUFFER_RAW, HFI_PORT_RAW, ob.index, ob.addr, 0,
                                 HFI_BUF_FW_FLAG_LAST, 0, 0);
            }
            break;
        }
        case HFI_CMD_BUFFER: {
            struct qcom_iris_hfi_buffer b;
            memcpy(&b, p->payload, sizeof b);
            if (b.flags & HFI_BUF_HOST_FLAG_RELEASE) {
                fwDeliverBufDone(s, b.type, p->port, b.index, b.base_address, 0,
                                 HFI_BUF_FW_FLAG_RELEASE_DONE, 0, 0);
                break;
            }
            if (b.type == HFI_BUFFER_BITSTREAM) {
                if (fw.firstInputBytes.empty()) {
                    if (uint8_t *src = iovaToCpu(b.base_address))
                        fw.firstInputBytes.assign(src, src + b.data_size);
                }
                fw.pendingIn.push_back(
                    {b.index, b.base_address, b.buffer_size, b.data_size, b.timestamp});
                fw.inputsSeen++;
                if (fw.drcLast != NoDrc && !fw.drcFired && fw.inputsSeen >= fw.drcAtInput) {
                    // This frame's parameter sets differ: the firmware pauses and tells the client.
                    fw.drcFired = true;
                    fwSettingsChange(s, fw, fw.drcWidth, fw.drcHeight, fw.drcBitDepth,
                                     fw.drcColorInfo);
                    if (fw.drcLast == PscInfoThenBuffer) {
                        fwPscInfo(s);
                        fw.pscDelivered = true;
                        // A RAW buffer the firmware held is given back empty (nothing decoded in it).
                        if (!fw.freeOut.empty()) {
                            FwBuf ob = fw.freeOut.front();
                            fw.freeOut.erase(fw.freeOut.begin());
                            fwDeliverBufDone(s, HFI_BUFFER_RAW, HFI_PORT_RAW, ob.index, ob.addr, 0,
                                             0, 0, 0);
                        }
                    }
                    break;
                }
                fwProcessPending(s, fw);
            } else if (b.type == HFI_BUFFER_RAW) {
                bool dup = false;
                for (const auto &e : fw.freeOut)
                    if (e.addr == b.base_address) { dup = true; break; }
                if (!dup) fw.freeOut.push_back({b.index, b.base_address, b.buffer_size, 0, 0});
                fwProcessPending(s, fw);
            }
            break;
        }
        default:
            break;
        }
    }
}

static void *fwLoop(void *) {
    for (;;) {
        std::vector<uint8_t> cmd;
        {
            std::unique_lock<std::mutex> lk(gFwMu);
            gFwCv.wait(lk, [&] { return gFwStop || !gFwQueue.empty(); });
            if (gFwStop && gFwQueue.empty()) break;
            cmd = std::move(gFwQueue.front());
            gFwQueue.erase(gFwQueue.begin());
        }
        IOLockLock(&gDeviceLock);
        fwHandleCmd(cmd.data(), uint32_t(cmd.size()));
        IOLockUnlock(&gDeviceLock);
    }
    return nullptr;
}

static void startFw() {
    if (!gFwRunning) {
        gFwRunning = true;
        CHECK(pthread_create(&gFwThread, nullptr, fwLoop, nullptr) == 0);
    }
}

static void stopFw() {
    if (gFwRunning) {
        {
            std::lock_guard<std::mutex> lk(gFwMu);
            gFwStop = true;
        }
        gFwCv.notify_all();
        pthread_join(gFwThread, nullptr);
        gFwRunning = false;
    }
}

// QcomIrisDevice hooks
bool QcomIrisDeviceReady(void) { return true; }
IOLock *QcomIrisDeviceLock(void) { return &gDeviceLock; }
struct qcom_iris_core *QcomIrisDeviceCore(void) { return &gCore; }

int QcomIrisDeviceAllocate(uint64_t bytes, QcomIrisBuffer *b) {
    *b = {};
    void *mem = nullptr;
    const size_t sz = (size_t(bytes) + 4095u) & ~size_t(4095);
    CHECK(posix_memalign(&mem, 4096, sz) == 0);
    memset(mem, 0, sz);
    auto *md = new IOMemoryDescriptor();
    md->backing = static_cast<uint8_t *>(mem);
    md->length = sz;
    md->ownsBacking = true;
    b->memory = md;
    b->iova = gNextIova;
    b->bytes = sz;
    b->cpu = mem;
    gNextIova += uint32_t((sz + 0x10000u) & ~0xfffu);
    gIovaMap[b->iova] = {static_cast<uint8_t *>(mem), uint32_t(sz)};
    return 0;
}

int QcomIrisDeviceMap(IOMemoryDescriptor *memory, uint64_t offset, uint64_t length,
                      QcomIrisBuffer *b) {
    *b = {};
    CHECK(memory && offset + length <= memory->getLength());
    memory->retain();
    b->memory = memory;
    b->iova = gNextIova;
    b->offset = offset;
    b->bytes = length;
    gNextIova += uint32_t((length + 0x10000u) & ~0xfffu);
    gIovaMap[b->iova] = {memory->backing + offset, uint32_t(length)};
    return 0;
}

void QcomIrisDeviceRelease(QcomIrisBuffer *b) {
    gIovaMap.erase(b->iova);
    if (b->memory) b->memory->release();
    memset(b, 0, sizeof *b);
}

int QcomIrisDeviceSend(const void *message, uint32_t size) {
    CHECK(qcom_iris_hfi_valid(message, size));
    startFw();
    {
        std::lock_guard<std::mutex> lk(gFwMu);
        const auto *p = static_cast<const uint8_t *>(message);
        gFwQueue.emplace_back(p, p + size);
    }
    gFwCv.notify_all();
    return 0;
}

bool QcomIrisDeviceWait(struct qcom_iris_session *s, unsigned ms) {
    uint64_t deadline = 0;
    clock_interval_to_deadline(ms, kMillisecondScale, &deadline);
    while (!s->responded) {
        if (IOLockSleepDeadline(&gDeviceLock, s, deadline, THREAD_UNINT) == THREAD_TIMED_OUT) break;
    }
    return s->responded;
}

void QcomIrisDeviceSignal(struct qcom_iris_session *s) {
    IOLockWakeup(&gDeviceLock, s, false);
}

int QcomIrisDeviceAllocateInternal(uint32_t bytes, uint64_t *device_addr, void **handle) {
    auto *h = static_cast<uint32_t *>(malloc(sizeof(uint32_t)));
    *h = gNextIova;
    *device_addr = gNextIova;
    gNextIova += (bytes + 0x10000u) & ~0xfffu;
    *handle = h;
    return 0;
}

void QcomIrisDeviceReleaseInternal(void *handle) { free(handle); }

extern "C" {
int qcom_iris_core_get(struct qcom_iris_core *) { return 0; }
void qcom_iris_core_put(struct qcom_iris_core *) {}
int qcom_iris_core_init(struct qcom_iris_core *c) {
    c->state = QcomIrisCoreInit;
    c->num_vpp_pipe = 4;
    return 0;
}
uint32_t qcom_iris_core_session_id(struct qcom_iris_core *c) { return ++c->next_session_id; }
int qcom_iris_core_add_session(struct qcom_iris_core *c, struct qcom_iris_session *s) {
    for (unsigned i = 0; i < QcomIrisMaxSessions; ++i)
        if (!c->sessions[i]) {
            c->sessions[i] = s;
            return 0;
        }
    return -16;
}
void qcom_iris_core_remove_session(struct qcom_iris_core *c, struct qcom_iris_session *s) {
    for (unsigned i = 0; i < QcomIrisMaxSessions; ++i)
        if (c->sessions[i] == s) c->sessions[i] = nullptr;
}
}

// ---- Minimal bplist00 reader for Dpba assertions ----
struct BplistView {
    const uint8_t *buf = nullptr;
    uint32_t len = 0;
    uint8_t offSize = 0, refSize = 0;
    uint64_t numObjs = 0, topObj = 0, offTable = 0;

    static uint64_t rdBE(const uint8_t *p, uint32_t n) {
        uint64_t v = 0;
        for (uint32_t i = 0; i < n; ++i) v = (v << 8) | p[i];
        return v;
    }

    bool init(const uint8_t *p, uint32_t n) {
        if (n < 40 || memcmp(p, "bplist00", 8) != 0) return false;
        buf = p;
        len = n;
        const uint8_t *tr = p + n - 32;
        offSize = tr[6];
        refSize = tr[7];
        numObjs = rdBE(tr + 8, 8);
        topObj = rdBE(tr + 16, 8);
        offTable = rdBE(tr + 24, 8);
        return offSize >= 1 && offSize <= 8 && refSize >= 1 && refSize <= 8 &&
               offTable + numObjs * offSize <= n - 32 && topObj < numObjs;
    }

    uint64_t objOff(uint64_t idx) const {
        CHECK(idx < numObjs);
        const uint64_t o = rdBE(buf + offTable + idx * offSize, offSize);
        CHECK(o < offTable);
        return o;
    }

    bool readLength(uint64_t &pos, uint64_t &count) const {
        const uint8_t lo = buf[pos] & 0x0f;
        pos++;
        if (lo != 0x0f) {
            count = lo;
            return true;
        }
        if (pos >= offTable || (buf[pos] & 0xf0) != 0x10) return false;
        const uint32_t nbytes = 1u << (buf[pos] & 0x0f);
        pos++;
        if (pos + nbytes > offTable) return false;
        count = rdBE(buf + pos, nbytes);
        pos += nbytes;
        return true;
    }

    bool getString(uint64_t idx, std::string &out) const {
        uint64_t pos = objOff(idx);
        if ((buf[pos] & 0xf0) != 0x50) return false;
        uint64_t n = 0;
        if (!readLength(pos, n) || pos + n > offTable) return false;
        out.assign(reinterpret_cast<const char *>(buf + pos), size_t(n));
        return true;
    }

    bool getBool(uint64_t idx, bool &out) const {
        const uint8_t b = buf[objOff(idx)];
        if (b == 0x08) { out = false; return true; }
        if (b == 0x09) { out = true; return true; }
        return false;
    }

    bool getInt(uint64_t idx, int64_t &out) const {
        uint64_t pos = objOff(idx);
        if ((buf[pos] & 0xf0) != 0x10) return false;
        const uint32_t nbytes = 1u << (buf[pos] & 0x0f);
        pos++;
        if (nbytes > 8 || pos + nbytes > offTable) return false;
        const uint64_t v = rdBE(buf + pos, nbytes);
        out = nbytes == 8 ? int64_t(v) : int64_t(v << (64 - 8 * nbytes)) >> (64 - 8 * nbytes);   // sign-extended
        return true;
    }

    bool getArray(uint64_t idx, std::vector<uint64_t> &items) const {
        uint64_t pos = objOff(idx);
        if ((buf[pos] & 0xf0) != 0xa0) return false;
        uint64_t n = 0;
        if (!readLength(pos, n) || pos + n * refSize > offTable) return false;
        items.clear();
        for (uint64_t i = 0; i < n; ++i)
            items.push_back(rdBE(buf + pos + i * refSize, refSize));
        return true;
    }

    bool dictLookup(uint64_t dictIdx, const char *key, uint64_t &valIdx) const {
        uint64_t pos = objOff(dictIdx);
        if ((buf[pos] & 0xf0) != 0xd0) return false;
        uint64_t n = 0;
        if (!readLength(pos, n) || pos + 2 * n * refSize > offTable) return false;
        for (uint64_t i = 0; i < n; ++i) {
            const uint64_t kIdx = rdBE(buf + pos + i * refSize, refSize);
            std::string s;
            if (getString(kIdx, s) && s == key) {
                valIdx = rdBE(buf + pos + (n + i) * refSize, refSize);
                return true;
            }
        }
        return false;
    }
};

// ---- Wire message helpers ----
static void appendPara(std::vector<uint8_t> &msg, uint32_t key, uint32_t type, const void *data,
                       uint32_t sz) {
    const size_t at = msg.size();
    msg.resize(at + 16u + sz, 0);
    put32(msg.data() + at + 0, 16u + sz);
    put32(msg.data() + at + 4, cc("para"));
    put32(msg.data() + at + 8, key);
    put32(msg.data() + at + 12, type);
    if (sz) memcpy(msg.data() + at + 16, data, sz);
}

static std::vector<uint8_t> makeFds(uint32_t codec, uint16_t w, uint16_t h, uint32_t extTag,
                                    const uint8_t *ext, uint32_t extSz) {
    std::vector<uint8_t> fds(86 + 8 + extSz, 0);
    put32(fds.data() + 0, uint32_t(fds.size()));
    put32(fds.data() + 4, codec);
    fds[32] = uint8_t(w >> 8);
    fds[33] = uint8_t(w & 0xff);
    fds[34] = uint8_t(h >> 8);
    fds[35] = uint8_t(h & 0xff);
    put32(fds.data() + 86, 8u + extSz);
    put32(fds.data() + 90, extTag);
    if (extSz) memcpy(fds.data() + 94, ext, extSz);
    return fds;
}

static std::vector<uint8_t> makeSbuf(const uint8_t *sdat, uint32_t sz) {
    const uint32_t sdatLen = 8u + sz;
    const uint32_t sbufLen = 8u + sdatLen;
    std::vector<uint8_t> v(sbufLen, 0);
    put32(v.data() + 0, sbufLen);
    put32(v.data() + 4, cc("sbuf"));
    put32(v.data() + 8, sdatLen);
    put32(v.data() + 12, cc("sdat"));
    if (sz) memcpy(v.data() + 16, sdat, sz);
    return v;
}

static std::vector<uint8_t> makeLenPrefixedNal(const uint8_t *nal, size_t sz) {
    std::vector<uint8_t> out(4 + sz);
    put32(out.data(), uint32_t(sz));
    if (sz) memcpy(out.data() + 4, nal, sz);
    return out;
}

// ---- Simulated guest transport (VideoToolbox's paravirtualized decoder client) ----
struct GuestMsg {
    Header h;
    std::vector<uint8_t> raw;
};

struct Guest {
    void *host = nullptr;
    std::mutex mu;
    std::condition_variable cv;
    std::vector<GuestMsg> rx;
    uint64_t nextReq = 1;
    uint32_t nextSid = 1000;
    uint32_t poolFmt = cc("420v");
    uint32_t poolW = 1280, poolH = 720;
    std::vector<uint32_t> dpbaFormats;
    std::vector<std::pair<uint32_t, uint32_t>> dpbaSizes;
    std::vector<uint32_t> dbufFormats;
    std::vector<std::pair<uint32_t, uint32_t>> dbufSizes;
    std::vector<int64_t> dbufFrames;   // each Dbuf's ,frm: 0 when a CAPTURE slot takes a pool surface (direct mode), the frame
                                       // number when a frame's pixel buffer is asked for (copy mode)
    uint32_t demtOk = 0, demtDrop = 0;

    void reset(uint32_t w, uint32_t h, uint32_t initFmt) {
        std::lock_guard<std::mutex> lk(mu);
        rx.clear();
        dpbaFormats.clear();
        dpbaSizes.clear();
        dbufFormats.clear();
        dbufSizes.clear();
        dbufFrames.clear();
        poolW = w;
        poolH = h;
        poolFmt = initFmt;
        demtOk = demtDrop = 0;
    }

    static bool onSend(void *ctx, const uint8_t *bytes, uint32_t size) {
        auto *self = static_cast<Guest *>(ctx);
        Header h;
        CHECK(header(bytes, size, h));
        GuestMsg gm{h, std::vector<uint8_t>(bytes, bytes + size)};

        bool needReply = false;
        std::vector<uint8_t> replyBuf;
        uint32_t replySid = 0;

        {
            std::lock_guard<std::mutex> lk(self->mu);
            if (h.type == cc("Dpba")) {
                Param pba;
                CHECK(param(bytes, size, cc(",pba"), pba));
                BplistView bp;
                CHECK(bp.init(pba.value, pba.size));
                uint64_t pfIdx = 0, wIdx = 0, hIdx = 0;
                CHECK(bp.dictLookup(bp.topObj, "PixelFormatType", pfIdx));
                std::vector<uint64_t> fmts;
                CHECK(bp.getArray(pfIdx, fmts) && fmts.size() == 1);
                int64_t fmtVal = 0;
                CHECK(bp.getInt(fmts[0], fmtVal));
                self->dpbaFormats.push_back(uint32_t(fmtVal));
                // Mirror VideoToolbox: recreate the pool in the asked pixel format at once, and at the asked size.
                self->poolFmt = uint32_t(fmtVal);
                if (bp.dictLookup(bp.topObj, "Width", wIdx) && bp.dictLookup(bp.topObj, "Height", hIdx)) {
                    int64_t wv = 0, hv = 0;
                    CHECK(bp.getInt(wIdx, wv) && bp.getInt(hIdx, hv));
                    self->poolW = uint32_t(wv);
                    self->poolH = uint32_t(hv);
                }
                self->dpbaSizes.emplace_back(self->poolW, self->poolH);
            } else if (h.type == cc("Dbuf") && (h.flags & FlagHostRequest)) {
                const uint32_t sid = self->nextSid++;
                int64_t dbufFrame = -1;
                CHECK(paramS64(bytes, size, cc(",frm"), dbufFrame));
                allocSurface(sid, self->poolFmt, self->poolW, self->poolH);
                self->dbufFormats.push_back(self->poolFmt);
                self->dbufSizes.emplace_back(self->poolW, self->poolH);
                self->dbufFrames.push_back(dbufFrame);
                replySid = sid;
                replyBuf.resize(160);
                Writer w(replyBuf.data(), uint32_t(replyBuf.size()));
                w.header(cc("Dbuf"), FlagGuestReply, h.uuid, h.request);
                w.s32(cc(",err"), 0);
                uint8_t u[16] = {};
                put32(u, sid);
                w.uuid(cc(",uui"), u);
                replyBuf.resize(w.size());
                needReply = true;
            } else if (h.type == cc("Dfub")) {
                hookForget();   // the guest's pool is told to forget pending surfaces: no seed lock may be on by then
            } else if (h.type == cc("Demt")) {
                int32_t inf = 0;
                paramS32(bytes, size, cc(",inf"), inf);
                if (inf & 2) self->demtDrop++;
                else self->demtOk++;
                if (h.flags & FlagHostRequest) {
                    replyBuf.resize(96);
                    Writer w(replyBuf.data(), uint32_t(replyBuf.size()));
                    w.header(cc("Demt"), FlagGuestReply, h.uuid, h.request);
                    w.s32(cc(",err"), 0);
                    replyBuf.resize(w.size());
                    needReply = true;
                }
            }
            self->rx.push_back(std::move(gm));
        }
        self->cv.notify_all();
        if (needReply) {
            vt_host_message(self->host, replyBuf.data(), uint32_t(replyBuf.size()),
                            replySid ? &replySid : nullptr, replySid ? 1u : 0u);
        }
        return true;
    }

    GuestMsg waitReply(uint32_t type, uint64_t req) {
        std::unique_lock<std::mutex> lk(mu);
        const bool ok = cv.wait_for(lk, std::chrono::seconds(5), [&] {
            for (const auto &m : rx)
                if (m.h.type == type && (m.h.flags & FlagReply) && m.h.request == req) return true;
            return false;
        });
        CHECK(ok);
        for (const auto &m : rx)
            if (m.h.type == type && (m.h.flags & FlagReply) && m.h.request == req) return m;
        abort();
    }

    template <typename Pred>
    void waitCond(Pred pred) {
        std::unique_lock<std::mutex> lk(mu);
        const bool ok = cv.wait_for(lk, std::chrono::seconds(5), pred);
        if (!ok) {
            fprintf(stderr,
                    "waitCond timeout: demtOk=%u demtDrop=%u dpba=%zu dbuf=%zu vt_errors=%u "
                    "iris_stats=[open=%u sc=%u unsup=%u fwerr=%u inq=%u outq=%u pic=%u ioctl=%x]\n",
                    demtOk, demtDrop, dpbaFormats.size(), dbufFormats.size(), vt_host_errors,
                    iris_media_stats[0], iris_media_stats[2], iris_media_stats[3],
                    iris_media_stats[4], iris_media_stats[9], iris_media_stats[10],
                    iris_media_stats[11], iris_media_stats[13]);
            const uint32_t tn = vt_host_trace_count;
            for (uint32_t ti = tn > 32 ? tn - 32 : 0; ti < tn; ++ti)
                fprintf(stderr, "  trace[%u]: %s\n", ti, vt_host_trace[ti % 64]);
            fflush(stderr);
        }
        CHECK(ok);
    }

    uint64_t sendSimple(uint32_t type, const uint8_t uuid[16]) {
        uint8_t buf[64];
        const uint64_t req = nextReq++;
        Writer w(buf, sizeof buf);
        w.header(type, FlagRequest, uuid, req);
        CHECK(vt_host_message(host, buf, w.size(), nullptr, 0) == 0);
        return req;
    }

    // dsta with the image description's extension record given as it is; the reply's ,err.
    int32_t dstaRaw(const uint8_t uuid[16], uint32_t codec, uint16_t w, uint16_t h, uint32_t extTag,
                    const uint8_t *ext, uint32_t extSz) {
        auto fds = makeFds(codec, w, h, extTag, ext, extSz);
        std::vector<uint8_t> msg(48, 0);
        const uint64_t req = nextReq++;
        put32(msg.data(), 48);
        put32(msg.data() + 4, cc("vtpv"));
        put32(msg.data() + 8, cc("dsta"));
        put32(msg.data() + 12, FlagRequest);
        memcpy(msg.data() + 16, uuid, 16);
        put64(msg.data() + 32, req);
        appendPara(msg, cc(",fds"), cc("=fds"), fds.data(), uint32_t(fds.size()));
        CHECK(vt_host_message(host, msg.data(), uint32_t(msg.size()), nullptr, 0) == 0);
        GuestMsg rep = waitReply(cc("dsta"), req);
        int32_t err = -1;
        CHECK(paramS32(rep.raw.data(), uint32_t(rep.raw.size()), cc(",err"), err));
        return err;
    }

    int32_t dsta(const uint8_t uuid[16], uint32_t codec, uint16_t w, uint16_t h, uint32_t extTag,
                 const std::vector<uint8_t> &ext) {
        return dstaRaw(uuid, codec, w, h, extTag, ext.data(), uint32_t(ext.size()));
    }

    void openDecoder(const uint8_t uuid[16], uint32_t codec) {
        uint8_t buf[128];
        const uint64_t req = nextReq++;
        Writer wr(buf, sizeof buf);
        wr.header(cc("+dec"), FlagRequest, uuid, req);
        wr.s32(cc(",cod"), int32_t(codec));
        CHECK(vt_host_message(host, buf, wr.size(), nullptr, 0) == 0);
        GuestMsg rep = waitReply(cc("+dec"), req);
        int32_t err = -1;
        CHECK(paramS32(rep.raw.data(), uint32_t(rep.raw.size()), cc(",err"), err) && err == 0);
    }

    void openAndStart(const uint8_t uuid[16], uint32_t codec, uint16_t w, uint16_t h,
                      uint32_t extTag, const std::vector<uint8_t> &ext) {
        openDecoder(uuid, codec);
        CHECK(dsta(uuid, codec, w, h, extTag, ext) == 0);
    }

    void sendFrame(const uint8_t uuid[16], int64_t fid, const std::vector<uint8_t> &sdat) {
        auto sbuf = makeSbuf(sdat.data(), uint32_t(sdat.size()));
        std::vector<uint8_t> msg(48, 0);
        const uint64_t req = nextReq++;
        put32(msg.data(), 48);
        put32(msg.data() + 4, cc("vtpv"));
        put32(msg.data() + 8, cc("dfrm"));
        put32(msg.data() + 12, FlagRequest);
        memcpy(msg.data() + 16, uuid, 16);
        put64(msg.data() + 32, req);
        uint8_t fb[8];
        put64(fb, uint64_t(fid));
        uint8_t fl[4];
        put32(fl, 1); // async
        appendPara(msg, cc(",frm"), cc("=s64"), fb, 8);
        appendPara(msg, cc(",dfl"), cc("=s32"), fl, 4);
        appendPara(msg, cc(",sbf"), cc("=sbf"), sbuf.data(), uint32_t(sbuf.size()));
        CHECK(vt_host_message(host, msg.data(), uint32_t(msg.size()), nullptr, 0) == 0);
        GuestMsg rep = waitReply(cc("dfrm"), req);
        int32_t err = -1;
        CHECK(paramS32(rep.raw.data(), uint32_t(rep.raw.size()), cc(",err"), err) && err == 0);
    }

    void sendDfin(const uint8_t uuid[16]) {
        const uint64_t req = sendSimple(cc("dfin"), uuid);
        GuestMsg rep = waitReply(cc("dfin"), req);
        int32_t err = -1;
        CHECK(paramS32(rep.raw.data(), uint32_t(rep.raw.size()), cc(",err"), err) && err == 0);
    }

    void closeSession(const uint8_t uuid[16]) {
        const uint64_t rInv = sendSimple(cc("dinv"), uuid);
        GuestMsg rep = waitReply(cc("dinv"), rInv);
        int32_t err = -1;
        CHECK(paramS32(rep.raw.data(), uint32_t(rep.raw.size()), cc(",err"), err) && err == 0);
        sendSimple(cc("-dec"), uuid);
    }
};

// ---- Bitstream fixtures ----
static const uint8_t kH264Sps[] = {0x67, 0x64, 0x00, 0x28, 0xac, 0xd9, 0x40, 0x78, 0x02, 0x27,
                                   0xe5, 0xc0, 0x44};   // High, progressive (Plan A's)
static const uint8_t kH264Pps[] = {0x68, 0xeb, 0xec, 0xb2, 0x2c};
static const uint8_t kH264Idr[] = {0x65, 0x88, 0x84, 0x00, 0x33, 0xff, 0xaa, 0xbb};
static const uint8_t kH264P[] = {0x41, 0x9a, 0x22, 0x11, 0x55, 0x66};

static const uint8_t kHevcVps[] = {0x40, 0x01, 0x0c, 0x01, 0xff, 0xff, 0x01, 0x60, 0x00, 0x00,
                                   0x03, 0x00, 0x80, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00,
                                   0x78, 0xac, 0x09};
static const uint8_t kHevcSps[] = {0x42, 0x01, 0x01, 0x01, 0x60, 0x00, 0x00, 0x03, 0x00, 0x80,
                                   0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00, 0x78, 0xa0, 0x02,
                                   0x80, 0x80, 0x2d, 0x16, 0x59, 0x59, 0xa4};
static const uint8_t kHevcPps[] = {0x44, 0x01, 0xc1, 0x72, 0xb4, 0x62, 0x40};
static const uint8_t kHevcIrap[] = {0x26, 0x01, 0xaf, 0x08, 0x42, 0x10, 0xde, 0xad};
static const uint8_t kHevcTrail[] = {0x02, 0x01, 0xd0, 0x11, 0x22, 0x33};

// avcC with one SPS and the PPS. The record's profile byte (AVCProfileIndication, what decodableFormat reads first) is
// `avcProfile`; the SPS's own profile_idc is the SPS's second byte, what h264Interlaced reads.
static std::vector<uint8_t> buildAvcC(const uint8_t *sps, size_t spsLen, int avcProfile = -1) {
    const uint8_t profile = avcProfile >= 0 ? uint8_t(avcProfile) : spsLen >= 2 ? sps[1] : uint8_t(100);
    std::vector<uint8_t> v = {1, profile, 0x00, 0x28, 0xff, 0xe1, uint8_t(spsLen >> 8), uint8_t(spsLen & 0xff)};
    if (spsLen) v.insert(v.end(), sps, sps + spsLen);
    v.push_back(1);
    v.push_back(0);
    v.push_back(uint8_t(sizeof kH264Pps));
    v.insert(v.end(), kH264Pps, kH264Pps + sizeof kH264Pps);
    return v;
}

static std::vector<uint8_t> buildHvcC(int lumaMinus8, int chromaMinus8, int chromaFormat = 1) {
    std::vector<uint8_t> v(23, 0);
    v[0] = 1;
    v[1] = lumaMinus8 == 0 ? 1 : 2;   // Main or Main 10
    v[12] = 150;                      // Level 5.0
    v[16] = uint8_t(chromaFormat);    // 4:2:0
    v[17] = uint8_t(lumaMinus8);
    v[18] = uint8_t(chromaMinus8);
    v[21] = 3;                        // 4-byte NAL length
    v[22] = 3;                        // VPS, SPS, PPS arrays
    auto addArr = [&](uint8_t nalType, const uint8_t *nal, size_t sz) {
        v.push_back(uint8_t(0x80 | nalType));
        v.push_back(0);
        v.push_back(1);
        v.push_back(uint8_t(sz >> 8));
        v.push_back(uint8_t(sz & 0xff));
        v.insert(v.end(), nal, nal + sz);
    };
    addArr(32, kHevcVps, sizeof kHevcVps);
    addArr(33, kHevcSps, sizeof kHevcSps);
    addArr(34, kHevcPps, sizeof kHevcPps);
    return v;
}

// An H.264 sequence parameter set built to order (H.264 7.3.2.1.1): the fields up to frame_mbs_only_flag and the two that
// follow it when it is 0, then rbsp trailing bits. Emulation-prevention bytes are inserted as 7.4.1 says.
struct SpsBuilder {
    std::vector<uint8_t> bits;   // one per bit
    void u(uint32_t n, uint32_t v) {
        for (int i = int(n) - 1; i >= 0; --i) bits.push_back((v >> i) & 1);
    }
    void ue(uint32_t v) {
        uint32_t leading = 0;
        for (uint32_t x = v + 1; x > 1; x >>= 1) ++leading;
        u(leading, 0);
        u(leading + 1, v + 1);
    }
    void se(int32_t v) { ue(v <= 0 ? uint32_t(-2 * v) : uint32_t(2 * v - 1)); }
    std::vector<uint8_t> nal(uint8_t profile, bool frameMbsOnly, bool scalingMatrix, uint32_t picOrderCntType,
                             uint32_t cycleCount = 1, uint32_t cycleEntriesGiven = 1) {
        std::vector<uint8_t> rbsp;
        rbsp.push_back(profile);
        rbsp.push_back(0);   // constraint flags + reserved
        rbsp.push_back(28);  // level 4.0
        bits.clear();
        ue(0);                                   // seq_parameter_set_id
        if (profile == 100) {
            ue(1);                               // chroma_format_idc (4:2:0)
            ue(0); ue(0); u(1, 0);               // bit_depth_luma_minus8, _chroma_minus8, qpprime_y_zero_transform_bypass_flag
            u(1, scalingMatrix ? 1 : 0);         // seq_scaling_matrix_present_flag
            if (scalingMatrix) {
                for (unsigned list = 0; list < 8; ++list) {
                    u(1, 1);                     // seq_scaling_list_present_flag[i]
                    const unsigned count = list < 6 ? 16 : 64;
                    for (unsigned i = 0; i < count; ++i) se(int32_t((i * 7) % 9) - 4);   // full lists (a 0 ends one early: allowed)
                }
            }
        }
        ue(0);                                   // log2_max_frame_num_minus4
        ue(picOrderCntType);                     // pic_order_cnt_type
        if (picOrderCntType == 0) ue(0);         // log2_max_pic_order_cnt_lsb_minus4
        else if (picOrderCntType == 1) {
            u(1, 1);                             // delta_pic_order_always_zero_flag
            se(0); se(0);                        // offset_for_non_ref_pic, offset_for_top_to_bottom_field
            ue(cycleCount);                      // num_ref_frames_in_pic_order_cnt_cycle
            for (uint32_t i = 0; i < cycleEntriesGiven; ++i) se(1);   // offset_for_ref_frame[i]
        }
        ue(1);                                   // max_num_ref_frames
        u(1, 0);                                 // gaps_in_frame_num_value_allowed_flag
        ue(119);                                 // pic_width_in_mbs_minus1 (1920)
        ue(frameMbsOnly ? 67 : 33);              // pic_height_in_map_units_minus1 (1088 / 544)
        u(1, frameMbsOnly ? 1 : 0);              // frame_mbs_only_flag
        if (!frameMbsOnly) u(1, 0);              // mb_adaptive_frame_field_flag
        u(1, 1);                                 // direct_8x8_inference_flag
        u(1, 0);                                 // frame_cropping_flag
        u(1, 0);                                 // vui_parameters_present_flag
        bits.push_back(1);                       // rbsp_stop_one_bit
        while (bits.size() % 8) bits.push_back(0);
        for (size_t i = 0; i < bits.size(); i += 8) {
            uint8_t b = 0;
            for (unsigned j = 0; j < 8; ++j) b = uint8_t(b << 1 | bits[i + j]);
            rbsp.push_back(b);
        }
        std::vector<uint8_t> out;
        out.push_back(0x67);
        unsigned zeros = 0;
        for (uint8_t b : rbsp) {
            if (zeros >= 2 && b <= 3) { out.push_back(3); zeros = 0; }   // emulation prevention
            out.push_back(b);
            zeros = b ? 0 : zeros + 1;
        }
        return out;
    }
};

// ---- Test 1: 3769fa53 -- what the codec can not decode is refused at dsta; the SPS reader is safe on anything ----
static void testRefuseUndecodable(Guest &g) {
    g.reset(1920, 1080, cc("420v"));
    gNextBitDepth = (8u << 16) | 8u;
    gNextColorInfo = 0;
    gNextEmitNoshowOnce = false;
    gNextDrcLast = NoDrc;
    const int32_t kUnsupported = -12910;   // VtHost.cpp's kVTVideoDecoderUnsupportedDataFormatErr
    const uint8_t uuid[16] = {0xD3, 0x01};
    g.openDecoder(uuid, cc("avc1"));

    // 1a. H.264: progressive passes, interlaced (frame_mbs_only_flag 0) is refused -- Baseline, Main, High with and
    //     without scaling lists, every pic_order_cnt_type. The answer does not depend on the avcC's profile byte alone.
    SpsBuilder sb;
    for (uint8_t profile : {uint8_t(66), uint8_t(77), uint8_t(100)}) {
        for (uint32_t poc : {0u, 1u, 2u}) {
            for (bool scaling : {false, true}) {
                if (profile != 100 && scaling) continue;
                const auto prog = sb.nal(profile, true, scaling, poc);
                const auto inter = sb.nal(profile, false, scaling, poc);
                CHECK(g.dsta(uuid, cc("avc1"), 1920, 1080, cc("avcC"), buildAvcC(prog.data(), prog.size())) == 0);
                CHECK(g.dsta(uuid, cc("avc1"), 1920, 1080, cc("avcC"), buildAvcC(inter.data(), inter.size())) == kUnsupported);
            }
        }
    }
    // Plan A's High-profile SPS is progressive: passes, as before.
    CHECK(g.dsta(uuid, cc("avc1"), 1920, 1080, cc("avcC"), buildAvcC(kH264Sps, sizeof kH264Sps)) == 0);
    // A cycle count declared and not given (truncated inside the cycle): cut short, so not refused as interlaced.
    {
        const auto hungry = sb.nal(66, true, false, 1, 1000000u, 0);
        CHECK(g.dsta(uuid, cc("avc1"), 1920, 1080, cc("avcC"), buildAvcC(hungry.data(), hungry.size())) == 0);
    }
    g.sendSimple(cc("-dec"), uuid);

    // 1b. The Moonlight sizes pass: 3048x2032, 1920x1080, 1280x720 -- H.264 and HEVC, 8 and 10 bits.
    for (auto wh : {std::pair<uint16_t, uint16_t>{3048, 2032}, {1920, 1080}, {1280, 720}}) {
        const uint8_t avc[16] = {0xD3, 0x02};
        g.openDecoder(avc, cc("avc1"));
        CHECK(g.dsta(avc, cc("avc1"), wh.first, wh.second, cc("avcC"), buildAvcC(kH264Sps, sizeof kH264Sps)) == 0);
        g.sendSimple(cc("-dec"), avc);
        for (int depth : {0, 2}) {
            const uint8_t hvc[16] = {0xD3, 0x03};
            g.openDecoder(hvc, cc("hvc1"));
            CHECK(g.dsta(hvc, cc("hvc1"), wh.first, wh.second, cc("hvcC"), buildHvcC(depth, depth)) == 0);
            g.sendSimple(cc("-dec"), hvc);
        }
    }

    // 1c. HEVC: 8 and 10 bits pass; 9 bits, 11 bits, luma != chroma, and a chroma format other than 4:2:0 are refused.
    {
        const uint8_t hvc[16] = {0xD3, 0x04};
        g.openDecoder(hvc, cc("hvc1"));
        CHECK(g.dsta(hvc, cc("hvc1"), 1920, 1080, cc("hvcC"), buildHvcC(0, 0)) == 0);
        CHECK(g.dsta(hvc, cc("hvc1"), 1920, 1080, cc("hvcC"), buildHvcC(2, 2)) == 0);
        CHECK(g.dsta(hvc, cc("hvc1"), 1920, 1080, cc("hvcC"), buildHvcC(1, 1)) == kUnsupported);   // 9-bit
        CHECK(g.dsta(hvc, cc("hvc1"), 1920, 1080, cc("hvcC"), buildHvcC(3, 3)) == kUnsupported);   // 11-bit
        CHECK(g.dsta(hvc, cc("hvc1"), 1920, 1080, cc("hvcC"), buildHvcC(0, 2)) == kUnsupported);   // 8 luma, 10 chroma
        CHECK(g.dsta(hvc, cc("hvc1"), 1920, 1080, cc("hvcC"), buildHvcC(2, 0)) == kUnsupported);   // 10 luma, 8 chroma
        CHECK(g.dsta(hvc, cc("hvc1"), 1920, 1080, cc("hvcC"), buildHvcC(0, 0, 0)) == kUnsupported);   // monochrome
        CHECK(g.dsta(hvc, cc("hvc1"), 1920, 1080, cc("hvcC"), buildHvcC(0, 0, 2)) == kUnsupported);   // 4:2:2
        g.sendSimple(cc("-dec"), hvc);
    }

    // 1d. Sizes through dsta: 8K portrait passes for H.264 and HEVC (4320x7680 is 270x480 = 129600 macroblocks);
    //     8192x4352 is 512x272 = 139264: past 138240; a side past 8192 or below 96 is refused; VP9 is refused past
    //     4096 on a side and past 36864 macroblocks (8K VP9 was accepted before).
    auto dstaIs = [&](const uint8_t *sid, uint32_t codec, uint16_t w, uint16_t h, uint32_t tag,
                      const std::vector<uint8_t> &ext, int32_t want) {
        const int32_t e = g.dsta(sid, codec, w, h, tag, ext);
        if (e != want)
            fprintf(stderr, "dsta %ux%u %08x: err %d, wanted %d (last stage %u value %d)\n", w, h, codec, e, want,
                    vt_host_error_stage, vt_host_error_value);
        CHECK(e == want);
    };
    {
        const uint8_t big[16] = {0xD3, 0x05};
        const auto avcc = buildAvcC(kH264Sps, sizeof kH264Sps);
        const auto hvcc = buildHvcC(0, 0);
        g.openDecoder(big, cc("avc1"));
        dstaIs(big, cc("avc1"), 4320, 7680, cc("avcC"), avcc, 0);
        dstaIs(big, cc("avc1"), 7680, 4320, cc("avcC"), avcc, 0);
        dstaIs(big, cc("avc1"), 8192, 4352, cc("avcC"), avcc, kUnsupported);
        dstaIs(big, cc("avc1"), 8193, 1080, cc("avcC"), avcc, kUnsupported);
        dstaIs(big, cc("avc1"), 95, 1080, cc("avcC"), avcc, kUnsupported);
        dstaIs(big, cc("avc1"), 96, 96, cc("avcC"), avcc, 0);
        g.sendSimple(cc("-dec"), big);
        const uint8_t bigh[16] = {0xD3, 0x06};
        g.openDecoder(bigh, cc("hvc1"));
        dstaIs(bigh, cc("hvc1"), 4320, 7680, cc("hvcC"), hvcc, 0);
        dstaIs(bigh, cc("hvc1"), 8192, 4352, cc("hvcC"), hvcc, kUnsupported);
        g.sendSimple(cc("-dec"), bigh);
        // VP9 (vpcC: version 1, profile 0 at byte 4, 8-bit at byte 6's high nibble): 4096 a side at most, 36864 macroblocks.
        const std::vector<uint8_t> vpcc = {1, 0, 0, 0, 0, 0, 0x80, 0, 0, 0, 0, 0};
        const uint8_t vp[16] = {0xD3, 0x07};
        g.openDecoder(vp, cc("vp09"));
        dstaIs(vp, cc("vp09"), 3840, 2160, cc("vpcC"), vpcc, 0);
        dstaIs(vp, cc("vp09"), 4096, 2304, cc("vpcC"), vpcc, 0);       // 256x144 = 36864: at the limit
        dstaIs(vp, cc("vp09"), 4097, 2160, cc("vpcC"), vpcc, kUnsupported);
        dstaIs(vp, cc("vp09"), 4096, 2400, cc("vpcC"), vpcc, kUnsupported);   // 256x150 = 38400
        dstaIs(vp, cc("vp09"), 7680, 4320, cc("vpcC"), vpcc, kUnsupported);   // 8K: refused (was accepted)
        g.sendSimple(cc("-dec"), vp);
    }

    // 1e. The SPS reader on anything. The avcC's profile byte is kept 100 (and 66) so the reader is reached; the SPS's own
    //     bytes are whatever the case makes them. Every answer is a clean one -- 0, -12910 (not decodable: what 3769fa53
    //     decides), or -12909 (a malformed avcC record, parameterSets' answer, there before) -- and nothing faults
    //     (ASan+UBSan).
    {
        const uint8_t fu[16] = {0xD3, 0x08};
        g.openDecoder(fu, cc("avc1"));
        const int32_t kBadData = -12909;
        auto expectClean = [&](const std::vector<uint8_t> &avcc) {
            const int32_t e = g.dsta(fu, cc("avc1"), 1920, 1080, cc("avcC"), avcc);
            if (e != 0 && e != kUnsupported && e != kBadData)
                fprintf(stderr, "avcC of %zu bytes: dsta err %d (stage %u value %d); first bytes %02x %02x %02x %02x %02x %02x %02x %02x\n",
                        avcc.size(), e, vt_host_error_stage, vt_host_error_value, avcc.size() > 0 ? avcc[0] : 0,
                        avcc.size() > 1 ? avcc[1] : 0, avcc.size() > 2 ? avcc[2] : 0, avcc.size() > 3 ? avcc[3] : 0,
                        avcc.size() > 4 ? avcc[4] : 0, avcc.size() > 5 ? avcc[5] : 0, avcc.size() > 6 ? avcc[6] : 0,
                        avcc.size() > 7 ? avcc[7] : 0);
            CHECK(e == 0 || e == kUnsupported || e == kBadData);
        };
        // Every truncation of built SPSs: High with full scaling lists (nested loops cut at every byte), Baseline with a
        // million-cycle count given none, interlaced ones.
        for (int avcProfile : {100, 66}) {
            const std::vector<std::vector<uint8_t>> built = {
                sb.nal(100, true, true, 0), sb.nal(100, false, true, 1), sb.nal(100, true, false, 2),
                sb.nal(66, true, false, 1, 1000000u, 0), sb.nal(66, false, false, 0), sb.nal(77, true, false, 1)};
            for (const auto &sps : built)
                for (size_t n = 0; n <= sps.size(); ++n) {
                    std::vector<uint8_t> cut(sps.begin(), sps.begin() + n);
                    expectClean(buildAvcC(cut.data(), cut.size(), avcProfile));
                }
        }
        // Long runs (the Exp-Golomb prefix counter stops at 32), emulation-prevention sequences, all ones.
        for (uint32_t n : {0u, 1u, 2u, 3u, 4u, 5u, 7u, 8u, 16u, 64u, 600u}) {
            std::vector<uint8_t> zeros(n, 0), ones(n, 0xff);
            expectClean(buildAvcC(zeros.data(), zeros.size(), 100));
            expectClean(buildAvcC(ones.data(), ones.size(), 100));
        }
        std::vector<uint8_t> epb;
        for (unsigned i = 0; i < 200; ++i) epb.insert(epb.end(), {0x00, 0x00, 0x03, 0x00});
        expectClean(buildAvcC(epb.data(), epb.size(), 100));
        std::vector<uint8_t> zerosThen(296, 0);
        zerosThen.push_back(0x80);
        expectClean(buildAvcC(zerosThen.data(), zerosThen.size(), 100));
        // The avcC record itself cut at every length, its SPS length field saying more than there is.
        const auto prog = sb.nal(100, true, true, 0);
        const auto raw = buildAvcC(prog.data(), prog.size());
        for (size_t n = 0; n < raw.size(); ++n) {
            std::vector<uint8_t> cut(raw.begin(), raw.begin() + n);
            const int32_t e = g.dstaRaw(fu, cc("avc1"), 1920, 1080, cc("avcC"), cut.data(), uint32_t(cut.size()));
            CHECK(e == 0 || e == kUnsupported || e == kBadData);
        }
        auto lying = raw;
        lying[6] = 0xff;
        lying[7] = 0xff;   // 65535 bytes of SPS said, 13 there
        expectClean(lying);
        // Random SPSs, four styles, with and without a SPS NAL header and a High / Baseline profile byte of their own.
        std::mt19937 rng(0xC0DEC0DEu);
        for (unsigned trial = 0; trial < 6000; ++trial) {
            std::vector<uint8_t> sps(1 + (rng() % 160));
            const uint32_t style = rng() % 4;
            for (auto &b : sps) {
                b = uint8_t(rng());
                if (style == 1) b &= uint8_t(rng() % 3 ? 0x07 : 0xff);   // many zero bits: long Exp-Golomb prefixes
                if (style == 2) b = uint8_t(rng() % 2 ? 0x00 : 0x03);     // zeros and emulation bytes
                if (style == 3) b = uint8_t(rng() % 2 ? 0x00 : 0xff);     // zeros and ones
            }
            if (trial % 3 == 0) sps[0] = 0x67;
            if (trial % 3 == 1 && sps.size() > 1) sps[1] = uint8_t(rng() % 2 ? 100 : 66);
            expectClean(buildAvcC(sps.data(), sps.size(), trial % 2 ? 100 : 66));
        }
        g.sendSimple(cc("-dec"), fu);
    }
    g.sendSimple(cc("-dec"), uuid);
    printf("test_qcom_iris_decoder_v2: [PASS] 3769fa53 refuse undecodable (H.264 interlaced, HEVC depth, VP9/MBPF), 8K portrait, SPS reader fuzz\n");
}

// ---- Test 2: 3769fa53 -- IrisMedia's per-codec frame limits through the V4L2 ioctls ----
// V4L2 pixel formats are packed little-endian (v4l2_fourcc): IrisMedia.cpp's FourccH264 = 0x34363248 is 'H264'.
static constexpr uint32_t v4l2Fourcc(const char *s) {
    return uint32_t(uint8_t(s[0])) | uint32_t(uint8_t(s[1])) << 8 | uint32_t(uint8_t(s[2])) << 16 | uint32_t(uint8_t(s[3])) << 24;
}

static void testFrameLimitsIoctl(void) {
    // VIDIOC_ENUM_FRAMESIZES = 74, VIDIOC_S_FMT = 5 on the decoder device (VtHost.cpp's IocEnumFramesizes / IocSFmt);
    // S_FMT takes the OUTPUT queue (type 9: the bitstream's codec and size) and opens the iris session for it.
    gNextDrcLast = NoDrc;
    constexpr uint32_t kEnumFramesizes = 74, kSFmt = 5, kOutputMplane = 10, kEinval = 22;   // V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE
    auto withSession = [&](auto &&body) {
        uint32_t sid = 0;
        CHECK(iris_media_open(IrisMediaDecoder, &sid) == 0 && sid);
        body(sid);
        CHECK(iris_media_close(IrisMediaDecoder, sid) == 0);
    };
    auto enumSizes = [&](uint32_t sid, uint32_t fourcc, uint32_t (&s)[11]) {   // struct v4l2_frmsizeenum: 44 bytes
        memset(s, 0, sizeof s);
        s[1] = fourcc;
        CHECK(iris_media_ioctl(IrisMediaDecoder, sid, kEnumFramesizes, s, sizeof s, sizeof s) == 0);
    };
    auto setOutput = [&](uint32_t sid, uint32_t fourcc, uint32_t w, uint32_t h) {
        uint32_t f[52] = {};   // struct v4l2_format, 208 bytes, native byte order
        f[0] = kOutputMplane;  // type; f[1] the pad
        f[2] = w;              // width
        f[3] = h;              // height
        f[4] = fourcc;         // pixelformat
        return iris_media_ioctl(IrisMediaDecoder, sid, kSFmt, f, sizeof f, sizeof f);
    };
    // ENUM_FRAMESIZES: continuous (3), 96..8192 both ways, MBPF 138240 -- VP9 96..4096 and 36864.
    for (uint32_t fourcc : {v4l2Fourcc("H264"), v4l2Fourcc("HEVC"), v4l2Fourcc("AV01")}) {
        withSession([&](uint32_t sid) {
            uint32_t s[11];
            enumSizes(sid, fourcc, s);
            CHECK(s[2] == 3 && s[3] == 96 && s[4] == 8192 && s[5] == 1);   // continuous, step 1
            CHECK(s[6] == 96 && s[7] == 8192 && s[8] == 1);
            CHECK(s[9] == 138240);
        });
    }
    withSession([&](uint32_t sid) {
        uint32_t s[11];
        enumSizes(sid, v4l2Fourcc("VP90"), s);
        CHECK(s[2] == 3 && s[3] == 96 && s[4] == 4096 && s[6] == 96 && s[7] == 4096 && s[9] == 36864);
    });
    // S_FMT: what fits opens; what does not is EINVAL before anything is opened. One session per accepted size.
    struct Fit { uint32_t fourcc, w, h; bool ok; };
    const Fit fits[] = {
        {v4l2Fourcc("H264"), 4320, 7680, true},    // 8K portrait: 270x480 = 129600
        {v4l2Fourcc("H264"), 7680, 4320, true},
        {v4l2Fourcc("H264"), 96, 96, true},
        {v4l2Fourcc("H264"), 95, 96, false},
        {v4l2Fourcc("H264"), 8192, 4352, false},   // 512x272 = 139264 > 138240
        {v4l2Fourcc("H264"), 8191, 4352, false},   // 512x272 as well: the side is within 8192, the macroblocks are not
        {v4l2Fourcc("H264"), 8192, 4336, false},   // 512x271 = 138752 > 138240
        {v4l2Fourcc("H264"), 8192, 4320, true},    // 512x270 = 138240: at the limit
        {v4l2Fourcc("HEVC"), 4320, 7680, true},
        {v4l2Fourcc("HEVC"), 8193, 96, false},
        {v4l2Fourcc("VP90"), 4096, 2304, true},    // 256x144 = 36864: at the limit
        {v4l2Fourcc("VP90"), 4097, 2160, false},   // a side past 4096
        {v4l2Fourcc("VP90"), 7680, 4320, false},   // 8K VP9: refused (was accepted)
        {v4l2Fourcc("VP90"), 4096, 2400, false},   // 256x150 = 38400 > 36864
        {v4l2Fourcc("VP90"), 4096, 2176, true},    // 256x136 = 34816
        {v4l2Fourcc("AV01"), 7680, 4320, true},    // 480x270 = 129600
    };
    for (const Fit &fit : fits) {
        withSession([&](uint32_t sid) {
            const int r = setOutput(sid, fit.fourcc, fit.w, fit.h);
            if ((fit.ok && r != 0) || (!fit.ok && r != int(kEinval)))
                fprintf(stderr, "S_FMT %08x %ux%u: r=%d, wanted %d\n", fit.fourcc, fit.w, fit.h, r, fit.ok ? 0 : int(kEinval));
            if (fit.ok) CHECK(r == 0);
            else CHECK(r == int(kEinval));
        });
    }
    printf("test_qcom_iris_decoder_v2: [PASS] 3769fa53 frame limits (ENUM_FRAMESIZES / S_FMT): 8K portrait, VP9 4096 & MBPF, min 96\n");
}

// ---- Test 3: 4fb6f545 -- a source change in the middle of a stream is followed, with per-frame dfin ----
static const uint32_t full = 0x36000003u, limited = 0x34000003u;   // HFI_PROP_SIGNAL_COLOR_INFO: present + full range / limited

struct SourceChangeCase {
    const char *name;
    bool hevc;
    uint32_t w0, h0, w1, h1;
    uint32_t depth0, depth1;
    uint32_t color0, color1;
    DrcLast last;
    bool full0, full1;   // the firmware's range flag before and after the change
};

static void runSourceChange(Guest &g, const SourceChangeCase &c) {
    const uint32_t codec = c.hevc ? cc("hvc1") : cc("avc1");
    const uint32_t extTag = c.hevc ? cc("hvcC") : cc("avcC");
    const uint32_t narrow = cc("420v"), wide = cc("x420");   // limited range, 8 and 10 bits
    g.reset(c.w0, c.h0, c.depth0 == 10 ? wide : narrow);
    gNextBitDepth = (c.depth0 << 16) | c.depth0;
    gNextColorInfo = c.color0;
    gNextEmitNoshowOnce = false;
    gNextDrcLast = c.last;
    gNextDrcAtInput = 4;   // frames 1..3 of the first sequence; frame 4 carries the new parameter sets
    gNextDrcWidth = c.w1;
    gNextDrcHeight = c.h1;
    gNextDrcBitDepth = (c.depth1 << 16) | c.depth1;
    gNextDrcColorInfo = c.color1;

    const uint32_t opensBefore = gFwTotalOpens.load();
    const uint32_t closesBefore = gFwTotalCloses.load();
    const uint32_t errorsBefore = vt_host_errors;
    uint8_t uuid[16] = {0x4F, 0x54, 0x45, uint8_t(c.last)};
    const auto ext = c.hevc ? buildHvcC(int(c.depth0) - 8, int(c.depth0) - 8)
                            : buildAvcC(kH264Sps, sizeof kH264Sps);
    const auto key = c.hevc ? makeLenPrefixedNal(kHevcIrap, sizeof kHevcIrap)
                            : makeLenPrefixedNal(kH264Idr, sizeof kH264Idr);
    const auto trail = c.hevc ? makeLenPrefixedNal(kHevcTrail, sizeof kHevcTrail)
                              : makeLenPrefixedNal(kH264P, sizeof kH264P);

    g.openAndStart(uuid, codec, uint16_t(c.w0), uint16_t(c.h0), extTag, ext);
    // Frames 1..3 of the first sequence, 4 (the change), 5..10 of the new one; a dfin after every frame, as Moonlight does.
    std::chrono::steady_clock::duration worstDfin{};
    for (int64_t fid = 1; fid <= 10; ++fid) {
        g.sendFrame(uuid, fid, (fid == 1 || fid == 4) ? key : trail);
        if (fid == 1) g.waitCond([&] { return g.demtOk >= 1; });   // the first settings change starts CAPTURE
        const auto t0 = std::chrono::steady_clock::now();
        g.sendDfin(uuid);
        const auto t1 = std::chrono::steady_clock::now();
        worstDfin = std::max(worstDfin, t1 - t0);
        g.waitCond([&] { return g.demtOk >= uint32_t(fid); });
    }
    CHECK(worstDfin < std::chrono::seconds(2));   // never the FinishMs deadline: the drain ended, or the frame came out
    CHECK(g.demtOk == 10);
    CHECK(g.demtDrop == 0);
    // The Dpba asks for the description's depth and the firmware's range: limited at the start (fullRange is reset), the
    // first settings change's range, then the change's -- each sent only when the format asked for differs (8a9c88bf).
    const bool ten = c.depth0 == 10;
    const uint32_t narrowF = cc("420f"), wideF = cc("xf20");
    auto asked = [&](bool full) { return ten ? (full ? wideF : wide) : (full ? narrowF : narrow); };
    std::vector<uint32_t> expectedDpba{asked(false)};
    for (bool full : {c.full0, c.full1})
        if (asked(full) != expectedDpba.back()) expectedDpba.push_back(asked(full));
    if (g.dpbaFormats != expectedDpba) {
        fprintf(stderr, "%s: Dpba sequence:", c.name);
        for (uint32_t f : g.dpbaFormats) fprintf(stderr, " %08x", f);
        fprintf(stderr, " -- wanted:");
        for (uint32_t f : expectedDpba) fprintf(stderr, " %08x", f);
        fprintf(stderr, "\n");
    }
    CHECK(g.dpbaFormats == expectedDpba);
    CHECK(!g.dbufFormats.empty() && g.dbufFormats.back() == expectedDpba.back());
    CHECK(g.dbufFormats.size() >= 4);
    // The device session stayed open through the change: one open, no close, two settings changes, the RAW port stopped
    // and started once more; every frame came out of the new sequence.
    {
        IOLockLock(&gDeviceLock);
        const uint32_t dOpens = gFwTotalOpens.load() - opensBefore;
        const uint32_t dCloses = gFwTotalCloses.load() - closesBefore;
        if (dOpens != 1 || dCloses != 0 || gFwSessions.size() != 1) {
            fprintf(stderr, "%s: reopen: dOpens=%u dCloses=%u sessions=%zu\n", c.name, dOpens, dCloses, gFwSessions.size());
            for (const auto &kv : gFwSessions)
                fprintf(stderr, "  fw %u: decoded=%u drcFired=%d restarted=%d settings=%u rawStops=%u rawStarts=%u\n", kv.first,
                        kv.second.decodedCount, int(kv.second.drcFired), int(kv.second.restarted),
                        kv.second.settingsChanges, kv.second.rawStops, kv.second.rawStarts);
        }
        CHECK(dOpens == 1 && dCloses == 0 && gFwSessions.size() == 1);
        const FwSession &fw = gFwSessions.begin()->second;
        if (fw.decodedCount != 10 || !fw.drcFired || !fw.restarted || fw.settingsChanges != 2 || fw.rawStops != 1 ||
            fw.rawStarts != 2 || vt_host_errors != errorsBefore) {
            fprintf(stderr, "%s: decoded=%u drcFired=%d restarted=%d settings=%u rawStops=%u rawStarts=%u vt_errors=%u (+%u)\n",
                    c.name, fw.decodedCount, int(fw.drcFired), int(fw.restarted), fw.settingsChanges, fw.rawStops,
                    fw.rawStarts, vt_host_errors, vt_host_errors - errorsBefore);
            const uint32_t tn = vt_host_trace_count;
            for (uint32_t ti = tn > 24 ? tn - 24 : 0; ti < tn; ++ti)
                fprintf(stderr, "  trace[%u]: %s\n", ti, vt_host_trace[ti % 64]);
            fflush(stderr);
        }
        CHECK(fw.decodedCount == 10);
        CHECK(fw.drcFired && fw.restarted && fw.settingsChanges == 2);
        CHECK(fw.rawStops == 1 && fw.rawStarts == 2);
        // The dfin of the change's frame drained (the frame could not come out before the restart): its last buffer went
        // out only after that frame was decoded. The other dfins drain only where the frame had not come out yet (#6).
        CHECK(!fw.drainPending && fw.drainLasts >= 1);
        CHECK(fw.drainLastAfterChangeAtDecoded >= 4);
        CHECK(fw.width == c.w1 && fw.height == c.h1 && fw.bitDepth == ((c.depth1 << 16) | c.depth1));
        IOLockUnlock(&gDeviceLock);
    }
    CHECK(vt_host_errors == errorsBefore);
    g.closeSession(uuid);
    freeAllSurfaces();
    printf("test_qcom_iris_decoder_v2: [PASS] 4fb6f545 %s\n", c.name);
}

static void testSourceChange(Guest &g) {
    runSourceChange(g, {"avc1 1920x1080 -> 1280x720, 8-bit limited, PSC_LAST on a buffer", false,
                        1920, 1080, 1280, 720, 8, 8, limited, limited, PscOnBuffer, false, false});
    runSourceChange(g, {"hvc1 1920x1080 -> 1280x720, 8-bit limited, PSC_LAST info packet then a buffer", true,
                        1920, 1080, 1280, 720, 8, 8, limited, limited, PscInfoThenBuffer, false, false});
    runSourceChange(g, {"hvc1 1280x720 -> 1920x1080 (upsizing; copy mode crops), 8-bit", true,
                        1280, 720, 1920, 1080, 8, 8, limited, limited, PscOnBuffer, false, false});
    // The pool's pixel format follows the description's bit depth (s->tenBit, from the hvcC at dsta) and the firmware's
    // range flag (the G_FMT of the re-set-up queue, 8a9c88bf): an in-band depth change with the same hvcC changes the range
    // asked for, not the depth, and copyFrame narrows the device's P010 to the pool's 8 bits.
    runSourceChange(g, {"hvc1 limited -> full range ('420v' then '420f'); the firmware goes 8 -> 10-bit under an 8-bit hvcC", true,
                        1920, 1080, 1920, 1080, 8, 10, limited, full, PscOnBuffer, false, true});
    runSourceChange(g, {"hvc1 full range -> limited ('xf20' then 'x420'); the firmware goes 10 -> 8-bit under a 10-bit hvcC", true,
                        1920, 1080, 1920, 1080, 10, 8, full, limited, PscInfoThenBuffer, true, false});
    runSourceChange(g, {"hvc1 8-bit limited -> 8-bit full range ('420v' then '420f')", true,
                        1920, 1080, 1920, 1080, 8, 8, limited, full, PscOnBuffer, false, true});
    runSourceChange(g, {"hvc1 10-bit limited -> 10-bit full range ('x420' then 'xf20'), size too", true,
                        1280, 720, 1920, 1080, 10, 10, limited, full, PscInfoThenBuffer, false, true});
}

// ---- Test 4: f6c11cee -- the surface's seed is told of each frame written, where the board binds the calls ----
#if !TEST_VT_DIRECT
static uint32_t testSurfaceSeed(Guest &g) {
    g.reset(1920, 1080, cc("420v"));
    gNextBitDepth = (8u << 16) | 8;
    gNextColorInfo = 0;
    gNextEmitNoshowOnce = false;
    gNextDrcLast = NoDrc;
    hookReset();
    const uint8_t uuid[16] = {0xF6, 0x11};
    const auto hvcc = buildHvcC(0, 0);
    const auto irap = makeLenPrefixedNal(kHevcIrap, sizeof kHevcIrap);
    const auto pfrm = makeLenPrefixedNal(kHevcTrail, sizeof kHevcTrail);
    const uint32_t errorsBefore = vt_host_errors;
    uint32_t expectedErrors = 0;

    g.openAndStart(uuid, cc("hvc1"), 1920, 1080, cc("hvcC"), hvcc);
    for (int64_t fid = 1; fid <= 4; ++fid) {
        g.sendFrame(uuid, fid, fid == 1 ? irap : pfrm);
        if (fid == 1) g.waitCond([&] { return g.demtOk >= 1; });
        g.waitCond([&] { return g.demtOk >= uint32_t(fid); });
    }
    CHECK(g.demtOk == 4 && g.demtDrop == 0);
#ifdef TEST_SURFACE_HOOKS_WIRED
    // Copy mode: the copy path looks the surface up and locks it before the copy writes, looks it up and unlocks after:
    // two lookups, one lock, one unlock a frame, each unlock on the surface just locked.
    CHECK(gLocks.load() == 4);
    CHECK(gUnlocks.load() == 4);
    CHECK(gLookups.load() == 8);
    {
        std::lock_guard<std::mutex> lk(gOrderMu);
        CHECK(gOrder.size() == 8);
        for (size_t i = 0; i < gOrder.size(); i += 2) {
            CHECK(gOrder[i].first == 0 && gOrder[i + 1].first == 1);
            CHECK(gOrder[i].second == gOrder[i + 1].second);
        }
    }
#else
    // VtHost.cpp without QCOM_IRIS_SURFACE_SEED_HOOKS (production): surfaceWrite is a no-op and the frames go as before.
#endif
    CHECK(vt_host_errors == errorsBefore);
    g.closeSession(uuid);
    freeAllSurfaces();

#ifdef TEST_SURFACE_HOOKS_WIRED
    // A lookup the board refuses: reported (stage 84) on each side of the copy, the frame still handed over.
    g.reset(1920, 1080, cc("420v"));
    hookReset();
    gRefuseLookup = true;
    const uint8_t uuid2[16] = {0xF6, 0x12};
    g.openAndStart(uuid2, cc("hvc1"), 1920, 1080, cc("hvcC"), hvcc);
    g.sendFrame(uuid2, 1, irap);
    g.waitCond([&] { return g.demtOk >= 1; });
    g.waitCond([&] { return g.demtOk >= 1; });
    CHECK(gLookups.load() >= 2);   // both sides of the copy were attempted
    CHECK(gLocks.load() == 0 && gUnlocks.load() == 0);
    CHECK(vt_host_errors > errorsBefore);
    CHECK(vt_host_error_stage == 84);
    expectedErrors = vt_host_errors - errorsBefore;
    g.closeSession(uuid2);
    freeAllSurfaces();
    gRefuseLookup = false;
    printf("test_qcom_iris_decoder_v2: [PASS] f6c11cee surface seed hooks WIRED (copy mode): lock/unlock bracket each frame; a refused lookup reported\n");
#else
    printf("test_qcom_iris_decoder_v2: [PASS] f6c11cee surface seed hooks COMPILED OUT (production, copy mode): frames flow untouched\n");
#endif
    return expectedErrors;
}
#else
// Direct mode, the kernel's default on device: each CAPTURE slot holds a pool surface the device decodes into. The seed lock
// is taken with the surface (takeSurface, at the settings change that starts CAPTURE), released when its frame goes out
// (emitFrame), and a surface the device never finished with is released where the slot lets go of it (giveSurfacesBack: a
// source change, the close), before the guest's pool is told to forget it. 1280x720: the pool's layout (stride 1280, 736
// rows) is the device's, so the slots go direct, every Dbuf asking for whatever frame (,frm 0).
static bool allDbufTakeSurface(const Guest &g) {
    if (g.dbufFrames.empty()) return false;
    for (int64_t frame : g.dbufFrames)
        if (frame != 0) return false;
    return true;
}

static uint32_t testSurfaceSeed(Guest &g) {
    const uint8_t uuid[16] = {0xF6, 0x21};
    const auto hvcc = buildHvcC(0, 0);
    const auto irap = makeLenPrefixedNal(kHevcIrap, sizeof kHevcIrap);
    const auto pfrm = makeLenPrefixedNal(kHevcTrail, sizeof kHevcTrail);
    gNextBitDepth = (8u << 16) | 8;
    gNextColorInfo = 0;
    gNextEmitNoshowOnce = false;
    gNextDrcLast = NoDrc;

    // (1) the slots take their surfaces at the first settings change; one frame comes out: its surface's lock was released
    //     first, the others' at the close, before the pool forgets them
    g.reset(1280, 720, cc("420v"));
    hookReset();
    const uint32_t errorsBefore = vt_host_errors;
    g.openAndStart(uuid, cc("hvc1"), 1280, 720, cc("hvcC"), hvcc);
    g.sendFrame(uuid, 1, irap);
    g.waitCond([&] { return g.demtOk >= 1; });
    CHECK(g.demtOk == 1 && g.demtDrop == 0);
    CHECK(allDbufTakeSurface(g));   // the slots' surfaces, none asked for a frame: direct mode
#ifdef TEST_SURFACE_HOOKS_WIRED
    const uint32_t taken = gLocks.load();
    CHECK(taken >= 2 && gUnlocks.load() == 1);   // the frame's surface (released) and at least one more slot's (held)
    CHECK(gLookups.load() == taken + 1);
#endif
    CHECK(vt_host_errors == errorsBefore);
    g.closeSession(uuid);
    freeAllSurfaces();
#ifdef TEST_SURFACE_HOOKS_WIRED
    CHECK(gLocks.load() >= taken && gLocks.load() == gUnlocks.load());   // the slots' other surfaces: released at the close
    CHECK(gLookups.load() == 2 * gLocks.load());
    CHECK(hookCount(2) >= 1);                                            // the pool forgot them after the last release
#endif

    // (2) a stream: a frame out of a surface releases that surface's lock and the slot takes another; all paired at the close
    g.reset(1280, 720, cc("420v"));
    hookReset();
    g.openAndStart(uuid, cc("hvc1"), 1280, 720, cc("hvcC"), hvcc);
    for (int64_t fid = 1; fid <= 8; ++fid) {
        g.sendFrame(uuid, fid, fid == 1 ? irap : pfrm);
        if (fid == 1) g.waitCond([&] { return g.demtOk >= 1; });
        g.waitCond([&] { return g.demtOk >= uint32_t(fid); });
#ifdef TEST_SURFACE_HOOKS_WIRED
        CHECK(gUnlocks.load() >= uint32_t(fid));   // every frame handed over released its surface first
#endif
    }
    CHECK(g.demtOk == 8 && g.demtDrop == 0);
    CHECK(allDbufTakeSurface(g));
    CHECK(vt_host_errors == errorsBefore);
#ifdef TEST_SURFACE_HOOKS_WIRED
    CHECK(gUnlocks.load() == 8);   // one release a frame, none other yet: the slots still holding a surface are locked
#endif
    g.closeSession(uuid);
    freeAllSurfaces();
#ifdef TEST_SURFACE_HOOKS_WIRED
    CHECK(gLocks.load() == gUnlocks.load());        // those: released at the close
    CHECK(gLookups.load() == 2 * gLocks.load());
#endif

    // (3) a source change in the stream: the slots' surfaces (the device mid-frame on some) go back at restartCapture,
    //     their locks released first; the new sequence's surfaces pair the same way
    g.reset(1280, 720, cc("420v"));
    hookReset();
    runSourceChange(g, {"hvc1 8-bit limited -> 8-bit full range (direct mode)", true,
                        1280, 720, 1280, 720, 8, 8, limited, full, PscOnBuffer, false, true});
    CHECK(allDbufTakeSurface(g));
#ifdef TEST_SURFACE_HOOKS_WIRED
    CHECK(gLocks.load() >= 1 && gLocks.load() == gUnlocks.load());
    CHECK(gLookups.load() == 2 * gLocks.load());
    CHECK(hookCount(2) >= 2);   // the pool forgot the old sequence's surfaces at the change, the rest at the close
#endif

#ifdef TEST_SURFACE_HOOKS_WIRED
    // (4) a board that refuses the lookup: reported once per surface taken (stage 84), no lock asked for and so none to
    //     release at the frame; the frames still come out
    g.reset(1280, 720, cc("420v"));
    hookReset();
    gRefuseLookup = true;
    const uint32_t errorsBefore4 = vt_host_errors;
    g.openAndStart(uuid, cc("hvc1"), 1280, 720, cc("hvcC"), hvcc);
    for (int64_t fid = 1; fid <= 3; ++fid) {
        g.sendFrame(uuid, fid, fid == 1 ? irap : pfrm);
        if (fid == 1) g.waitCond([&] { return g.demtOk >= 1; });
        g.waitCond([&] { return g.demtOk >= uint32_t(fid); });
    }
    CHECK(g.demtOk == 3 && g.demtDrop == 0 && allDbufTakeSurface(g));
    g.closeSession(uuid);
    freeAllSurfaces();
    gRefuseLookup = false;
    CHECK(gLocks.load() == 0 && gUnlocks.load() == 0);
    CHECK(gLookups.load() >= 4 && vt_host_errors - errorsBefore4 == gLookups.load());   // one report a lookup, none at the frame
    CHECK(vt_host_error_stage == 84);
    printf("test_qcom_iris_decoder_v2: [PASS] f6c11cee surface seed hooks WIRED (direct mode): each surface's lock released at its frame, or at the close / the source change before the pool forgets it; a refused lookup reported once\n");
    return vt_host_errors - errorsBefore4;
#else
    printf("test_qcom_iris_decoder_v2: [PASS] f6c11cee surface seed hooks COMPILED OUT (production, direct mode): frames flow untouched\n");
    return 0;
#endif
}
#endif

int main(void) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    memset(&gCore, 0, sizeof gCore);
    CHECK(iris_media_devices() == 1);   // QCOM_IRIS_ENABLE_ENCODER OFF => decoder only
    CHECK(vt_host_available());

    Guest g;
    g.host = vt_host_client_open(&g, Guest::onSend, current_task(), proc_selfpid());
    CHECK(g.host != nullptr);

#if TEST_VT_DIRECT
    // The mode is read once per process: this build runs the surface seed cases alone.
    const uint32_t expectedErrors = testSurfaceSeed(g);
#else
    testRefuseUndecodable(g);
    testFrameLimitsIoctl();
    testSourceChange(g);
    const uint32_t expectedErrors = testSurfaceSeed(g);
#endif

    vt_host_client_close(g.host);
    stopFw();
    CHECK(gIovaMap.empty());   // every device mapping released: no leak across the re-set-up queues
    CHECK(gSurfaces.empty());
    CHECK(vt_host_errors == expectedErrors);
    printf("test_qcom_iris_decoder_v2: ALL DECODER/VPU V2 FIXES PASSED (%d checks, errors=%u)\n",
           gChecks, vt_host_errors);
    return 0;
}
