#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Apply the QcomIris streaming 4-in-1 fix bundle on top of QcomIris 3944d594 (#4).

Base pin (handled by workflow / caller):
  - UniXNU/QcomIris @ 3944d594347d39c4723e6fb41ac37018483e13e5 (includes #4 AV1 UBWC/TD/IOSurface,
    #5 encoder 420f/Main10/B-frames gated behind QCOM_IRIS_ENABLE_ENCODER, and b42b99fd).

Patches applied idempotently by this script:
  1. UniXNU/QcomIris#6 (1e8b549dd2b4ed0b51152dc4c4cec1efa2753c27):
     Keep VPU device sessions across per-frame dfin flushes and short pauses;
     start fresh sessions only at a sync sample; guard dfin workerRunning under s->lock.
  2. UniXNU/QcomIris#8 (84335738ff2ab5287a0f6c127e9a14eb0eec38ad):
     Report HEVC Main and Main 10 capabilities for dcap queries via VtHevcCapabilities.h.
  3. UniXNU/QcomIris night/integration 8a9c88bff89852118adc63315b80ff569579ef93 (#11):
     Propagate firmware HFI_PROP_SIGNAL_COLOR_INFO video_full_range_flag through
     IrisMedia G_FMT quantization to VtHost Dpba ('420f' / 'xf20').
  4. UniXNU/QcomIris night/integration af9201c92124e1bcf09fb3b38cb05319565b76ac:
     Drop the stale UBWC stride expectation in tests/vthost_host.cpp left from before #4.

Strict constraints:
  - Does NOT modify UniXNU-sheng v1.0.0 base pins, unixnu.toml, or stylus/dual-boot patches.
  - Preserves QCOM_IRIS_ENABLE_ENCODER=OFF and QCOM_IRIS_HEAP_TABLES=OFF defaults.
  - Preserves per-file SPDX license boundaries (BSD-2-Clause-Patent vs GPL-2.0-only).
"""
from __future__ import annotations

import argparse
from pathlib import Path
import shutil

REPO_ROOT = Path(__file__).resolve().parents[1]
ASSETS = REPO_ROOT / "assets/qcom-iris"
EXPECTED_BASE_MARKERS = (
    ("src/IrisSession.c", "QcomIris outputs linear NV12/P010 only, so omit it."),
    ("kernel/VtHost.cpp", "uint32_t av1LeadingTdLength("),
)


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
        raise SystemExit(f"ERROR: missing QcomIris asset {src}")
    dst.parent.mkdir(parents=True, exist_ok=True)
    if dst.is_file() and dst.read_bytes() == src.read_bytes():
        print(f"[SKIP] {dst}: {label} unchanged")
        return
    shutil.copyfile(src, dst)
    print(f"[OK]   {dst}: copied {label}")


def verify_base(iris: Path) -> None:
    for rel, marker in EXPECTED_BASE_MARKERS:
        path = iris / rel
        if not path.is_file():
            raise SystemExit(f"ERROR: missing expected QcomIris file {path}")
        if marker not in path.read_text(encoding="utf-8"):
            raise SystemExit(
                f"ERROR: {path} does not appear to be based on QcomIris 3944d594 (#4); "
                f"missing marker: {marker!r}"
            )


def patch_pr8_hevc_dcap(iris: Path) -> None:
    """Apply UniXNU/QcomIris#8 (84335738): HEVC Main/Main 10 dcap reply."""
    copy_asset(
        ASSETS / "VtHevcCapabilities.h",
        iris / "kernel/VtHevcCapabilities.h",
        "VtHevcCapabilities.h (PR #8)",
    )
    vthost = iris / "kernel/VtHost.cpp"

    replace_once(
        vthost,
        "//   decs   the decoder list: one entry per coded format the iris media decoder offers that VideoToolbox can describe (H.264,\n"
        "//          HEVC). The guest registers each as \"paravirtualized:<CMClassImplementationID>\" (rating 400, above its software ones).\n"
        "//   +dec   a decoder instance (,cod the codec type, ,cid the ID): answered with ,err ,ver ,hin.\n",
        "//   decs   the decoder list: one entry per coded format the iris media decoder offers that VideoToolbox can describe (H.264,\n"
        "//          HEVC). The guest registers each as \"paravirtualized:<CMClassImplementationID>\" (rating 400, above its software ones).\n"
        "//   dcap   HEVC decoder capabilities (,cod the codec type): answered with ,err and ,dca.\n"
        "//   +dec   a decoder instance (,cod the codec type, ,cid the ID): answered with ,err ,ver ,hin.\n",
        "VtHost.cpp document dcap message (PR #8)",
    )

    replace_once(
        vthost,
        '#include "VtWire.h"\n'
        '#include "IrisMedia.h"\n',
        '#include "VtWire.h"\n'
        '#include "VtHevcCapabilities.h"\n'
        '#include "IrisMedia.h"\n',
        "VtHost.cpp include VtHevcCapabilities.h (PR #8)",
    )

    replace_once(
        vthost,
        "bool av1Offered() {\n"
        "    static int offered = -1;\n"
        "    if (offered < 0) {\n"
        "        int value = 1;\n"
        "        PE_parse_boot_argn(\"vt-av1\", &value, sizeof value);\n"
        "        offered = value != 0;\n"
        "    }\n"
        "    return offered != 0;\n"
        "}\n"
        "\n"
        "void decoderList(Client *c, const Header &h) {\n",
        "bool av1Offered() {\n"
        "    static int offered = -1;\n"
        "    if (offered < 0) {\n"
        "        int value = 1;\n"
        "        PE_parse_boot_argn(\"vt-av1\", &value, sizeof value);\n"
        "        offered = value != 0;\n"
        "    }\n"
        "    return offered != 0;\n"
        "}\n"
        "\n"
        "void decoderCapabilities(Client *c, const Header &h, const uint8_t *m, uint32_t n) {\n"
        "    int32_t codec = 0;\n"
        "    if (!(h.flags & FlagRequest)) return;\n"
        "    if (!paramS32(m, n, cc(\",cod\"), codec) || codec != int32_t(cc(\"hvc1\")) ||\n"
        "        !hevcOffered() || decoderDevice() == ~0u) {\n"
        "        replyStatus(c, h, -12900);\n"
        "        return;\n"
        "    }\n"
        "    Plist *p = new Plist();\n"
        "    uint8_t *buffer = static_cast<uint8_t *>(IOMallocZero(1024));\n"
        "    Writer w(buffer, 1024);\n"
        "    if (p && buffer) hevcCapabilities(w, h, *p);\n"
        "    if (p && buffer && w.ok()) sendToGuest(c, w, buffer);\n"
        "    else replyStatus(c, h, -12904);\n"
        "    delete p;\n"
        "    if (buffer) IOFree(buffer, 1024);\n"
        "}\n"
        "\n"
        "void decoderList(Client *c, const Header &h) {\n",
        "VtHost.cpp add decoderCapabilities() (PR #8)",
    )

    replace_once(
        vthost,
        '    switch (h.type) {\n'
        '    case cc("decs"): decoderList(c, h); break;\n'
        '    case cc("encs"): encoderList(c, h); break;\n',
        '    switch (h.type) {\n'
        '    case cc("decs"): decoderList(c, h); break;\n'
        '    case cc("dcap"): decoderCapabilities(c, h, m, n); break;\n'
        '    case cc("encs"): encoderList(c, h); break;\n',
        "VtHost.cpp dispatch dcap in vt_host_message (PR #8)",
    )


def patch_pr6_keep_session_across_dfin(iris: Path) -> None:
    """Apply UniXNU/QcomIris#6 (1e8b549d): keep sessions across per-frame dfin/pauses & sync start."""
    vthost = iris / "kernel/VtHost.cpp"

    replace_once(
        vthost,
        "void answerFinish(Session *s) {\n"
        "    if (!s->finishWanted) return;\n"
        "    // Every given frame fed and some still inside the codec: drain it (once per dfin).\n"
        "    if (s->pendingFrames && !s->draining && s->inputHead == s->inputTail && mach_absolute_time() < s->finishDeadline) {\n"
        "        s->draining = true;\n"
        "        IOLockUnlock(s->lock);\n"
        "        const int r = decoderCommand(s, DecCmdStop);\n"
        "        IOLockLock(s->lock);\n"
        "        if (r) { failed(55, r); s->draining = false; }\n"
        "        return;\n"
        "    }\n"
        "    if (s->pendingFrames && mach_absolute_time() < s->finishDeadline) return;\n"
        "    // The deadline is for a stuck device or guest, not a slow one: frames still coming out, another FinishMs. The player reads a\n"
        "    // clip in at once and its dfin waits for the whole clip; the rest of it dropped at two seconds was the clip on screen cut.\n"
        "    if (s->pendingFrames && s->pendingFrames < s->pendingAtDeadline) {\n"
        "        s->pendingAtDeadline = s->pendingFrames;\n"
        "        clock_interval_to_deadline(FinishMs, kMillisecondScale, &s->finishDeadline);\n"
        "        return;\n"
        "    }\n"
        "    if (s->outstandingCount) {\n"
        "        // Handed over failed, these frames are VideoToolbox's no more: those still waiting go too (isOutstanding keeps the\n"
        "        // device's late ones from being handed over again).\n"
        "        discardInputs(s, nullptr, 0);\n"
        "        IOLockUnlock(s->lock);\n"
        "        dropOutstanding(s);\n"
        "        IOLockLock(s->lock);\n"
        "        s->pendingFrames = 0;\n"
        "    }\n"
        "    Header h;\n"
        "    h.type = cc(\"dfin\");\n"
        "    memcpy(h.uuid, s->uuid, 16);\n"
        "    h.request = s->finishRequest;\n"
        "    s->finishWanted = false;\n"
        "    s->finished = true;\n"
        "    IOLockUnlock(s->lock);\n"
        "    replyStatus(s->client, h, 0);\n"
        "    IOLockLock(s->lock);\n"
        "}\n",
        "bool answerFinish(Session *s) {\n"
        "    if (!s->finishWanted) return false;\n"
        "    // Every given frame fed and some still inside the codec: drain it (once per dfin).\n"
        "    if (s->pendingFrames && !s->draining && s->inputHead == s->inputTail && mach_absolute_time() < s->finishDeadline) {\n"
        "        s->draining = true;\n"
        "        IOLockUnlock(s->lock);\n"
        "        const int r = decoderCommand(s, DecCmdStop);\n"
        "        IOLockLock(s->lock);\n"
        "        if (r) { failed(55, r); s->draining = false; }\n"
        "        return false;\n"
        "    }\n"
        "    if (s->pendingFrames && mach_absolute_time() < s->finishDeadline) return false;\n"
        "    // The deadline is for a stuck device or guest, not a slow one: frames still coming out, another FinishMs. The player reads a\n"
        "    // clip in at once and its dfin waits for the whole clip; the rest of it dropped at two seconds was the clip on screen cut.\n"
        "    if (s->pendingFrames && s->pendingFrames < s->pendingAtDeadline) {\n"
        "        s->pendingAtDeadline = s->pendingFrames;\n"
        "        clock_interval_to_deadline(FinishMs, kMillisecondScale, &s->finishDeadline);\n"
        "        return false;\n"
        "    }\n"
        "    if (s->outstandingCount) {\n"
        "        // Handed over failed, these frames are VideoToolbox's no more: those still waiting go too (isOutstanding keeps the\n"
        "        // device's late ones from being handed over again).\n"
        "        discardInputs(s, nullptr, 0);\n"
        "        IOLockUnlock(s->lock);\n"
        "        dropOutstanding(s);\n"
        "        IOLockLock(s->lock);\n"
        "        s->pendingFrames = 0;\n"
        "    }\n"
        "    Header h;\n"
        "    h.type = cc(\"dfin\");\n"
        "    memcpy(h.uuid, s->uuid, 16);\n"
        "    h.request = s->finishRequest;\n"
        "    s->finishWanted = false;\n"
        "    s->finished = true;\n"
        "    IOLockUnlock(s->lock);\n"
        "    replyStatus(s->client, h, 0);\n"
        "    IOLockLock(s->lock);\n"
        "    return true;\n"
        "}\n",
        "VtHost.cpp answerFinish return true after unlocked dfin reply so workerMain re-checks new inputs",
    )

    replace_once(
        vthost,
        "void workerMain(void *argument, wait_result_t) {\n"
        "    Session *s = static_cast<Session *>(argument);\n"
        "    bool idle = false;\n"
        "    for (;;) {\n"
        "        IOLockLock(s->lock);\n"
        "        for (;;) {\n"
        "            if (s->stopping || evictNow(s) || s->eventHead != s->eventTail) break;\n"
        "            if (feedInput(s)) continue;\n"
        "            answerFinish(s);\n"
        "            if (s->stopping || evictNow(s) || s->eventHead != s->eventTail) break;\n"
        "            // The lock screen's player reads each clip to its end with a new session and lets the old one go only much later\n"
        "            // (its -dec): each held its device session, some 300 MB of the host's memory and one of the reference decoder's eight, until\n"
        "            // the host ran out (and the reference decoder refused the ninth). A session with every frame handed over after a dfin, or given\n"
        "            // none for IdleCloseMs, let its device session go. Only the first now: the player opens the next clip's session ahead,\n"
        "            // gives it its first frame (the clip's one sync sample) and nothing more for seconds -- closed then, it had nothing to\n"
        "            // start again from (11-04). Sessions left open are makeRoom's.\n"
        "            if (sessionQuiet(s) && s->finished && !s->pendingFrames) {\n"
        "                idle = true;\n"
        "                break;\n"
        "            }\n"
        "            AbsoluteTime deadline;\n"
        "            clock_interval_to_deadline(IdleCloseMs, kMillisecondScale, &deadline);\n",
        "void workerMain(void *argument, wait_result_t) {\n"
        "    Session *s = static_cast<Session *>(argument);\n"
        "    bool idle = false;\n"
        "    uint64_t idleTicks;\n"
        "    nanoseconds_to_absolutetime(uint64_t(IdleCloseMs) * 1000000, &idleTicks);\n"
        "    for (;;) {\n"
        "        IOLockLock(s->lock);\n"
        "        for (;;) {\n"
        "            if (s->stopping || evictNow(s) || s->eventHead != s->eventTail) break;\n"
        "            if (feedInput(s)) continue;\n"
        "            if (answerFinish(s)) continue;\n"
        "            if (s->stopping || evictNow(s) || s->eventHead != s->eventTail) break;\n"
        "            // The lock screen's player reads each clip to its end with a new session and lets the old one go only much later\n"
        "            // (its -dec): each held its device session, some 300 MB of the host's memory and one of the reference decoder's eight, until\n"
        "            // the host ran out (and the reference decoder refused the ninth). A session with every frame handed over after a dfin,\n"
        "            // and no frame given for IdleCloseMs, lets its device session go. The player sends a dfin after every frame: closing\n"
        "            // at once let the device session go and made the next frame resume it and replay every frame since its sync sample\n"
        "            // again, up to MaxReplay where the replay was dropped (12-25). The player also opens the next clip's session ahead:\n"
        "            // a frame given, then nothing for seconds -- its replay keeps the sync sample, so it starts again from that (11-04).\n"
        "            // Sessions left open are makeRoom's.\n"
        "            const bool quiet = sessionQuiet(s) && s->finished && !s->pendingFrames;\n"
        "            // Let a device session go only when the frames since its last sync sample are still kept (replayable): let go\n"
        "            // without them, the next non-sync frame is handed over dropped, and the player invalidates its decoder (12-25).\n"
        "            if (quiet && s->replayable && mach_absolute_time() - s->lastInputAt >= idleTicks) {\n"
        "                idle = true;\n"
        "                break;\n"
        "            }\n"
        "            AbsoluteTime deadline;\n"
        "            clock_interval_to_deadline(IdleCloseMs, kMillisecondScale, &deadline);\n"
        "            if (quiet && s->replayable && s->lastInputAt + idleTicks < deadline)\n"
        "                deadline = s->lastInputAt + idleTicks;\n",
        "VtHost.cpp workerMain idle-close wait, replayable guard & answerFinish re-check (PR #6)",
    )

    replace_once(
        vthost,
        "            if (finish) replyStatus(s->client, h, 0);\n"
        "            if (evicted) logEnd(s, \"let go\");\n"
        "            closeDevice(s);\n"
        "            IOLockLock(s->lock);\n"
        "            break;\n",
        "            if (finish) replyStatus(s->client, h, 0);\n"
        "            if (idle) IOLog(\"vt %u idle close (replay %u)\\n\", s->v4l2, s->replayCount);\n"
        "            if (evicted) logEnd(s, \"let go\");\n"
        "            closeDevice(s);\n"
        "            IOLockLock(s->lock);\n"
        "            if (s->finishWanted) {\n"
        "                // A dfin that came in while the device session was closing (the handler reads workerRunning under this\n"
        "                // lock): the worker never reaches answerFinish() again, so answer it here.\n"
        "                Header f;\n"
        "                f.type = cc(\"dfin\");\n"
        "                memcpy(f.uuid, s->uuid, 16);\n"
        "                f.request = s->finishRequest;\n"
        "                s->finishWanted = s->draining = false;\n"
        "                IOLockUnlock(s->lock);\n"
        "                replyStatus(s->client, f, 0);\n"
        "                IOLockLock(s->lock);\n"
        "            }\n"
        "            break;\n",
        "VtHost.cpp workerMain answer late dfin on closeDevice exit (PR #6)",
    )

    replace_once(
        vthost,
        "    s->outputStreaming = true;\n"
        "    s->stopping = false;\n"
        "    s->workerRunning = true;\n",
        "    s->outputStreaming = true;\n"
        "    // A fresh device session can only start at a sync sample: after VideoToolbox invalidated its old decoder, the\n"
        "    // player makes a new one in the middle of the stream, and a mid-GOP first frame decodes to nothing (12-25).\n"
        "    s->resync = true;\n"
        "    s->stopping = false;\n"
        "    s->workerRunning = true;\n",
        "VtHost.cpp startSession set s->resync = true (PR #6)",
    )

    replace_once(
        vthost,
        "    if (s->resync) {\n"
        "        if (!sync && !(s->idleClosed && s->replayable && s->replayCount)) {\n"
        "            handOverDropped(s, frame, false);\n"
        "            vt_host_frames_in = vt_host_frames_in + 1;\n"
        "            return 0;\n"
        "        }\n",
        "    if (s->resync) {\n"
        "        if (!sync && !(s->idleClosed && s->replayable && s->replayCount)) {\n"
        "            IOLog(\"vt %u resync drop %lld (sync %d, idleClosed %d replayable %d replay %u)\\n\",\n"
        "                  s->v4l2, frame, sync, s->idleClosed, s->replayable, s->replayCount);\n"
        "            handOverDropped(s, frame, false);\n"
        "            vt_host_frames_in = vt_host_frames_in + 1;\n"
        "            return 0;\n"
        "        }\n",
        "VtHost.cpp queueFrame resync drop diagnostic IOLog (PR #6)",
    )

    replace_once(
        vthost,
        "            IOLog(\"vt %u again at %lld (%u replayed)\\n\", s->v4l2, frame,\n"
        "                  sync ? 0 : s->replayCount);\n"
        "        }\n"
        "        s->resync = false;\n",
        "            IOLog(\"vt %u again at %lld (%u replayed)\\n\", s->v4l2, frame,\n"
        "                  sync ? 0 : s->replayCount);\n"
        "        }\n"
        "        IOLog(\"vt %u resync pass %lld (sync %d, idleClosed %d replay %u)\\n\",\n"
        "              s->v4l2, frame, sync, s->idleClosed, s->replayCount);\n"
        "        s->resync = false;\n",
        "VtHost.cpp queueFrame resync pass diagnostic IOLog (PR #6)",
    )

    replace_once(
        vthost,
        '    case cc("dfin"):\n'
        '        if (s && s->workerRunning) {\n'
        '            IOLockLock(s->lock);\n'
        '            s->finishWanted = true;\n'
        '            s->finishRequest = h.request;\n'
        '            clock_interval_to_deadline(FinishMs, kMillisecondScale, &s->finishDeadline);\n'
        '            s->pendingAtDeadline = s->pendingFrames;\n'
        '            IOLockUnlock(s->lock);\n'
        '            IOLockWakeup(s->lock, &s->events, false);\n'
        '        } else {\n'
        '            replyStatus(c, h, 0);\n'
        '        }\n'
        '        break;\n',
        '    case cc("dfin"):\n'
        '        if (s) {\n'
        '            IOLockLock(s->lock);\n'
        '            if (s->workerRunning) {\n'
        '                s->finishWanted = true;\n'
        '                s->finishRequest = h.request;\n'
        '                clock_interval_to_deadline(FinishMs, kMillisecondScale, &s->finishDeadline);\n'
        '                s->pendingAtDeadline = s->pendingFrames;\n'
        '                IOLockUnlock(s->lock);\n'
        '                IOLockWakeup(s->lock, &s->events, false);\n'
        '            } else {\n'
        '                IOLockUnlock(s->lock);\n'
        '                replyStatus(c, h, 0);\n'
        '            }\n'
        '        } else {\n'
        '            replyStatus(c, h, 0);\n'
        '        }\n'
        '        break;\n',
        "VtHost.cpp dfin check workerRunning under s->lock (PR #6)",
    )


def patch_full_range_8a9c88bf(iris: Path) -> None:
    """Apply UniXNU/QcomIris 8a9c88bf (#11): full-range decoder output ('420f' / 'xf20')."""
    media = iris / "kernel/IrisMedia.cpp"
    vthost = iris / "kernel/VtHost.cpp"

    # IrisMedia.cpp: move Quantization* enum constants out of QCOM_IRIS_ENABLE_ENCODER
    replace_once(
        media,
        "    CidPrependSpsPpsToIdr = 0x00990b84, CidFrameSkipMode = 0x00990b86,\n"
        "    QuantizationDefault = 0, QuantizationFullRange = 1, QuantizationLimRange = 2,\n"
        "#endif\n"
        "    TypeCaptureMplane = 9, TypeOutputMplane = 10, MemoryUserPtr = 2,\n"
        "    EventEos = 2, EventSourceChange = 5,\n",
        "    CidPrependSpsPpsToIdr = 0x00990b84, CidFrameSkipMode = 0x00990b86,\n"
        "#endif\n"
        "    TypeCaptureMplane = 9, TypeOutputMplane = 10, MemoryUserPtr = 2,\n"
        "    EventEos = 2, EventSourceChange = 5,\n"
        "    QuantizationDefault = 0, QuantizationFullRange = 1, QuantizationLimRange = 2,\n",
        "IrisMedia.cpp expose Quantization* constants to decoder builds (8a9c88bf)",
    )

    replace_once(
        media,
        "    f->pixelformat = tenBit(m) ? FourccP010 : FourccNv12;\n"
        "    f->planes[0].bytesperline = tenBit(m) ? alignUp(m->info.output_width * 2, 256) : m->info.output_width;\n"
        "    f->planes[0].sizeimage = outputBytes(m);\n",
        "    f->pixelformat = tenBit(m) ? FourccP010 : FourccNv12;\n"
        "    f->planes[0].bytesperline = tenBit(m) ? alignUp(m->info.output_width * 2, 256) : m->info.output_width;\n"
        "    /* color_info as iris_hfi_gen2_read_input_subcr_params reads it: bit 29 video_signal_type_present_flag, 25 the full range flag */\n"
        "    f->quantization = !(m->info.color_info & 0x20000000) ? QuantizationDefault : m->info.color_info & 0x2000000 ? QuantizationFullRange : QuantizationLimRange;\n"
        "    f->planes[0].sizeimage = outputBytes(m);\n",
        "IrisMedia.cpp populate CAPTURE G_FMT quantization from HFI color_info (8a9c88bf)",
    )

    # VtHost.cpp: move Quantization* enum constants out of QCOM_IRIS_ENABLE_ENCODER
    replace_once(
        vthost,
        "    TypeCaptureMplane = 9, TypeOutputMplane = 10, MemoryMmap = 1, MemoryUserPtr = 2,\n"
        "    EventEos = 2, EventSourceChange = 5,\n"
        "    BufFlagLast = 0x00100000, BufFlagError = 0x40,\n",
        "    TypeCaptureMplane = 9, TypeOutputMplane = 10, MemoryMmap = 1, MemoryUserPtr = 2,\n"
        "    EventEos = 2, EventSourceChange = 5,\n"
        "    QuantizationDefault = 0, QuantizationFullRange = 1, QuantizationLimRange = 2,\n"
        "    BufFlagLast = 0x00100000, BufFlagError = 0x40,\n",
        "VtHost.cpp expose Quantization* constants in base V4L2 enum (8a9c88bf)",
    )

    replace_once(
        vthost,
        "    CidHevcProfile = 0x00990b67, CidHevcLevel = 0x00990b68,\n"
        "    CidPrependSpsPpsToIdr = 0x00990b84,\n"
        "    QuantizationDefault = 0, QuantizationFullRange = 1, QuantizationLimRange = 2,\n"
        "};\n",
        "    CidHevcProfile = 0x00990b67, CidHevcLevel = 0x00990b68,\n"
        "    CidPrependSpsPpsToIdr = 0x00990b84,\n"
        "};\n",
        "VtHost.cpp remove duplicate encoder-only Quantization* constants (8a9c88bf)",
    )

    replace_once(
        vthost,
        "    bool direct = false;\n"
        "    uint32_t extendBottom = 0;   // the ExtendedPixelsBottom the last Dpba asked for\n",
        "    bool direct = false;\n"
        "    uint32_t extendBottom = 0;   // the ExtendedPixelsBottom the last Dpba asked for\n"
        "    bool fullRange = false;      // the stream's samples are full range: 420f/xf20 asked for (the firmware tells, setUpCapture)\n",
        "VtHost.cpp add Session::fullRange (8a9c88bf)",
    )

    replace_once(
        vthost,
        "    s->captureStride = f.planes[0].bytesperline ? f.planes[0].bytesperline : f.width;\n"
        "    s->captureP010 = f.pixelformat == cc(\"010P\");   // V4L2_PIX_FMT_P010\n"
        "    uint32_t control[2] = {CidMinBuffersForCapture, 0};\n",
        "    s->captureStride = f.planes[0].bytesperline ? f.planes[0].bytesperline : f.width;\n"
        "    s->captureP010 = f.pixelformat == cc(\"010P\");   // V4L2_PIX_FMT_P010\n"
        "    const bool fullRange = f.quantization == QuantizationFullRange;\n"
        "    if (fullRange != s->fullRange) {\n"
        "        s->fullRange = fullRange;\n"
        "        pixelBufferAttributes(s);\n"
        "    }\n"
        "    uint32_t control[2] = {CidMinBuffersForCapture, 0};\n",
        "VtHost.cpp setUpCapture update fullRange & resend Dpba (8a9c88bf)",
    )

    replace_once(
        vthost,
        "    // '420v', or 'x420' for a 10-bit stream: the player of a 10-bit (HDR) video takes nothing else and drops 420v frames\n"
        "    // unseen (the lock screen's aerials stayed black), so the device's 8 bits are widened into it (copyFrame).\n"
        "    const int format = p->integer(s->tenBit ? int64_t(cc(\"x420\")) : 875704438);\n",
        "    // '420v', or 'x420' for a 10-bit stream ('420f', 'xf20' for a full-range one, as Apple's decoders give): the player of a 10-bit (HDR) video takes nothing else and drops 420v frames\n"
        "    // unseen (the lock screen's aerials stayed black), so the device's 8 bits are widened into it (copyFrame).\n"
        "    const int format = p->integer(s->tenBit ? s->fullRange ? cc(\"xf20\") : cc(\"x420\") : s->fullRange ? cc(\"420f\") : cc(\"420v\"));\n",
        "VtHost.cpp pixelBufferAttributes select 420f/xf20 for full-range (8a9c88bf)",
    )

    replace_once(
        vthost,
        "    s->extendBottom = directLayout() ? ((s->height + 31) & ~31u) - s->height : 0;\n"
        "    pixelBufferAttributes(s);\n",
        "    s->extendBottom = directLayout() ? ((s->height + 31) & ~31u) - s->height : 0;\n"
        "    s->fullRange = false;\n"
        "    pixelBufferAttributes(s);\n",
        "VtHost.cpp startSession reset fullRange before initial Dpba (8a9c88bf)",
    )


def patch_vthost_test_af9201c(iris: Path) -> None:
    """Apply UniXNU/QcomIris af9201c: drop stale UBWC stride check in tests/vthost_host.cpp."""
    vthost_test = iris / "tests/vthost_host.cpp"
    if not vthost_test.is_file():
        return

    replace_once(
        vthost_test,
        "    bool sawPartialBuf = false, sawNonComvBuf = false, sawUbwcProp = false;\n",
        "    bool sawPartialBuf = false, sawNonComvBuf = false;\n",
        "tests/vthost_host.cpp remove stale sawUbwcProp field (af9201c)",
    )

    replace_once(
        vthost_test,
        "        case 0x0300015b: /* HFI_PROP_DECODE_ORDER_OUTPUT */\n"
        "            fw.decodeOrder = p->payload[0] != 0;\n"
        "            break;\n"
        "        case HFI_PROP_UBWC_STRIDE_SCANLINE:\n"
        "            fw.sawUbwcProp = true;\n"
        "            break;\n"
        "        case HFI_PROP_AV1_FILM_GRAIN_PRESENT:\n",
        "        case 0x0300015b: /* HFI_PROP_DECODE_ORDER_OUTPUT */\n"
        "            fw.decodeOrder = p->payload[0] != 0;\n"
        "            break;\n"
        "        case HFI_PROP_AV1_FILM_GRAIN_PRESENT:\n",
        "tests/vthost_host.cpp remove stale UBWC case (af9201c)",
    )

    replace_once(
        vthost_test,
        "        if (codec == cc(\"av01\")) {\n"
        "            CHECK(fw.sawPartialBuf && !fw.sawNonComvBuf);\n"
        "            CHECK(fw.sawUbwcProp && fw.sawFilmGrainOpsc && fw.sawSuperBlockOpsc);\n",
        "        if (codec == cc(\"av01\")) {\n"
        "            CHECK(fw.sawPartialBuf && !fw.sawNonComvBuf);\n"
        "            CHECK(fw.sawFilmGrainOpsc && fw.sawSuperBlockOpsc);\n",
        "tests/vthost_host.cpp drop stale sawUbwcProp assertion (af9201c)",
    )


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    group = ap.add_mutually_exclusive_group(required=True)
    group.add_argument("--device", type=Path, help="Path to UniXNU-sheng checkout (patches <device>/drivers/QcomIris)")
    group.add_argument("--iris", type=Path, help="Direct path to UniXNU/QcomIris checkout")
    args = ap.parse_args()

    iris = args.iris if args.iris is not None else (args.device / "drivers/QcomIris")
    verify_base(iris)
    patch_pr8_hevc_dcap(iris)
    patch_pr6_keep_session_across_dfin(iris)
    patch_full_range_8a9c88bf(iris)
    patch_vthost_test_af9201c(iris)
    print(f"[VERIFIED] QcomIris streaming 4-in-1 patches applied cleanly to {iris}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
