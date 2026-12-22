#!/usr/bin/env python3
"""Patch latest uefi-sheng (PR #12 16GB + HyperOS 3) and UniXNU UniXNULib for persistent graphical dual-boot.

Adds:
  1. Open-source ShengUfsBlockIoDxe (read-only FAT32 ESP access on UFS LUN 0)
  2. Open-source ShengCoverKeyboardDxe (official Nanosic WN8030 magnetic keyboard cover in UEFI menu)
  3. ShengKeyInputDxe multi-instance ConIn fix (AppendDevicePathInstance)
  4. MemoryMapLib GCC + UFS MMIO regions & optional ABL initrd (preserving PR #12 16GB + HyperOS 3 carveouts)
  5. UniXNULib 'android' (HyperOS) and 'fastboot' menu actions via SPMI SDAM 0x7149 / 0x7148
"""
from __future__ import annotations

import argparse
from pathlib import Path
import shutil


SPMI_BOOTFLAG_HELPER = r'''#include "ShengBootFlag.h"

#define SHENG_SPMI_CORE  0x0C400000ULL
#define SHENG_SPMI_CNFG  0x0C42D000ULL
#define SHENG_SPMI_OBSV  0x0C440000ULL
#define SHENG_SPMI_CHNL  0x0C500000ULL

STATIC
UINT32
ShengMmioRead32 (
  IN UINT64  Addr
  )
{
  return *(volatile UINT32 *)(UINTN)Addr;
}

STATIC
VOID
ShengMmioWrite32 (
  IN UINT64  Addr,
  IN UINT32  Val
  )
{
  *(volatile UINT32 *)(UINTN)Addr = Val;
  MemoryFence ();
}

STATIC
INT32
ShengSpmiFindApid (
  IN  UINT16  Ppid,
  OUT UINT32  *OwnerOut
  )
{
  UINT32  Ver = ShengMmioRead32 (SHENG_SPMI_CORE);
  UINT32  Num = ShengMmioRead32 (SHENG_SPMI_CORE + 4) & 0x7FFU;
  INT32   Found = -1;
  UINT32  FoundOwner = 0xFFU;
  UINT32  Index;

  if (((Ver >> 28) != 7U) || (Num == 0U) || (Num > 1024U)) {
    return -1;
  }

  for (Index = 0; Index < Num; Index++) {
    UINT32  Map = ShengMmioRead32 (SHENG_SPMI_CORE + 0x2000ULL + 4ULL * Index);
    UINT32  Owner;
    if ((Map == 0U) || (((Map >> 8) & 0xFFFU) != Ppid)) {
      continue;
    }

    Owner = ShengMmioRead32 (SHENG_SPMI_CNFG + 4ULL * Index) & 7U;
    if ((Found < 0) || ((Owner == 0U) && (FoundOwner != 0U))) {
      Found      = (INT32)Index;
      FoundOwner = Owner;
    }
  }

  if (OwnerOut != NULL) {
    *OwnerOut = FoundOwner;
  }

  return Found;
}

STATIC
BOOLEAN
ShengSpmiPoll (
  IN UINT64  Ch
  )
{
  UINT32  Index;
  for (Index = 0; Index < 2000U; Index++) {
    UINT32  St = ShengMmioRead32 (Ch + 0x08ULL);
    if ((St & 0x1U) != 0U) {
      return (St & 0xEU) == 0U;
    }
    gBS->Stall (1);
  }
  return FALSE;
}

STATIC
BOOLEAN
ShengSpmiRead8 (
  IN  INT32  Apid,
  IN  UINT8  Reg,
  OUT UINT8  *Val
  )
{
  UINT64  Ch;
  UINT32  Try;

  if (Apid < 0) {
    return FALSE;
  }

  Ch = SHENG_SPMI_OBSV + 0x20ULL * (UINT32)Apid;
  for (Try = 0; Try < 5U; Try++) {
    ShengMmioWrite32 (Ch + 0x00ULL, (1U << 27) | ((UINT32)Reg << 4));
    if (ShengSpmiPoll (Ch)) {
      *Val = (UINT8)ShengMmioRead32 (Ch + 0x18ULL);
      return TRUE;
    }
    gBS->Stall (500);
  }
  return FALSE;
}

STATIC
BOOLEAN
ShengSpmiWrite8 (
  IN INT32   Apid,
  IN UINT32  Owner,
  IN UINT8   Reg,
  IN UINT8   Val
  )
{
  UINT64  Ch;
  if ((Apid < 0) || (Owner != 0U)) {
    return FALSE;
  }

  Ch = SHENG_SPMI_CHNL + 0x1000ULL * (UINT32)Apid;
  ShengMmioWrite32 (Ch + 0x10ULL, Val);
  ShengMmioWrite32 (Ch + 0x00ULL, (0U << 27) | ((UINT32)Reg << 4));
  return ShengSpmiPoll (Ch);
}

STATIC
EFI_STATUS
ShengRequestOnceAndroid (
  VOID
  )
{
  UINT32    Owner = 0xFFU;
  INT32     Apid  = ShengSpmiFindApid (PIANO_BOOTFLAG_PPID, &Owner);
  UINT8     Old   = 0;
  UINT8     Back  = 0xFF;
  unsigned  Next  = 0;

  if ((Apid < 0) || (Owner != 0U)) {
    UniXNULog ("action: android SDAM APID lookup failed (apid=%d owner=%u)", Apid, Owner);
    return EFI_DEVICE_ERROR;
  }

  if (!ShengSpmiRead8 (Apid, (UINT8)PIANO_BOOTFLAG_OFFSET, &Old)) {
    UniXNULog ("action: android SDAM read failed");
    return EFI_DEVICE_ERROR;
  }

  if (piano_bootflag_apply (Old, PIANO_REQ_ONCE_ANDROID, &Next) != 0) {
    UniXNULog ("action: android refused foreign SDAM value 0x%02x", Old);
    return EFI_ACCESS_DENIED;
  }

  if (!ShengSpmiWrite8 (Apid, Owner, (UINT8)PIANO_BOOTFLAG_OFFSET, (UINT8)Next) ||
      !ShengSpmiRead8 (Apid, (UINT8)PIANO_BOOTFLAG_OFFSET, &Back) ||
      (Back != (UINT8)Next)) {
    UniXNULog ("action: android SDAM write/verify failed (want=0x%02x got=0x%02x)", Next, Back);
    return EFI_DEVICE_ERROR;
  }

  UniXNULog ("action: android flag 0x%02x -> 0x%02x; cold reset", Old, Back);
  gRT->ResetSystem (EfiResetCold, EFI_SUCCESS, 0, NULL);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
ShengRequestFastboot (
  VOID
  )
{
  UINT32  Owner = 0xFFU;
  INT32   Apid  = ShengSpmiFindApid (PIANO_BOOTFLAG_PPID, &Owner);
  UINT8   Old   = 0;

  if ((Apid >= 0) && (Owner == 0U) && ShengSpmiRead8 (Apid, 0x48U, &Old)) {
    (VOID)ShengSpmiWrite8 (Apid, Owner, 0x48U, (UINT8)((Old & 1U) | (0x02U << 1)));
  }

  UniXNULog ("action: fastboot cold reset");
  gRT->ResetSystem (EfiResetCold, EFI_SUCCESS, 0, NULL);
  return EFI_SUCCESS;
}
'''


def replace_once(path: Path, old: str, new: str, label: str) -> None:
    text = path.read_text(encoding="utf-8")
    if new in text:
        print(f"[SKIP] {path.name}: {label}")
        return
    count = text.count(old)
    if count != 1:
        raise SystemExit(f"ERROR: {path}: expected 1 match for {label}, found {count}")
    path.write_text(text.replace(old, new, 1), encoding="utf-8", newline="\n")
    print(f"[OK]   {path.name}: {label}")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--unixnu", type=Path, required=True)
    ap.add_argument("--uefi", type=Path, required=True)
    ap.add_argument("--mccding", type=Path, required=True)
    args = ap.parse_args()

    # 1. Copy open-source ShengUfsBlockIoDxe & ShengCoverKeyboardDxe into uefi-sheng
    drivers_dst = args.uefi / "Platforms/Xiaomi/shengPkg/Drivers"
    for drv in ("ShengUfsBlockIoDxe", "ShengCoverKeyboardDxe"):
        src_dir = args.mccding / "firmware/drivers" / drv
        dst_dir = drivers_dst / drv
        dst_dir.mkdir(parents=True, exist_ok=True)
        for f in src_dir.iterdir():
            if f.is_file() and f.suffix in (".c", ".h", ".inf"):
                shutil.copyfile(f, dst_dir / f.name)
        print(f"[OK]   Copied {drv} -> {dst_dir}")

    # 2. Wire DXE drivers into sheng.dsc & DXE.inc
    dsc = args.uefi / "Platforms/Xiaomi/shengPkg/sheng.dsc"
    replace_once(
        dsc,
        "  UniXNUPkg/Driver/UniXNURamDiskDxe/UniXNURamDiskDxe.inf",
        "  UniXNUPkg/Driver/UniXNURamDiskDxe/UniXNURamDiskDxe.inf\n"
        "  shengPkg/Drivers/ShengUfsBlockIoDxe/ShengUfsBlockIoDxe.inf",
        "sheng.dsc add ShengUfsBlockIoDxe",
    )
    replace_once(
        dsc,
        "  shengPkg/Drivers/ShengKeyInputDxe/ShengKeyInputDxe.inf",
        "  shengPkg/Drivers/ShengKeyInputDxe/ShengKeyInputDxe.inf\n"
        "  shengPkg/Drivers/ShengCoverKeyboardDxe/ShengCoverKeyboardDxe.inf",
        "sheng.dsc add ShengCoverKeyboardDxe",
    )

    dxe_inc = args.uefi / "Platforms/Xiaomi/shengPkg/Include/DXE.inc"
    replace_once(
        dxe_inc,
        "  INF UniXNUPkg/Driver/UniXNURamDiskDxe/UniXNURamDiskDxe.inf",
        "  INF UniXNUPkg/Driver/UniXNURamDiskDxe/UniXNURamDiskDxe.inf\n"
        "  INF shengPkg/Drivers/ShengUfsBlockIoDxe/ShengUfsBlockIoDxe.inf",
        "DXE.inc add ShengUfsBlockIoDxe",
    )
    replace_once(
        dxe_inc,
        "  INF shengPkg/Drivers/ShengKeyInputDxe/ShengKeyInputDxe.inf",
        "  INF shengPkg/Drivers/ShengKeyInputDxe/ShengKeyInputDxe.inf\n"
        "  INF shengPkg/Drivers/ShengCoverKeyboardDxe/ShengCoverKeyboardDxe.inf",
        "DXE.inc add ShengCoverKeyboardDxe",
    )

    # 2b. Make SHENG_VENDOR_HW=0 cleanly skip Binaries/sheng in APRIORI.inc and sheng.fdf
    apriori_inc = args.uefi / "Platforms/Xiaomi/shengPkg/Include/APRIORI.inc"
    replace_once(
        apriori_inc,
        "  INF Binaries/sheng/MdeModulePkg/Universal/DevicePathDxe/DevicePathDxe.inf",
        "  INF MdeModulePkg/Universal/DevicePathDxe/DevicePathDxe.inf",
        "APRIORI.inc use open-source DevicePathDxe.inf",
    )
    sheng_fdf = args.uefi / "Platforms/Xiaomi/shengPkg/sheng.fdf"
    replace_once(
        sheng_fdf,
        "  !include Include/RAW.inc",
        "!if $(SHENG_VENDOR_HW) == 1\n  !include Include/RAW.inc\n!endif",
        "sheng.fdf guard RAW.inc under SHENG_VENDOR_HW=1",
    )

    # 3. Fix ShengKeyInputDxe.c AddToConIn() multi-instance ConIn bug
    key_c = args.uefi / "Platforms/Xiaomi/shengPkg/Drivers/ShengKeyInputDxe/ShengKeyInputDxe.c"
    replace_once(
        key_c,
        "  UINT8       *Old, *New;",
        "  UINT8       *Old;",
        "ShengKeyInputDxe remove unused New",
    )
    replace_once(
        key_c,
        "    //\n"
        "    // Append: drop the old list's end node, then our node and end.\n"
        "    //\n"
        "    New     = Old;\n"
        "    NewSize = OldSize - sizeof (EFI_DEVICE_PATH_PROTOCOL);\n"
        "    CopyMem (New + NewSize, &mPath, OurSize);\n"
        "    NewSize += OurSize;\n"
        "    Status   = gRT->SetVariable (EFI_CON_IN_VARIABLE_NAME, &gEfiGlobalVariableGuid, Attributes, NewSize, New);",
        "    //\n"
        "    // Append as a valid multi-instance device path (preserves ShengCoverKeyboardDxe).\n"
        "    //\n"
        "    {\n"
        "      EFI_DEVICE_PATH_PROTOCOL  *Joined;\n"
        "      Joined = AppendDevicePathInstance ((EFI_DEVICE_PATH_PROTOCOL *)Old, (EFI_DEVICE_PATH_PROTOCOL *)&mPath);\n"
        "      if (Joined != NULL) {\n"
        "        NewSize = GetDevicePathSize (Joined);\n"
        "        Status  = gRT->SetVariable (EFI_CON_IN_VARIABLE_NAME, &gEfiGlobalVariableGuid, Attributes, NewSize, Joined);\n"
        "        FreePool (Joined);\n"
        "      } else {\n"
        "        Status = EFI_OUT_OF_RESOURCES;\n"
        "      }\n"
        "    }",
        "ShengKeyInputDxe AppendDevicePathInstance fix",
    )

    # 4. Patch MemoryMapLib.c (keeping PR #12 16GB + HyperOS 3 carveouts intact!)
    mm_c = args.uefi / "Platforms/Xiaomi/shengPkg/Library/MemoryMapLib/MemoryMapLib.c"
    replace_once(
        mm_c,
        '  {"IPC_ROUTER_TOP", 0x00400000, 0x00100000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},',
        '  {"GCC", 0x00100000, 0x00200000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},\n'
        '  {"UFS", 0x01D80000, 0x00010000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},\n'
        '  {"IPC_ROUTER_TOP", 0x00400000, 0x00100000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},',
        "MemoryMapLib add GCC + UFS MMIO regions",
    )
    replace_once(
        mm_c,
        "  SHENG_RAM_RANGE Inputs[2];\n",
        "  SHENG_RAM_RANGE Inputs[2];\n  UINTN InputCount = 0;\n",
        "MemoryMapLib add InputCount",
    )
    replace_once(
        mm_c,
        "      FreeCount == 0 || !ShengInitrd (Fdt, &Inputs[0])) { return; }",
        "      FreeCount == 0) { return; }",
        "MemoryMapLib make ShengInitrd optional",
    )
    replace_once(
        mm_c,
        "  Inputs[1] = (SHENG_RAM_RANGE){(UINT64)(UINTN)Fdt, (UINT64)(UINTN)Fdt + Total};\n"
        "  for (UINTN I = 0; I < ARRAY_SIZE (Inputs); I++) {",
        "  if (ShengInitrd (Fdt, &Inputs[InputCount])) { InputCount++; }\n"
        "  Inputs[InputCount++] = (SHENG_RAM_RANGE){(UINT64)(UINTN)Fdt, (UINT64)(UINTN)Fdt + Total};\n"
        "  for (UINTN I = 0; I < InputCount; I++) {",
        "MemoryMapLib populate dynamic Inputs[]",
    )
    replace_once(
        mm_c,
        "        for (UINTN K = 0; K < ARRAY_SIZE (Inputs); K++) {",
        "        for (UINTN K = 0; K < InputCount; K++) {",
        "MemoryMapLib use InputCount in Keep check",
    )
    replace_once(
        mm_c,
        "  // Map handoff inputs that lie in gaps in the original firmware map.\n"
        "  for (UINTN I = 0; I < ARRAY_SIZE (Inputs); I++) {",
        "  // Map handoff inputs that lie in gaps in the original firmware map.\n"
        "  for (UINTN I = 0; I < InputCount; I++) {",
        "MemoryMapLib use InputCount in gap map",
    )

    # 5. Patch UniXNU UniXNULib for 'android' (HyperOS) & 'fastboot' actions
    unilib = args.unixnu / "package/UniXNUPkg/Library/UniXNULib"
    shutil.copyfile(args.mccding / "firmware/selector/bootflag.h", unilib / "ShengBootFlag.h")
    print("[OK]   Copied bootflag.h -> UniXNULib/ShengBootFlag.h")

    replace_once(
        unilib / "Internal.h",
        "  UniXNUActionExit,\n  UniXNUActionTools\n} UNIXNU_ACTION;",
        "  UniXNUActionExit,\n  UniXNUActionTools,\n  UniXNUActionAndroid,\n  UniXNUActionFastboot\n} UNIXNU_ACTION;",
        "Internal.h add UniXNUActionAndroid & UniXNUActionFastboot",
    )
    replace_once(
        unilib / "Config.c",
        '    } else if (AsciiStrCmp (Action, "tools") == 0) {\n'
        '      Entry->Action = UniXNUActionTools;\n'
        '    } else {',
        '    } else if (AsciiStrCmp (Action, "tools") == 0) {\n'
        '      Entry->Action = UniXNUActionTools;\n'
        '    } else if (AsciiStrCmp (Action, "android") == 0) {\n'
        '      Entry->Action = UniXNUActionAndroid;\n'
        '    } else if (AsciiStrCmp (Action, "fastboot") == 0) {\n'
        '      Entry->Action = UniXNUActionFastboot;\n'
        '    } else {',
        "Config.c parse android & fastboot actions",
    )
    replace_once(
        unilib / "Boot.c",
        "#include <Protocol/UniXNULoader.h>\n",
        "#include <Protocol/UniXNULoader.h>\n\n" + SPMI_BOOTFLAG_HELPER + "\n",
        "Boot.c add SPMI bootflag helpers",
    )
    replace_once(
        unilib / "Boot.c",
        "    case UniXNUActionExit:\n"
        "      UniXNULog (\"action: exit\");\n"
        "      return EFI_SUCCESS;\n"
        "    default:",
        "    case UniXNUActionExit:\n"
        "      UniXNULog (\"action: exit\");\n"
        "      return EFI_SUCCESS;\n"
        "    case UniXNUActionAndroid:\n"
        "      return ShengRequestOnceAndroid ();\n"
        "    case UniXNUActionFastboot:\n"
        "      return ShengRequestFastboot ();\n"
        "    default:",
        "Boot.c wire UniXNUActionAndroid & UniXNUActionFastboot",
    )

    # 6. Install custom modern UEFI boot menu theme (theme = "modern") & Left/Right navigation
    modern_src = Path(__file__).resolve().parents[1] / "assets" / "modern-ui"
    for fname in ("UiModern.c", "UiModernFont.h", "UiModernIcons.h"):
        shutil.copyfile(modern_src / fname, unilib / fname)
        print(f"[OK]   Copied {fname} -> {unilib / fname}")

    replace_once(
        unilib / "UniXNULib.inf",
        "  Ui.c\n  UiOcLike.c\n  Volume.c",
        "  Ui.c\n  UiModern.c\n  UiOcLike.c\n  Volume.c",
        "UniXNULib.inf add UiModern.c",
    )

    replace_once(
        unilib / "Internal.h",
        "typedef enum {\n  UniXNUThemeDefault,\n  UniXNUThemeOcLike\n} UNIXNU_THEME;",
        "typedef enum {\n  UniXNUThemeDefault,\n  UniXNUThemeOcLike,\n  UniXNUThemeModern\n} UNIXNU_THEME;",
        "Internal.h add UniXNUThemeModern",
    )
    replace_once(
        unilib / "Internal.h",
        "VOID\nUniXNUUiOcLikeDrawStatus (\n  IN UNIXNU_UI      *Ui,\n  IN UINTN          Line,\n  IN CONST CHAR16   *Text\n  );",
        "VOID\nUniXNUUiOcLikeDrawStatus (\n  IN UNIXNU_UI      *Ui,\n  IN UINTN          Line,\n  IN CONST CHAR16   *Text\n  );\n\n"
        "VOID\nUniXNUUiModernInit (\n  IN  UNIXNU_CONFIG  *Config,\n  OUT UNIXNU_UI      *Ui\n  );\n\n"
        "VOID\nUniXNUUiModernDrawFrame (\n  IN UNIXNU_UI      *Ui,\n  IN UNIXNU_CONFIG  *Config\n  );\n\n"
        "VOID\nUniXNUUiModernDrawEntry (\n  IN UNIXNU_UI      *Ui,\n  IN UNIXNU_CONFIG  *Config,\n  IN UINTN          Index,\n  IN BOOLEAN        Selected\n  );\n\n"
        "VOID\nUniXNUUiModernDrawStatus (\n  IN UNIXNU_UI      *Ui,\n  IN UINTN          Line,\n  IN CONST CHAR16   *Text\n  );\n\n"
        "VOID\nUniXNUUiModernUpdateProgress (\n  IN UNIXNU_UI            *Ui,\n  IN CONST UNIXNU_CONFIG  *Config,\n  IN UINTN                TargetIndex,\n  IN INTN                 RemainingMs,\n  IN INTN                 TotalMs\n  );\n\n"
        "VOID\nUniXNUUiUpdateProgress (\n  IN UNIXNU_UI            *Ui,\n  IN CONST UNIXNU_CONFIG  *Config,\n  IN UINTN                TargetIndex,\n  IN INTN                 RemainingMs,\n  IN INTN                 TotalMs\n  );",
        "Internal.h declare UniXNUUiModern* & UniXNUUiUpdateProgress functions",
    )

    replace_once(
        unilib / "Config.c",
        '  } else if (AsciiStriCmp (Theme, "oc-like") == 0) {\n'
        '    Config->Theme = UniXNUThemeOcLike;\n'
        '  } else {\n'
        '    Config->Theme = UniXNUThemeDefault;\n'
        '    ConfigError (Config, "[ui] theme \'%a\' is not default or oc-like", Theme);\n'
        '  }',
        '  } else if (AsciiStriCmp (Theme, "oc-like") == 0) {\n'
        '    Config->Theme = UniXNUThemeOcLike;\n'
        '  } else if (AsciiStriCmp (Theme, "modern") == 0) {\n'
        '    Config->Theme = UniXNUThemeModern;\n'
        '  } else {\n'
        '    Config->Theme = UniXNUThemeDefault;\n'
        '    ConfigError (Config, "[ui] theme \'%a\' is not default, oc-like or modern", Theme);\n'
        '  }',
        "Config.c parse theme = modern",
    )

    replace_once(
        unilib / "Ui.c",
        "      if (Ui->Theme == UniXNUThemeOcLike) {\n"
        "        UniXNUUiOcLikeInit (Config, Ui);\n"
        "      } else if (Ui->Portrait) {",
        "      if (Ui->Theme == UniXNUThemeModern) {\n"
        "        UniXNUUiModernInit (Config, Ui);\n"
        "      } else if (Ui->Theme == UniXNUThemeOcLike) {\n"
        "        UniXNUUiOcLikeInit (Config, Ui);\n"
        "      } else if (Ui->Portrait) {",
        "Ui.c dispatch UniXNUUiModernInit",
    )
    replace_once(
        unilib / "Ui.c",
        '      (Ui->Theme == UniXNUThemeOcLike) ? "oc-like" : "default"',
        '      (Ui->Theme == UniXNUThemeModern) ? "modern" : ((Ui->Theme == UniXNUThemeOcLike) ? "oc-like" : "default")',
        "Ui.c log modern theme name",
    )
    replace_once(
        unilib / "Ui.c",
        "  if (Ui->Theme == UniXNUThemeOcLike) {\n"
        "    UniXNUUiOcLikeDrawFrame (Ui, Config);\n"
        "    return;\n"
        "  }",
        "  if (Ui->Theme == UniXNUThemeModern) {\n"
        "    UniXNUUiModernDrawFrame (Ui, Config);\n"
        "    return;\n"
        "  }\n\n"
        "  if (Ui->Theme == UniXNUThemeOcLike) {\n"
        "    UniXNUUiOcLikeDrawFrame (Ui, Config);\n"
        "    return;\n"
        "  }",
        "Ui.c dispatch UniXNUUiModernDrawFrame",
    )
    replace_once(
        unilib / "Ui.c",
        "  if (Ui->Theme == UniXNUThemeOcLike) {\n"
        "    UniXNUUiOcLikeDrawEntry (Ui, Config, Index, Selected);\n"
        "    return;\n"
        "  }",
        "  if (Ui->Theme == UniXNUThemeModern) {\n"
        "    UniXNUUiModernDrawEntry (Ui, Config, Index, Selected);\n"
        "    return;\n"
        "  }\n\n"
        "  if (Ui->Theme == UniXNUThemeOcLike) {\n"
        "    UniXNUUiOcLikeDrawEntry (Ui, Config, Index, Selected);\n"
        "    return;\n"
        "  }",
        "Ui.c dispatch UniXNUUiModernDrawEntry",
    )
    replace_once(
        unilib / "Ui.c",
        "  if (Ui->Theme == UniXNUThemeOcLike) {\n"
        "    UniXNUUiOcLikeDrawStatus (Ui, Line, Text);\n"
        "    return;\n"
        "  }",
        "  if (Ui->Theme == UniXNUThemeModern) {\n"
        "    UniXNUUiModernDrawStatus (Ui, Line, Text);\n"
        "    return;\n"
        "  }\n\n"
        "  if (Ui->Theme == UniXNUThemeOcLike) {\n"
        "    UniXNUUiOcLikeDrawStatus (Ui, Line, Text);\n"
        "    return;\n"
        "  }",
        "Ui.c dispatch UniXNUUiModernDrawStatus",
    )
    replace_once(
        unilib / "Ui.c",
        "  FillRect (Ui, 0, Y, Ui->Width, Ch, mBackground);\n"
        "  DrawCentered (Ui, Y, Text, Ui->Scale, (Line == 0) ? mText : mDim);\n"
        "}",
        "  FillRect (Ui, 0, Y, Ui->Width, Ch, mBackground);\n"
        "  DrawCentered (Ui, Y, Text, Ui->Scale, (Line == 0) ? mText : mDim);\n"
        "}\n\n"
        "VOID\n"
        "UniXNUUiUpdateProgress (\n"
        "  IN UNIXNU_UI            *Ui,\n"
        "  IN CONST UNIXNU_CONFIG  *Config,\n"
        "  IN UINTN                TargetIndex,\n"
        "  IN INTN                 RemainingMs,\n"
        "  IN INTN                 TotalMs\n"
        "  )\n"
        "{\n"
        "  if ((Ui == NULL) || (Ui->Mode != UniXNUUiGraphics)) {\n"
        "    return;\n"
        "  }\n\n"
        "  if (Ui->Theme == UniXNUThemeModern) {\n"
        "    UniXNUUiModernUpdateProgress (Ui, Config, TargetIndex, RemainingMs, TotalMs);\n"
        "  }\n"
        "}",
        "Ui.c add UniXNUUiUpdateProgress",
    )

    replace_once(
        unilib / "Menu.c",
        "#define TICK_MS             100",
        "#define TICK_MS             20",
        "Menu.c raise timer refresh to 50 FPS (20 ms)",
    )
    replace_once(
        unilib / "Menu.c",
        "STATIC\n"
        "VOID\n"
        "DrawCountdown (\n"
        "  IN UNIXNU_UI      *Ui,\n"
        "  IN UNIXNU_CONFIG  *Config,\n"
        "  IN INTN       RemainingMs,\n"
        "  IN BOOLEAN    HasInput\n"
        "  )\n"
        "{\n"
        "  CHAR16  Line[128];\n\n"
        "  if (RemainingMs >= 0) {\n"
        "    UnicodeSPrint (\n"
        "      Line,\n"
        "      sizeof (Line),\n"
        "      L\"Booting %s in %u s\",\n"
        "      Config->Entries[Config->DefaultIndex].Title,\n"
        "      (UINT32)((RemainingMs + 999) / 1000)\n"
        "      );\n"
        "  } else {\n"
        "    UnicodeSPrint (Line, sizeof (Line), L\"Select an entry\");\n"
        "  }\n\n"
        "  UniXNUUiDrawStatus (Ui, 0, Line);\n"
        "}",
        "STATIC\n"
        "BOOLEAN\n"
        "IsAutoBootOsEntry (\n"
        "  IN CONST UNIXNU_ENTRY  *Entry\n"
        "  )\n"
        "{\n"
        "  if ((Entry == NULL) || (Entry->Confirm != NULL)) {\n"
        "    return FALSE;\n"
        "  }\n\n"
        "  if ((Entry->Type == UniXNUEntryXnu) || (Entry->Type == UniXNUEntryLinux)) {\n"
        "    return TRUE;\n"
        "  }\n\n"
        "  if ((Entry->Type == UniXNUEntryAction) && (Entry->Action == UniXNUActionAndroid)) {\n"
        "    return TRUE;\n"
        "  }\n\n"
        "  if ((Entry->Id != NULL) &&\n"
        "      ((AsciiStriCmp (Entry->Id, \"android\") == 0) ||\n"
        "       (AsciiStriCmp (Entry->Id, \"macos\") == 0) ||\n"
        "       (AsciiStriCmp (Entry->Id, \"linux\") == 0)))\n"
        "  {\n"
        "    return TRUE;\n"
        "  }\n\n"
        "  return FALSE;\n"
        "}\n\n"
        "STATIC\n"
        "VOID\n"
        "DrawCountdown (\n"
        "  IN UNIXNU_UI      *Ui,\n"
        "  IN UNIXNU_CONFIG  *Config,\n"
        "  IN UINTN          TargetIndex,\n"
        "  IN INTN           RemainingMs,\n"
        "  IN BOOLEAN        HasInput\n"
        "  )\n"
        "{\n"
        "  CHAR16  Line[128];\n\n"
        "  (VOID)HasInput;\n"
        "  if ((RemainingMs >= 0) && (TargetIndex < Config->EntryCount)) {\n"
        "    UnicodeSPrint (\n"
        "      Line,\n"
        "      sizeof (Line),\n"
        "      L\"Booting %s in %u s\",\n"
        "      Config->Entries[TargetIndex].Title,\n"
        "      (UINT32)((RemainingMs + 999) / 1000)\n"
        "      );\n"
        "  } else {\n"
        "    UnicodeSPrint (Line, sizeof (Line), L\"Select an entry\");\n"
        "  }\n\n"
        "  UniXNUUiDrawStatus (Ui, 0, Line);\n"
        "}",
        "Menu.c show active countdown target title & add IsAutoBootOsEntry",
    )
    replace_once(
        unilib / "Menu.c",
        "  BOOLEAN        UserActive;\n"
        "  INTN           RemainingMs;\n"
        "  UINTN          RotateMs;\n"
        "  UINTN          RotateAccum;\n"
        "  INTN           LastShownSecond;",
        "  BOOLEAN        UserActive;\n"
        "  BOOLEAN        ExplicitPaused;\n"
        "  BOOLEAN        AllowAutoReset;\n"
        "  INTN           RemainingMs;\n"
        "  INTN           TotalMs;\n"
        "  UINTN          CountdownTarget;\n"
        "  UINTN          LastShownTarget;\n"
        "  UINTN          RotateMs;\n"
        "  UINTN          RotateAccum;\n"
        "  INTN           LastShownSecond;",
        "Menu.c add countdown reset & target tracking locals",
    )
    replace_once(
        unilib / "Menu.c",
        "  RotateMs = Config->RotateSeconds * 1000;",
        "  AllowAutoReset  = (Countdown && (Config->Timeout > 0));\n"
        "  TotalMs         = (RemainingMs > 0) ? RemainingMs : 0;\n"
        "  CountdownTarget = Config->DefaultIndex;\n"
        "  RotateMs        = Config->RotateSeconds * 1000;",
        "Menu.c initialize AllowAutoReset, TotalMs & CountdownTarget",
    )
    replace_once(
        unilib / "Menu.c",
        "  UserActive      = FALSE;\n"
        "  RotateAccum     = 0;\n"
        "  LastShownSecond = -2;\n"
        "  for ( ; ;) {\n"
        "    INTN  Second = (RemainingMs < 0) ? -1 : (RemainingMs + 999) / 1000;\n\n"
        "    if (Second != LastShownSecond) {\n"
        "      DrawCountdown (Ui, Config, RemainingMs, HasInput);\n"
        "      LastShownSecond = Second;\n"
        "    }\n\n"
        "    Status = gBS->WaitForEvent (EventCount, Events, &Signaled);\n"
        "    if (EFI_ERROR (Status)) {\n"
        "      break;\n"
        "    }\n\n"
        "    Previous = Selected;\n"
        "    if (Signaled == 0) {\n"
        "      if (RemainingMs > 0) {\n"
        "        RemainingMs -= TICK_MS;\n"
        "        if (RemainingMs <= 0) {\n"
        "          UniXNULog (\"menu: timeout, booting default %u\", (UINT32)Config->DefaultIndex);\n"
        "          Selected = Config->DefaultIndex;\n"
        "          break;\n"
        "        }\n"
        "      }\n\n"
        "      if (!UserActive && (RotateMs > 0) && (Count > 1)) {\n"
        "        RotateAccum += TICK_MS;\n"
        "        if (RotateAccum >= RotateMs) {\n"
        "          RotateAccum = 0;\n"
        "          Selected    = (Selected + 1) % Count;\n"
        "        }\n"
        "      }\n"
        "    } else {\n"
        "      if (EFI_ERROR (gST->ConIn->ReadKeyStroke (gST->ConIn, &Key))) {\n"
        "        continue;\n"
        "      }\n\n"
        "      if (!UserActive) {\n"
        "        //\n"
        "        // The first key takes over: no more countdown or rotation, and the\n"
        "        // highlight returns to the default before the key applies.\n"
        "        //\n"
        "        UserActive  = TRUE;\n"
        "        RemainingMs = -1;\n"
        "        Selected    = Config->DefaultIndex;\n"
        "      }\n\n"
        "      if ((Key.ScanCode == SCAN_UP) || (Key.UnicodeChar == L'k')) {\n"
        "        Selected = (Selected + Count - 1) % Count;\n"
        "      } else if ((Key.ScanCode == SCAN_DOWN) || (Key.UnicodeChar == L'j')) {\n"
        "        Selected = (Selected + 1) % Count;\n"
        "      } else if (Key.ScanCode == SCAN_HOME) {\n"
        "        Selected = 0;\n"
        "      } else if (Key.ScanCode == SCAN_END) {\n"
        "        Selected = Count - 1;\n"
        "      } else if ((Key.UnicodeChar >= L'1') && (Key.UnicodeChar <= L'9') && ((UINTN)(Key.UnicodeChar - L'1') < Count)) {\n"
        "        Selected = Key.UnicodeChar - L'1';\n"
        "        UniXNULog (\"menu: key %c, booting %u\", Key.UnicodeChar, (UINT32)Selected);\n"
        "        break;\n"
        "      } else if ((Key.UnicodeChar == CHAR_CARRIAGE_RETURN) || (Key.UnicodeChar == CHAR_LINEFEED) ||\n"
        "                 (Key.UnicodeChar == L' ') || (Key.ScanCode == SCAN_RIGHT) || (Key.ScanCode == SCAN_SUSPEND))\n"
        "      {\n"
        "        UniXNULog (\"menu: enter, booting %u\", (UINT32)Selected);\n"
        "        break;\n"
        "      }\n"
        "    }\n\n"
        "    if (Selected != Previous) {\n"
        "      UniXNUUiDrawEntry (Ui, Config, Previous, FALSE);\n"
        "      UniXNUUiDrawEntry (Ui, Config, Selected, TRUE);\n"
        "    }\n"
        "  }",
        "  UserActive      = FALSE;\n"
        "  ExplicitPaused  = FALSE;\n"
        "  RotateAccum     = 0;\n"
        "  LastShownSecond = -2;\n"
        "  LastShownTarget = (UINTN)-1;\n"
        "  for ( ; ;) {\n"
        "    INTN  Second = (RemainingMs < 0) ? -1 : (RemainingMs + 999) / 1000;\n\n"
        "    if ((TotalMs > 0) && (RemainingMs >= 0)) {\n"
        "      UniXNUUiUpdateProgress (Ui, Config, CountdownTarget, RemainingMs, TotalMs);\n"
        "    }\n\n"
        "    if ((Second != LastShownSecond) || ((RemainingMs >= 0) && (CountdownTarget != LastShownTarget))) {\n"
        "      DrawCountdown (Ui, Config, CountdownTarget, RemainingMs, HasInput);\n"
        "      LastShownSecond = Second;\n"
        "      LastShownTarget = CountdownTarget;\n"
        "    }\n\n"
        "    Status = gBS->WaitForEvent (EventCount, Events, &Signaled);\n"
        "    if (EFI_ERROR (Status)) {\n"
        "      break;\n"
        "    }\n\n"
        "    Previous = Selected;\n"
        "    if (Signaled == 0) {\n"
        "      if (RemainingMs > 0) {\n"
        "        RemainingMs -= TICK_MS;\n"
        "        if (RemainingMs <= 0) {\n"
        "          UniXNUUiUpdateProgress (Ui, Config, CountdownTarget, 0, TotalMs);\n"
        "          Selected = CountdownTarget;\n"
        "          UniXNULog (\"menu: timeout, booting %u\", (UINT32)Selected);\n"
        "          break;\n"
        "        }\n"
        "      }\n\n"
        "      if (!UserActive && (RotateMs > 0) && (Count > 1)) {\n"
        "        RotateAccum += TICK_MS;\n"
        "        if (RotateAccum >= RotateMs) {\n"
        "          RotateAccum = 0;\n"
        "          Selected    = (Selected + 1) % Count;\n"
        "        }\n"
        "      }\n"
        "    } else {\n"
        "      BOOLEAN  NavKey;\n\n"
        "      if (EFI_ERROR (gST->ConIn->ReadKeyStroke (gST->ConIn, &Key))) {\n"
        "        continue;\n"
        "      }\n\n"
        "      NavKey = FALSE;\n"
        "      if ((Key.ScanCode == SCAN_UP) || (Key.ScanCode == SCAN_LEFT) || (Key.UnicodeChar == L'k')) {\n"
        "        if (!UserActive) {\n"
        "          UserActive = TRUE;\n"
        "          Selected   = Config->DefaultIndex;\n"
        "        }\n\n"
        "        Selected = (Selected + Count - 1) % Count;\n"
        "        NavKey   = TRUE;\n"
        "      } else if ((Key.ScanCode == SCAN_DOWN) || (Key.ScanCode == SCAN_RIGHT) || (Key.UnicodeChar == L'j')) {\n"
        "        if (!UserActive) {\n"
        "          UserActive = TRUE;\n"
        "          Selected   = Config->DefaultIndex;\n"
        "        }\n\n"
        "        Selected = (Selected + 1) % Count;\n"
        "        NavKey   = TRUE;\n"
        "      } else if (Key.ScanCode == SCAN_HOME) {\n"
        "        if (!UserActive) {\n"
        "          UserActive = TRUE;\n"
        "        }\n\n"
        "        Selected = 0;\n"
        "        NavKey   = TRUE;\n"
        "      } else if (Key.ScanCode == SCAN_END) {\n"
        "        if (!UserActive) {\n"
        "          UserActive = TRUE;\n"
        "        }\n\n"
        "        Selected = Count - 1;\n"
        "        NavKey   = TRUE;\n"
        "      } else if (Key.ScanCode == SCAN_ESC) {\n"
        "        if (!UserActive) {\n"
        "          UserActive = TRUE;\n"
        "          Selected   = Config->DefaultIndex;\n"
        "        }\n\n"
        "        ExplicitPaused  = TRUE;\n"
        "        RemainingMs     = -1;\n"
        "        LastShownSecond = -2;\n"
        "      } else if ((Key.UnicodeChar >= L'1') && (Key.UnicodeChar <= L'9') && ((UINTN)(Key.UnicodeChar - L'1') < Count)) {\n"
        "        Selected = Key.UnicodeChar - L'1';\n"
        "        UniXNULog (\"menu: key %c, booting %u\", Key.UnicodeChar, (UINT32)Selected);\n"
        "        break;\n"
        "      } else if ((Key.UnicodeChar == CHAR_CARRIAGE_RETURN) || (Key.UnicodeChar == CHAR_LINEFEED) ||\n"
        "                 (Key.UnicodeChar == L' ') || (Key.ScanCode == SCAN_SUSPEND))\n"
        "      {\n"
        "        if (!UserActive) {\n"
        "          Selected = Config->DefaultIndex;\n"
        "        }\n\n"
        "        UniXNULog (\"menu: enter, booting %u\", (UINT32)Selected);\n"
        "        break;\n"
        "      }\n\n"
        "      if (NavKey) {\n"
        "        if (AllowAutoReset && !ExplicitPaused && IsAutoBootOsEntry (&Config->Entries[Selected])) {\n"
        "          CountdownTarget = Selected;\n"
        "          RemainingMs     = TotalMs;\n"
        "          LastShownSecond = -2;\n"
        "        } else if (RemainingMs >= 0) {\n"
        "          RemainingMs     = -1;\n"
        "          LastShownSecond = -2;\n"
        "        }\n"
        "      }\n"
        "    }\n\n"
        "    if (Selected != Previous) {\n"
        "      UniXNUUiDrawEntry (Ui, Config, Previous, FALSE);\n"
        "      UniXNUUiDrawEntry (Ui, Config, Selected, TRUE);\n"
        "    }\n\n"
        "    if (RemainingMs < 0) {\n"
        "      UniXNUUiUpdateProgress (Ui, Config, Selected, -1, 0);\n"
        "    }\n"
        "  }",
        "Menu.c follow selected OS with 8s countdown reset, utility pause, Esc pause & Left/Right nav",
    )

    print("ALL UEFI dual-boot patches applied cleanly!")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
