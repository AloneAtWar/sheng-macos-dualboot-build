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
import re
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

    # 1. Copy open-source ShengUfsBlockIoDxe, ShengCoverKeyboardDxe & ShengTouchDxe into uefi-sheng
    drivers_dst = args.uefi / "Platforms/Xiaomi/shengPkg/Drivers"
    for drv in ("ShengUfsBlockIoDxe", "ShengCoverKeyboardDxe"):
        src_dir = args.mccding / "firmware/drivers" / drv
        dst_dir = drivers_dst / drv
        dst_dir.mkdir(parents=True, exist_ok=True)
        for f in src_dir.iterdir():
            if f.is_file() and f.suffix in (".c", ".h", ".inf"):
                shutil.copyfile(f, dst_dir / f.name)
        print(f"[OK]   Copied {drv} -> {dst_dir}")

    touch_src = Path(__file__).resolve().parents[1] / "assets" / "touch-dxe"
    touch_dst = drivers_dst / "ShengTouchDxe"
    touch_dst.mkdir(parents=True, exist_ok=True)
    for f in touch_src.iterdir():
        if f.is_file() and f.suffix in (".c", ".h", ".inf"):
            shutil.copyfile(f, touch_dst / f.name)
    print(f"[OK]   Copied ShengTouchDxe -> {touch_dst}")

    # 2. Wire DXE drivers into sheng.dsc & DXE.inc + Silent Boot (zero debug text & zero SI logo)
    dsc = args.uefi / "Platforms/Xiaomi/shengPkg/sheng.dsc"
    replace_once(
        dsc,
        "  gSiliciumPkgTokenSpaceGuid.PcdFrameBufferDelay|0",
        "  gSiliciumPkgTokenSpaceGuid.PcdFrameBufferDelay|0\n"
        "  gEfiMdePkgTokenSpaceGuid.PcdDebugPrintErrorLevel|0x00000000\n"
        "  gEfiMdePkgTokenSpaceGuid.PcdPlatformBootTimeOut|0",
        "sheng.dsc silent boot (PcdDebugPrintErrorLevel=0, PcdPlatformBootTimeOut=0)",
    )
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
        "  shengPkg/Drivers/ShengCoverKeyboardDxe/ShengCoverKeyboardDxe.inf\n"
        "  shengPkg/Drivers/ShengTouchDxe/ShengTouchDxe.inf",
        "sheng.dsc add ShengCoverKeyboardDxe & ShengTouchDxe",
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
        "  INF shengPkg/Drivers/ShengCoverKeyboardDxe/ShengCoverKeyboardDxe.inf\n"
        "  INF shengPkg/Drivers/ShengTouchDxe/ShengTouchDxe.inf",
        "DXE.inc add ShengCoverKeyboardDxe & ShengTouchDxe",
    )

    # 2a. Silent Boot: suppress FrameBufferSerialPortLib glyph drawing & Silicium BootLogo / combo text
    fb_serial_c = args.uefi / "Silicon/Silicium/SiliciumPkg/Library/FrameBufferSerialPortLib/FrameBufferSerialPortLib.c"
    replace_once(
        fb_serial_c,
        "}\n\nSTATIC\n"
        "VOID\n"
        "LoadGeometry (",
        "}\n\nVOID\n"
        "LoadGeometry (",
        "FrameBufferSerialPortLib make LoadGeometry non-static",
    )
    replace_once(
        fb_serial_c,
        "UINTN\n"
        "EFIAPI\n"
        "SerialPortWrite (\n"
        "  IN UINT8 *Buffer,\n"
        "  IN UINTN  NumberOfBytes)\n"
        "{\n"
        "  EFI_STATUS           Status;\n"
        "  EFI_PHYSICAL_ADDRESS FbBase;\n"
        "  UINT64               FbLength;\n\n"
        "  // Get Frame Buffer Memory\n"
        "  Status = GetFrameBufferMemory (&FbBase, &FbLength);\n"
        "  if (EFI_ERROR (Status)) {\n"
        "    return 0;\n"
        "  }\n\n"
        "  // Use the Geometry of the Frame Buffer that is really scanned out\n"
        "  LoadGeometry (FbBase, FbLength);\n\n"
        "  // Get Interrupts State\n"
        "  BOOLEAN InterruptState = ArmGetInterruptState ();\n\n"
        "  // Disable Interrupts\n"
        "  if (InterruptState) {\n"
        "    ArmDisableInterrupts ();\n"
        "  }\n\n"
        "  // Write Debug Message to Frame Buffer\n"
        "  for (UINTN i = 0; i < NumberOfBytes; i++) {\n"
        "    WriteFrameBuffer (FbBase, FbLength, *Buffer++);\n"
        "  }\n\n"
        "  // Enable Interrupts\n"
        "  if (InterruptState) {\n"
        "    ArmEnableInterrupts ();\n"
        "  }\n\n"
        "  // Flush Frame Buffer\n"
        "  WriteBackInvalidateDataCacheRange ((VOID *)mFbGeometry.Base, (UINTN)FB_PITCH * FB_HEIGHT);\n\n"
        "  return NumberOfBytes;\n"
        "}",
        "UINTN\n"
        "EFIAPI\n"
        "SerialPortWrite (\n"
        "  IN UINT8 *Buffer,\n"
        "  IN UINTN  NumberOfBytes)\n"
        "{\n"
        "  (VOID)Buffer;\n"
        "  return NumberOfBytes;\n"
        "}",
        "FrameBufferSerialPortLib silence framebuffer debug text",
    )

    bm_c = args.uefi / "Silicon/Silicium/SiliciumPkg/Library/BootManagerLib/BootManager.c"
    replace_once(
        bm_c,
        "  // Display Boot Logo\n"
        "  Status = DisplayBootGraphic (BG_SYSTEM_LOGO);\n"
        "  if (EFI_ERROR (Status)) {\n"
        "    DEBUG ((EFI_D_ERROR, \"%a: Failed to Display Boot Logo! Status = %r\\n\", __FUNCTION__, Status));\n"
        "  }",
        "  // Silent Boot: skip Project Silicium SI BootLogo splash.",
        "BootManager.c suppress SI BootLogo splash",
    )
    replace_once(
        bm_c,
        "VOID\n"
        "EFIAPI\n"
        "PlatformBootManagerWaitCallback (IN UINT16 TimeoutRemain)\n"
        "{\n"
        "  EFI_GRAPHICS_OUTPUT_BLT_PIXEL Color;\n\n"
        "  // Verify Combo Message Position\n"
        "  if (XPos == 0 && YPos == 0) {\n"
        "    return;\n"
        "  }\n\n"
        "  // Get Timeout Time\n"
        "  UINT16 Timeout = PcdGet16 (PcdPlatformBootTimeOut);\n\n"
        "  // Check Remaining Timeout\n"
        "  if (TimeoutRemain == Timeout || TimeoutRemain == 0) {\n"
        "    // Set Draw Color\n"
        "    UINT8 DrawColor = (TimeoutRemain == Timeout) ? 0xFF : 0x00;\n\n"
        "    // Set GOP Draw Color\n"
        "    Color.Red = Color.Green = Color.Blue = DrawColor;\n\n"
        "    // Print Combo Message\n"
        "    AsciiPrintXY (XPos, YPos, &Color, NULL, ComboMessage);\n"
        "  }\n"
        "}",
        "VOID\n"
        "EFIAPI\n"
        "PlatformBootManagerWaitCallback (IN UINT16 TimeoutRemain)\n"
        "{\n"
        "  (VOID)TimeoutRemain;\n"
        "}",
        "BootManager.c suppress [Volume Up] Boot Manager text",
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

    # 3. Fix ShengKeyInputDxe.c AddToConIn() multi-instance ConIn bug & Power-key edge-trigger safety
    key_c = args.uefi / "Platforms/Xiaomi/shengPkg/Drivers/ShengKeyInputDxe/ShengKeyInputDxe.c"
    replace_once(
        key_c,
        "STATIC\n"
        "EFI_STATUS\n"
        "EFIAPI\n"
        "KeyReset (\n"
        "  IN EFI_SIMPLE_TEXT_INPUT_PROTOCOL  *This,\n"
        "  IN BOOLEAN                         ExtendedVerification\n"
        "  )\n"
        "{\n"
        "  EFI_TPL  Tpl = gBS->RaiseTPL (TPL_NOTIFY);\n\n"
        "  mHead  = 0;\n"
        "  mCount = 0;\n"
        "  gBS->RestoreTPL (Tpl);\n"
        "  return EFI_SUCCESS;\n"
        "}",
        "STATIC\n"
        "EFI_STATUS\n"
        "EFIAPI\n"
        "KeyReset (\n"
        "  IN EFI_SIMPLE_TEXT_INPUT_PROTOCOL  *This,\n"
        "  IN BOOLEAN                         ExtendedVerification\n"
        "  )\n"
        "{\n"
        "  EFI_TPL  Tpl     = gBS->RaiseTPL (TPL_NOTIFY);\n"
        "  UINT8    Pressed = 0;\n\n"
        "  (VOID)ExtendedVerification;\n"
        "  mHead  = 0;\n"
        "  mCount = 0;\n"
        "  if (sk_sample (&mArbiter, &mKeys, &Pressed) == 0) {\n"
        "    mFilter.last   = Pressed;\n"
        "    mFilter.stable = Pressed;\n"
        "    ZeroMem (mFilter.held, sizeof (mFilter.held));\n"
        "  }\n\n"
        "  gBS->RestoreTPL (Tpl);\n"
        "  if ((This != NULL) && (This->WaitForKey != NULL)) {\n"
        "    (VOID)gBS->CheckEvent (This->WaitForKey);\n"
        "  }\n\n"
        "  return EFI_SUCCESS;\n"
        "}",
        "ShengKeyInputDxe KeyReset re-seed filter from hardware & clear WaitForKey",
    )
    replace_once(
        key_c,
        "  DEBUG ((DEBUG_INFO, \"ShengKeyInput: PON apid %d, volume up apid %d\\n\", mKeys.pon, mKeys.gpio));\n\n"
        "  Status = gBS->CreateEvent (EVT_NOTIFY_WAIT, TPL_NOTIFY, KeyWait, NULL, &mInput.WaitForKey);",
        "  DEBUG ((DEBUG_INFO, \"ShengKeyInput: PON apid %d, volume up apid %d\\n\", mKeys.pon, mKeys.gpio));\n\n"
        "  //\n"
        "  // Seed debounce filter from live hardware state so a Power/Volume key already\n"
        "  // held at driver start cannot enqueue a synthetic press edge on startup.\n"
        "  //\n"
        "  {\n"
        "    UINT8  InitialPressed = 0;\n"
        "    if (sk_sample (&mArbiter, &mKeys, &InitialPressed) == 0) {\n"
        "      mFilter.last   = InitialPressed;\n"
        "      mFilter.stable = InitialPressed;\n"
        "    }\n"
        "  }\n\n"
        "  Status = gBS->CreateEvent (EVT_NOTIFY_WAIT, TPL_NOTIFY, KeyWait, NULL, &mInput.WaitForKey);",
        "ShengKeyInputDxe seed initial key filter from hardware state",
    )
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

    # 3b. Harden ShengCoverKeyboardDxe.c KeyReset() so held keys do not re-fire on ConIn->Reset()
    cover_c = args.uefi / "Platforms/Xiaomi/shengPkg/Drivers/ShengCoverKeyboardDxe/ShengCoverKeyboardDxe.c"
    replace_once(
        cover_c,
        "STATIC\n"
        "EFI_STATUS\n"
        "EFIAPI\n"
        "KeyReset (\n"
        "  IN EFI_SIMPLE_TEXT_INPUT_PROTOCOL  *This,\n"
        "  IN BOOLEAN                         ExtendedVerification\n"
        "  )\n"
        "{\n"
        "  EFI_TPL  Tpl = gBS->RaiseTPL (TPL_NOTIFY);\n\n"
        "  (VOID)This;\n"
        "  (VOID)ExtendedVerification;\n"
        "  mHead  = 0;\n"
        "  mCount = 0;\n"
        "  sc_key_reset (&mKeyState);\n"
        "  gBS->RestoreTPL (Tpl);\n"
        "  return EFI_SUCCESS;\n"
        "}",
        "STATIC\n"
        "EFI_STATUS\n"
        "EFIAPI\n"
        "KeyReset (\n"
        "  IN EFI_SIMPLE_TEXT_INPUT_PROTOCOL  *This,\n"
        "  IN BOOLEAN                         ExtendedVerification\n"
        "  )\n"
        "{\n"
        "  EFI_TPL  Tpl = gBS->RaiseTPL (TPL_NOTIFY);\n\n"
        "  (VOID)ExtendedVerification;\n"
        "  mHead                 = 0;\n"
        "  mCount                = 0;\n"
        "  mKeyState.RepeatUsage = 0;\n"
        "  mKeyState.RepeatTicks = 0;\n"
        "  gBS->RestoreTPL (Tpl);\n"
        "  if ((This != NULL) && (This->WaitForKey != NULL)) {\n"
        "    (VOID)gBS->CheckEvent (This->WaitForKey);\n"
        "  }\n\n"
        "  return EFI_SUCCESS;\n"
        "}",
        "ShengCoverKeyboardDxe KeyReset preserve Held[] & clear WaitForKey",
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

    # 6. Install custom modern UEFI boot menu theme (theme = "modern"), Left/Right nav & Touch support
    modern_src = Path(__file__).resolve().parents[1] / "assets" / "modern-ui"
    for fname in ("UiModern.c", "UiModernFont.h", "UiModernIcons.h", "UiTouchState.h"):
        shutil.copyfile(modern_src / fname, unilib / fname)
        print(f"[OK]   Copied {fname} -> {unilib / fname}")

    replace_once(
        unilib / "UniXNULib.inf",
        "  Ui.c\n  UiOcLike.c\n  Volume.c",
        "  Ui.c\n  UiModern.c\n  UiOcLike.c\n  Volume.c",
        "UniXNULib.inf add UiModern.c",
    )
    replace_once(
        unilib / "UniXNULib.inf",
        "  gEfiSimpleTextInProtocolGuid      ## SOMETIMES_CONSUMES",
        "  gEfiAbsolutePointerProtocolGuid   ## SOMETIMES_CONSUMES\n"
        "  gEfiSimpleTextInProtocolGuid      ## SOMETIMES_CONSUMES",
        "UniXNULib.inf add gEfiAbsolutePointerProtocolGuid",
    )

    replace_once(
        unilib / "Internal.h",
        "#include <Protocol/SimpleTextIn.h>",
        "#include <Protocol/AbsolutePointer.h>\n#include <Protocol/SimpleTextIn.h>",
        "Internal.h include Protocol/AbsolutePointer.h",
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
        "INTN\nUniXNUUiModernHitTest (\n  IN UNIXNU_UI            *Ui,\n  IN CONST UNIXNU_CONFIG  *Config,\n  IN UINTN                X,\n  IN UINTN                Y\n  );\n\n"
        "VOID\nUniXNUUiModernDrawBootSplash (\n  IN UNIXNU_UI           *Ui,\n  IN CONST UNIXNU_ENTRY  *Entry\n  );\n\n"
        "VOID\nUniXNUUiUpdateProgress (\n  IN UNIXNU_UI            *Ui,\n  IN CONST UNIXNU_CONFIG  *Config,\n  IN UINTN                TargetIndex,\n  IN INTN                 RemainingMs,\n  IN INTN                 TotalMs\n  );\n\n"
        "INTN\nUniXNUUiHitTest (\n  IN UNIXNU_UI            *Ui,\n  IN CONST UNIXNU_CONFIG  *Config,\n  IN UINTN                X,\n  IN UINTN                Y\n  );\n\n"
        "VOID\nUniXNUUiDrawBootSplash (\n  IN UNIXNU_UI           *Ui,\n  IN CONST UNIXNU_ENTRY  *Entry\n  );",
        "Internal.h declare UniXNUUiModern*, UniXNUUiUpdateProgress, UniXNUUiHitTest & UniXNUUiDrawBootSplash functions",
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
        "      if (gST->ConOut != NULL) {\n"
        "        gST->ConOut->EnableCursor (gST->ConOut, FALSE);\n"
        "      }\n\n"
        "      if (Ui->Theme == UniXNUThemeModern) {\n"
        "        UniXNUUiModernInit (Config, Ui);\n"
        "      } else if (Ui->Theme == UniXNUThemeOcLike) {\n"
        "        UniXNUUiOcLikeInit (Config, Ui);\n"
        "      } else if (Ui->Portrait) {",
        "Ui.c disable ConOut cursor & dispatch UniXNUUiModernInit",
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
        "}\n\n"
        "INTN\n"
        "UniXNUUiHitTest (\n"
        "  IN UNIXNU_UI            *Ui,\n"
        "  IN CONST UNIXNU_CONFIG  *Config,\n"
        "  IN UINTN                X,\n"
        "  IN UINTN                Y\n"
        "  )\n"
        "{\n"
        "  if ((Ui == NULL) || (Ui->Mode != UniXNUUiGraphics)) {\n"
        "    return -1;\n"
        "  }\n\n"
        "  if (Ui->Theme == UniXNUThemeModern) {\n"
        "    return UniXNUUiModernHitTest (Ui, Config, X, Y);\n"
        "  }\n\n"
        "  return -1;\n"
        "}\n\n"
        "VOID\n"
        "UniXNUUiDrawBootSplash (\n"
        "  IN UNIXNU_UI           *Ui,\n"
        "  IN CONST UNIXNU_ENTRY  *Entry\n"
        "  )\n"
        "{\n"
        "  if ((Ui == NULL) || (Ui->Mode != UniXNUUiGraphics)) {\n"
        "    return;\n"
        "  }\n\n"
        "  if (Ui->Theme == UniXNUThemeModern) {\n"
        "    UniXNUUiModernDrawBootSplash (Ui, Entry);\n"
        "  }\n"
        "}",
        "Ui.c add UniXNUUiUpdateProgress, UniXNUUiHitTest & UniXNUUiDrawBootSplash",
    )

    replace_once(
        unilib / "Menu.c",
        "#include \"Internal.h\"\n",
        "#include \"Internal.h\"\n#include \"UiTouchState.h\"\n",
        "Menu.c include UiTouchState.h",
    )
    replace_once(
        unilib / "Menu.c",
        "#define TICK_MS             100",
        "#define TICK_MS                20\n"
        "#define INSTANT_BOOT_GUARD_MS  300U",
        "Menu.c raise timer refresh to 50 FPS (20 ms) & add 300 ms instant-boot guard",
    )
    replace_once(
        unilib / "Menu.c",
        "STATIC\n"
        "UINTN\n"
        "CountInputDevices (\n"
        "  VOID\n"
        "  )\n"
        "{\n"
        "  EFI_STATUS  Status;\n"
        "  EFI_HANDLE  *Handles;\n"
        "  UINTN       Count;\n"
        "  UINTN       Index;\n"
        "  UINTN       Physical;\n"
        "  VOID        *Path;\n\n"
        "  if (gST->ConIn == NULL) {\n"
        "    return 0;\n"
        "  }\n\n"
        "  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleTextInProtocolGuid, NULL, &Count, &Handles);\n"
        "  if (EFI_ERROR (Status)) {\n"
        "    return 0;\n"
        "  }\n\n"
        "  Physical = 0;\n"
        "  for (Index = 0; Index < Count; Index++) {\n"
        "    if (!EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiDevicePathProtocolGuid, &Path))) {\n"
        "      Physical++;\n"
        "    }\n"
        "  }\n\n"
        "  FreePool (Handles);\n"
        "  return Physical;\n"
        "}",
        "STATIC\n"
        "UINTN\n"
        "CountInputDevices (\n"
        "  VOID\n"
        "  )\n"
        "{\n"
        "  EFI_STATUS  Status;\n"
        "  EFI_HANDLE  *Handles;\n"
        "  UINTN       Count;\n"
        "  UINTN       Index;\n"
        "  UINTN       Physical;\n"
        "  VOID        *Path;\n\n"
        "  Physical = 0;\n"
        "  if (gST->ConIn != NULL) {\n"
        "    Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleTextInProtocolGuid, NULL, &Count, &Handles);\n"
        "    if (!EFI_ERROR (Status)) {\n"
        "      for (Index = 0; Index < Count; Index++) {\n"
        "        if (!EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiDevicePathProtocolGuid, &Path))) {\n"
        "          Physical++;\n"
        "        }\n"
        "      }\n\n"
        "      FreePool (Handles);\n"
        "    }\n"
        "  }\n\n"
        "  Handles = NULL;\n"
        "  Count   = 0;\n"
        "  if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiAbsolutePointerProtocolGuid, NULL, &Count, &Handles))) {\n"
        "    Physical += Count;\n"
        "    FreePool (Handles);\n"
        "  }\n\n"
        "  return Physical;\n"
        "}\n\n"
        "STATIC\n"
        "EFI_ABSOLUTE_POINTER_PROTOCOL *\n"
        "LocateTouchPointer (\n"
        "  VOID\n"
        "  )\n"
        "{\n"
        "  EFI_HANDLE                     *Handles;\n"
        "  UINTN                          Count;\n"
        "  UINTN                          Index;\n"
        "  EFI_ABSOLUTE_POINTER_PROTOCOL  *AbsPtr;\n"
        "  EFI_ABSOLUTE_POINTER_PROTOCOL  *Found;\n\n"
        "  Handles = NULL;\n"
        "  Count   = 0;\n"
        "  Found   = NULL;\n"
        "  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiAbsolutePointerProtocolGuid, NULL, &Count, &Handles))) {\n"
        "    return NULL;\n"
        "  }\n\n"
        "  for (Index = 0; Index < Count; Index++) {\n"
        "    AbsPtr = NULL;\n"
        "    if (!EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiAbsolutePointerProtocolGuid, (VOID **)&AbsPtr)) &&\n"
        "        (AbsPtr != NULL) && (AbsPtr->GetState != NULL) && (AbsPtr->Mode != NULL) &&\n"
        "        (AbsPtr->Mode->AbsoluteMaxX > AbsPtr->Mode->AbsoluteMinX) &&\n"
        "        (AbsPtr->Mode->AbsoluteMaxY > AbsPtr->Mode->AbsoluteMinY))\n"
        "    {\n"
        "      Found = AbsPtr;\n"
        "      break;\n"
        "    }\n"
        "  }\n\n"
        "  FreePool (Handles);\n"
        "  if ((Found != NULL) && (Found->Reset != NULL)) {\n"
        "    (VOID)Found->Reset (Found, FALSE);\n"
        "  }\n\n"
        "  return Found;\n"
        "}\n\n"
        "STATIC\n"
        "BOOLEAN\n"
        "MapAbsoluteToScreen (\n"
        "  IN  CONST UNIXNU_UI                  *Ui,\n"
        "  IN  CONST EFI_ABSOLUTE_POINTER_MODE  *Mode,\n"
        "  IN  CONST EFI_ABSOLUTE_POINTER_STATE *State,\n"
        "  OUT UINTN                            *ScreenX,\n"
        "  OUT UINTN                            *ScreenY\n"
        "  )\n"
        "{\n"
        "  UINT64  SpanX;\n"
        "  UINT64  SpanY;\n"
        "  UINT64  RelX;\n"
        "  UINT64  RelY;\n\n"
        "  if ((Ui == NULL) || (Mode == NULL) || (State == NULL) || (Ui->Width == 0U) || (Ui->Height == 0U)) {\n"
        "    return FALSE;\n"
        "  }\n\n"
        "  SpanX = (Mode->AbsoluteMaxX > Mode->AbsoluteMinX) ? (Mode->AbsoluteMaxX - Mode->AbsoluteMinX) : 0ULL;\n"
        "  SpanY = (Mode->AbsoluteMaxY > Mode->AbsoluteMinY) ? (Mode->AbsoluteMaxY - Mode->AbsoluteMinY) : 0ULL;\n"
        "  if ((SpanX == 0ULL) || (SpanY == 0ULL)) {\n"
        "    return FALSE;\n"
        "  }\n\n"
        "  RelX = (State->CurrentX > Mode->AbsoluteMinX) ? (State->CurrentX - Mode->AbsoluteMinX) : 0ULL;\n"
        "  RelY = (State->CurrentY > Mode->AbsoluteMinY) ? (State->CurrentY - Mode->AbsoluteMinY) : 0ULL;\n"
        "  if (RelX >= SpanX) {\n"
        "    RelX = SpanX - 1ULL;\n"
        "  }\n\n"
        "  if (RelY >= SpanY) {\n"
        "    RelY = SpanY - 1ULL;\n"
        "  }\n\n"
        "  *ScreenX = (UINTN)((RelX * (UINT64)Ui->Width) / SpanX);\n"
        "  *ScreenY = (UINTN)((RelY * (UINT64)Ui->Height) / SpanY);\n"
        "  return TRUE;\n"
        "}",
        "Menu.c count AbsolutePointer input devices & add touch helpers",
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
        "Menu.c show active countdown target title",
    )
    replace_once(
        unilib / "Menu.c",
        "  EFI_EVENT      Events[2];",
        "  EFI_EVENT                      Events[3];\n"
        "  EFI_ABSOLUTE_POINTER_PROTOCOL  *AbsPtr;\n"
        "  UINTN                          ConInEventIdx;\n"
        "  UINTN                          TouchEventIdx;\n"
        "  UNIXNU_TOUCH_TAP_STATE         TouchTap;",
        "Menu.c add AbsolutePointer event & tap state locals",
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
        "  UINT32         MenuElapsedMs;\n"
        "  INTN           RemainingMs;\n"
        "  INTN           TotalMs;\n"
        "  UINTN          CountdownTarget;\n"
        "  UINTN          LastShownTarget;\n"
        "  UINTN          RotateMs;\n"
        "  UINTN          RotateAccum;\n"
        "  INTN           LastShownSecond;",
        "Menu.c add countdown pause, target & post-draw guard tracking locals",
    )
    replace_once(
        unilib / "Menu.c",
        "  RotateMs = Config->RotateSeconds * 1000;",
        "  TotalMs         = (RemainingMs > 0) ? RemainingMs : 0;\n"
        "  CountdownTarget = Config->DefaultIndex;\n"
        "  RotateMs        = Config->RotateSeconds * 1000;",
        "Menu.c initialize TotalMs & CountdownTarget",
    )
    replace_once(
        unilib / "Menu.c",
        "  EventCount = 0;\n"
        "  Events[EventCount++] = Timer;\n"
        "  if (gST->ConIn != NULL) {\n"
        "    Events[EventCount++] = gST->ConIn->WaitForKey;\n"
        "  }",
        "  AbsPtr        = LocateTouchPointer ();\n"
        "  ConInEventIdx = (UINTN)-1;\n"
        "  TouchEventIdx = (UINTN)-1;\n"
        "  UniXNUTouchInit (&TouchTap);\n\n"
        "  EventCount = 0;\n"
        "  Events[EventCount++] = Timer;\n"
        "  if (gST->ConIn != NULL) {\n"
        "    ConInEventIdx        = EventCount;\n"
        "    Events[EventCount++] = gST->ConIn->WaitForKey;\n"
        "  }\n\n"
        "  if ((AbsPtr != NULL) && (AbsPtr->WaitForInput != NULL)) {\n"
        "    TouchEventIdx        = EventCount;\n"
        "    Events[EventCount++] = AbsPtr->WaitForInput;\n"
        "  }",
        "Menu.c register AbsolutePointer WaitForInput event",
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
        "  //\n"
        "  // Flush buffered pre-menu keys & touches right after Frame 0 draw so residual\n"
        "  // keyboard/power-key input during wallpaper decode cannot instant-boot Entry 0.\n"
        "  //\n"
        "  if (gST->ConIn != NULL) {\n"
        "    EFI_INPUT_KEY  DrainKey;\n"
        "    UINTN          DrainIdx;\n\n"
        "    if (gST->ConIn->Reset != NULL) {\n"
        "      (VOID)gST->ConIn->Reset (gST->ConIn, FALSE);\n"
        "    }\n\n"
        "    if (gST->ConIn->ReadKeyStroke != NULL) {\n"
        "      for (DrainIdx = 0;\n"
        "           (DrainIdx < 64U) && (gST->ConIn->ReadKeyStroke (gST->ConIn, &DrainKey) == EFI_SUCCESS);\n"
        "           DrainIdx++)\n"
        "      {\n"
        "      }\n"
        "    }\n"
        "  }\n\n"
        "  if ((AbsPtr != NULL) && (AbsPtr->Reset != NULL)) {\n"
        "    (VOID)AbsPtr->Reset (AbsPtr, FALSE);\n"
        "  }\n\n"
        "  UserActive      = FALSE;\n"
        "  ExplicitPaused  = FALSE;\n"
        "  MenuElapsedMs   = 0U;\n"
        "  Previous        = Selected;\n"
        "  RotateAccum     = 0;\n"
        "  LastShownSecond = -2;\n"
        "  LastShownTarget = (UINTN)-1;\n"
        "  for ( ; ;) {\n"
        "    INTN  Second = (ExplicitPaused || (RemainingMs < 0)) ? -1 : (RemainingMs + 999) / 1000;\n\n"
        "    if (!ExplicitPaused && (TotalMs > 0) && (RemainingMs >= 0)) {\n"
        "      UniXNUUiUpdateProgress (Ui, Config, CountdownTarget, RemainingMs, TotalMs);\n"
        "    }\n\n"
        "    if ((Second != LastShownSecond) || (!ExplicitPaused && (RemainingMs >= 0) && (CountdownTarget != LastShownTarget))) {\n"
        "      DrawCountdown (Ui, Config, CountdownTarget, ExplicitPaused ? -1 : RemainingMs, HasInput);\n"
        "      LastShownSecond = Second;\n"
        "      LastShownTarget = CountdownTarget;\n"
        "    }\n\n"
        "    Status = gBS->WaitForEvent (EventCount, Events, &Signaled);\n"
        "    if (EFI_ERROR (Status)) {\n"
        "      break;\n"
        "    }\n\n"
        "    Previous = Selected;\n"
        "    if (Signaled == 0) {\n"
        "      if (MenuElapsedMs < INSTANT_BOOT_GUARD_MS) {\n"
        "        MenuElapsedMs += TICK_MS;\n"
        "      }\n\n"
        "      UniXNUTouchTick (&TouchTap, TICK_MS);\n\n"
        "      if (!ExplicitPaused && (RemainingMs > 0)) {\n"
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
        "    } else if (Signaled == ConInEventIdx) {\n"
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
        "        NavKey = TRUE;\n"
        "      } else if ((Key.UnicodeChar >= L'1') && (Key.UnicodeChar <= L'9') && ((UINTN)(Key.UnicodeChar - L'1') < Count)) {\n"
        "        if (MenuElapsedMs < INSTANT_BOOT_GUARD_MS) {\n"
        "          UniXNULog (\"menu: ignored early key %c at %u ms\", Key.UnicodeChar, MenuElapsedMs);\n"
        "          continue;\n"
        "        }\n\n"
        "        Selected = Key.UnicodeChar - L'1';\n"
        "        UniXNULog (\"menu: key %c, booting %u\", Key.UnicodeChar, (UINT32)Selected);\n"
        "        break;\n"
        "      } else if ((Key.UnicodeChar == CHAR_CARRIAGE_RETURN) || (Key.UnicodeChar == CHAR_LINEFEED) ||\n"
        "                 (Key.UnicodeChar == L' ') || (Key.ScanCode == SCAN_SUSPEND))\n"
        "      {\n"
        "        if (MenuElapsedMs < INSTANT_BOOT_GUARD_MS) {\n"
        "          UniXNULog (\"menu: ignored early confirm at %u ms\", MenuElapsedMs);\n"
        "          continue;\n"
        "        }\n\n"
        "        if (!UserActive) {\n"
        "          Selected = Config->DefaultIndex;\n"
        "        }\n\n"
        "        UniXNULog (\"menu: enter, booting %u\", (UINT32)Selected);\n"
        "        break;\n"
        "      }\n\n"
        "      if (NavKey) {\n"
        "        UserActive     = TRUE;\n"
        "        ExplicitPaused = TRUE;\n"
        "        if (RemainingMs >= 0) {\n"
        "          RemainingMs     = -1;\n"
        "          LastShownSecond = -2;\n"
        "        }\n"
        "      }\n"
        "    }\n\n"
        "    if ((AbsPtr != NULL) && ((Signaled == 0) || (Signaled == TouchEventIdx))) {\n"
        "      EFI_ABSOLUTE_POINTER_STATE  TouchState;\n"
        "      BOOLEAN                     TouchBoot = FALSE;\n\n"
        "      while (!EFI_ERROR (AbsPtr->GetState (AbsPtr, &TouchState))) {\n"
        "        UINTN                Tx = 0;\n"
        "        UINTN                Ty = 0;\n"
        "        INTN                 Hit;\n"
        "        BOOLEAN              IsDown;\n"
        "        UINTN                Target;\n"
        "        UNIXNU_TOUCH_ACTION  Act;\n\n"
        "        if (!MapAbsoluteToScreen (Ui, AbsPtr->Mode, &TouchState, &Tx, &Ty)) {\n"
        "          continue;\n"
        "        }\n\n"
        "        IsDown = ((TouchState.ActiveButtons & EFI_ABSP_TouchActive) != 0U);\n"
        "        Hit    = UniXNUUiHitTest (Ui, Config, Tx, Ty);\n"
        "        Target = Selected;\n"
        "        Act    = UniXNUTouchStep (&TouchTap, IsDown, Hit, Selected, Count, &Target);\n"
        "        if (Act == UniXNUTouchSelect) {\n"
        "          UserActive     = TRUE;\n"
        "          ExplicitPaused = TRUE;\n"
        "          Selected       = Target;\n"
        "          if (RemainingMs >= 0) {\n"
        "            RemainingMs     = -1;\n"
        "            LastShownSecond = -2;\n"
        "          }\n"
        "        } else if (Act == UniXNUTouchBoot) {\n"
        "          if (MenuElapsedMs < INSTANT_BOOT_GUARD_MS) {\n"
        "            UniXNULog (\"menu: ignored early touch boot at %u ms\", MenuElapsedMs);\n"
        "            continue;\n"
        "          }\n\n"
        "          UserActive     = TRUE;\n"
        "          ExplicitPaused = TRUE;\n"
        "          Selected       = Target;\n"
        "          UniXNULog (\"menu: touch boot %u\", (UINT32)Selected);\n"
        "          TouchBoot = TRUE;\n"
        "          break;\n"
        "        } else if (Act == UniXNUTouchPause) {\n"
        "          if (!UserActive) {\n"
        "            UserActive = TRUE;\n"
        "            Selected   = Config->DefaultIndex;\n"
        "          }\n\n"
        "          ExplicitPaused = TRUE;\n"
        "          if (RemainingMs >= 0) {\n"
        "            RemainingMs     = -1;\n"
        "            LastShownSecond = -2;\n"
        "          }\n"
        "        }\n"
        "      }\n\n"
        "      if (TouchBoot) {\n"
        "        break;\n"
        "      }\n"
        "    }\n\n"
        "    if (ExplicitPaused || (RemainingMs < 0)) {\n"
        "      UniXNUUiUpdateProgress (Ui, Config, Selected, -1, 0);\n"
        "    }\n\n"
        "    if (Selected != Previous) {\n"
        "      UniXNUUiDrawEntry (Ui, Config, Previous, FALSE);\n"
        "      UniXNUUiDrawEntry (Ui, Config, Selected, TRUE);\n"
        "    }\n"
        "  }\n\n"
        "  if (Selected != Previous) {\n"
        "    UniXNUUiUpdateProgress (Ui, Config, Selected, -1, 0);\n"
        "    UniXNUUiDrawEntry (Ui, Config, Previous, FALSE);\n"
        "    UniXNUUiDrawEntry (Ui, Config, Selected, TRUE);\n"
        "  }",
        "Menu.c flush ConIn/Touch post-Frame-0, add 300ms instant-boot guard, permanently stop countdown on manual selection, Left/Right nav & touch",
    )

    # 7. Switch immediately to pure-black Retina Apple splash for XNU (macOS) in modern theme,
    #    and keep clean "Loading/Starting <Title>..." transition for non-XNU entries/other themes.
    replace_once(
        unilib / "Main.c",
        "    Status = UniXNUBootEntry (ImageHandle, &Config, &BootCopy);",
        "    if (Ui.Mode == UniXNUUiGraphics) {\n"
        "      if ((Ui.Theme == UniXNUThemeModern) && (Entry->Type == UniXNUEntryXnu)) {\n"
        "        UniXNUUiDrawBootSplash (&Ui, Entry);\n"
        "      } else if (!((Entry->Type == UniXNUEntryAction) && (Entry->Action == UniXNUActionExit))) {\n"
        "        CHAR16  StatusLine[128];\n\n"
        "        UniXNUUiUpdateProgress (&Ui, &Config, Index, -1, 0);\n"
        "        if (Entry->Type == UniXNUEntryAction) {\n"
        "          UnicodeSPrint (StatusLine, sizeof (StatusLine), L\"Starting %s...\", Entry->Title);\n"
        "        } else {\n"
        "          UnicodeSPrint (StatusLine, sizeof (StatusLine), L\"Loading %s...\", Entry->Title);\n"
        "        }\n\n"
        "        UniXNUUiDrawStatus (&Ui, 0, StatusLine);\n"
        "      }\n"
        "    }\n\n"
        "    Status = UniXNUBootEntry (ImageHandle, &Config, &BootCopy);",
        "Main.c draw native Apple boot splash for XNU in modern theme & transition status otherwise",
    )

    # 8. Silence DarwinBoot normal-path Print() calls (route to DEBUG_INFO) so GraphicsConsoleDxe
    #    never stamps a black text overlay box over our modern aurora UI during successful kernel
    #    loading, while preserving all fatal error/refusal Print() & DiagDraw() diagnostics.
    darwin_c = args.unixnu / "drivers/DarwinBoot/DarwinBootPkg/Driver/DarwinBoot.c"
    darwin_normal_prints = [
        (
            '          Print (L"DARWINBOOT: window auto 0x%lx (config 0x%lx, high 0x%lx..0x%lx usable 0x%lx)\\n",\n'
            '                 (UINT64)WindowSize, (UINT64)ConfigWindowSize, (UINT64)HighMin, (UINT64)HighMax, (UINT64)HighUsable);',
            '          DEBUG ((DEBUG_INFO, "DARWINBOOT: window auto 0x%lx (config 0x%lx, high 0x%lx..0x%lx usable 0x%lx)\\n",\n'
            '                 (UINT64)WindowSize, (UINT64)ConfigWindowSize, (UINT64)HighMin, (UINT64)HighMax, (UINT64)HighUsable));',
            "DarwinBoot.c silence window auto info",
        ),
        (
            '      Print (L"DARWINBOOT: window auto 0x%lx failed (%r), falling back to config 0x%lx\\n",\n'
            '             (UINT64)WindowSize, Status, (UINT64)ConfigWindowSize);',
            '      DEBUG ((DEBUG_INFO, "DARWINBOOT: window auto 0x%lx failed (%r), falling back to config 0x%lx\\n",\n'
            '             (UINT64)WindowSize, Status, (UINT64)ConfigWindowSize));',
            "DarwinBoot.c silence window auto fallback info",
        ),
        (
            '  Print (L"DARWINBOOT: ARM64 va=0x%lx pa=0x%lx args=0x%lx entry=0x%lx owned=0x%lx\\n",\n'
            '         Kernel.Base, Address, ArgsAddress, Address + Kernel.Entry - Kernel.Base, (UINT64)WindowSize);',
            '  DEBUG ((DEBUG_INFO, "DARWINBOOT: ARM64 va=0x%lx pa=0x%lx args=0x%lx entry=0x%lx owned=0x%lx\\n",\n'
            '         Kernel.Base, Address, ArgsAddress, Address + Kernel.Entry - Kernel.Base, (UINT64)WindowSize));',
            "DarwinBoot.c silence ARM64 address summary",
        ),
        (
            '    Print (L"DARWINBOOT: payload disk not located; disabling outside-bs for safety\\n");',
            '    DEBUG ((DEBUG_INFO, "DARWINBOOT: payload disk not located; disabling outside-bs for safety\\n"));',
            "DarwinBoot.c silence payload disk fallback info",
        ),
        (
            '    Print (L"DARWINBOOT: payload disk 0x%lx + 0x%lx type %d state %x usable 0x%lx\\n",\n'
            '           Inputs[DARWIN_INPUT_PAYLOAD_DISK].Base, Inputs[DARWIN_INPUT_PAYLOAD_DISK].Size, (INT32)Inputs[DARWIN_INPUT_PAYLOAD_DISK].Type,\n'
            '           Inputs[DARWIN_INPUT_PAYLOAD_DISK].State, Inputs[DARWIN_INPUT_PAYLOAD_DISK].Usable);',
            '    DEBUG ((DEBUG_INFO, "DARWINBOOT: payload disk 0x%lx + 0x%lx type %d state %x usable 0x%lx\\n",\n'
            '           Inputs[DARWIN_INPUT_PAYLOAD_DISK].Base, Inputs[DARWIN_INPUT_PAYLOAD_DISK].Size, (INT32)Inputs[DARWIN_INPUT_PAYLOAD_DISK].Type,\n'
            '           Inputs[DARWIN_INPUT_PAYLOAD_DISK].State, Inputs[DARWIN_INPUT_PAYLOAD_DISK].Usable));',
            "DarwinBoot.c silence payload disk info",
        ),
        (
            '    Print (L"DARWINBOOT: initrd buffer 0x%lx + 0x%lx type %d state %x usable 0x%lx\\n",\n'
            '           Inputs[DARWIN_INPUT_INITRD].Base, Inputs[DARWIN_INPUT_INITRD].Size, (INT32)Inputs[DARWIN_INPUT_INITRD].Type,\n'
            '           Inputs[DARWIN_INPUT_INITRD].State, Inputs[DARWIN_INPUT_INITRD].Usable);',
            '    DEBUG ((DEBUG_INFO, "DARWINBOOT: initrd buffer 0x%lx + 0x%lx type %d state %x usable 0x%lx\\n",\n'
            '           Inputs[DARWIN_INPUT_INITRD].Base, Inputs[DARWIN_INPUT_INITRD].Size, (INT32)Inputs[DARWIN_INPUT_INITRD].Type,\n'
            '           Inputs[DARWIN_INPUT_INITRD].State, Inputs[DARWIN_INPUT_INITRD].Usable));',
            "DarwinBoot.c silence initrd buffer info",
        ),
        (
            '    Print (L"DARWINBOOT: free memory outside the window: %lu ranges of %lu, 0x%lx bytes (fdt=0x%lx bs=%u splash-tail=0x%lx pil=0x%lx)\\n",\n'
            '           (UINT64)OutsideCount, (UINT64)OutsideCapacity, OutsideBytes, FirmwareFdt,\n'
            '           OutsideBootServices ? 1U : 0U, SplashTailBytes, UnusedPilBytes);',
            '    DEBUG ((DEBUG_INFO, "DARWINBOOT: free memory outside the window: %lu ranges of %lu, 0x%lx bytes (fdt=0x%lx bs=%u splash-tail=0x%lx pil=0x%lx)\\n",\n'
            '           (UINT64)OutsideCount, (UINT64)OutsideCapacity, OutsideBytes, FirmwareFdt,\n'
            '           OutsideBootServices ? 1U : 0U, SplashTailBytes, UnusedPilBytes));',
            "DarwinBoot.c silence free memory outside window summary",
        ),
        (
            '        Print (L"DARWINBOOT: dxe-hole 0x%lx + 0x%lx type=%u\\n", DStart, DEnd - DStart, Desc->Type);',
            '        DEBUG ((DEBUG_INFO, "DARWINBOOT: dxe-hole 0x%lx + 0x%lx type=%u\\n", DStart, DEnd - DStart, Desc->Type));',
            "DarwinBoot.c silence dxe-hole info",
        ),
        (
            '      Print (L"DARWINBOOT: outside 0x%lx + 0x%lx\\n",\n'
            '             DarwinRangeBase ((UINT8 *)(UINTN)(TreeAddress + OutsideOffset), Index),\n'
            '             DarwinRangeSize ((UINT8 *)(UINTN)(TreeAddress + OutsideOffset), Index));',
            '      DEBUG ((DEBUG_INFO, "DARWINBOOT: outside 0x%lx + 0x%lx\\n",\n'
            '             DarwinRangeBase ((UINT8 *)(UINTN)(TreeAddress + OutsideOffset), Index),\n'
            '             DarwinRangeSize ((UINT8 *)(UINTN)(TreeAddress + OutsideOffset), Index)));',
            "DarwinBoot.c silence outside range info",
        ),
        (
            '    Print (L"DARWINBOOT: window head=0x%lx usable=0x%lx excluded ranges=%lu of %lu\\n",\n'
            '           HeadSize, Args->MemorySizeActual, (UINT64)ExcludedCount, (UINT64)ExcludedCapacity);',
            '    DEBUG ((DEBUG_INFO, "DARWINBOOT: window head=0x%lx usable=0x%lx excluded ranges=%lu of %lu\\n",\n'
            '           HeadSize, Args->MemorySizeActual, (UINT64)ExcludedCount, (UINT64)ExcludedCapacity));',
            "DarwinBoot.c silence window head summary",
        ),
        (
            '      Print (L"DARWINBOOT: excluded 0x%lx + 0x%lx\\n", DarwinRangeBase (Excluded, Index), DarwinRangeSize (Excluded, Index));',
            '      DEBUG ((DEBUG_INFO, "DARWINBOOT: excluded 0x%lx + 0x%lx\\n", DarwinRangeBase (Excluded, Index), DarwinRangeSize (Excluded, Index)));',
            "DarwinBoot.c silence excluded range info",
        ),
        (
            '  Print (L"DARWINBOOT: video base=0x%lx display=%lu row=%lu width=%lu height=%lu depth=%lu\\n",\n'
            '         Video[0], Video[1], Video[2], Video[3], Video[4], Video[5]);',
            '  DEBUG ((DEBUG_INFO, "DARWINBOOT: video base=0x%lx display=%lu row=%lu width=%lu height=%lu depth=%lu\\n",\n'
            '         Video[0], Video[1], Video[2], Video[3], Video[4], Video[5]));',
            "DarwinBoot.c silence video geometry info",
        ),
        (
            '  Print (L"DARWINBOOT: command line: %a\\n", CommandLine);',
            '  DEBUG ((DEBUG_INFO, "DARWINBOOT: command line: %a\\n", CommandLine));',
            "DarwinBoot.c silence command line info",
        ),
        (
            '  Print (L"DARWINBOOT: inputs validated; exiting boot services\\n");',
            '  DEBUG ((DEBUG_INFO, "DARWINBOOT: inputs validated; exiting boot services\\n"));',
            "DarwinBoot.c silence exiting boot services info",
        ),
        (
            '    Print (L"DARWINBOOT: loader v2 installed EL%u\\n", (UINT32)(DarwinCurrentEl () >> 2));',
            '    DEBUG ((DEBUG_INFO, "DARWINBOOT: loader v2 installed EL%u\\n", (UINT32)(DarwinCurrentEl () >> 2)));',
            "DarwinBoot.c silence loader v2 installed info",
        ),
    ]
    for old_s, new_s, label in darwin_normal_prints:
        replace_once(darwin_c, old_s, new_s, label)

    remaining_prints = [
        line.strip()
        for line in darwin_c.read_text(encoding="utf-8").splitlines()
        if re.search(r"\bPrint\s*\(", line)
    ]
    expected_error_markers = (
        "attr %lx size %lu limit %lu",
        "unsupported inputs or exception level",
        "ramdisk layout rejected",
        "boot args rejected",
        "used %lu window %lu kernel %lu ramdisk %lu",
        "boot refused:",
    )
    if len(remaining_prints) != len(expected_error_markers) or not all(
        any(m in line for m in expected_error_markers) for line in remaining_prints
    ):
        raise SystemExit(
            "ERROR: unexpected Print() calls remaining in DarwinBoot.c:\n"
            + "\n".join(remaining_prints)
        )
    print(f"[OK]   DarwinBoot.c verified: 15 normal-path Print() silenced, {len(remaining_prints)} error/refusal Print() preserved")

    # 9. Remove DarwinBoot Entry.S Slot 0 bottom-right green square (0xFF00FF00) so the pure-black
    #    Retina Apple splash hands off seamlessly to macOS while preserving all cache/MMU shutdown steps.
    darwin_entry_s = args.unixnu / "drivers/DarwinBoot/DarwinBootPkg/Driver/Entry.S"
    replace_once(
        darwin_entry_s,
        "  // Paint and flush a 24x24 green square (BGRA 0xFF00FF00) in the bottom-right\n"
        "  // corner (slot 0 of 3: x=width-120, y=height-48; 12px gap, 24px edge margin)\n"
        "  // before cache maintenance, MMU shutdown and the branch to the kernel.\n"
        "  cbz x4, 2f\n"
        "  ldr x9, [x0, #0x38]\n"
        "  cbz x9, 2f\n"
        "  ldr x10, [x0, #0x40]\n"
        "  ldr x11, [x0, #0x48]\n"
        "  subs x10, x10, #120\n"
        "  b.lo 2f\n"
        "  subs x11, x11, #48\n"
        "  b.lo 2f\n"
        "  madd x11, x11, x9, x4\n"
        "  add x11, x11, x10, lsl #2\n"
        "  mov w12, #0xFF00\n"
        "  movk w12, #0xFF00, lsl #16\n"
        "  mov x10, #24\n"
        "3:\n"
        "  mov x13, #96\n"
        "4:\n"
        "  subs x13, x13, #4\n"
        "  str w12, [x11, x13]\n"
        "  b.ne 4b\n"
        "  dsb sy\n"
        "  bic x14, x11, x7\n"
        "  add x15, x11, #96\n"
        "5:\n"
        "  dc civac, x14\n"
        "  add x14, x14, x6\n"
        "  cmp x14, x15\n"
        "  b.lo 5b\n"
        "  add x11, x11, x9\n"
        "  subs x10, x10, #1\n"
        "  b.ne 3b\n"
        "  dsb sy\n"
        "2:\n"
        "  add x5, x2, x3",
        "  // Silent Boot: skip Slot 0 bottom-right green square diagnostic overlay so the\n"
        "  // pure-black Retina Apple splash transitions cleanly into macOS.\n"
        "2:\n"
        "  add x5, x2, x3",
        "Entry.S remove bottom-right Slot 0 green square",
    )
    entry_s_text = darwin_entry_s.read_text(encoding="utf-8")
    if "0xFF00" in entry_s_text:
        raise SystemExit("ERROR: unexpected green square constant 0xFF00 still present in Entry.S")
    for required_asm in (
        "msr daifset, #15",
        "mrs x6, ctr_el0",
        "dc civac, x4",
        "ic iallu",
        "mrs x4, sctlr_el1",
        "tlbi vmalle1",
        "br x1",
    ):
        if required_asm not in entry_s_text:
            raise SystemExit(f"ERROR: Entry.S missing critical instruction: {required_asm}")
    print("[OK]   Entry.S verified: Slot 0 green square removed, all cache/MMU/branch steps intact")

    print("ALL UEFI dual-boot patches applied cleanly!")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
