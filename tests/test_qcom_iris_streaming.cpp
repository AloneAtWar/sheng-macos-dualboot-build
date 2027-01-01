// SPDX-License-Identifier: BSD-2-Clause-Patent
// Full-stack ASan+UBSan regression suite for the QcomIris streaming 4-in-1 bundle
// compiled with production sheng defaults (QCOM_IRIS_ENABLE_ENCODER OFF,
// QCOM_IRIS_HEAP_TABLES OFF).
//
// Coverage:
//   1. Fix #4 (3944d594): AV1 linear output omits HFI_PROP_UBWC_STRIDE_SCANLINE,
//      uses HFI_PAYLOAD_U32_ENUM for film_grain/super_block, preserves leading
//      OBU_TEMPORAL_DELIMITER before prepended av1C configOBU, and decodes
//      multiple frames (including NOSHOW) without deadlock.
//   2. Fix #6 (1e8b549d): Per-frame dfin streaming (> MaxReplay = 16 frames,
//      Moonlight FFmpegVideoDecoder pattern) keeps the VPU session open with zero
//      close/reopen and zero dropped frames; fresh session drops mid-GOP first
//      P-frame under resync and starts cleanly at the next IRAP; dfin on an
//      inactive/stopped session replies immediately with err=0.
//   3. Fix #8 (84335738): dcap for 'hvc1' returns ,err=0 and ,dca bplist with
//      VTSupportedProfiles=[1,2] and VTPerProfileSupport["1"/"2"] level 150;
//      unsupported/missing codecs return -12900; non-request flags ignored.
//   4. Fix 8a9c88bf (#11): Firmware HFI_PROP_SIGNAL_COLOR_INFO full-range flag
//      propagates through IrisSession -> IrisMedia G_FMT -> VtHost Dpba:
//      8-bit full-range switches '420v' -> '420f', 10-bit full-range switches
//      'x420' -> 'xf20', while limited-range and unspecified stay on '420v'.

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

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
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
#error "test_qcom_iris_streaming.cpp must be built with default production flags (QCOM_IRIS_ENABLE_ENCODER OFF)"
#endif
#ifdef QCOM_IRIS_HEAP_TABLES
#error "test_qcom_iris_streaming.cpp must be built with default production flags (QCOM_IRIS_HEAP_TABLES OFF)"
#endif

using namespace vtwire;

static int gChecks = 0;
#define CHECK(cond)                                                                           \
    do {                                                                                      \
        ++gChecks;                                                                            \
        if (!(cond)) {                                                                        \
            fprintf(stderr, "test_qcom_iris_streaming: FAILED %s:%d: %s\n", __FILE__,         \
                    __LINE__, #cond);                                                         \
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
extern "C" int proc_selfpid(void) { return 7001; }
extern "C" ipc_space_t get_task_ipcspace(task_t) { return reinterpret_cast<ipc_space_t>(0x3); }
extern "C" kern_return_t mach_port_deallocate(ipc_space_t, mach_port_name_t) { return 0; }

bool PE_parse_boot_argn(const char *arg, void *ptr, int max_len) {
    if (!strcmp(arg, "vt-direct") && max_len >= 4) {
        int v = 0; // Copy mode exercises Dbuf/copyFrame/Demt cleanly in host test.
        memcpy(ptr, &v, 4);
        return true;
    }
    return false;
}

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

static SimSurface *allocSurface(uint32_t id, uint32_t format, uint32_t w, uint32_t h) {
    const uint32_t bpp = (format == cc("x420") || format == cc("xf20")) ? 2u : 1u;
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
    const uint32_t bpp = (s.format == cc("x420") || s.format == cc("xf20")) ? 2u : 1u;
    const uint32_t hAlign = (s.height + 31u) & ~31u;
    // Plane 0 (luma)
    wr32(0x60 + 0x00, s.width);
    wr32(0x60 + 0x04, s.height);
    wr32(0x60 + 0x08, s.stride);
    wr32(0x60 + 0x0c, s.plane0Off);
    wr64(0x60 + 0x10, uint64_t(s.stride) * hAlign);
    wr32(0x60 + 0x18, bpp);
    // Plane 1 (chroma)
    wr32(0x60 + 0x20, s.width / 2u);
    wr32(0x60 + 0x24, s.height / 2u);
    wr32(0x60 + 0x28, s.stride);
    wr32(0x60 + 0x2c, s.plane1Off);
    wr64(0x60 + 0x30, uint64_t(s.stride) * (hAlign / 2u));
    wr32(0x60 + 0x38, bpp * 2u);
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

// ---- Simulated SM8550 Iris HFI Gen2 VPU firmware ----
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
    bool sawWorstCompSub = false;
    bool sawWorstCplxSub = false;
    uint32_t decodedCount = 0;
    std::vector<uint8_t> firstInputBytes;
    std::vector<FwBuf> pendingIn;
    std::vector<FwBuf> freeOut;
};

static std::map<uint32_t, FwSession> gFwSessions;
static std::atomic<uint32_t> gFwTotalOpens{0};
static std::atomic<uint32_t> gFwTotalCloses{0};
static uint32_t gNextBitDepth = (8u << 16) | 8u;
static uint32_t gNextColorInfo = 0;
static bool gNextEmitNoshowOnce = false;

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

static void fwProcessPending(struct qcom_iris_session *s, FwSession &fw) {
    if (!fw.sentSettingsChange && !fw.pendingIn.empty()) {
        fw.sentSettingsChange = true;
        uint8_t msg[512];
        struct qcom_iris_hfi_writer w;
        qcom_iris_hfi_begin(&w, msg, sizeof msg, s->session_id, 1);
        const uint32_t res = (fw.width << 16) | fw.height;
        const uint32_t crop[2] = {0, 0};
        const uint32_t frames = HFI_BITMASK_FRAME_MBS_ONLY_FLAG;
        const uint32_t minOut = 4;
        const uint32_t one = 1;
        qcom_iris_hfi_add(&w, HFI_PROP_BITSTREAM_RESOLUTION, 0, HFI_PAYLOAD_U32, HFI_PORT_BITSTREAM,
                          0, &res, 4);
        qcom_iris_hfi_add(&w, HFI_PROP_CROP_OFFSETS, 0, HFI_PAYLOAD_64_PACKED, HFI_PORT_BITSTREAM,
                          0, crop, 8);
        qcom_iris_hfi_add(&w, HFI_PROP_LUMA_CHROMA_BIT_DEPTH, 0, HFI_PAYLOAD_U32, HFI_PORT_BITSTREAM,
                          0, &fw.bitDepth, 4);
        qcom_iris_hfi_add(&w, HFI_PROP_CODED_FRAMES, 0, HFI_PAYLOAD_U32, HFI_PORT_BITSTREAM, 0,
                          &frames, 4);
        qcom_iris_hfi_add(&w, HFI_PROP_BUFFER_FW_MIN_OUTPUT_COUNT, 0, HFI_PAYLOAD_U32,
                          HFI_PORT_BITSTREAM, 0, &minOut, 4);
        if (fw.colorInfo) {
            qcom_iris_hfi_add(&w, HFI_PROP_SIGNAL_COLOR_INFO, 0, HFI_PAYLOAD_32_PACKED,
                              HFI_PORT_BITSTREAM, 0, &fw.colorInfo, 4);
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
        return;
    }
    while (fw.inputStarted && fw.outputStarted && !fw.pendingIn.empty() && !fw.freeOut.empty()) {
        if (fw.emitNoshowOnce && fw.freeOut.size() < 2) break;
        FwBuf in = fw.pendingIn.front();
        fw.pendingIn.erase(fw.pendingIn.begin());
        FwBuf out = fw.freeOut.front();
        fw.freeOut.erase(fw.freeOut.begin());

        fwDeliverBufDone(s, HFI_BUFFER_BITSTREAM, HFI_PORT_BITSTREAM, in.index, in.addr,
                         in.dataSize, 0, in.ts, 0);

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
        case HFI_CMD_SUBSCRIBE_MODE:
            if (p->port == HFI_PORT_RAW) {
                const uint32_t words = (p->size - sizeof(*p)) / 4u;
                for (uint32_t i = 1; i < words; ++i) {
                    if (p->payload[i] == HFI_PROP_WORST_COMPRESSION_RATIO)
                        fw.sawWorstCompSub = true;
                    if (p->payload[i] == HFI_PROP_WORST_COMPLEXITY_FACTOR)
                        fw.sawWorstCplxSub = true;
                }
            }
            break;
        case HFI_CMD_START:
            if (p->port == HFI_PORT_BITSTREAM) fw.inputStarted = true;
            else fw.outputStarted = true;
            fwProcessPending(s, fw);
            break;
        case HFI_CMD_RESUME:
            fwProcessPending(s, fw);
            break;
        case HFI_CMD_STOP: {
            if (p->port == HFI_PORT_BITSTREAM) fw.inputStarted = false;
            else if (p->port == HFI_PORT_RAW) fw.outputStarted = false;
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
            fwProcessPending(s, fw);
            if (!fw.freeOut.empty()) {
                FwBuf ob = fw.freeOut.front();
                fw.freeOut.erase(fw.freeOut.begin());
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
                fwProcessPending(s, fw);
            } else if (b.type == HFI_BUFFER_RAW) {
                bool dup = false;
                for (const auto &e : fw.freeOut)
                    if (e.index == b.index) { dup = true; break; }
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

// ---- Minimal bplist00 reader for Dpba / dcap assertions ----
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
        out = int64_t(rdBE(buf + pos, nbytes));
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
    memcpy(fds.data() + 94, ext, extSz);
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
    memcpy(v.data() + 16, sdat, sz);
    return v;
}

static std::vector<uint8_t> makeLenPrefixedNal(const uint8_t *nal, size_t sz) {
    std::vector<uint8_t> out(4 + sz);
    put32(out.data(), uint32_t(sz));
    memcpy(out.data() + 4, nal, sz);
    return out;
}

// ---- Simulated guest transport ----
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
    std::vector<uint32_t> dbufFormats;
    uint32_t demtOk = 0, demtDrop = 0;

    void reset(uint32_t w, uint32_t h, uint32_t initFmt) {
        std::lock_guard<std::mutex> lk(mu);
        rx.clear();
        dpbaFormats.clear();
        dbufFormats.clear();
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
                uint64_t pfIdx = 0;
                CHECK(bp.dictLookup(bp.topObj, "PixelFormatType", pfIdx));
                std::vector<uint64_t> fmts;
                CHECK(bp.getArray(pfIdx, fmts) && fmts.size() == 1);
                int64_t fmtVal = 0;
                CHECK(bp.getInt(fmts[0], fmtVal));
                self->dpbaFormats.push_back(uint32_t(fmtVal));
                // Mirror VideoToolbox: recreate pool in the requested pixel format immediately.
                self->poolFmt = uint32_t(fmtVal);
            } else if (h.type == cc("Dbuf") && (h.flags & FlagHostRequest)) {
                const uint32_t sid = self->nextSid++;
                allocSurface(sid, self->poolFmt, self->poolW, self->poolH);
                self->dbufFormats.push_back(self->poolFmt);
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

    void openAndStart(const uint8_t uuid[16], uint32_t codec, uint16_t w, uint16_t h,
                      uint32_t extTag, const std::vector<uint8_t> &ext) {
        {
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
        {
            auto fds = makeFds(codec, w, h, extTag, ext.data(), uint32_t(ext.size()));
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
            CHECK(paramS32(rep.raw.data(), uint32_t(rep.raw.size()), cc(",err"), err) && err == 0);
        }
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

// Minimal valid bitstream fixtures
static const uint8_t kH264Sps[] = {0x67, 0x64, 0x00, 0x28, 0xac, 0xd9, 0x40, 0x78, 0x02, 0x27,
                                   0xe5, 0xc0, 0x44};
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
static const uint8_t kHevcIrap[] = {0x26, 0x01, 0xaf, 0x08, 0x42, 0x10, 0xde, 0xad};  // IDR_W_RADL (19)
static const uint8_t kHevcTrail[] = {0x02, 0x01, 0xd0, 0x11, 0x22, 0x33};             // TRAIL_R (1)

static std::vector<uint8_t> buildAvcC() {
    std::vector<uint8_t> v = {1, 0x64, 0x00, 0x28, 0xff, 0xe1, 0, uint8_t(sizeof kH264Sps)};
    v.insert(v.end(), kH264Sps, kH264Sps + sizeof kH264Sps);
    v.push_back(1);
    v.push_back(0);
    v.push_back(uint8_t(sizeof kH264Pps));
    v.insert(v.end(), kH264Pps, kH264Pps + sizeof kH264Pps);
    return v;
}

static std::vector<uint8_t> buildHvcC(bool tenBit) {
    std::vector<uint8_t> v(23, 0);
    v[0] = 1;
    v[1] = tenBit ? 2 : 1; // Main 10 or Main
    v[12] = 150;           // Level 5.0
    v[16] = 1;             // 4:2:0
    v[17] = tenBit ? 2 : 0;
    v[18] = tenBit ? 2 : 0;
    v[21] = 3;             // 4-byte NAL length
    v[22] = 3;             // VPS, SPS, PPS arrays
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

// ---- Test 1: PR #8 dcap HEVC Main & Main 10 capabilities ----
static void testDcapHevcCapabilities(Guest &g) {
    g.reset(1920, 1080, cc("420v"));
    uint8_t zeroUuid[16] = {};

    // 1a. hvc1 request -> err=0 + ,dca bplist with Main(1) & Main10(2) level 150
    {
        uint8_t buf[128];
        const uint64_t req = g.nextReq++;
        Writer w(buf, sizeof buf);
        w.header(cc("dcap"), FlagRequest, zeroUuid, req);
        w.s32(cc(",cod"), int32_t(cc("hvc1")));
        CHECK(vt_host_message(g.host, buf, w.size(), nullptr, 0) == 0);
        GuestMsg rep = g.waitReply(cc("dcap"), req);
        int32_t err = -1;
        CHECK(paramS32(rep.raw.data(), uint32_t(rep.raw.size()), cc(",err"), err) && err == 0);
        Param dca;
        CHECK(param(rep.raw.data(), uint32_t(rep.raw.size()), cc(",dca"), dca));
        BplistView bp;
        CHECK(bp.init(dca.value, dca.size));

        uint64_t profIdx = 0;
        CHECK(bp.dictLookup(bp.topObj, "VTSupportedProfiles", profIdx));
        std::vector<uint64_t> profs;
        CHECK(bp.getArray(profIdx, profs) && profs.size() == 2);
        int64_t p0 = 0, p1 = 0;
        CHECK(bp.getInt(profs[0], p0) && p0 == 1);
        CHECK(bp.getInt(profs[1], p1) && p1 == 2);

        uint64_t perIdx = 0;
        CHECK(bp.dictLookup(bp.topObj, "VTPerProfileSupport", perIdx));
        for (const char *pname : {"1", "2"}) {
            uint64_t entryIdx = 0;
            CHECK(bp.dictLookup(perIdx, pname, entryIdx));
            uint64_t hwIdx = 0, decIdx = 0, playIdx = 0;
            bool hw = false;
            int64_t decLvl = 0, playLvl = 0;
            CHECK(bp.dictLookup(entryIdx, "VTIsHardwareAccelerated", hwIdx) &&
                  bp.getBool(hwIdx, hw) && hw);
            CHECK(bp.dictLookup(entryIdx, "VTMaxDecodeLevel", decIdx) &&
                  bp.getInt(decIdx, decLvl) && decLvl == 150);
            CHECK(bp.dictLookup(entryIdx, "VTMaxPlaybackLevel", playIdx) &&
                  bp.getInt(playIdx, playLvl) && playLvl == 150);
        }
    }

    // 1b. Non-hvc1 codecs and missing ,cod -> err=-12900
    for (uint32_t codec : {cc("avc1"), cc("av01"), cc("vp09")}) {
        uint8_t buf[128];
        const uint64_t req = g.nextReq++;
        Writer w(buf, sizeof buf);
        w.header(cc("dcap"), FlagRequest, zeroUuid, req);
        w.s32(cc(",cod"), int32_t(codec));
        CHECK(vt_host_message(g.host, buf, w.size(), nullptr, 0) == 0);
        GuestMsg rep = g.waitReply(cc("dcap"), req);
        int32_t err = 0;
        CHECK(paramS32(rep.raw.data(), uint32_t(rep.raw.size()), cc(",err"), err) &&
              err == -12900);
    }
    {
        uint8_t buf[64];
        const uint64_t req = g.nextReq++;
        Writer w(buf, sizeof buf);
        w.header(cc("dcap"), FlagRequest, zeroUuid, req);
        CHECK(vt_host_message(g.host, buf, w.size(), nullptr, 0) == 0);
        GuestMsg rep = g.waitReply(cc("dcap"), req);
        int32_t err = 0;
        CHECK(paramS32(rep.raw.data(), uint32_t(rep.raw.size()), cc(",err"), err) &&
              err == -12900);
    }

    // 1c. Non-request dcap (flags=0) is ignored cleanly
    {
        const size_t beforeRx = g.rx.size();
        uint8_t buf[128];
        Writer w(buf, sizeof buf);
        w.header(cc("dcap"), 0, zeroUuid, g.nextReq++);
        w.s32(cc(",cod"), int32_t(cc("hvc1")));
        CHECK(vt_host_message(g.host, buf, w.size(), nullptr, 0) == 0);
        CHECK(g.rx.size() == beforeRx);
    }
    printf("test_qcom_iris_streaming: [PASS] Fix #8 dcap HEVC Main/Main10 capabilities\n");
}

// ---- Test 2: Fix #4 AV1 linear output, TD ordering & multi-frame decode ----
static void testAv1LinearAndTdOrder(Guest &g) {
    g.reset(1280, 720, cc("420v"));
    gNextBitDepth = (8u << 16) | 8u;
    gNextColorInfo = 0;
    gNextEmitNoshowOnce = true;

    const uint8_t uuid[16] = {0xA1, 0x04};
    // av1C: marker=1, version=1, seq_profile=0, seq_level_idx_0=8, configOBUs = OBU_SEQUENCE_HEADER
    const std::vector<uint8_t> seqObu = {0x0a, 0x04, 0x11, 0x22, 0x33, 0x44};
    std::vector<uint8_t> av1c = {0x81, 0x08, 0x0c, 0x00};
    av1c.insert(av1c.end(), seqObu.begin(), seqObu.end());

    // Frame 1 starts with OBU_TEMPORAL_DELIMITER (0x12 0x00) + OBU_FRAME (0x32 ...) without seq hdr.
    // Fix #4 must insert av1C configOBU AFTER the leading TD, not before it.
    const std::vector<uint8_t> td = {0x12, 0x00};
    const std::vector<uint8_t> frameObu = {0x32, 0x04, 0xaa, 0xbb, 0xcc, 0xdd};
    std::vector<uint8_t> frame1;
    frame1.insert(frame1.end(), td.begin(), td.end());
    frame1.insert(frame1.end(), frameObu.begin(), frameObu.end());

    const std::vector<uint8_t> frame2 = {0x12, 0x00, 0x32, 0x04, 0x10, 0x20, 0x30, 0x40};
    const std::vector<uint8_t> frame3 = {0x12, 0x00, 0x32, 0x04, 0x50, 0x60, 0x70, 0x80};

    g.openAndStart(uuid, cc("av01"), 1280, 720, cc("av1C"), av1c);
    g.sendFrame(uuid, 1, frame1);
    g.waitCond([&] { return g.demtOk >= 1; });

    {
        IOLockLock(&gDeviceLock);
        CHECK(gFwSessions.size() == 1);
        const FwSession &fw = gFwSessions.begin()->second;
        // #4 assertions:
        CHECK(!fw.sawUbwcStride);
        CHECK(fw.sawFilmGrainEnum && fw.sawSuperBlockEnum);
        CHECK(fw.sawWorstCompSub && fw.sawWorstCplxSub);
        // Canonical TU order: [TD] [av1C seqObu] [OBU_FRAME]
        std::vector<uint8_t> expected;
        expected.insert(expected.end(), td.begin(), td.end());
        expected.insert(expected.end(), seqObu.begin(), seqObu.end());
        expected.insert(expected.end(), frameObu.begin(), frameObu.end());
        CHECK(fw.firstInputBytes == expected);
        IOLockUnlock(&gDeviceLock);
    }

    // Frame 2 & Frame 3 decode cleanly with no deadlock/timeout
    g.sendFrame(uuid, 2, frame2);
    g.waitCond([&] { return g.demtOk >= 2; });
    g.sendFrame(uuid, 3, frame3);
    g.waitCond([&] { return g.demtOk >= 3; });
    CHECK(g.demtDrop == 0);

    g.sendDfin(uuid);
    g.closeSession(uuid);
    freeAllSurfaces();
    printf("test_qcom_iris_streaming: [PASS] Fix #4 AV1 linear output, TD order & multi-frame decode\n");
}

// ---- Test 3: Fix #6 per-frame dfin streaming (> MaxReplay) + mid-GOP resync ----
static void testPerFrameDfinAndResync(Guest &g) {
    // 3a. Moonlight pattern: 1 IRAP + 19 P-frames (total 20 > MaxReplay=16) with dfin after EVERY frame
    g.reset(1920, 1080, cc("420v"));
    gNextBitDepth = (8u << 16) | 8u;
    gNextColorInfo = 0;
    gNextEmitNoshowOnce = false;

    const uint32_t opensBefore = gFwTotalOpens.load();
    const uint32_t closesBefore = gFwTotalCloses.load();
    const uint8_t uuid[16] = {0x66, 0x01};
    const auto hvcc = buildHvcC(false);
    const auto irap = makeLenPrefixedNal(kHevcIrap, sizeof kHevcIrap);
    const auto pfrm = makeLenPrefixedNal(kHevcTrail, sizeof kHevcTrail);

    struct FrameTiming { uint64_t dfrmMs, dfinMs, waitMs; };
    std::vector<FrameTiming> frameTimes;
    g.openAndStart(uuid, cc("hvc1"), 1920, 1080, cc("hvcC"), hvcc);
    for (int64_t fid = 1; fid <= 20; ++fid) {
        const uint64_t t0 = mach_absolute_time();
        g.sendFrame(uuid, fid, fid == 1 ? irap : pfrm);
        const uint64_t t1 = mach_absolute_time();
        if (fid == 1) g.waitCond([&] { return g.demtOk >= 1; }); // let initial SOURCE_CHANGE start CAPTURE
        g.sendDfin(uuid);
        const uint64_t t2 = mach_absolute_time();
        g.waitCond([&] { return g.demtOk >= uint32_t(fid); });
        const uint64_t t3 = mach_absolute_time();
        frameTimes.push_back({(t1 - t0) / 1000000ULL, (t2 - t1) / 1000000ULL, (t3 - t2) / 1000000ULL});
    }
    CHECK(g.demtOk == 20);
    CHECK(g.demtDrop == 0);
    {
        IOLockLock(&gDeviceLock);
        const uint32_t dOpens = gFwTotalOpens.load() - opensBefore;
        const uint32_t dCloses = gFwTotalCloses.load() - closesBefore;
        if (dOpens != 1 || dCloses != 0) {
            fprintf(stderr, "Fix #6 unexpected reopen: dOpens=%u dCloses=%u sessions=%zu\n",
                    dOpens, dCloses, gFwSessions.size());
            for (size_t i = 0; i < frameTimes.size(); ++i)
                fprintf(stderr, "  f%zu: dfrm=%llu dfin=%llu wait=%llu\n", i + 1,
                        (unsigned long long)frameTimes[i].dfrmMs,
                        (unsigned long long)frameTimes[i].dfinMs,
                        (unsigned long long)frameTimes[i].waitMs);
            const uint32_t tn = vt_host_trace_count;
            for (uint32_t ti = tn > 32 ? tn - 32 : 0; ti < tn; ++ti)
                fprintf(stderr, "  trace[%u]: %s\n", ti, vt_host_trace[ti % 64]);
            fflush(stderr);
        }
        // Critical #6 invariant: session was NEVER closed/reopened across all 20 per-frame dfin flushes!
        CHECK(dOpens == 1);
        CHECK(dCloses == 0);
        CHECK(gFwSessions.size() == 1);
        CHECK(gFwSessions.begin()->second.decodedCount == 20);
        IOLockUnlock(&gDeviceLock);
    }
    g.closeSession(uuid);

    // 3b. dfin after dinv (worker stopped) must reply immediately with err=0
    {
        const uint8_t uuid2[16] = {0x66, 0x02};
        g.openAndStart(uuid2, cc("hvc1"), 1920, 1080, cc("hvcC"), hvcc);
        const uint64_t rInv = g.sendSimple(cc("dinv"), uuid2);
        g.waitReply(cc("dinv"), rInv);
        g.sendDfin(uuid2); // Must NOT hang
        g.sendSimple(cc("-dec"), uuid2);
    }

    // 3c. Fresh session starting mid-GOP: non-sync P-frame dropped cleanly under resync,
    //     next IRAP + P-frame decode cleanly.
    g.reset(1920, 1080, cc("420v"));
    {
        const uint8_t uuid3[16] = {0x66, 0x03};
        g.openAndStart(uuid3, cc("hvc1"), 1920, 1080, cc("hvcC"), hvcc);
        g.sendFrame(uuid3, 1, pfrm); // mid-GOP P-frame -> dropped by resync
        g.waitCond([&] { return g.demtDrop == 1; });
        CHECK(g.demtOk == 0);

        g.sendFrame(uuid3, 2, irap); // sync sample -> clears resync and decodes
        g.waitCond([&] { return g.demtOk == 1; });
        g.sendFrame(uuid3, 3, pfrm); // subsequent P-frame decodes
        g.waitCond([&] { return g.demtOk == 2; });
        CHECK(g.demtDrop == 1);

        g.sendDfin(uuid3);
        g.closeSession(uuid3);
    }
    freeAllSurfaces();
    printf("test_qcom_iris_streaming: [PASS] Fix #6 per-frame dfin (20 frames, 0 reopens) & mid-GOP resync\n");
}

// ---- Test 4: Fix 8a9c88bf full-range decoder output ('420f' / 'xf20') ----
static void testFullRangeDecoder(Guest &g) {
    // 4a. 8-bit HEVC full-range (HFI_PROP_SIGNAL_COLOR_INFO bit 29 + bit 25 set: 0x36000003)
    {
        g.reset(1920, 1080, cc("420v"));
        gNextBitDepth = (8u << 16) | 8u;
        gNextColorInfo = 0x36000003u; // video_signal_type_present=1 (bit 29), full_range=1 (bit 25)
        gNextEmitNoshowOnce = false;
        const uint8_t uuid[16] = {0x8A, 0x08};
        const auto hvcc = buildHvcC(false);
        const auto irap = makeLenPrefixedNal(kHevcIrap, sizeof kHevcIrap);

        g.openAndStart(uuid, cc("hvc1"), 1920, 1080, cc("hvcC"), hvcc);
        g.sendFrame(uuid, 1, irap);
        g.waitCond([&] { return g.demtOk >= 1; });

        CHECK(g.dpbaFormats.size() == 2);
        CHECK(g.dpbaFormats[0] == cc("420v"));
        CHECK(g.dpbaFormats[1] == cc("420f"));
        CHECK(!g.dbufFormats.empty() && g.dbufFormats[0] == cc("420f"));
        g.closeSession(uuid);
        freeAllSurfaces();
    }

    // 4b. 10-bit HEVC Main 10 full-range -> 'x420' then 'xf20'
    {
        g.reset(1920, 1080, cc("x420"));
        gNextBitDepth = (10u << 16) | 10u;
        gNextColorInfo = 0x22000000u; // bit 29 + bit 25
        gNextEmitNoshowOnce = false;
        const uint8_t uuid[16] = {0x8A, 0x10};
        const auto hvcc10 = buildHvcC(true);
        const auto irap = makeLenPrefixedNal(kHevcIrap, sizeof kHevcIrap);

        g.openAndStart(uuid, cc("hvc1"), 1920, 1080, cc("hvcC"), hvcc10);
        g.sendFrame(uuid, 1, irap);
        g.waitCond([&] { return g.demtOk >= 1; });

        CHECK(g.dpbaFormats.size() == 2);
        CHECK(g.dpbaFormats[0] == cc("x420"));
        CHECK(g.dpbaFormats[1] == cc("xf20"));
        CHECK(!g.dbufFormats.empty() && g.dbufFormats[0] == cc("xf20"));
        g.closeSession(uuid);
        freeAllSurfaces();
    }

    // 4c. 8-bit H.264 limited-range (bit 29=1, bit 25=0: 0x34000003) -> stays on '420v' (1 Dpba only)
    {
        g.reset(1920, 1080, cc("420v"));
        gNextBitDepth = (8u << 16) | 8u;
        gNextColorInfo = 0x34000003u;
        gNextEmitNoshowOnce = false;
        const uint8_t uuid[16] = {0x8A, 0x20};
        const auto avcc = buildAvcC();
        const auto idr = makeLenPrefixedNal(kH264Idr, sizeof kH264Idr);
        const auto pfrm = makeLenPrefixedNal(kH264P, sizeof kH264P);

        g.openAndStart(uuid, cc("avc1"), 1920, 1080, cc("avcC"), avcc);
        g.sendFrame(uuid, 1, idr);
        g.waitCond([&] { return g.demtOk >= 1; });
        g.sendFrame(uuid, 2, pfrm);
        g.waitCond([&] { return g.demtOk >= 2; });

        CHECK(g.dpbaFormats.size() == 1);
        CHECK(g.dpbaFormats[0] == cc("420v"));
        CHECK(!g.dbufFormats.empty() && g.dbufFormats[0] == cc("420v"));
        g.closeSession(uuid);
        freeAllSurfaces();
    }

    // 4d. Unspecified color info (bit 29=0 even if bit 25 set: 0x02000000) -> QuantizationDefault -> stays on '420v'
    {
        g.reset(1920, 1080, cc("420v"));
        gNextBitDepth = (8u << 16) | 8u;
        gNextColorInfo = 0x02000000u; // bit 29 = 0 => video_signal_type_present_flag is absent
        gNextEmitNoshowOnce = false;
        const uint8_t uuid[16] = {0x8A, 0x30};
        const auto avcc = buildAvcC();
        const auto idr = makeLenPrefixedNal(kH264Idr, sizeof kH264Idr);

        g.openAndStart(uuid, cc("avc1"), 1920, 1080, cc("avcC"), avcc);
        g.sendFrame(uuid, 1, idr);
        g.waitCond([&] { return g.demtOk >= 1; });

        CHECK(g.dpbaFormats.size() == 1);
        CHECK(g.dpbaFormats[0] == cc("420v"));
        g.closeSession(uuid);
        freeAllSurfaces();
    }
    printf("test_qcom_iris_streaming: [PASS] Fix 8a9c88bf full-range 420f/xf20 & limited-range 420v\n");
}

int main(void) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    memset(&gCore, 0, sizeof gCore);
    CHECK(iris_media_devices() == 1); // QCOM_IRIS_ENABLE_ENCODER OFF => decoder only
    CHECK(vt_host_available());

    Guest g;
    g.host = vt_host_client_open(&g, Guest::onSend, current_task(), proc_selfpid());
    CHECK(g.host != nullptr);

    testDcapHevcCapabilities(g);
    testAv1LinearAndTdOrder(g);
    testPerFrameDfinAndResync(g);
    testFullRangeDecoder(g);

    vt_host_client_close(g.host);
    stopFw();
    CHECK(gIovaMap.empty());
    CHECK(vt_host_errors == 0);
    printf("test_qcom_iris_streaming: ALL 4 STREAMING FIXES PASSED (%d checks, errors=%u)\n",
           gChecks, vt_host_errors);
    return 0;
}
