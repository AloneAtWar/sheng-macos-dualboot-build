#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Apply the QcomIris decoder/VPU v2 fix bundle (4 fixes) on top of the Plan A streaming bundle.

Run AFTER scripts/patch-qcom-iris-streaming.py (Plan A) against the same checkout:
  QcomIris base 3944d594347d39c4723e6fb41ac37018483e13e5 + Plan A (#6, #8, 8a9c88bf, af9201c).

Patches applied idempotently by this script (each is the upstream hunk, byte for byte, unless marked):

  1. UniXNU/QcomIris night/integration 3769fa53bc6e0eec3170445cb31f8580f7fc95e8:
     fix(decoder): refuse at the start what the codec can not decode, and take 8K portrait.
     Refuses interlaced H.264 (frame_mbs_only_flag 0, parsed from the avcC SPS), 9-bit or mismatched HEVC and oversize VP9
     (max side 4096, MBPF 36864) with kVTVideoDecoderUnsupportedDataFormatErr; accepts 8K portrait (4320x7680, MBPF 138240).
       ADAPTED: IrisMedia.cpp DECODER hunks only (FrameLimits helpers, setFormat, enumFramesizes). The encoder hunks
       (encSetFormat, encEnumFramesizes) and the encoder assertion in tests/vthost_host.cpp depend on intervening encoder
       commits (FourccP010, 656db11) and are NOT ported: MinWidth..MaxHeight stay for the encoder paths (guarded under
       #ifdef QCOM_IRIS_ENABLE_ENCODER so decoder-only builds do not trigger -Wunused-const-variable), so encoder code is
       byte-identical to Plan A (QCOM_IRIS_ENABLE_ENCODER stays OFF in production).
       ADAPTED (one field): setFormat's bitstream-buffer query gets .max_mbpf = frameLimits(codec, false).macroblocks. The
       query omitted it, and above 4K's 36864 macroblocks iris_dec_bitstream_buffer_size sizes the bitstream buffer from
       max_mbpf: 0 gave a 0-byte buffer, QUERYBUF a 0-length plane and dsta -12904 for every sequence the new limits admit
       past 4K -- so 3769fa53's "take 8K portrait" did not hold end to end. At or below 36864 macroblocks the value is not
       read (the size is identical for every stream up to 4096x2304, measured), so nothing current changes.

  2. UniXNU/QcomIris night/integration 4fb6f5455bff888b6c29dc026c0d48c1a2a9eadf:
     fix(decoder): follow a source change in the middle of a stream.
     V4L2 dynamic resolution change: frames up to the V4L2_BUF_FLAG_LAST buffer (HFI_BUF_FW_FLAG_PSC_LAST, or the info packet
     when no buffer carried it), STREAMOFF, REQBUFS, G_FMT, new buffers, STREAMON. A capture buffer's size check stays the old
     sequence's until then (captureNeed).
       RE-ANCHORED: kernel/IrisMedia.h -- upstream anchors on encoder CIDs from intervening commits; the IrisEventCaptureOff
       enum is inserted after iris_media_card() instead (same file scope, same content).

  3. UniXNU/QcomIris night/integration f6c11cee51aaaf6a05006bc508772c583b2d0077:
     fix(decoder): the frame's surface tells its users of its new content.
     IOSurface device_lock/device_unlock (seed update) around each frame written by DMA, through three __attribute__
     ((weak_import)) board symbols (native_legacy_surface_lookup / _device_lock / _device_unlock).
       RE-ANCHORED: the weak_import declarations are inserted after `int proc_selfpid(void);` and surfaceWrite() before
       lookupSurface(): upstream anchors (native_adreno_service_wait_writers, lookupRefused) come from intervening encoder
       commits and do not exist at this base. The tests/vthost_host.cpp stubs are anchored after the proc_selfpid stub.
       ADAPTED (compile-time gate QCOM_IRIS_SURFACE_SEED_HOOKS): the three weak_import declarations and the body of
       surfaceWrite() are compiled only with -DQCOM_IRIS_SURFACE_SEED_HOOKS=1; without it surfaceWrite() is a no-op that
       returns false and nothing refers to the symbols. Why: the static arm64e kernel link cannot leave a weak import undefined
       (UniXNU/scripts/build-sheng-source-storage.py, build-fileset-release-reference.py), a weak stub would make every frame
       call it and fail(84), and UniXNU-sheng v1.0.0 (57c10652, 26C5035r) and its upstream head d08f67e bind none of the three
       (legacy-display-26C5035r.json has descriptor/width/height/stride/format/planes/create/allocate only). So the production
       kernel and the null-hook host tests carry zero references to the symbols; the wired host test (and tools/check.sh's
       vthost_host, whose stubs f6c11cee adds) compile VtHost.cpp with the define. No board binding is added here.
       ADAPTED (direct-mode pairing): upstream locks a pool surface when a CAPTURE slot takes it (takeSurface) and unlocks it
       when its frame goes out (emitFrame), but a surface the device never finished with -- a slot dropped by a failed
       setUpDirect, by a source change's restartCapture, or by closeDevice -- stayed locked. Mapped::seedHeld records the lock
       (true only when the call was made), surfaceLockForDevice()/surfaceUnlockHeld() take and release it, and
       giveSurfacesBack() releases every held lock first, before the guest's pool is told to forget the surfaces (the lookup
       needs the surface still the pool's). The copy-mode bracket around copyFrame is upstream's, byte for byte.

  4. UniXNU/QcomIris#13 (OPEN, draft) beb985f3a55301bbf97d2baff007eb93f4447945:
     fix(core): retry refused or timed-out firmware initialization.
     A refused INIT leaves the core Deinit (was Error) so qcom_iris_core_init rolls back (unload, power off) and a retry is
     possible; a timed-out INIT rolls back unless a system_error already owns recovery; system_error is idempotent and wakes
     the init waiter; a stale qcom_iris_core_recover() on a healthy core is ignored; the ARM DSB is gated to ARM (no change
     on aarch64). src/IrisCore.c, src/IrisHfi.c, tests/core_host.c -- byte for byte.

  5. UniXNU-sheng v1.0.0 package/VideoProbe.cpp waitInit(): clear v.initSignalled BEFORE waiting (sheng glue adaptation
     required by #13). The glue cleared it after the wait, so any signal_init() that arrived while nothing waited -- which
     #13 now sends on every runtime system error -- was latched and taken as the next init's answer: core_init() returned 0
     before the firmware confirmed INIT, and a later genuine refusal skipped #13's rollback. Race-free: core_init holds v.lock
     from the INIT write until wait_init sleeps, and the interrupt thread delivers signal_init under the same v.lock.

Strict constraints:
  - Does NOT modify UniXNU-sheng v1.0.0 base pins, unixnu.toml, GPU (NativeMetal), display/DPU, or stylus/dual-boot patches.
  - Preserves QCOM_IRIS_ENABLE_ENCODER=OFF and QCOM_IRIS_HEAP_TABLES=OFF defaults.
  - Preserves per-file SPDX license boundaries (BSD-2-Clause-Patent VtHost.cpp vs GPL-2.0-only IrisMedia/IrisCore/IrisHfi/tests).
"""
from __future__ import annotations

import argparse
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[1]

# Plan A (patch-qcom-iris-streaming.py) must already be on the tree: #8, #6 and 8a9c88bf markers.
EXPECTED_PLAN_A_MARKERS = (
    ("kernel/VtHost.cpp", "case cc(\"dcap\"): decoderCapabilities(c, h, m, n); break;"),
    ("kernel/VtHost.cpp", "bool answerFinish(Session *s) {"),
    ("kernel/VtHost.cpp", "const bool fullRange = f.quantization == QuantizationFullRange;"),
    ("kernel/IrisMedia.cpp", "f->quantization = !(m->info.color_info & 0x20000000)"),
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


def verify_plan_a(iris: Path) -> None:
    for rel, marker in EXPECTED_PLAN_A_MARKERS:
        path = iris / rel
        if not path.is_file():
            raise SystemExit(f"ERROR: missing expected QcomIris file {path}")
        if marker not in path.read_text(encoding="utf-8"):
            raise SystemExit(
                f"ERROR: {path} lacks Plan A marker {marker!r}: run scripts/patch-qcom-iris-streaming.py first"
            )


# ---- 1. 3769fa53: refuse what the codec can not decode; 8K portrait --------------------------------------------
def patch_3769fa53_refuse_undecodable(iris: Path) -> None:
    media = iris / "kernel/IrisMedia.cpp"
    vthost = iris / "kernel/VtHost.cpp"

    # ADAPTED (decoder-only): guard MinWidth..MaxHeight under #ifdef QCOM_IRIS_ENABLE_ENCODER (only the unported
    # encoder paths still reference them; decoder-only builds otherwise fail Apple Clang -Werror,-Wunused-const-variable)
    # and add the shared FrameLimits helpers after them.
    replace_once(
        media,
        "constexpr uint32_t MinWidth = 96, MinHeight = 96, MaxWidth = 8192, MaxHeight = 4352;   /* platform_inst_cap_sm8550 */\n"
        "\n"
        "struct Slot {\n",
        "#ifdef QCOM_IRIS_ENABLE_ENCODER\n"
        "constexpr uint32_t MinWidth = 96, MinHeight = 96, MaxWidth = 8192, MaxHeight = 4352;   /* platform_inst_cap_sm8550 */\n"
        "#endif\n"
        "/* FRAME_WIDTH, FRAME_HEIGHT and MBPF of instance_cap_data_kalama (msm_vidc_kalama.c): the least and largest side, either way up, and\n"
        " * the 16x16 macroblocks of a frame. */\n"
        "struct FrameLimits { uint32_t min, max, macroblocks; };\n"
        "constexpr FrameLimits frameLimits(uint32_t pixelformat, bool encoder) {\n"
        "    if (encoder) return {pixelformat == FourccHevc ? 96u : 128u, 8192, 138240};\n"
        "    return pixelformat == FourccVp9 ? FrameLimits{96, 4096, 36864} : FrameLimits{96, 8192, 138240};\n"
        "}\n"
        "bool frameFits(const FrameLimits &l, uint32_t width, uint32_t height) {\n"
        "    return width >= l.min && height >= l.min && width <= l.max && height <= l.max && ((width + 15) / 16) * ((height + 15) / 16) <= l.macroblocks;\n"
        "}\n"
        "\n"
        "struct Slot {\n",
        "IrisMedia.cpp FrameLimits/frameFits helpers (3769fa53, decoder-only adaptation)",
    )

    replace_once(
        media,
        "    else if (f->pixelformat == FourccAv1) m->codec = QcomIrisCodecAv1;\n"
        "    else return Einval;\n"
        "    if (f->width < MinWidth || f->height < MinHeight || f->width > MaxWidth || f->height > MaxHeight) return Einval;\n"
        "    m->codecSet = true;\n",
        "    else if (f->pixelformat == FourccAv1) m->codec = QcomIrisCodecAv1;\n"
        "    else return Einval;\n"
        "    if (!frameFits(frameLimits(f->pixelformat, false), f->width, f->height)) return Einval;\n"
        "    m->codecSet = true;\n",
        "IrisMedia.cpp setFormat frameFits (3769fa53)",
    )

    replace_once(
        media,
        "    if (sizes[1] != FourccH264 && sizes[1] != FourccHevc && sizes[1] != FourccVp9 && sizes[1] != FourccAv1) return Einval;\n"
        "    sizes[2] = FrmsizeStepwise;\n"
        "    sizes[3] = MinWidth; sizes[4] = MaxWidth; sizes[5] = 1;\n"
        "    sizes[6] = MinHeight; sizes[7] = MaxHeight; sizes[8] = 1;\n"
        "    return 0;\n",
        "    if (sizes[1] != FourccH264 && sizes[1] != FourccHevc && sizes[1] != FourccVp9 && sizes[1] != FourccAv1) return Einval;\n"
        "    sizes[2] = FrmsizeStepwise;\n"
        "    const FrameLimits l = frameLimits(sizes[1], false);\n"
        "    sizes[3] = sizes[6] = l.min; sizes[4] = sizes[7] = l.max; sizes[5] = sizes[8] = 1;\n"
        "    sizes[9] = l.macroblocks;   /* reserved in V4L2's: the most 16x16 macroblocks of a frame */\n"
        "    return 0;\n",
        "IrisMedia.cpp enumFramesizes per-codec limits + MBPF (3769fa53)",
    )

    # ADAPTED (required for 3769fa53's 8K portrait to work): setFormat sizes the bitstream buffer through a query of its own
    # that omits max_mbpf. Above 4K's 36864 macroblocks iris_dec_bitstream_buffer_size sizes it from max_mbpf (IrisBuffers.c),
    # so with 0 the buffer was 0 bytes, QUERYBUF gave a 0-length plane and dsta failed with -12904 (mapBuffer, stage 10) for
    # every sequence the new limits admit past 4K. At or below 36864 macroblocks the value is not read: the size is the same
    # for every stream up to 4096x2304. The platform's figure (msm_vidc_kalama.c), from 3769fa53's own table.
    replace_once(
        media,
        "                                             .num_vpp_pipe = m->iris.num_vpp_pipe};\n"
        "    m->inSize = alignUp(qcom_iris_buffer_size(&q, QcomIrisBufInput), 4096);\n",
        "                                             .num_vpp_pipe = m->iris.num_vpp_pipe,\n"
        "                                             .max_mbpf = frameLimits(f->pixelformat, false).macroblocks};   /* above 4K's macroblocks the bitstream buffer is sized from it: msm_vidc_kalama.c's max_mbpf */\n"
        "    m->inSize = alignUp(qcom_iris_buffer_size(&q, QcomIrisBufInput), 4096);\n",
        "IrisMedia.cpp setFormat query max_mbpf for >4K bitstream buffers (3769fa53, adaptation)",
    )

    replace_once(
        vthost,
        "\n"
        "// What the decoder is not given, so that VideoToolbox decodes it in software instead: a picture outside the coded sizes\n"
        "// the device reports (ENUM_FRAMESIZES; Qualcomm's start at 96x96), or a stream that is not 4:2:0, since the CAPTURE queue is\n"
        "// NV12 alone (H.264 High 10, 4:2:2 and 4:4:4 profiles, which the codec fails frame by frame; HEVC by the hvcC's chroma format\n"
        "// and bit depths: Main 10 comes out as 8-bit NV12, which the 420v pixel buffers VideoToolbox is given want anyway).\n"
        "bool decodableFormat(const ImageDescription &d) {\n",
        "\n"
        "// What the decoder is not given, so that VideoToolbox decodes it in software instead: a picture outside the coded sizes\n"
        "// the device reports (ENUM_FRAMESIZES; Qualcomm's start at 96x96), or a stream that is not 4:2:0, since the CAPTURE queue is\n"
        "// Whether an H.264 sequence parameter set (its NAL unit) says frame_mbs_only_flag 0: H.264 7.3.2.1.1. One cut short: no.\n"
        "bool h264Interlaced(const uint8_t *nal, uint32_t n) {\n"
        "    uint32_t at = 4 * 8;   // bits of the NAL unit past its header, profile_idc, the constraint flags and level_idc; emulation bytes skipped\n"
        "    uint32_t byte = 0, zeros = 0, read = 0;\n"
        "    bool over = false;\n"
        "    uint8_t current = 0;\n"
        "    auto bit = [&]() -> uint32_t {\n"
        "        if (!(read & 7)) {\n"
        "            if (byte < n && zeros >= 2 && nal[byte] == 3) { ++byte; zeros = 0; }\n"
        "            if (byte >= n) { over = true; return 0; }\n"
        "            current = nal[byte++];\n"
        "            zeros = current ? 0 : zeros + 1;\n"
        "        }\n"
        "        return current >> (7 - (read++ & 7)) & 1;\n"
        "    };\n"
        "    auto bits = [&](uint32_t count) { uint32_t v = 0; while (count--) v = v << 1 | bit(); return v; };\n"
        "    auto ue = [&]() -> uint32_t {\n"
        "        uint32_t leading = 0;\n"
        "        while (!over && leading < 32 && !bit()) ++leading;\n"
        "        return over || leading > 31 ? 0 : (1u << leading) - 1 + bits(leading);\n"
        "    };\n"
        "    while (at--) (void)bit();\n"
        "    if (over) return false;\n"
        "    const uint8_t profile = nal[1];\n"
        "    ue();                                                        // seq_parameter_set_id\n"
        "    if (profile == 100) {\n"
        "        if (ue() == 3) bit();                                    // chroma_format_idc, separate_colour_plane_flag\n"
        "        ue(); ue(); bit();                                       // bit_depth_luma_minus8, _chroma_minus8, qpprime_y_zero_transform_bypass_flag\n"
        "        if (bit())                                               // seq_scaling_matrix_present_flag\n"
        "            for (unsigned list = 0; list < 8 && !over; ++list) {\n"
        "                if (!bit()) continue;\n"
        "                uint32_t last = 8, following = 8;                // scaling_list()\n"
        "                for (unsigned i = 0, count = list < 6 ? 16 : 64; i < count && !over; ++i) {\n"
        "                    if (following) {\n"
        "                        const uint32_t code = ue();              // delta_scale, se(v)\n"
        "                        following = (last + (code & 1 ? (code + 1) / 2 : 0u - code / 2)) & 255;\n"
        "                    }\n"
        "                    last = following ? following : last;\n"
        "                }\n"
        "            }\n"
        "    }\n"
        "    ue();                                                        // log2_max_frame_num_minus4\n"
        "    const uint32_t order = ue();                                 // pic_order_cnt_type\n"
        "    if (order == 0) ue();\n"
        "    else if (order == 1) {\n"
        "        bit(); ue(); ue();                                       // delta_pic_order_always_zero_flag, the two offsets\n"
        "        for (uint32_t cycle = ue(); cycle-- && !over;) ue();\n"
        "    }\n"
        "    ue(); bit(); ue(); ue();                                     // max_num_ref_frames, gaps_allowed, the width and height in macroblocks\n"
        "    const uint32_t framesOnly = bit();\n"
        "    return !over && !framesOnly;\n"
        "}\n"
        "\n"
        "// NV12 alone (H.264 High 10, 4:2:2 and 4:4:4 profiles, which the codec fails frame by frame; HEVC by the hvcC's chroma format\n"
        "// and bit depths: Main 10 comes out as 8-bit NV12, which the 420v pixel buffers VideoToolbox is given want anyway).\n"
        "bool decodableFormat(const ImageDescription &d) {\n",
        "VtHost.cpp h264Interlaced SPS bit-reader (3769fa53)",
    )

    replace_once(
        vthost,
        "    if (find(d.extensions, d.extensionsSize, cc(\"avcC\"), record)) {\n"
        "        if (record.size < 4) return false;\n"
        "        const uint8_t profile = record.body[1];\n"
        "        return profile == 66 || profile == 77 || profile == 100;   // Baseline, Main, High\n"
        "    }\n"
        "    if (find(d.extensions, d.extensionsSize, cc(\"hvcC\"), record)) {\n"
        "        if (record.size < 23) return false;\n"
        "        const uint8_t chroma = record.body[16] & 3, lumaDepth = (record.body[17] & 7) + 8, chromaDepth = (record.body[18] & 7) + 8;\n"
        "        return chroma == 1 && lumaDepth <= 10 && chromaDepth <= 10;\n"
        "    }\n",
        "    if (find(d.extensions, d.extensionsSize, cc(\"avcC\"), record)) {\n"
        "        if (record.size < 4) return false;\n"
        "        const uint8_t profile = record.body[1];\n"
        "        if (profile != 66 && profile != 77 && profile != 100) return false;   // Baseline, Main, High\n"
        "        // Frames alone: the codec takes no field or MBAFF pictures (the settings change refuses them, iris_hfi_gen2_response.c).\n"
        "        const uint32_t n = record.size < 8 || !(record.body[5] & 0x1f) ? 0 : be16(record.body + 6);\n"
        "        return !n || record.size - 8 < n || !h264Interlaced(record.body + 8, n);\n"
        "    }\n"
        "    if (find(d.extensions, d.extensionsSize, cc(\"hvcC\"), record)) {\n"
        "        if (record.size < 23) return false;\n"
        "        const uint8_t chroma = record.body[16] & 3, lumaDepth = (record.body[17] & 7) + 8, chromaDepth = (record.body[18] & 7) + 8;\n"
        "        return chroma == 1 && lumaDepth == chromaDepth && (lumaDepth == 8 || lumaDepth == 10);   // the depths NV12 and P010 have\n"
        "    }\n",
        "VtHost.cpp decodableFormat refuse interlaced H.264 / 9-bit or mismatched HEVC (3769fa53)",
    )

    replace_once(
        vthost,
        "    const uint32_t minWidth = sizes[3], maxWidth = sizes[4], minHeight = sizes[6], maxHeight = sizes[7];\n"
        "    const bool fits = s->width >= minWidth && s->width <= maxWidth && s->height >= minHeight && s->height <= maxHeight;\n",
        "    const uint32_t minWidth = sizes[3], maxWidth = sizes[4], minHeight = sizes[6], maxHeight = sizes[7];\n"
        "    const uint32_t macroblocks = ((s->width + 15) / 16) * ((s->height + 15) / 16), most = sizes[9];   // iris media's\n"
        "    const bool fits = s->width >= minWidth && s->width <= maxWidth && s->height >= minHeight && s->height <= maxHeight && (!most || macroblocks <= most);\n",
        "VtHost.cpp decodableSize MBPF limit (3769fa53)",
    )


# ---- 2. 4fb6f545: follow a source change in the middle of a stream ---------------------------------------------
def patch_4fb6f545_mid_stream_source_change(iris: Path) -> None:
    media = iris / "kernel/IrisMedia.cpp"
    header = iris / "kernel/IrisMedia.h"
    vthost = iris / "kernel/VtHost.cpp"

    replace_once(
        media,
        "    bool inputOn, outputOn, haveInfo, draining, sourceChange, eos;\n"
        "    struct qcom_iris_stream_info info;\n"
        "    uint32_t inCount, outCount;\n",
        "    bool inputOn, outputOn, haveInfo, draining, sourceChange, eos;\n"
        "    struct qcom_iris_stream_info info;\n"
        "    uint32_t captureNeed;     // a CAPTURE buffer's bytes while the queue streams: info is the next stream's after a source change\n"
        "    bool sourceChangeLast;    // the last buffer before the source change was handed over (V4L2_BUF_FLAG_LAST)\n"
        "    uint32_t inCount, outCount;\n",
        "IrisMedia.cpp Media::captureNeed/sourceChangeLast (4fb6f545)",
    )

    replace_once(
        media,
        "    if (f->last) flags |= BufFlagLast;\n"
        "    if (dataSize) iris_media_stats[11] = iris_media_stats[11] + 1;\n"
        "    if (f->error) iris_media_stats[12] = iris_media_stats[12] + 1;\n"
        "    if (f->last && m->draining) {\n"
        "        m->draining = false;\n"
        "        m->eos = true;\n"
        "    }\n",
        "    if (f->last) flags |= BufFlagLast;\n"
        "    if (dataSize) iris_media_stats[11] = iris_media_stats[11] + 1;\n"
        "    if (f->error) iris_media_stats[12] = iris_media_stats[12] + 1;\n"
        "    const bool sourceChange = is->sub_state & QcomIrisSubDrcLast;\n"
        "    if (sourceChange && !m->sourceChangeLast) { m->sourceChangeLast = true; flags |= BufFlagLast; }\n"
        "    if (f->last && m->draining && !sourceChange) {   /* a drain ends with a last buffer of its own, after the source change's */\n"
        "        m->draining = false;\n"
        "        m->eos = true;\n"
        "    }\n",
        "IrisMedia.cpp outputDone source-change LAST flag (4fb6f545)",
    )

    replace_once(
        media,
        "void opSignal(void *, struct qcom_iris_session *is) { QcomIrisDeviceSignal(is); }\n"
        "\n"
        "void unmapSlot(Slot &slot) {\n",
        "void opSignal(void *, struct qcom_iris_session *is) { QcomIrisDeviceSignal(is); }\n"
        "\n"
        "bool encoding(const Media *m) {\n"
        "#ifdef QCOM_IRIS_ENABLE_ENCODER\n"
        "    return m->encoder;\n"
        "#else\n"
        "    (void)m;\n"
        "    return false;\n"
        "#endif\n"
        "}\n"
        "void unmapSlot(Slot &slot) {\n",
        "IrisMedia.cpp encoding() helper (4fb6f545)",
    )

    replace_once(
        media,
        "    if (const int e = qcom_iris_decoder_start_output(&m->iris, m->info.output_width, m->info.output_height)) return e < 0 ? -e : Eio;\n"
        "    m->outputOn = true;\n"
        "    /* iris_vb2_start_streaming: the buffers queued before the port streamed go to the firmware now. */\n",
        "    if (const int e = qcom_iris_decoder_start_output(&m->iris, m->info.output_width, m->info.output_height)) return e < 0 ? -e : Eio;\n"
        "    m->outputOn = true;\n"
        "    m->captureNeed = outputBytes(m);\n"
        "    m->sourceChangeLast = false;\n"
        "    /* iris_vb2_start_streaming: the buffers queued before the port streamed go to the firmware now. */\n",
        "IrisMedia.cpp streamOn captureNeed (4fb6f545)",
    )

    replace_once(
        media,
        "    for (unsigned i = 0; i < count; ++i) slots[i].queued = false;   /* the firmware gave every buffer of the port back */\n"
        "    if (!input) m->draining = false;\n"
        "    return 0;\n"
        "}\n"
        "int decoderCommand(Media *m, const uint32_t *cmd) {\n",
        "    for (unsigned i = 0; i < count; ++i) slots[i].queued = false;   /* the firmware gave every buffer of the port back */\n"
        "    if (!input) m->draining = false;\n"
        "    if (!input && !encoding(m)) noteEvent(m, EvtEvent, IrisEventCaptureOff);\n"
        "    return 0;\n"
        "}\n"
        "int decoderCommand(Media *m, const uint32_t *cmd) {\n",
        "IrisMedia.cpp streamOff CAPTURE notes IrisEventCaptureOff (4fb6f545)",
    )

    replace_once(
        media,
        "#ifdef QCOM_IRIS_ENABLE_ENCODER\n"
        "        const uint32_t need = input ? m->inSize : m->encoder ? m->outSize : m->haveInfo ? outputBytes(m) : 0;\n"
        "#else\n"
        "        const uint32_t need = input ? m->inSize : m->haveInfo ? outputBytes(m) : 0;\n"
        "#endif\n",
        "#ifdef QCOM_IRIS_ENABLE_ENCODER\n"
        "        const uint32_t need = input ? m->inSize : m->encoder ? m->outSize : m->outputOn ? m->captureNeed : m->haveInfo ? outputBytes(m) : 0;\n"
        "#else\n"
        "        const uint32_t need = input ? m->inSize : m->outputOn ? m->captureNeed : m->haveInfo ? outputBytes(m) : 0;\n"
        "#endif\n",
        "IrisMedia.cpp qbuf capture size check pinned to captureNeed (4fb6f545)",
    )

    replace_once(
        media,
        "                        else { slot.queued = true; iris_media_stats[9] = iris_media_stats[9] + 1; }\n"
        "                    } else if (!m->outputOn || (m->iris.sub_state & QcomIrisSubOutputPause)) {\n",
        "                        else { slot.queued = true; iris_media_stats[9] = iris_media_stats[9] + 1; }\n"
        "                    } else if (m->outputOn && !encoding(m) && (m->iris.sub_state & QcomIrisSubDrcLast) && !m->sourceChangeLast) {\n"
        "                        m->sourceChangeLast = true;   /* iris_vb2_buf_queue: no buffer was with the firmware to carry it */\n"
        "                        noteBuffer(m, TypeCaptureMplane, b->index, slot, 0, BufFlagLast, 0);\n"
        "                    } else if (!m->outputOn || (m->iris.sub_state & QcomIrisSubOutputPause)) {\n",
        "IrisMedia.cpp qbuf PSC_LAST carried by the next queued buffer (4fb6f545)",
    )

    # RE-ANCHORED: upstream inserts after encoder CIDs (27de26b/d37614b) absent at this base.
    replace_once(
        header,
        "const char *iris_media_card(unsigned device);\n",
        "const char *iris_media_card(unsigned device);\n"
        "/* An event beside V4L2's (V4L2_EVENT_PRIVATE_START): the decoder's CAPTURE queue is off, its last buffer event before this one. */\n"
        "enum : uint32_t { IrisEventCaptureOff = 0x08000000 };\n",
        "IrisMedia.h IrisEventCaptureOff (4fb6f545, re-anchored)",
    )

    replace_once(
        vthost,
        "    int64_t sec;\n"
        "};\n"
        "\n"
        "struct Session {\n",
        "    int64_t sec;\n"
        "};\n"
        "\n"
        "enum : uint8_t { SourceSteady, SourceChanges, SourceChangeStops };\n"
        "struct Session {\n",
        "VtHost.cpp SourceChange state enum (4fb6f545)",
    )

    replace_once(
        vthost,
        "    uint32_t extendBottom = 0;   // the ExtendedPixelsBottom the last Dpba asked for\n"
        "    bool fullRange = false;      // the stream's samples are full range: 420f/xf20 asked for (the firmware tells, setUpCapture)\n",
        "    uint32_t extendBottom = 0;   // the ExtendedPixelsBottom the last Dpba asked for\n"
        "    uint8_t sourceChange = 0;    // one met while CAPTURE streams: SourceChanges till its last buffer, then SourceChangeStops till the queue is off\n"
        "    bool fullRange = false;      // the stream's samples are full range: 420f/xf20 asked for (the firmware tells, setUpCapture)\n",
        "VtHost.cpp Session::sourceChange (4fb6f545)",
    )

    replace_once(
        vthost,
        "    return mach_absolute_time() >= s->evictDrainUntil;\n"
        "}\n"
        "\n"
        "void workerMain(void *argument, wait_result_t) {\n",
        "    return mach_absolute_time() >= s->evictDrainUntil;\n"
        "}\n"
        "\n"
        "// The device session closed as when evicted, a new one at the next sync sample.\n"
        "void letGo(Session *s) {\n"
        "    IOLockLock(s->lock);\n"
        "    s->evict = true;\n"
        "    IOLockUnlock(s->lock);\n"
        "}\n"
        "\n"
        "// CAPTURE set up again for the stream after a source change: the queue off, every buffer event of the old one taken.\n"
        "bool restartCapture(Session *s) {\n"
        "    s->sourceChange = SourceSteady;\n"
        "    s->captureStreaming = false;\n"
        "    uint32_t request[5] = {0, TypeCaptureMplane, MemoryUserPtr, 0, 0};\n"
        "    const int r = ioctl(s, IocReqbufs, request, sizeof request, sizeof request);\n"
        "    if (r) { failed(51, r); return false; }\n"
        "    if (s->direct) giveSurfacesBack(s);\n"
        "    for (Mapped &m : s->capture) unmapBuffer(s, m);\n"
        "    s->direct = false;\n"
        "    s->captureCount = 0;\n"
        "    IOLog(\"vt %u source change\\n\", s->v4l2);\n"
        "    return setUpCapture(s);\n"
        "}\n"
        "\n"
        "void workerMain(void *argument, wait_result_t) {\n",
        "VtHost.cpp letGo() + restartCapture() (4fb6f545)",
    )

    replace_once(
        vthost,
        "        if (e.kind == MediaEvtEvent && e.type == EventSourceChange) {\n"
        "            if (!s->captureStreaming) setUpCapture(s);\n"
        "        } else if (e.kind == MediaEvtDqbuf && e.type == TypeOutputMplane && e.index < OutputBuffers) {\n",
        "        if (e.kind == MediaEvtEvent && e.type == EventSourceChange) {\n"
        "            // While it streams, the sequence changed its size, bit depth or picture buffers: what is decoded comes out up to the\n"
        "            // buffer with BufFlagLast, then the queue is set up anew (V4L2's dynamic resolution change).\n"
        "            if (!s->captureStreaming) setUpCapture(s);\n"
        "            else s->sourceChange = SourceChanges;\n"
        "        } else if (e.kind == MediaEvtEvent && e.type == IrisEventCaptureOff) {\n"
        "            if (s->sourceChange == SourceChangeStops && !restartCapture(s)) letGo(s);\n"
        "        } else if (e.kind == MediaEvtDqbuf && e.type == TypeOutputMplane && e.index < OutputBuffers) {\n",
        "VtHost.cpp workerMain source change while CAPTURE streams + IrisEventCaptureOff (4fb6f545)",
    )

    replace_once(
        vthost,
        "            s->capture[e.index].queued = false;\n"
        "            bool handedOver = false;\n"
        "            if (e.bytesused && !(e.flags & BufFlagError) && isOutstanding(s, e.sec)) {\n"
        "                handedOver = emitFrame(s, e.index, e.sec, e.bytesused);\n",
        "            s->capture[e.index].queued = false;\n"
        "            bool handedOver = false;\n"
        "            if (s->sourceChange == SourceChangeStops) {\n"
        "                // Given back by the queue's stop, nothing decoded in it.\n"
        "            } else if (e.bytesused && !(e.flags & BufFlagError) && isOutstanding(s, e.sec)) {\n"
        "                handedOver = emitFrame(s, e.index, e.sec, e.bytesused);\n",
        "VtHost.cpp workerMain CAPTURE dqbuf: buffers given back by the stop are not frames (4fb6f545)",
    )

    replace_once(
        vthost,
        "            if (e.flags & BufFlagLast) endDrain(s);\n"
        "            if (handedOver) dropSurface(s->capture[e.index]);\n"
        "            if (!s->direct) {\n"
        "                requeueCapture(s, e.index);\n",
        "            const bool changes = s->sourceChange == SourceChanges && (e.flags & BufFlagLast);\n"
        "            if ((e.flags & BufFlagLast) && !changes) endDrain(s);\n"
        "            if (handedOver) dropSurface(s->capture[e.index]);\n"
        "            if (changes) {\n"
        "                s->sourceChange = SourceChangeStops;\n"
        "                uint32_t type = TypeCaptureMplane;\n"
        "                const int r = ioctl(s, IocStreamoff, &type, 4, 0);\n"
        "                if (r) { failed(59, r); letGo(s); }\n"
        "            }\n"
        "            if (s->sourceChange == SourceChangeStops) {\n"
        "                // The queue is off: a buffer it gave back stays here.\n"
        "            } else if (!s->direct) {\n"
        "                requeueCapture(s, e.index);\n",
        "VtHost.cpp workerMain source-change LAST: STREAMOFF CAPTURE, hold returned buffers (4fb6f545)",
    )

    replace_once(
        vthost,
        "            failed(70, 0);\n"
        "            IOLockLock(s->lock);\n"
        "            s->evict = true;\n"
        "            IOLockUnlock(s->lock);\n"
        "        }\n",
        "            failed(70, 0);\n"
        "            letGo(s);\n"
        "        }\n",
        "VtHost.cpp workerMain MediaEvtError via letGo() (4fb6f545)",
    )

    replace_once(
        vthost,
        "    s->open = s->outputStreaming = s->captureStreaming = s->fast = s->direct = false;\n"
        "    s->captureCount = 0;\n",
        "    s->open = s->outputStreaming = s->captureStreaming = s->fast = s->direct = false;\n"
        "    s->sourceChange = SourceSteady;\n"
        "    s->captureCount = 0;\n",
        "VtHost.cpp closeDevice reset sourceChange (4fb6f545)",
    )


# ---- 3. f6c11cee: the frame's surface tells its users of its new content ----------------------------------------
def patch_f6c11cee_surface_seed(iris: Path) -> None:
    vthost = iris / "kernel/VtHost.cpp"
    vthost_test = iris / "tests/vthost_host.cpp"
    check_sh = iris / "tools/check.sh"

    # ADAPTED: the lock's bookkeeping (see the module docstring): Mapped::seedHeld, set by takeSurface, cleared by emitFrame
    # and giveSurfacesBack.
    replace_once(
        vthost,
        "    uint32_t surfaceId = 0;\n"
        "    uint8_t uuid[16] = {};\n"
        "};\n",
        "    uint32_t surfaceId = 0;\n"
        "    // The surface's seed lock (surfaceWrite) is held from the slot taking the surface until its frame is out of it: released\n"
        "    // by the emit, or by giveSurfacesBack for one the device never finished with.\n"
        "    bool seedHeld = false;\n"
        "    uint8_t uuid[16] = {};\n"
        "};\n",
        "VtHost.cpp Mapped::seedHeld (f6c11cee, direct-mode pairing adaptation)",
    )

    # RE-ANCHORED: upstream anchors on native_adreno_service_wait_writers (an intervening encoder commit's line).
    # ADAPTED: gated -- the kernel link cannot leave a weak import undefined, and no board binds these.
    replace_once(
        vthost,
        "int proc_selfpid(void);\n"
        "ipc_space_t get_task_ipcspace(task_t task);\n",
        "int proc_selfpid(void);\n"
        "// IOSurface's own, where the board binds them: the surface `id` as `task` knows it (retained), and the calls a driver makes\n"
        "// before and after its device writes one. The second advances the surface's seed (IOSurfaceGetSeed) unless `options` has bit 0.\n"
        "// Compiled only with QCOM_IRIS_SURFACE_SEED_HOOKS: the kernel link cannot leave a weak import undefined (arm64e), and a board\n"
        "// that binds none (sheng v1.0.0) keeps what it had -- surfaceWrite() below then tells nothing.\n"
        "#ifdef QCOM_IRIS_SURFACE_SEED_HOOKS\n"
        "OSObject *native_legacy_surface_lookup(OSObject *root, uint32_t id, task_t task) __attribute__((weak_import));\n"
        "IOReturn native_legacy_surface_device_lock(OSObject *surface, uint32_t options) __attribute__((weak_import));\n"
        "IOReturn native_legacy_surface_device_unlock(OSObject *surface, uint32_t options) __attribute__((weak_import));\n"
        "#endif\n"
        "ipc_space_t get_task_ipcspace(task_t task);\n",
        "VtHost.cpp weak_import native_legacy_surface_* declarations (f6c11cee, re-anchored; gated by QCOM_IRIS_SURFACE_SEED_HOOKS)",
    )

    # RE-ANCHORED: upstream inserts after lookupRefused() (an intervening commit's function); here before lookupSurface().
    # ADAPTED: the body is upstream's behind the gate (returning whether the call was made); without the gate a no-op.
    replace_once(
        vthost,
        "bool lookupSurface(IOUserClient *client, uint32_t id, SurfaceView &view, IOUserClient *holder = nullptr,\n"
        "                   IOReturn *outStatus = nullptr) {\n",
        "// The device is about to write the surface, or has. Users keep copies of a surface by its seed (Metal's RGB texture of a\n"
        "// 420v one), so a frame decoded into it without the second call is taken for the surface's previous one. AppleAVD brackets\n"
        "// each picture so (24A446, 0xfffffe00086e4de4 and 0xfffffe00086e5c3c).\n"
        "#ifdef QCOM_IRIS_SURFACE_SEED_HOOKS\n"
        "// True when the call was made.\n"
        "bool surfaceWrite(task_t task, uint32_t id, bool done) {\n"
        "    if (!native_legacy_surface_lookup || !native_legacy_surface_device_lock || !native_legacy_surface_device_unlock) return false;\n"
        "    IOService *root = surfaceRoot();\n"
        "    OSObject *surface = root && id ? native_legacy_surface_lookup(root, id, task) : nullptr;\n"
        "    if (!surface) { failed(84, int32_t(id)); return false; }\n"
        "    if (done) native_legacy_surface_device_unlock(surface, 0);\n"
        "    else native_legacy_surface_device_lock(surface, 0);\n"
        "    surface->release();\n"
        "    return true;\n"
        "}\n"
        "#else\n"
        "// The board binds none of the calls: nothing to tell, and nothing is ever held.\n"
        "bool surfaceWrite(task_t, uint32_t, bool) { return false; }\n"
        "#endif\n"
        "\n"
        "bool lookupSurface(IOUserClient *client, uint32_t id, SurfaceView &view, IOUserClient *holder = nullptr,\n"
        "                   IOReturn *outStatus = nullptr) {\n",
        "VtHost.cpp surfaceWrite() (f6c11cee, re-anchored; upstream body gated by QCOM_IRIS_SURFACE_SEED_HOOKS, no-op otherwise)",
    )

    # ADAPTED: the seed lock of a slot's surface, paired over the surface's life in the slot.
    replace_once(
        vthost,
        "// A pool surface for CAPTURE slot `index` (its length already the device's): Dbuf, the layout checked, its pages wired and\n"
        "// listed. False, the surface given back, when it does not fit or anything fails.\n"
        "bool takeSurface(Session *s, unsigned index) {\n",
        "// The seed lock of a slot's surface, paired over the surface's life in the slot (direct mode): taken with the surface, for\n"
        "// the device to write into; released when its frame is out, or when the slot lets go of it with no frame out. Held only when\n"
        "// the call was made, so a board that refuses the lookup (failed(84), once) is asked for no unlock.\n"
        "inline void surfaceLockForDevice(Session *s, Mapped &m) { m.seedHeld = surfaceWrite(s->client->task, m.surfaceId, false); }\n"
        "inline void surfaceUnlockHeld(Session *s, Mapped &m) {\n"
        "    if (!m.seedHeld) return;\n"
        "    m.seedHeld = false;\n"
        "    surfaceWrite(s->client->task, __atomic_load_n(&m.surfaceId, __ATOMIC_ACQUIRE), true);\n"
        "}\n"
        "\n"
        "// A pool surface for CAPTURE slot `index` (its length already the device's): Dbuf, the layout checked, its pages wired and\n"
        "// listed. False, the surface given back, when it does not fit or anything fails.\n"
        "bool takeSurface(Session *s, unsigned index) {\n",
        "VtHost.cpp surfaceLockForDevice()/surfaceUnlockHeld() (f6c11cee, direct-mode pairing adaptation)",
    )

    replace_once(
        vthost,
        "    memory->performOperation(kIOMemoryIncoherentIOFlush, 0, m.length);\n"
        "    m.bytes = reinterpret_cast<uint8_t *>(uintptr_t(view.base + view.plane[0].offset));   // echoed by the device, never read here\n",
        "    surfaceLockForDevice(s, m);\n"
        "    memory->performOperation(kIOMemoryIncoherentIOFlush, 0, m.length);\n"
        "    m.bytes = reinterpret_cast<uint8_t *>(uintptr_t(view.base + view.plane[0].offset));   // echoed by the device, never read here\n",
        "VtHost.cpp takeSurface device_lock before the device writes (f6c11cee, via surfaceLockForDevice)",
    )

    replace_once(
        vthost,
        "        if (buffer.memory) buffer.memory->performOperation(kIOMemoryIncoherentIOFlush, 0, buffer.length);\n"
        "        const bool sync = syncFrame(s, frame);\n",
        "        if (buffer.memory) buffer.memory->performOperation(kIOMemoryIncoherentIOFlush, 0, buffer.length);\n"
        "        surfaceUnlockHeld(s, buffer);   // the device has written it; the frame goes out of it below\n"
        "        const bool sync = syncFrame(s, frame);\n",
        "VtHost.cpp emitFrame direct path device_unlock after the device wrote (f6c11cee, via surfaceUnlockHeld)",
    )

    # ADAPTED: a surface the device never finished with keeps its lock until the slot lets go of it: released before the pool
    # is told to forget, the lookup needing the surface still the pool's.
    replace_once(
        vthost,
        "// Every surface the slots still hold, back to the guest's pool (the session's end).\n"
        "void giveSurfacesBack(Session *s) {\n",
        "// Every surface the slots still hold, back to the guest's pool (the session's end). One the device never finished with\n"
        "// still holds its seed lock: released first, while the pool still knows the surface.\n"
        "void giveSurfacesBack(Session *s) {\n"
        "    for (unsigned i = 0; i < s->captureCount; ++i) surfaceUnlockHeld(s, s->capture[i]);\n",
        "VtHost.cpp giveSurfacesBack releases held seed locks first (f6c11cee, direct-mode pairing adaptation)",
    )

    # Upstream's call sites in emitFrame's copy path, byte for byte.
    replace_once(
        vthost,
        "        if (buffer.buffer) buffer.buffer->performOperation(kIOMemoryIncoherentIOFlush, 0, bytesused);\n"
        "        copyFrame(s, buffer, surface);\n"
        "    }\n",
        "        if (buffer.buffer) buffer.buffer->performOperation(kIOMemoryIncoherentIOFlush, 0, bytesused);\n"
        "        surfaceWrite(s->client->task, surface.id, false);\n"
        "        copyFrame(s, buffer, surface);\n"
        "        surfaceWrite(s->client->task, surface.id, true);\n"
        "    }\n",
        "VtHost.cpp emitFrame copy path device_lock/unlock around copyFrame (f6c11cee)",
    )

    # ADAPTED: check.sh's vthost_host compiles VtHost.cpp with the gate on, so the stubs f6c11cee adds to vthost_host.cpp are
    # what the object refers to.
    if check_sh.is_file():
        replace_once(
            check_sh,
            "vt_cxxflags=\"-std=gnu++20 -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter -Wno-unused-function "
            "-fsanitize=address,undefined -DQCOM_IRIS_ENABLE_ENCODER=1 -DQCOM_IRIS_HEAP_TABLES=1 ",
            "vt_cxxflags=\"-std=gnu++20 -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter -Wno-unused-function "
            "-fsanitize=address,undefined -DQCOM_IRIS_ENABLE_ENCODER=1 -DQCOM_IRIS_HEAP_TABLES=1 -DQCOM_IRIS_SURFACE_SEED_HOOKS=1 ",
            "tools/check.sh vthost_host with QCOM_IRIS_SURFACE_SEED_HOOKS=1 (f6c11cee gate)",
        )

    # RE-ANCHORED test stubs: upstream anchors on the native_adreno stub (absent here); the wired path is exercised by check.sh.
    if vthost_test.is_file():
        replace_once(
            vthost_test,
            "extern \"C\" int proc_selfpid(void) { return 4242; }\n"
            "extern \"C\" ipc_space_t get_task_ipcspace(task_t) { return reinterpret_cast<ipc_space_t>(0x3); }\n",
            "extern \"C\" int proc_selfpid(void) { return 4242; }\n"
            "struct WrittenSurface : OSObject {};\n"
            "static std::atomic<uint32_t> gDeviceLocks{0}, gDeviceUnlocks{0};\n"
            "extern \"C\" OSObject *native_legacy_surface_lookup(OSObject *, uint32_t, task_t) { return new WrittenSurface; }\n"
            "extern \"C\" IOReturn native_legacy_surface_device_lock(OSObject *, uint32_t) { ++gDeviceLocks; return kIOReturnSuccess; }\n"
            "extern \"C\" IOReturn native_legacy_surface_device_unlock(OSObject *, uint32_t) { ++gDeviceUnlocks; return kIOReturnSuccess; }\n"
            "extern \"C\" ipc_space_t get_task_ipcspace(task_t) { return reinterpret_cast<ipc_space_t>(0x3); }\n",
            "tests/vthost_host.cpp wired surface hook stubs (f6c11cee, re-anchored)",
        )


# ---- 4. QcomIris#13 (beb985f): retry refused or timed-out firmware initialization ------------------------------
def patch_pr13_core_init_recovery(iris: Path) -> None:
    core = iris / "src/IrisCore.c"
    hfi = iris / "src/IrisHfi.c"
    core_test = iris / "tests/core_host.c"

    replace_once(
        core,
        "    if (!c->ops->wait_init(c->ops->context, QCOM_IRIS_RESPONSE_TIMEOUT_MS)) {\n"
        "        c->state = QcomIrisCoreError;\n"
        "        note(c, \"iris: no answer to the system init\");\n"
        "        return -ETIMEDOUT;\n"
        "    }\n"
        "    return c->state == QcomIrisCoreInit ? 0 : -EIO;\n"
        "firmware:\n",
        "    if (!c->ops->wait_init(c->ops->context, QCOM_IRIS_RESPONSE_TIMEOUT_MS)) {\n"
        "        note(c, \"iris: no answer to the system init\");\n"
        "        ret = -ETIMEDOUT;\n"
        "        /* If a system_error already arrived and scheduled recovery, let it own cleanup;\n"
        "         * otherwise unload firmware and power off now so the core is not wedged in Error. */\n"
        "        if (c->state == QcomIrisCoreError) return ret;\n"
        "        goto firmware;\n"
        "    }\n"
        "    if (c->state != QcomIrisCoreInit) {\n"
        "        ret = -EIO;\n"
        "        if (c->state == QcomIrisCoreError) return ret;\n"
        "        goto firmware;\n"
        "    }\n"
        "    return 0;\n"
        "firmware:\n",
        "IrisCore.c qcom_iris_core_init roll back refused/timed-out init (QcomIris#13)",
    )

    replace_once(
        core,
        "static void system_error(struct qcom_iris_core *c, uint32_t type)\n"
        "{\n"
        "    c->last_error = type;\n"
        "    c->state = QcomIrisCoreError;\n"
        "    note(c, \"iris: system error\");\n"
        "    for (unsigned i = 0; i < QcomIrisMaxSessions; ++i)\n",
        "static void system_error(struct qcom_iris_core *c, uint32_t type)\n"
        "{\n"
        "    if (c->state == QcomIrisCoreError) return;\n"
        "    c->last_error = type;\n"
        "    c->state = QcomIrisCoreError;\n"
        "    note(c, \"iris: system error\");\n"
        "    c->ops->signal_init(c->ops->context);\n"
        "    for (unsigned i = 0; i < QcomIrisMaxSessions; ++i)\n",
        "IrisCore.c system_error idempotent + wake init waiter (QcomIris#13)",
    )

    replace_once(
        core,
        "    /* iris_hfi_gen2_handle_system_init: a failed init leaves the core in error, the waiter is woken either way */\n"
        "    if (e.init_failed) {c->state = QcomIrisCoreError; c->ops->signal_init(c->ops->context);}\n",
        "    /* iris_hfi_gen2_handle_system_init: a failed init rolls back cleanly via qcom_iris_core_init */\n"
        "    if (e.init_failed) {c->state = QcomIrisCoreDeinit; c->ops->signal_init(c->ops->context);}\n",
        "IrisCore.c handle() refused init leaves core Deinit (QcomIris#13)",
    )

    replace_once(
        core,
        "void qcom_iris_core_recover(struct qcom_iris_core *c)\n"
        "{\n"
        "    c->recoveries++;\n",
        "void qcom_iris_core_recover(struct qcom_iris_core *c)\n"
        "{\n"
        "    if (c->state != QcomIrisCoreError) return;\n"
        "    c->recoveries++;\n",
        "IrisCore.c qcom_iris_core_recover ignores stale callback (QcomIris#13)",
    )

    replace_once(
        hfi,
        "static void barrier(void) {__atomic_thread_fence(__ATOMIC_SEQ_CST); __asm__ volatile(\"dsb sy\" ::: \"memory\");}\n",
        "static void barrier(void)\n"
        "{\n"
        "    __atomic_thread_fence(__ATOMIC_SEQ_CST);\n"
        "#if defined(__aarch64__) || defined(__arm__)\n"
        "    __asm__ volatile(\"dsb sy\" ::: \"memory\");\n"
        "#endif\n"
        "}\n",
        "IrisHfi.c barrier() DSB gated to ARM (QcomIris#13)",
    )

    # tests/core_host.c: refusal, timeout, retry, watchdog during init, duplicate watchdog, stale recovery callback.
    replace_once(
        core_test,
        "static enum {Answer, Refuse, Silent} mode;\n",
        "static enum {Answer, Refuse, Silent, WatchdogDuringInit} mode;\n",
        "tests/core_host.c WatchdogDuringInit mode (QcomIris#13)",
    )
    replace_once(
        core_test,
        "                if (mode == Silent) continue;\n"
        "                qcom_iris_hfi_begin(&w, out, sizeof out, 0, 0);\n"
        "                qcom_iris_hfi_add(&w, HFI_CMD_INIT, mode == Answer ? HFI_FW_FLAGS_SUCCESS : 0, HFI_PAYLOAD_NONE, HFI_PORT_NONE, 0, NULL, 0);\n",
        "                if (mode == Silent || mode == WatchdogDuringInit) continue;\n"
        "                qcom_iris_hfi_begin(&w, out, sizeof out, 0, 0);\n"
        "                qcom_iris_hfi_add(&w, HFI_CMD_INIT, mode == Answer ? HFI_FW_FLAGS_SUCCESS : 0, HFI_PAYLOAD_NONE, HFI_PORT_NONE, 0, NULL, 0);\n",
        "tests/core_host.c firmware silent under WatchdogDuringInit (QcomIris#13)",
    )
    replace_once(
        core_test,
        "static int scheduled_suspend = -1, scheduled_recovery = -1;\n"
        "static uint64_t now;\n",
        "static int scheduled_suspend = -1, scheduled_recovery = -1;\n"
        "static unsigned recovery_requests;\n"
        "static uint64_t now;\n",
        "tests/core_host.c recovery_requests counter (QcomIris#13)",
    )
    replace_once(
        core_test,
        "    signalled = false;\n"
        "    interrupt(1u << 2);\n"
        "    return signalled;\n"
        "}\n"
        "static void signal_init(void *c) {(void)c; signalled = true;}\n"
        "static void recovery(void *c, unsigned ms) {(void)c; scheduled_recovery = (int)ms;}\n",
        "    signalled = false;\n"
        "    if (mode == WatchdogDuringInit) {\n"
        "        irq_enabled = false; /* primary watchdog handler disables the line */\n"
        "        interrupt(1u << 3);\n"
        "    } else {\n"
        "        interrupt(1u << 2);\n"
        "    }\n"
        "    return signalled;\n"
        "}\n"
        "static void signal_init(void *c) {(void)c; signalled = true;}\n"
        "static void recovery(void *c, unsigned ms) {(void)c; ++recovery_requests; scheduled_recovery = (int)ms;}\n",
        "tests/core_host.c wait_init watchdog-during-init + recovery counter (QcomIris#13)",
    )
    replace_once(
        core_test,
        "    mode = Refuse;\n"
        "    assert(qcom_iris_core_init(&core) == -EIO && core.state == QcomIrisCoreError);\n"
        "    assert(qcom_iris_core_init(&core) == -EINVAL);\n"
        "    qcom_iris_core_deinit(&core);\n"
        "    mode = Silent;\n"
        "    assert(qcom_iris_core_init(&core) == -ETIMEDOUT && core.state == QcomIrisCoreError);\n"
        "    qcom_iris_core_deinit(&core);\n",
        "    mode = Refuse;\n"
        "    assert(qcom_iris_core_init(&core) == -EIO);\n"
        "    assert(core.state == QcomIrisCoreDeinit && !core.powered && !irq_enabled);\n"
        "    mode = Answer;\n"
        "    assert(!qcom_iris_core_init(&core) && core.powered && irq_enabled);\n"
        "    qcom_iris_core_deinit(&core);\n"
        "    mode = Silent;\n"
        "    assert(qcom_iris_core_init(&core) == -ETIMEDOUT);\n"
        "    assert(core.state == QcomIrisCoreDeinit && !core.powered && !irq_enabled);\n"
        "    mode = Answer;\n"
        "    assert(!qcom_iris_core_init(&core) && core.powered && irq_enabled);\n"
        "    const unsigned recovered = core.recoveries;\n"
        "    qcom_iris_core_recover(&core); /* stale scheduled recovery must not reset a healthy core */\n"
        "    assert(core.recoveries == recovered && core.state == QcomIrisCoreInit);\n"
        "    qcom_iris_core_deinit(&core);\n"
        "    mode = WatchdogDuringInit;\n"
        "    const unsigned recovery_before = recovery_requests;\n"
        "    assert(qcom_iris_core_init(&core) == -EIO && core.state == QcomIrisCoreError);\n"
        "    assert(core.powered && !irq_enabled && recovery_requests == recovery_before + 1);\n"
        "    assert(!interrupt(1u << 3) && recovery_requests == recovery_before + 1);\n"
        "    mode = Answer;\n"
        "    qcom_iris_core_recover(&core);\n"
        "    assert(core.state == QcomIrisCoreInit && core.powered && irq_enabled);\n"
        "    qcom_iris_core_deinit(&core);\n",
        "tests/core_host.c refusal/timeout/retry/watchdog/duplicate/stale assertions (QcomIris#13)",
    )


# ---- 5. sheng glue: waitInit clears the init flag before waiting (required by #13) ------------------------------
def patch_sheng_init_wait_glue(device: Path) -> None:
    probe = device / "package/VideoProbe.cpp"
    if not probe.is_file():
        raise SystemExit(f"ERROR: missing UniXNU-sheng glue {probe}")
    replace_once(
        probe,
        "    while (!v.initSignalled && mach_absolute_time() < deadline) IOLockSleepDeadline(v.lock, &v.initSignalled, deadline, THREAD_UNINT);\n"
        "    const bool signalled = v.initSignalled;\n"
        "    v.initSignalled = false;\n"
        "    return signalled;\n"
        "}\n",
        "    // Cleared before the wait, not after: a signal that came while nothing waited (a system error's, QcomIris#13) must not be\n"
        "    // taken for the next init's answer. Nothing is lost by it: the lock is held from the INIT command's write until the sleep\n"
        "    // below, so the interrupt thread's signal can only arrive once this waits.\n"
        "    v.initSignalled = false;\n"
        "    while (!v.initSignalled && mach_absolute_time() < deadline) IOLockSleepDeadline(v.lock, &v.initSignalled, deadline, THREAD_UNINT);\n"
        "    return v.initSignalled;\n"
        "}\n",
        "package/VideoProbe.cpp waitInit clears initSignalled before waiting (sheng glue for QcomIris#13)",
    )


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    group = ap.add_mutually_exclusive_group(required=True)
    group.add_argument("--device", type=Path, help="Path to UniXNU-sheng checkout (patches <device>/drivers/QcomIris and the glue)")
    group.add_argument("--iris", type=Path, help="Direct path to UniXNU/QcomIris checkout (the sheng glue is not patched)")
    ap.add_argument("--skip-glue", action="store_true", help="With --device: do not patch package/VideoProbe.cpp")
    args = ap.parse_args()

    iris = args.iris if args.iris is not None else (args.device / "drivers/QcomIris")
    verify_plan_a(iris)
    patch_3769fa53_refuse_undecodable(iris)
    patch_4fb6f545_mid_stream_source_change(iris)
    patch_f6c11cee_surface_seed(iris)
    patch_pr13_core_init_recovery(iris)
    if args.device is not None and not args.skip_glue:
        patch_sheng_init_wait_glue(args.device)
    else:
        print("[SKIP] sheng glue package/VideoProbe.cpp (no --device, or --skip-glue)")
    print(f"[VERIFIED] QcomIris decoder/VPU v2 patches (3769fa53, 4fb6f545, f6c11cee, #13) applied cleanly to {iris}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
