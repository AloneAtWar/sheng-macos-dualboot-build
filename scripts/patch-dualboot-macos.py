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
    if new in text and old not in text:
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

    # 3. Update userdata.py flash_command label so generated JSON points to `macos`, never `userdata`
    userdata_py = args.unixnu / "scripts/unixnu/userdata.py"
    replace_once(
        userdata_py,
        "'flash_command': f'fastboot flash userdata {image}'",
        f"'flash_command': f'fastboot flash {MACOS_PARTITION_NAME} {{image}}'",
        f"userdata.py flash_command -> {MACOS_PARTITION_NAME}",
    )

    # Sanity verification of capacity math
    cap_bytes = (MACOS_LAST_LBA - MACOS_FIRST_LBA + 1) * 4096
    expected_bytes = 256 * 1024**3
    if cap_bytes != expected_bytes:
        raise SystemExit(f"ERROR: Partition size {cap_bytes} != {expected_bytes}")
    print(f"[VERIFIED] Target partition='{MACOS_PARTITION_NAME}', size={cap_bytes // (1024**3)} GiB, data_gib={MACOS_DATA_GIB} GiB")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
