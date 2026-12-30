#!/usr/bin/env python3
"""Apply minimal, strictly-verified dual-boot patches to UniXNU-sheng, ShengUfs, and UniXNU.

Target device layout (Xiaomi Pad 6S Pro 16 GiB + 1 TB, 4096-byte UFS LUN 0 sectors):
  - sda29: userdata  (HyperOS 3, untouched by macOS)
  - sda30: esp       (1 GiB FAT32, UEFI boot menu + macOS payloads)
  - sda31: macos     (256 GiB = 67,108,864 4K LBAs: first=182248192, last=249357055)
  - data_gib: 230 GiB persistent APFS Data volume inside `macos`
"""
from __future__ import annotations

import argparse
from pathlib import Path
import sys

MACOS_PARTITION_NAME = "macos"
MACOS_FIRST_LBA = 182248192
MACOS_LAST_LBA = 249357055
MACOS_DATA_GIB = 230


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


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--unixnu", type=Path, required=True)
    ap.add_argument("--device", type=Path, required=True)
    args = ap.parse_args()

    # 1. Redirect ShengUfs GPT lookup from "userdata" to "macos"
    root_layout_h = args.device / "drivers/ShengUfs/RootLayout.h"
    replace_once(
        root_layout_h,
        '  static const char wanted[] = "userdata";',
        f'  static const char wanted[] = "{MACOS_PARTITION_NAME}";',
        'ShengUfs RootLayout.h target partition -> "macos"',
    )

    root_layout_test = args.device / "drivers/ShengUfs/tests/RootLayout.cpp"
    if root_layout_test.is_file():
        replace_once(
            root_layout_test,
            '  for(unsigned i=0;i<8;++i)entries[56+2*i]="userdata"[i];',
            f'  for(unsigned i=0;i<{len(MACOS_PARTITION_NAME)};++i)entries[56+2*i]="{MACOS_PARTITION_NAME}"[i];',
            'ShengUfs RootLayout.cpp unit test -> "macos"',
        )

    # 2. Update board.toml [userdata] geometry to 256 GiB `macos` partition & data_gib = 230
    board_toml = args.device / "board.toml"
    replace_once(
        board_toml,
        '["userdata"]\n"first_lba" = 3094592\n"last_lba" = 64007162\n"lba_bytes" = 4096',
        f'["userdata"]\n"first_lba" = {MACOS_FIRST_LBA}\n"last_lba" = {MACOS_LAST_LBA}\n"lba_bytes" = 4096',
        f"board.toml [userdata] LBA span -> {MACOS_FIRST_LBA}..{MACOS_LAST_LBA} (256 GiB)",
    )
    replace_once(
        board_toml,
        '"data_gib" = 210',
        f'"data_gib" = {MACOS_DATA_GIB}',
        f"board.toml macos data_gib -> {MACOS_DATA_GIB} GiB",
    )

    # 2b. Apply upstream PR #211 -Os + -ffile-prefix-map so long CI workspace paths don't bloat __TEXT,__cstring past __PRELINK_TEXT (0x1db750)
    macos_defconfig = args.device / "configs/sheng_macos_defconfig"
    ws_root = args.unixnu.resolve().parent
    tree_root = args.unixnu.resolve() / "out/sheng/macos-27.3-26C5035r/sheng_macos/tree"
    prefix_flags = f"-ffile-prefix-map={tree_root}=/t -ffile-prefix-map={ws_root}=/w"
    replace_once(
        macos_defconfig,
        "CONFIG_XNU_ARM64_16K_PAGES=y\n",
        "CONFIG_XNU_ARM64_16K_PAGES=y\n"
        f'CONFIG_XNU_EXTRA_CFLAGS="-Os {prefix_flags} -Wno-reserved-identifier -Wno-pre-c11-compat -Wno-missing-designated-field-initializers -Wno-suggest-override -Wno-unnecessary-virtual-specifier -Wno-suggest-destructor-override -Wno-ms-bitfield-padding"\n',
        "sheng_macos_defconfig add -Os + -ffile-prefix-map for 16K __PRELINK_TEXT headroom",
    )

    gop_script = args.device / "scripts/build-gop-legacy-display-27.py"
    gop_text = gop_script.read_text(encoding="utf-8")
    os_count = gop_text.count("'-Os'")
    if os_count >= 3:
        gop_script.write_text(gop_text.replace("'-Os'", "'-Oz'"), encoding="utf-8", newline="\n")
        print(f"[OK]   {gop_script}: switched {os_count} '-Os' flags -> '-Oz' for __PRELINK_TEXT headroom")
    else:
        print(f"[SKIP] {gop_script}: found {os_count} '-Os' flags")

    iris_script = args.device / "scripts/build-qcom-iris.py"
    if iris_script.is_file():
        replace_once(
            iris_script,
            "cmd += ['-Os', '-Wall',",
            "cmd += ['-Oz', '-Wall',",
            "build-qcom-iris.py switch '-Os' -> '-Oz' for __PRELINK_TEXT headroom",
        )

    # 3. Update userdata.py flash_command label so generated JSON points to `macos`, never `userdata`
    userdata_py = args.unixnu / "scripts/unixnu/userdata.py"
    replace_once(
        userdata_py,
        "'flash_command': f'fastboot flash userdata {image}'",
        f"'flash_command': f'fastboot flash {MACOS_PARTITION_NAME} {{image}}'",
        f"userdata.py flash_command -> {MACOS_PARTITION_NAME}",
    )

    # 4. Patch Nanosic WN8030 + QTEE devauth for 0x2010 online-key (0x40000002) auth via FS Listener 0x0A
    patch_online_keyboard_auth(args.device)

    # 5. Keep the registry blob out of __PRELINK_TEXT to preserve headroom on 16K kernels.
    # Upstream UniXNU-sheng v1.0.0 (PR #252) already places kShengSensorRegBlob in __DATA,__firmware
    # on macOS via SHENG_SNS_DC; only apply the fallback patch on older checkouts.
    sensors_reg_h = args.device / "package/ShengSensorsRegistryData.h"
    if sensors_reg_h.is_file():
        reg_text = sensors_reg_h.read_text(encoding="utf-8")
        if "SHENG_SNS_DC" in reg_text:
            print(f"[SKIP] {sensors_reg_h}: upstream SHENG_SNS_DC section placement already present")
        else:
            replace_once(
                sensors_reg_h,
                "static const uint8_t kShengSensorRegBlob[107300] = {\n",
                "#ifdef KERNEL\n__attribute__((section(\"__DATA_CONST,__const\")))\n#endif\n"
                "static const uint8_t kShengSensorRegBlob[107300] = {\n",
                "ShengSensorsRegistryData.h move 107 KiB kShengSensorRegBlob to __DATA_CONST for __PRELINK_TEXT headroom",
            )

    # 6. Private dual-boot cosmetic patch: suppress ONLY the 2 bottom-right 24x24 blue/magenta
    # XNU entry-probe squares while keeping panic_screen and _panic_trap_to_debugger 100% intact.
    patch_suppress_entry_probe_squares(args.unixnu)

    # Sanity verification of capacity math
    cap_bytes = (MACOS_LAST_LBA - MACOS_FIRST_LBA + 1) * 4096
    expected_bytes = 256 * 1024**3
    if cap_bytes != expected_bytes:
        raise SystemExit(f"ERROR: Partition size {cap_bytes} != {expected_bytes}")
    print(f"[VERIFIED] Target partition='{MACOS_PARTITION_NAME}', size={cap_bytes // (1024**3)} GiB, data_gib={MACOS_DATA_GIB} GiB")
    return 0


def patch_suppress_entry_probe_squares(unixnu: Path) -> None:
    """Suppress stage 1 blue & stage 2 magenta 24x24 entry-probe squares without harming panic_screen."""
    probe_py = unixnu / "scripts/patch-xnu-entry-probe.py"
    replace_once(
        probe_py,
        "    # (site, cave stage, symbols the cave is linked with)\n"
        "    sites = [(ENTRY_VA, 1, {'target': START_FIRST_CPU}),\n"
        "             (MMU_ENABLE_VA, 2, {'target': MMU_ENABLE_VA + 4})]\n",
        "    # (site, cave stage, symbols the cave is linked with)\n"
        "    # Suppress visual stage 1 blue & stage 2 magenta 24x24 entry-probe squares while keeping panic_screen intact.\n"
        "    sites = []\n",
        "patch-xnu-entry-probe.py suppress stage 1 blue & stage 2 magenta entry-probe squares",
    )
    replace_once(
        probe_py,
        "        PANIC_CAVE = max(CAVES[stage] for _, stage, _ in sites) + CAVE_SIZE\n",
        "        PANIC_CAVE = (max(CAVES[stage] for _, stage, _ in sites) + CAVE_SIZE) if sites else CAVES[1]\n",
        "patch-xnu-entry-probe.py place PANIC_CAVE at CAVES[1] when sites is empty",
    )
    replace_once(
        probe_py,
        "    print(f'patched {args.kernel.name}: stage 1 blue bar, stage 2 magenta bar, {description}')\n",
        "    print(f'patched {args.kernel.name}: no entry probe squares, {description}')\n",
        "patch-xnu-entry-probe.py log suppression of entry probe squares",
    )


def patch_online_keyboard_auth(device: Path) -> None:
    """Enable QTEE devauth 0x2010 online-key (40000002) auth using QTEE FS Listener 0x0A."""
    # 4a. package/Wn8030.h
    wn8030_h = device / "package/Wn8030.h"
    replace_once(
        wn8030_h,
        "    const uint8_t *uid;         /* AuthInit: the cover's 16-byte uid (inside the frame) */\n",
        "    const uint8_t *uid;         /* AuthInit: the cover's 16-byte uid (inside the frame) */\n"
        "    const uint8_t *keymeta2;    /* AuthInit: the cover's 4-byte online key slot (inside the frame, or NULL) */\n",
        "Wn8030.h add keymeta2 to Wn8030Frame",
    )
    replace_once(
        wn8030_h,
        "uint32_t wn8030_auth_s3t1(uint8_t out[1 + WN8030_COMMAND_BYTES]);\n",
        "uint32_t wn8030_auth_s3t1(uint8_t out[1 + WN8030_COMMAND_BYTES]);\n"
        "uint32_t wn8030_auth_s3t1_key(uint8_t out[1 + WN8030_COMMAND_BYTES], const uint8_t keymeta[4]);\n",
        "Wn8030.h declare wn8030_auth_s3t1_key",
    )
    replace_once(
        wn8030_h,
        "    uint8_t uid[WN8030_AUTH_BYTES], challenge[WN8030_AUTH_BYTES], token[WN8030_AUTH_BYTES];\n",
        "    uint8_t uid[WN8030_AUTH_BYTES], challenge[WN8030_AUTH_BYTES], token[WN8030_AUTH_BYTES];\n"
        "    uint8_t keymeta[4], online;\n",
        "Wn8030.h add keymeta/online to wn8030_auth",
    )

    # 4b. package/Wn8030.c
    wn8030_c = device / "package/Wn8030.c"
    replace_once(
        wn8030_c,
        "uint32_t wn8030_auth_s3t1(uint8_t out[1 + WN8030_COMMAND_BYTES])\n"
        "{\n"
        "    /* The key slot, then the host's fixed challenge. */\n"
        "    static const uint8_t payload[4 + WN8030_AUTH_BYTES] = {0, 0, 0, 2, 0x80, 0x3d, 0x84, 0x36, 0x29, 0x82, 0xde, 0x6a, 0x0e, 0x68, 0x1d, 0x3d, 0x6b, 0x32, 0xa5, 0xa6};\n"
        "    return pack_command(out, 0x4f, WN8030_AUTH_S3T1, payload, sizeof payload);\n"
        "}\n",
        "uint32_t wn8030_auth_s3t1_key(uint8_t out[1 + WN8030_COMMAND_BYTES], const uint8_t keymeta[4])\n"
        "{\n"
        "    /* The key slot, then the host's fixed challenge. */\n"
        "    static const uint8_t challenge[WN8030_AUTH_BYTES] = {0x80, 0x3d, 0x84, 0x36, 0x29, 0x82, 0xde, 0x6a, 0x0e, 0x68, 0x1d, 0x3d, 0x6b, 0x32, 0xa5, 0xa6};\n"
        "    uint8_t payload[4 + WN8030_AUTH_BYTES];\n"
        "    for (uint32_t i = 0; i < 4u; ++i) payload[i] = keymeta ? keymeta[i] : (uint8_t)(i == 3u ? 2u : 0u);\n"
        "    for (uint32_t i = 0; i < WN8030_AUTH_BYTES; ++i) payload[4u + i] = challenge[i];\n"
        "    return pack_command(out, 0x4f, WN8030_AUTH_S3T1, payload, sizeof payload);\n"
        "}\n"
        "\n"
        "uint32_t wn8030_auth_s3t1(uint8_t out[1 + WN8030_COMMAND_BYTES])\n"
        "{\n"
        "    static const uint8_t offline[4] = {0, 0, 0, 2};\n"
        "    return wn8030_auth_s3t1_key(out, offline);\n"
        "}\n",
        "Wn8030.c implement wn8030_auth_s3t1_key",
    )
    replace_once(
        wn8030_c,
        "    case Wn8030AuthInit:\n"
        "        if (a->stage != Wn8030AuthSentInit || !f->uid) return Wn8030AuthNothing;\n"
        "        copy16(a->uid, f->uid);\n"
        "        auth_stage(a, Wn8030AuthSentChallenge, now_ms);\n"
        "        return Wn8030AuthSendS3t1;\n",
        "    case Wn8030AuthInit:\n"
        "        if (a->stage != Wn8030AuthSentInit || !f->uid) return Wn8030AuthNothing;\n"
        "        copy16(a->uid, f->uid);\n"
        "        a->keymeta[0] = 0; a->keymeta[1] = 0; a->keymeta[2] = 0; a->keymeta[3] = 2;\n"
        "        a->online = 0;\n"
        "        if (f->keymeta2 && (f->keymeta2[0] & 0x40u)) {\n"
        "            for (uint32_t i = 0; i < 4u; ++i) a->keymeta[i] = f->keymeta2[i];\n"
        "            a->online = 1;\n"
        "        }\n"
        "        auth_stage(a, Wn8030AuthSentChallenge, now_ms);\n"
        "        return Wn8030AuthSendS3t1;\n",
        "Wn8030.c capture online keymeta2 on AuthInit",
    )
    replace_once(
        wn8030_c,
        "    case 0x31: out->uid = frame + 11; return out->kind = Wn8030AuthInit;\n",
        "    case 0x31: out->uid = frame + 11; out->keymeta2 = (frame[8] >= 0x1au) ? (frame + 31) : 0; return out->kind = Wn8030AuthInit;\n",
        "Wn8030.c parse keymeta2 in 0x31 frame",
    )

    # 4c. package/ShengDevauth.h
    devauth_h = device / "package/ShengDevauth.h"
    replace_once(
        devauth_h,
        "#define SHENG_DEVAUTH_OFFLINE_TOKEN 0x2020u\n",
        "#define SHENG_DEVAUTH_OFFLINE_TOKEN 0x2020u\n"
        "#define SHENG_DEVAUTH_ONLINE_TOKEN 0x2010u\n"
        "#define SHENG_FS_LISTENER 0x0au\n"
        "#define SHENG_FS_BUF_LEN 0x6000u\n"
        "#define SHENG_DEVAUTH_FS_CBO 0x80000201u\n"
        "#define SHENG_DEVAUTH_FS_MEM 0x80000202u\n"
        "#define SHENG_DEVAUTH_FS_MAP 0x80000203u\n"
        "#define SHENG_DEVAUTH_FS_MAP_END 0x80000300u\n",
        "ShengDevauth.h add online token and FS listener constants",
    )
    replace_once(
        devauth_h,
        "    uint8_t probe_tried; int32_t probe_result; int probe_scm;   /* the probe registration: tried, QTEE's result, qtee_invoke's error */\n"
        "};\n",
        "    uint8_t probe_tried; int32_t probe_result; int probe_scm;   /* the probe registration: tried, QTEE's result, qtee_invoke's error */\n"
        "    uint8_t *fs; uint32_t fs_size; uint64_t fs_pa;              /* optional FS listener (0x0A) shared memory (>= SHENG_FS_BUF_LEN) */\n"
        "    uint32_t next_fs_map;\n"
        "    uint8_t fs_registered;\n"
        "    int32_t fs_reg_result; int fs_reg_scm;\n"
        "    uint32_t fs_calls, fs_reads, fs_writes, fs_last_cmd;\n"
        "};\n",
        "ShengDevauth.h add FS listener fields to sheng_devauth",
    )
    replace_once(
        devauth_h,
        "void sheng_devauth_request(const uint8_t uid[16], const uint8_t challenge[16], uint8_t req[128]);\n",
        "void sheng_devauth_request(const uint8_t uid[16], const uint8_t challenge[16], uint8_t req[128]);\n"
        "void sheng_devauth_set_online_key(const uint8_t *sfs, uint32_t len);\n"
        "uint32_t sheng_devauth_online_key_len(void);\n"
        "void sheng_devauth_request_ex(const uint8_t uid[16], const uint8_t challenge[16], uint8_t online, uint8_t req[128]);\n"
        "int sheng_devauth_token_ex(struct sheng_devauth *d, const uint8_t uid[16], const uint8_t challenge[16], uint8_t online, uint8_t token[16]);\n",
        "ShengDevauth.h declare online key and token_ex APIs",
    )

    # 4d. package/ShengDevauth.c
    devauth_c = device / "package/ShengDevauth.c"
    replace_once(
        devauth_c,
        "static int is_listener_memory(const struct sheng_devauth *d, uint32_t id)\n"
        "{\n"
        "    return id == SHENG_DEVAUTH_RPMB_MEM || id == SHENG_DEVAUTH_PROBE_MEM || (id >= SHENG_DEVAUTH_RPMB_MAP && id < d->next_map);\n"
        "}\n",
        "#define FS_SLOTS 4u\n"
        "#define FS_SLOT_CAP 2048u\n"
        "#define FS_MAX_IO 0x4e20u\n"
        "struct devauth_fs_slot {\n"
        "    uint8_t data[FS_SLOT_CAP];\n"
        "    uint32_t len, pos;\n"
        "    uint8_t exists;\n"
        "};\n"
        "static struct devauth_fs_slot fs_slots[FS_SLOTS];\n"
        "\n"
        "void sheng_devauth_set_online_key(const uint8_t *sfs, uint32_t len)\n"
        "{\n"
        "    memset(fs_slots, 0, sizeof fs_slots);\n"
        "    if (!sfs || !len || len > FS_SLOT_CAP) return;\n"
        "    memcpy(fs_slots[0].data, sfs, len);\n"
        "    fs_slots[0].len = len;\n"
        "    fs_slots[0].exists = 1;\n"
        "}\n"
        "\n"
        "uint32_t sheng_devauth_online_key_len(void)\n"
        "{\n"
        "    return fs_slots[0].exists ? fs_slots[0].len : 0u;\n"
        "}\n"
        "\n"
        "static int is_listener_memory(const struct sheng_devauth *d, uint32_t id)\n"
        "{\n"
        "    return id == SHENG_DEVAUTH_RPMB_MEM || id == SHENG_DEVAUTH_PROBE_MEM || (id >= SHENG_DEVAUTH_RPMB_MAP && id < d->next_map);\n"
        "}\n"
        "\n"
        "static int is_fs_memory(const struct sheng_devauth *d, uint32_t id)\n"
        "{\n"
        "    return d->fs && (id == SHENG_DEVAUTH_FS_MEM || (id >= SHENG_DEVAUTH_FS_MAP && id < d->next_fs_map));\n"
        "}\n",
        "ShengDevauth.c add RAMFS slots and is_fs_memory",
    )
    replace_once(
        devauth_c,
        "    case PrimordialMapRegion: {\n"
        "        /* Only the listener memory maps. As Linux: the mapping info fills the first 20 bytes and the OB keeps the size QTEE gave; the\n"
        "         * mapping object is the same memory under a fresh id (ENOSPC, which QTEE sees as BUSY, once the ids run out). */\n"
        "        if (cb->n != 3 || a[0].type != QteeOB || a[0].size < MAPPING_INFO || a[1].type != QteeIO ||\n"
        "            !is_listener_memory(d, a[1].object) || a[2].type != QteeOO) return -22;\n"
        "        if (d->next_map >= SHENG_DEVAUTH_MAP_END) {++d->map_refusals; return -28;}\n"
        "        uint8_t *info = a[0].buf;\n"
        "        put_le(info, d->rpmb_pa, 8);\n"
        "        put_le(info + 8, d->rpmb_size, 8);\n"
        "        put_le(info + 16, PERM_RW, 4);\n"
        "        a[2].object = d->next_map++;\n"
        "        return 0;\n"
        "    }\n",
        "    case PrimordialMapRegion: {\n"
        "        /* Only the listener memory maps. As Linux: the mapping info fills the first 20 bytes and the OB keeps the size QTEE gave; the\n"
        "         * mapping object is the same memory under a fresh id (ENOSPC, which QTEE sees as BUSY, once the ids run out). */\n"
        "        if (cb->n != 3 || a[0].type != QteeOB || a[0].size < MAPPING_INFO || a[1].type != QteeIO || a[2].type != QteeOO) return -22;\n"
        "        uint8_t *info = a[0].buf;\n"
        "        if (is_listener_memory(d, a[1].object)) {\n"
        "            if (d->next_map >= SHENG_DEVAUTH_MAP_END) {++d->map_refusals; return -28;}\n"
        "            put_le(info, d->rpmb_pa, 8);\n"
        "            put_le(info + 8, d->rpmb_size, 8);\n"
        "            put_le(info + 16, PERM_RW, 4);\n"
        "            a[2].object = d->next_map++;\n"
        "            return 0;\n"
        "        }\n"
        "        if (is_fs_memory(d, a[1].object)) {\n"
        "            if (d->next_fs_map >= SHENG_DEVAUTH_FS_MAP_END) {++d->map_refusals; return -28;}\n"
        "            put_le(info, d->fs_pa, 8);\n"
        "            put_le(info + 8, d->fs_size, 8);\n"
        "            put_le(info + 16, PERM_RW, 4);\n"
        "            a[2].object = d->next_fs_map++;\n"
        "            return 0;\n"
        "        }\n"
        "        return -22;\n"
        "    }\n",
        "ShengDevauth.c map FS listener memory in primordial",
    )
    replace_once(
        devauth_c,
        "static int32_t devauth_dispatch(void *ctx, struct qtee_callback *cb)\n"
        "{\n"
        "    struct sheng_devauth *d = ctx;\n"
        "    switch (cb->cxt) {\n"
        "    case SHENG_DEVAUTH_PRIMORDIAL: return primordial(d, cb);\n"
        "    case SHENG_DEVAUTH_RPMB_CBO: return listener(d, cb);\n"
        "    case SHENG_DEVAUTH_PROBE_CBO: return cb->op == ListenerWait ? 0 : -22;   /* waits as the listener does, serves nothing */\n",
        "static int fs_path_has(const uint8_t *p, uint32_t max_len, const char *needle)\n"
        "{\n"
        "    size_t nlen = strlen(needle);\n"
        "    uint32_t plen = 0;\n"
        "    while (plen < max_len && p[plen] != 0) ++plen;\n"
        "    if (nlen == 0 || nlen > plen) return 0;\n"
        "    for (uint32_t i = 0; i + nlen <= plen; ++i) {\n"
        "        if (memcmp(p + i, needle, nlen) == 0) return 1;\n"
        "    }\n"
        "    return 0;\n"
        "}\n"
        "\n"
        "static int fs_slot_for_path(const uint8_t *path)\n"
        "{\n"
        "    if (fs_path_has(path, 256u, \"6f6e6c696e65446572697665645f6b6579\")) return 0;\n"
        "    if (fs_path_has(path, 256u, \"626c61636b\")) return 2;\n"
        "    if (fs_path_has(path, 256u, \"7569645f6c697374\")) return 1;\n"
        "    return 3;\n"
        "}\n"
        "\n"
        "static void fs_fill_stat(uint8_t *b, uint32_t cmd, const struct devauth_fs_slot *s)\n"
        "{\n"
        "    memset(b, 0, 0x68u);\n"
        "    put_le(b, cmd, 4);\n"
        "    if (!s || !s->exists) {\n"
        "        put_le(b + 0x64u, (uint32_t)-1, 4);\n"
        "        return;\n"
        "    }\n"
        "    put_le(b + 0x14u, 0x8180u, 4);\n"
        "    put_le(b + 0x30u, s->len, 8);\n"
        "    put_le(b + 0x38u, 4096u, 4);\n"
        "    put_le(b + 0x64u, 0u, 4);\n"
        "}\n"
        "\n"
        "static int fs_dispatch(struct sheng_devauth *d)\n"
        "{\n"
        "    uint8_t *b = d->fs;\n"
        "    if (!b || d->fs_size < SHENG_FS_BUF_LEN) return -22;\n"
        "    uint32_t cmd = le32(b);\n"
        "    ++d->fs_calls;\n"
        "    d->fs_last_cmd = cmd;\n"
        "    switch (cmd) {\n"
        "    case 0x202u: {\n"
        "        int idx = fs_slot_for_path(b + 4);\n"
        "        uint32_t flags = le32(b + 0x104u);\n"
        "        struct devauth_fs_slot *s = &fs_slots[idx];\n"
        "        int32_t fd = -1;\n"
        "        if (!s->exists) {\n"
        "            if (flags & 0x40u) {s->exists = 1; s->len = 0; s->pos = 0; fd = idx + 1;}\n"
        "        } else {\n"
        "            s->pos = 0;\n"
        "            if ((flags & 0x200u) && ((flags & 3u) != 0u)) s->len = 0;\n"
        "            fd = idx + 1;\n"
        "        }\n"
        "        put_le(b, cmd, 4);\n"
        "        put_le(b + 4, (uint32_t)fd, 4);\n"
        "        return 0;\n"
        "    }\n"
        "    case 0x207u: {\n"
        "        int32_t fd = (int32_t)le32(b + 4);\n"
        "        uint32_t cnt = le32(b + 8);\n"
        "        int32_t ret = -1;\n"
        "        if (fd >= 1 && (uint32_t)fd <= FS_SLOTS) {\n"
        "            struct devauth_fs_slot *s = &fs_slots[fd - 1];\n"
        "            if (s->exists) {\n"
        "                uint32_t avail = s->pos < s->len ? s->len - s->pos : 0u;\n"
        "                uint32_t n = cnt < avail ? cnt : avail;\n"
        "                if (n > FS_MAX_IO) n = FS_MAX_IO;\n"
        "                if (n) memcpy(b + 4, s->data + s->pos, n);\n"
        "                s->pos += n;\n"
        "                ret = (int32_t)n;\n"
        "                ++d->fs_reads;\n"
        "            }\n"
        "        }\n"
        "        put_le(b, cmd, 4);\n"
        "        put_le(b + 0x4e24u, (uint32_t)ret, 4);\n"
        "        return 0;\n"
        "    }\n"
        "    case 0x208u: {\n"
        "        int32_t fd = (int32_t)le32(b + 4);\n"
        "        uint32_t cnt = le32(b + 0x4e28u);\n"
        "        int32_t ret = -1;\n"
        "        if (fd >= 1 && (uint32_t)fd <= FS_SLOTS && cnt <= FS_MAX_IO) {\n"
        "            struct devauth_fs_slot *s = &fs_slots[fd - 1];\n"
        "            if (s->exists && s->pos <= FS_SLOT_CAP && cnt <= FS_SLOT_CAP - s->pos) {\n"
        "                if (cnt) memcpy(s->data + s->pos, b + 8, cnt);\n"
        "                s->pos += cnt;\n"
        "                if (s->pos > s->len) s->len = s->pos;\n"
        "                ret = (int32_t)cnt;\n"
        "                ++d->fs_writes;\n"
        "            }\n"
        "        }\n"
        "        put_le(b, cmd, 4);\n"
        "        put_le(b + 4, (uint32_t)ret, 4);\n"
        "        return 0;\n"
        "    }\n"
        "    case 0x20au: {\n"
        "        int32_t fd = (int32_t)le32(b + 4);\n"
        "        int32_t off = (int32_t)le32(b + 8);\n"
        "        uint32_t whence = le32(b + 12);\n"
        "        int32_t ret = -1;\n"
        "        if (fd >= 1 && (uint32_t)fd <= FS_SLOTS && fs_slots[fd - 1].exists) {\n"
        "            struct devauth_fs_slot *s = &fs_slots[fd - 1];\n"
        "            int64_t base = whence == 0u ? 0 : whence == 1u ? (int64_t)s->pos : whence == 2u ? (int64_t)s->len : -1;\n"
        "            if (base >= 0 && base + off >= 0 && base + off <= (int64_t)FS_SLOT_CAP) {\n"
        "                s->pos = (uint32_t)(base + off);\n"
        "                ret = (int32_t)s->pos;\n"
        "            }\n"
        "        }\n"
        "        put_le(b, cmd, 4);\n"
        "        put_le(b + 4, (uint32_t)ret, 4);\n"
        "        return 0;\n"
        "    }\n"
        "    case 0x20cu: {\n"
        "        int idx = fs_slot_for_path(b + 4);\n"
        "        fs_slots[idx].exists = 0; fs_slots[idx].len = 0; fs_slots[idx].pos = 0;\n"
        "        put_le(b, cmd, 4);\n"
        "        put_le(b + 4, 0u, 4);\n"
        "        return 0;\n"
        "    }\n"
        "    case 0x20eu: {\n"
        "        int32_t fd = (int32_t)le32(b + 4);\n"
        "        const struct devauth_fs_slot *s = (fd >= 1 && (uint32_t)fd <= FS_SLOTS) ? &fs_slots[fd - 1] : NULL;\n"
        "        fs_fill_stat(b, cmd, s);\n"
        "        return 0;\n"
        "    }\n"
        "    case 0x20fu: {\n"
        "        int idx = fs_slot_for_path(b + 4);\n"
        "        fs_fill_stat(b, cmd, &fs_slots[idx]);\n"
        "        return 0;\n"
        "    }\n"
        "    default:\n"
        "        put_le(b, cmd, 4);\n"
        "        put_le(b + 4, 0u, 4);\n"
        "        return 0;\n"
        "    }\n"
        "}\n"
        "\n"
        "static int32_t fs_listener(struct sheng_devauth *d, struct qtee_callback *cb)\n"
        "{\n"
        "    struct qtee_arg *a = cb->args;\n"
        "    if (cb->op == ListenerWait) return 0;\n"
        "    if (cb->op != ListenerRequest || cb->n != 6 || a[0].type != QteeOB || a[1].type != QteeOB || a[1].size < 4) return -22;\n"
        "    for (unsigned i = 2; i < 6; ++i)\n"
        "        if (a[i].type != QteeOO) return -22;\n"
        "    if (fs_dispatch(d) != 0) return -22;\n"
        "    a[0].size = 0;\n"
        "    put_le(a[1].buf, 0, 4);\n"
        "    a[1].size = 4;\n"
        "    for (unsigned i = 2; i < 6; ++i) a[i].object = QTEE_OBJ_NULL;\n"
        "    return 0;\n"
        "}\n"
        "\n"
        "static int32_t devauth_dispatch(void *ctx, struct qtee_callback *cb)\n"
        "{\n"
        "    struct sheng_devauth *d = ctx;\n"
        "    switch (cb->cxt) {\n"
        "    case SHENG_DEVAUTH_PRIMORDIAL: return primordial(d, cb);\n"
        "    case SHENG_DEVAUTH_RPMB_CBO: return listener(d, cb);\n"
        "    case SHENG_DEVAUTH_FS_CBO: return fs_listener(d, cb);\n"
        "    case SHENG_DEVAUTH_PROBE_CBO: return cb->op == ListenerWait ? 0 : -22;   /* waits as the listener does, serves nothing */\n",
        "ShengDevauth.c add QTEE FS Listener 0x0A dispatcher",
    )
    replace_once(
        devauth_c,
        "    d->probe_tried = 0, d->probe_result = 0, d->probe_scm = 0;\n"
        "}\n",
        "    d->probe_tried = 0, d->probe_result = 0, d->probe_scm = 0;\n"
        "    d->next_fs_map = SHENG_DEVAUTH_FS_MAP;\n"
        "    d->fs_registered = 0, d->fs_reg_result = 0, d->fs_reg_scm = 0;\n"
        "    d->fs_calls = d->fs_reads = d->fs_writes = d->fs_last_cmd = 0;\n"
        "}\n",
        "ShengDevauth.c init FS listener state",
    )
    replace_once(
        devauth_c,
        "    d->stage = DevauthListener;\n"
        "    return 0;\n"
        "}\n",
        "    if (d->fs && d->fs_size >= SHENG_FS_BUF_LEN && !((d->fs_pa | d->fs_size) & PAGE_MASK)) {\n"
        "        uint8_t fsid[4];\n"
        "        int32_t fsres = 0;\n"
        "        put_le(fsid, SHENG_FS_LISTENER, 4);\n"
        "        struct qtee_arg fsreg[3] = {{QteeIB, fsid, 4, 0}, {QteeIO, NULL, 0, SHENG_DEVAUTH_FS_CBO},\n"
        "                                    {QteeIO, NULL, 0, SHENG_DEVAUTH_FS_MEM}};\n"
        "        d->fs_reg_scm = qtee_invoke(&d->qtee, d->register_obj, RegisterListener, fsreg, 3, &fsres);\n"
        "        d->fs_reg_result = d->fs_reg_scm ? 0 : fsres;\n"
        "        d->fs_registered = (!d->fs_reg_scm && !fsres) ? 1u : 0u;\n"
        "    }\n"
        "    d->stage = DevauthListener;\n"
        "    return 0;\n"
        "}\n",
        "ShengDevauth.c register QTEE FS Listener 0x0A in open",
    )
    replace_once(
        devauth_c,
        "void sheng_devauth_request(const uint8_t uid[16], const uint8_t challenge[16], uint8_t req[128])\n"
        "{\n"
        "    static const char hex[] = \"0123456789ABCDEF\";\n"
        "    if (!uid || !challenge || !req) return;\n"
        "    memset(req, 0, REQ_LEN);\n"
        "    put_le(req, 1, 4);\n"
        "    put_le(req + 4, SHENG_DEVAUTH_OFFLINE_TOKEN, 4);\n"
        "    for (unsigned i = 0; i < 16; ++i) req[12 + 2 * i] = (uint8_t)hex[uid[i] >> 4], req[13 + 2 * i] = (uint8_t)hex[uid[i] & 0xf];\n"
        "    memcpy(req + 44, \"00000002\", 8);   /* key meta */\n"
        "    memcpy(req + 52, challenge, 16);\n"
        "}\n"
        "\n"
        "int sheng_devauth_token(struct sheng_devauth *d, const uint8_t uid[16], const uint8_t challenge[16], uint8_t token[16])\n"
        "{\n"
        "    int32_t result = 0;\n"
        "    uint8_t is64[4];\n"
        "    int err, ok;\n"
        "    if (!d || d->stage != DevauthLoaded || !uid || !challenge || !token) return -22;\n"
        "    sheng_devauth_request(uid, challenge, request);\n",
        "void sheng_devauth_request_ex(const uint8_t uid[16], const uint8_t challenge[16], uint8_t online, uint8_t req[128])\n"
        "{\n"
        "    static const char hex[] = \"0123456789ABCDEF\";\n"
        "    if (!uid || !challenge || !req) return;\n"
        "    memset(req, 0, REQ_LEN);\n"
        "    put_le(req, 1, 4);\n"
        "    put_le(req + 4, online ? SHENG_DEVAUTH_ONLINE_TOKEN : SHENG_DEVAUTH_OFFLINE_TOKEN, 4);\n"
        "    if (online) put_le(req + 8, 56, 4);\n"
        "    for (unsigned i = 0; i < 16; ++i) req[12 + 2 * i] = (uint8_t)hex[uid[i] >> 4], req[13 + 2 * i] = (uint8_t)hex[uid[i] & 0xf];\n"
        "    memcpy(req + 44, online ? \"40000002\" : \"00000002\", 8);   /* key meta */\n"
        "    memcpy(req + 52, challenge, 16);\n"
        "}\n"
        "\n"
        "void sheng_devauth_request(const uint8_t uid[16], const uint8_t challenge[16], uint8_t req[128])\n"
        "{\n"
        "    sheng_devauth_request_ex(uid, challenge, 0, req);\n"
        "}\n"
        "\n"
        "int sheng_devauth_token_ex(struct sheng_devauth *d, const uint8_t uid[16], const uint8_t challenge[16], uint8_t online, uint8_t token[16])\n"
        "{\n"
        "    int32_t result = 0;\n"
        "    uint8_t is64[4];\n"
        "    int err, ok;\n"
        "    if (!d || d->stage != DevauthLoaded || !uid || !challenge || !token) return -22;\n"
        "    const uint8_t use_online = (online && d->fs_registered && sheng_devauth_online_key_len() >= 52u) ? 1u : 0u;\n"
        "    sheng_devauth_request_ex(uid, challenge, use_online, request);\n",
        "ShengDevauth.c add sheng_devauth_request_ex and sheng_devauth_token_ex",
    )
    replace_once(
        devauth_c,
        "    if (d->qtee.in) memset(d->qtee.in, 0, d->qtee.in_size);\n"
        "    return ok ? 0 : -5;\n"
        "}\n",
        "    if (d->qtee.in) memset(d->qtee.in, 0, d->qtee.in_size);\n"
        "    return ok ? 0 : -5;\n"
        "}\n"
        "\n"
        "int sheng_devauth_token(struct sheng_devauth *d, const uint8_t uid[16], const uint8_t challenge[16], uint8_t token[16])\n"
        "{\n"
        "    return sheng_devauth_token_ex(d, uid, challenge, 0, token);\n"
        "}\n",
        "ShengDevauth.c add sheng_devauth_token wrapper",
    )

    # 4e. package/ShengDevauthProbe.cpp
    probe_cpp = device / "package/ShengDevauthProbe.cpp"
    replace_once(
        probe_cpp,
        'const char kDevauthFirmware[] = "/private/var/ngpu/firmware/qcom/sm8550/sheng/devauth.mbn";\n'
        "\n"
        "constexpr uint32_t kInSize = 256 * 1024, kOutSize = 16 * 1024, kRpmbSize = 24 * 1024;\n",
        'const char kDevauthFirmware[] = "/private/var/ngpu/firmware/qcom/sm8550/sheng/devauth.mbn";\n'
        'const char kDevauthOnlineSfs[] = "/private/var/ngpu/firmware/qcom/sm8550/sheng/devauth_40000002.sfs";\n'
        "\n"
        "constexpr uint32_t kInSize = 256 * 1024, kOutSize = 16 * 1024, kRpmbSize = 24 * 1024, kFsSize = 24 * 1024;\n",
        "ShengDevauthProbe.cpp add kDevauthOnlineSfs and kFsSize",
    )
    replace_once(
        probe_cpp,
        "Shm gIn, gOut, gRpmb;\n",
        "Shm gIn, gOut, gRpmb, gFs;\n",
        "ShengDevauthProbe.cpp add gFs Shm",
    )
    replace_once(
        probe_cpp,
        "void cleanAll() {\n"
        "    cleanToPoc(gIn.va, gIn.size);\n"
        "    cleanToPoc(gOut.va, gOut.size);\n"
        "    cleanToPoc(gRpmb.va, gRpmb.size);\n"
        "}\n",
        "void cleanAll() {\n"
        "    cleanToPoc(gIn.va, gIn.size);\n"
        "    cleanToPoc(gOut.va, gOut.size);\n"
        "    cleanToPoc(gRpmb.va, gRpmb.size);\n"
        "    if (gFs.va && gFs.size) cleanToPoc(gFs.va, gFs.size);\n"
        "}\n",
        "ShengDevauthProbe.cpp clean gFs cache in cleanAll",
    )
    replace_once(
        probe_cpp,
        "struct Request {uint32_t gen; uint8_t uid[16], challenge[16]; Done done; void *ctx;};\n",
        "struct Request {uint32_t gen; uint8_t uid[16], challenge[16]; uint8_t online; Done done; void *ctx;};\n",
        "ShengDevauthProbe.cpp add online flag to Request",
    )
    replace_once(
        probe_cpp,
        "    if (!allocate(gIn, kInSize) || !allocate(gOut, kOutSize) || !allocate(gRpmb, kRpmbSize)) {\n"
        "        release(gIn); release(gOut); release(gRpmb);   // no secure world call has seen them\n",
        "    if (!allocate(gIn, kInSize) || !allocate(gOut, kOutSize) || !allocate(gRpmb, kRpmbSize) || !allocate(gFs, kFsSize)) {\n"
        "        release(gIn); release(gOut); release(gRpmb); release(gFs);   // no secure world call has seen them\n",
        "ShengDevauthProbe.cpp allocate gFs in setUpMemory",
    )
    replace_once(
        probe_cpp,
        "    Shm *const all[3] = {&gIn, &gOut, &gRpmb};\n"
        "    for (unsigned i = 0; bridge && i < 3; ++i) {\n",
        "    Shm *const all[4] = {&gIn, &gOut, &gRpmb, &gFs};\n"
        "    for (unsigned i = 0; bridge && i < 4; ++i) {\n",
        "ShengDevauthProbe.cpp SHM-bridge gFs",
    )
    replace_once(
        probe_cpp,
        "    d.rpmb = gRpmb.va, d.rpmb_size = gRpmb.size, d.rpmb_pa = gRpmb.pa;   // the whole page-aligned 24 KiB\n"
        "    d.sleep_ms = sleepMs;\n",
        "    d.rpmb = gRpmb.va, d.rpmb_size = gRpmb.size, d.rpmb_pa = gRpmb.pa;   // the whole page-aligned 24 KiB\n"
        "    d.fs = gFs.va, d.fs_size = gFs.size, d.fs_pa = gFs.pa;\n"
        "    d.sleep_ms = sleepMs;\n",
        "ShengDevauthProbe.cpp wire gFs into sheng_devauth",
    )
    replace_once(
        probe_cpp,
        '    IOLog("sheng devauth: client env and RPMB listener open (callbacks %u, waitq %u)\\n", d.qtee.callbacks, native_devauth_stats[13]);\n',
        '    IOLog("sheng devauth: client env and listeners open (callbacks %u, waitq %u, fs_reg %u res %d scm %d, online_sfs %u)\\n",\n'
        "          d.qtee.callbacks, native_devauth_stats[13], unsigned(d.fs_registered), d.fs_reg_result, d.fs_reg_scm,\n"
        "          sheng_devauth_online_key_len());\n",
        "ShengDevauthProbe.cpp log FS listener registration and online SFS size",
    )
    replace_once(
        probe_cpp,
        "    if (!openSession()) {\n"
        "        sheng_fw_close(file);\n"
        "        return false;\n"
        "    }\n",
        "    {\n"
        "        void *kf = nullptr;\n"
        "        uint64_t ksize = 0;\n"
        "        int krc = sheng_fw_open(kDevauthOnlineSfs, &kf, &ksize);\n"
        "        if (!krc && ksize >= 52 && ksize <= 2048) {\n"
        "            uint8_t *kbuf = static_cast<uint8_t *>(IOMallocData(static_cast<vm_size_t>(ksize)));\n"
        "            if (kbuf) {\n"
        "                krc = sheng_fw_read(kf, 0, kbuf, static_cast<size_t>(ksize));\n"
        "                if (!krc) sheng_devauth_set_online_key(kbuf, static_cast<uint32_t>(ksize));\n"
        "                wipe(kbuf, static_cast<size_t>(ksize));\n"
        "                IOFreeData(kbuf, static_cast<vm_size_t>(ksize));\n"
        "            }\n"
        "        }\n"
        "        if (kf) sheng_fw_close(kf);\n"
        '        IOLog("sheng devauth: online key sfs %u bytes (rc %d)\\n", sheng_devauth_online_key_len(), krc);\n'
        "    }\n"
        "    if (!openSession()) {\n"
        "        sheng_fw_close(file);\n"
        "        return false;\n"
        "    }\n",
        "ShengDevauthProbe.cpp load devauth_40000002.sfs before openSession",
    )
    replace_once(
        probe_cpp,
        "        const int rc = sheng_devauth_token(&gDevauth, r.uid, r.challenge, token);\n",
        "        const int rc = sheng_devauth_token_ex(&gDevauth, r.uid, r.challenge, r.online, token);\n",
        "ShengDevauthProbe.cpp call sheng_devauth_token_ex in serve",
    )
    replace_once(
        probe_cpp,
        '        if (!rc)\n'
        '            IOLog("sheng devauth: token (gen %u, ms %u, callbacks %u, rpmb reads %u writes %u errors %u)\\n", r.gen, ms, d.qtee.callbacks,\n'
        '                  d.rpmb_stats.reads, d.rpmb_stats.writes, d.rpmb_stats.errors);\n'
        '        else if (!fatal)\n'
        '            IOLog("sheng devauth: token refused (gen %u, rc %d, result %d, ms %u, failures %u, rpmb inits %u reads %u writes %u errors %u, "\n'
        '                  "ufs failures %u last %x in %s)\\n", r.gen, rc, d.last_result, ms, d.token_failures, d.rpmb_stats.inits,\n'
        '                  d.rpmb_stats.reads, d.rpmb_stats.writes, d.rpmb_stats.errors, native_devauth_stats[18], native_devauth_stats[16],\n'
        '                  rpmbCallName(native_devauth_stats[17]));\n',
        '        if (!rc)\n'
        '            IOLog("sheng devauth: token (gen %u, online %u, ms %u, callbacks %u, rpmb reads %u writes %u errors %u, fs %u/%u/%u)\\n",\n'
        '                  r.gen, unsigned(r.online), ms, d.qtee.callbacks, d.rpmb_stats.reads, d.rpmb_stats.writes, d.rpmb_stats.errors,\n'
        '                  d.fs_calls, d.fs_reads, d.fs_writes);\n'
        '        else if (!fatal)\n'
        '            IOLog("sheng devauth: token refused (gen %u, online %u, rc %d, result %d, ms %u, failures %u, rpmb inits %u reads %u writes %u errors %u, "\n'
        '                  "fs %u/%u/%u/%x, ufs failures %u last %x in %s)\\n", r.gen, unsigned(r.online), rc, d.last_result, ms, d.token_failures,\n'
        '                  d.rpmb_stats.inits, d.rpmb_stats.reads, d.rpmb_stats.writes, d.rpmb_stats.errors, d.fs_calls, d.fs_reads, d.fs_writes,\n'
        '                  d.fs_last_cmd, native_devauth_stats[18], native_devauth_stats[16], rpmbCallName(native_devauth_stats[17]));\n',
        "ShengDevauthProbe.cpp log online and FS listener stats",
    )
    replace_once(
        probe_cpp,
        'extern "C" bool sheng_devauth_ready(void) {return __atomic_load_n(&gReady, __ATOMIC_ACQUIRE);}\n',
        'extern "C" bool sheng_devauth_ready(void) {return __atomic_load_n(&gReady, __ATOMIC_ACQUIRE);}\n'
        'extern "C" bool sheng_devauth_online_ready(void) {\n'
        '    return __atomic_load_n(&gReady, __ATOMIC_ACQUIRE) && gDevauth.fs_registered && sheng_devauth_online_key_len() >= 52u;\n'
        '}\n',
        "ShengDevauthProbe.cpp export sheng_devauth_online_ready",
    )
    replace_once(
        probe_cpp,
        'extern "C" bool sheng_devauth_submit(uint32_t gen, const uint8_t uid[16], const uint8_t challenge[16],\n'
        '                                     void (*done)(void *ctx, uint32_t gen, int status, const uint8_t token[16]), void *ctx) {\n'
        '    IOSimpleLock *lock = __atomic_load_n(&gLock, __ATOMIC_ACQUIRE);\n'
        '    if (!lock || !uid || !challenge || !done) return false;\n'
        '    IOSimpleLockLock(lock);\n'
        '    const bool taken = __atomic_load_n(&gReady, __ATOMIC_ACQUIRE);\n'
        '    if (taken) {\n'
        '        gSlot.gen = gen, gSlot.done = done, gSlot.ctx = ctx;\n'
        '        memcpy(gSlot.uid, uid, sizeof gSlot.uid);\n'
        '        memcpy(gSlot.challenge, challenge, sizeof gSlot.challenge);\n'
        '        gFull = true;   // replaces a request the thread has not taken yet\n'
        '        native_devauth_stats[14] = native_devauth_stats[14] + 1;\n'
        '    }\n'
        '    IOSimpleLockUnlock(lock);\n'
        '    if (taken) thread_wakeup((event_t)&gFull);\n'
        '    return taken;\n'
        '}\n',
        'extern "C" bool sheng_devauth_submit_ex(uint32_t gen, const uint8_t uid[16], const uint8_t challenge[16], uint8_t online,\n'
        '                                        void (*done)(void *ctx, uint32_t gen, int status, const uint8_t token[16]), void *ctx) {\n'
        '    IOSimpleLock *lock = __atomic_load_n(&gLock, __ATOMIC_ACQUIRE);\n'
        '    if (!lock || !uid || !challenge || !done) return false;\n'
        '    IOSimpleLockLock(lock);\n'
        '    const bool taken = __atomic_load_n(&gReady, __ATOMIC_ACQUIRE);\n'
        '    if (taken) {\n'
        '        gSlot.gen = gen, gSlot.online = online, gSlot.done = done, gSlot.ctx = ctx;\n'
        '        memcpy(gSlot.uid, uid, sizeof gSlot.uid);\n'
        '        memcpy(gSlot.challenge, challenge, sizeof gSlot.challenge);\n'
        '        gFull = true;   // replaces a request the thread has not taken yet\n'
        '        native_devauth_stats[14] = native_devauth_stats[14] + 1;\n'
        '    }\n'
        '    IOSimpleLockUnlock(lock);\n'
        '    if (taken) thread_wakeup((event_t)&gFull);\n'
        '    return taken;\n'
        '}\n'
        '\n'
        'extern "C" bool sheng_devauth_submit(uint32_t gen, const uint8_t uid[16], const uint8_t challenge[16],\n'
        '                                     void (*done)(void *ctx, uint32_t gen, int status, const uint8_t token[16]), void *ctx) {\n'
        '    return sheng_devauth_submit_ex(gen, uid, challenge, 0, done, ctx);\n'
        '}\n',
        "ShengDevauthProbe.cpp export sheng_devauth_submit_ex",
    )

    # 4f. package/KeyboardProbe.cpp
    kb_cpp = device / "package/KeyboardProbe.cpp"
    replace_once(
        kb_cpp,
        'extern "C" bool sheng_devauth_ready(void) __attribute__((weak_import));\n'
        'extern "C" bool sheng_devauth_submit(uint32_t gen, const uint8_t uid[16], const uint8_t challenge[16],\n'
        '                                     void (*done)(void *ctx, uint32_t gen, int status, const uint8_t token[16]), void *ctx)\n'
        '    __attribute__((weak_import));\n',
        'extern "C" bool sheng_devauth_ready(void) __attribute__((weak_import));\n'
        'extern "C" bool sheng_devauth_online_ready(void) __attribute__((weak_import));\n'
        'extern "C" bool sheng_devauth_submit(uint32_t gen, const uint8_t uid[16], const uint8_t challenge[16],\n'
        '                                     void (*done)(void *ctx, uint32_t gen, int status, const uint8_t token[16]), void *ctx)\n'
        '    __attribute__((weak_import));\n'
        'extern "C" bool sheng_devauth_submit_ex(uint32_t gen, const uint8_t uid[16], const uint8_t challenge[16], uint8_t online,\n'
        '                                        void (*done)(void *ctx, uint32_t gen, int status, const uint8_t token[16]), void *ctx)\n'
        '    __attribute__((weak_import));\n',
        "KeyboardProbe.cpp weak-import online devauth hooks",
    )
    replace_once(
        kb_cpp,
        "    case Wn8030AuthSendS3t1: n = wn8030_auth_s3t1(out); command = WN8030_AUTH_S3T1; break;\n"
        "    case Wn8030AuthAskToken: {\n"
        "        const uint32_t gen = kb->auth.gen;\n"
        "        const bool asked = sheng_devauth_submit && sheng_devauth_submit(gen, kb->auth.uid, kb->auth.challenge, tokenDone, nullptr);\n",
        "    case Wn8030AuthSendS3t1:\n"
        "        if (kb->auth.online && sheng_devauth_online_ready && sheng_devauth_online_ready()) {\n"
        "            n = wn8030_auth_s3t1_key(out, kb->auth.keymeta);\n"
        "        } else {\n"
        "            kb->auth.online = 0;\n"
        "            n = wn8030_auth_s3t1(out);\n"
        "        }\n"
        "        command = WN8030_AUTH_S3T1;\n"
        "        break;\n"
        "    case Wn8030AuthAskToken: {\n"
        "        const uint32_t gen = kb->auth.gen;\n"
        "        const bool asked = sheng_devauth_submit_ex\n"
        "            ? sheng_devauth_submit_ex(gen, kb->auth.uid, kb->auth.challenge, kb->auth.online, tokenDone, nullptr)\n"
        "            : (sheng_devauth_submit && sheng_devauth_submit(gen, kb->auth.uid, kb->auth.challenge, tokenDone, nullptr));\n",
        "KeyboardProbe.cpp use online keymeta and sheng_devauth_submit_ex",
    )
    replace_once(
        kb_cpp,
        '    IOLog("sheng keyboard: cover authenticated (gen %u, ms %u, auth %d)\\n", gen, kb->authMs, native_keyboard_stats[15] & 0xffff);\n',
        '    IOLog("sheng keyboard: cover authenticated (gen %u, online %u, ms %u, auth %d)\\n", gen, unsigned(kb->auth.online), kb->authMs, native_keyboard_stats[15] & 0xffff);\n',
        "KeyboardProbe.cpp log online flag on cover authenticated",
    )

    # 4g. scripts/stage-devauth-firmware.py
    stage_py = device / "scripts/stage-devauth-firmware.py"
    replace_once(
        stage_py,
        "stage('Auth', 'package/ShengDevauthProbe.cpp', 'kDevauthFirmware', a.output, a.source, 'devauth firmware')\n",
        "stage('Auth', 'package/ShengDevauthProbe.cpp', 'kDevauthFirmware', a.output, a.source, 'devauth firmware')\n"
        "import base64, os\n"
        "_b64 = os.environ.get('UNIXNU_DEVAUTH_ONLINE_KEY_B64', '').strip()\n"
        "if _b64:\n"
        "    _raw = base64.b64decode(_b64)\n"
        "    _dst = a.output.resolve() / 'firmware/qcom/sm8550/sheng/devauth_40000002.sfs'\n"
        "    _dst.parent.mkdir(parents=True, exist_ok=True)\n"
        "    _dst.write_bytes(_raw)\n"
        "    print(f'Staged devauth online key SFS: {_dst} ({len(_raw)} bytes)')\n",
        "stage-devauth-firmware.py stage devauth_40000002.sfs from UNIXNU_DEVAUTH_ONLINE_KEY_B64",
    )


if __name__ == "__main__":
    raise SystemExit(main())
