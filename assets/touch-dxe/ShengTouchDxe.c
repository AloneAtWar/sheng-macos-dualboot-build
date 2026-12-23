/** @file
  Open-source, fail-safe Novatek NT36532E touchscreen DXE driver for Xiaomi
  Pad 6S Pro (sheng, SM8550 QUP1 SE4 SPI4).

  Architecture:
    - Loads user-extracted Novatek firmware dynamically from ESP at runtime
      (\EFI\UniXNU\novatek_nt36532_n81a_fw_csot.bin or \EFI\UniXNU\touch_fw.bin).
    - 100% fail-safe: if firmware is absent or fails header validation, exits
      cleanly without touching GCC clocks, TLMM pins, SMMU, or QUP1 SE4.
    - Supports SM8550 QUP1 SE4 polled SE DMA (required when FIFO_IF_DISABLE=1)
      via apps_smmu stream 0xA3 sharing the last bypass bank with UFS (0x60),
      with automatic polled FIFO fallback if FIFO_IF_DISABLE=0.
    - Pure integer THP 40x60 capacitance matrix processing (zero floats).
    - Publishes standard EFI_ABSOLUTE_POINTER_PROTOCOL (3048x2032 landscape).
    - Quiesces NT36532E, GENI SE4, TLMM IRQ, and SMMU slot on ExitBootServices.
    - Completely silent on ConOut; records compact status in volatile EFI
      variable "ShengTouchDiag".

  Copyright (c) 2026, AloneAtWar / sheng-macos-dualboot contributors.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DevicePathLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiDriverEntryPoint.h>
#include <Library/UefiLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Protocol/AbsolutePointer.h>
#include <Protocol/DevicePath.h>
#include <Protocol/SimpleFileSystem.h>
#include <Guid/EventGroup.h>
#include <Guid/FileInfo.h>

#include "ShengTouchCore.h"

// ---------------------------------------------------------------------------
// GENI SE4 SPI registers
// ---------------------------------------------------------------------------

#define QUPV3_HW_VER_REG          0x004U

#define GENI_FORCE_DEFAULT_REG    0x020U
#define GENI_OUTPUT_CTRL          0x024U
#define SE_GENI_CGC_CTRL          0x028U
#define SE_GENI_STATUS            0x040U
#define GENI_SER_M_CLK_CFG        0x048U
#define GENI_IF_DISABLE_RO        0x064U
#define GENI_FW_REVISION_RO       0x068U
#define SE_GENI_CLK_SEL           0x07CU
#define SE_SPI_CPHA               0x224U
#define SE_SPI_LOOPBACK           0x22CU
#define SE_SPI_CPOL               0x230U
#define SE_SPI_DEMUX_OUTPUT_INV   0x24CU
#define SE_SPI_DEMUX_SEL          0x250U
#define SE_GENI_BYTE_GRAN         0x254U
#define SE_GENI_DMA_MODE_EN       0x258U
#define SE_SPI_TRANS_CFG          0x25CU
#define SE_GENI_TX_PACKING_CFG0   0x260U
#define SE_GENI_TX_PACKING_CFG1   0x264U
#define SE_SPI_WORD_LEN           0x268U
#define SE_SPI_TX_TRANS_LEN       0x26CU
#define SE_SPI_RX_TRANS_LEN       0x270U
#define SE_GENI_RX_PACKING_CFG0   0x284U
#define SE_GENI_RX_PACKING_CFG1   0x288U
#define SE_GENI_M_CMD0            0x600U
#define SE_GENI_M_CMD_CTRL_REG    0x604U
#define SE_GENI_M_IRQ_STATUS      0x610U
#define SE_GENI_M_IRQ_EN          0x614U
#define SE_GENI_M_IRQ_CLEAR       0x618U
#define SE_GENI_S_IRQ_EN          0x644U
#define SE_GENI_S_IRQ_CLEAR       0x648U
#define SE_GENI_TX_FIFO           0x700U
#define SE_GENI_RX_FIFO           0x780U
#define SE_GENI_TX_FIFO_STATUS    0x800U
#define SE_GENI_RX_FIFO_STATUS    0x804U
#define SE_GENI_TX_WATERMARK      0x80CU
#define SE_GENI_RX_WATERMARK      0x810U
#define SE_GENI_RX_RFR_WATERMARK  0x814U
#define SE_DMA_TX_PTR_L           0xC30U
#define SE_DMA_TX_PTR_H           0xC34U
#define SE_DMA_TX_ATTR            0xC38U
#define SE_DMA_TX_LEN             0xC3CU
#define SE_DMA_TX_IRQ_STAT        0xC40U
#define SE_DMA_TX_IRQ_CLR         0xC44U
#define SE_DMA_TX_IRQ_EN_SET      0xC4CU
#define SE_DMA_TX_FSM_RST         0xC58U
#define SE_DMA_RX_PTR_L           0xD30U
#define SE_DMA_RX_PTR_H           0xD34U
#define SE_DMA_RX_ATTR            0xD38U
#define SE_DMA_RX_LEN             0xD3CU
#define SE_DMA_RX_IRQ_STAT        0xD40U
#define SE_DMA_RX_IRQ_CLR         0xD44U
#define SE_DMA_RX_IRQ_EN_SET      0xD4CU
#define SE_DMA_RX_FSM_RST         0xD58U
#define SE_GSI_EVENT_EN           0xE18U
#define SE_IRQ_EN                 0xE1CU
#define SE_HW_PARAM_0             0xE24U
#define SE_DMA_GENERAL_CFG        0xE30U

#define GENI_M_CMD_DONE           (1U << 0)
#define GENI_M_CMD_OVERRUN        (1U << 1)
#define GENI_M_ILLEGAL_CMD        (1U << 2)
#define GENI_M_CMD_FAILURE        (1U << 3)
#define GENI_M_CMD_CANCEL_DONE    (1U << 4)
#define GENI_M_CMD_ABORT_DONE     (1U << 5)
#define GENI_M_RX_FIFO_RD_ERR     (1U << 24)
#define GENI_M_RX_FIFO_WR_ERR     (1U << 25)
#define GENI_M_RX_FIFO_WM         (1U << 26)
#define GENI_M_RX_FIFO_LAST       (1U << 27)
#define GENI_M_TX_FIFO_RD_ERR     (1U << 28)
#define GENI_M_TX_FIFO_WR_ERR     (1U << 29)
#define GENI_M_TX_FIFO_WM         (1U << 30)
#define GENI_M_ERRORS             (GENI_M_CMD_OVERRUN | GENI_M_ILLEGAL_CMD | GENI_M_CMD_FAILURE | \
                                   GENI_M_RX_FIFO_RD_ERR | GENI_M_RX_FIFO_WR_ERR | \
                                   GENI_M_TX_FIFO_RD_ERR | GENI_M_TX_FIFO_WR_ERR)
#define GENI_M_COMMON_EN          (0x7EU | (1U << 22) | (1U << 23) | (1U << 24) | (1U << 25) | (1U << 28) | (1U << 29))
#define GENI_S_COMMON_EN          (0x3EU | 0x3E00U | (1U << 24) | (1U << 25))

#define GENI_DMA_DONE             (1U << 0)
#define GENI_DMA_EOT              (1U << 1)
#define GENI_DMA_AHB_ERR          (1U << 2)

#define GENI_OP_TX_ONLY           1U
#define GENI_OP_RX_ONLY           2U
#define GENI_OP_TX_RX             3U

#define TLMM_CTL                  0x0U
#define TLMM_IO                   0x4U
#define TLMM_INTR_CFG             0x8U
#define TLMM_INTR_STATUS          0xCU

// ---------------------------------------------------------------------------
// NT36532E register map constants
// ---------------------------------------------------------------------------

#define NVT_ENG_RST_ADDR          0x7FFF80U
#define NVT_CHIP_VER_TRIM         0x1FB104U
#define NVT_ENB_CASC_ADDR         0x1FB12CU
#define NVT_SWRST_SIF_ADDR        0x1FB43EU
#define NVT_G_ILM_CHECKSUM        0x1FB500U
#define NVT_G_DLM_CHECKSUM        0x1FB504U
#define NVT_BOOT_RDY_ADDR         0x1FB50DU
#define NVT_ILM_LENGTH_ADDR       0x1FB518U
#define NVT_ILM_DES_ADDR          0x1FB528U
#define NVT_DLM_DES_ADDR          0x1FB52CU
#define NVT_DLM_LENGTH_ADDR       0x1FB530U
#define NVT_TX_AUTO_COPY_EN       0x1FC925U
#define NVT_DOZE_DELAY_ADDR       0x113718U

#define NVT_EVENT_BUF_SINGLE      0x125800U
#define NVT_EVENT_BUF_ECASC       0x11C400U
#define NVT_EVENT_HOST_CMD        0x50U
#define NVT_EVENT_RESET_COMPLETE  0x60U
#define NVT_EVENT_FWINFO          0x78U

#define TOUCH_DMA_BUF_BYTES       (64U * 1024U)
#define TOUCH_DMA_PAGES           32U           /* 128 KiB = 64 KiB TX + 64 KiB RX */
#define TOUCH_FW_MAX_BYTES        (1024U * 1024U)
#define POLL_INTERVAL_MS          16U
#define INSURANCE_POLL_TICKS      10U
#define MAX_CONSEC_BUS_ERRORS     16U
#define SPI_POLL_TIMEOUT_US       250000U

typedef struct {
  VENDOR_DEVICE_PATH        Vendor;
  EFI_DEVICE_PATH_PROTOCOL  End;
} SHENG_TOUCH_DEVICE_PATH;

STATIC SHENG_TOUCH_DEVICE_PATH  mTouchPath = {
  {
    { HARDWARE_DEVICE_PATH, HW_VENDOR_DP, { sizeof (VENDOR_DEVICE_PATH), 0 } },
    { 0x7D4A2E81, 0x5F3C, 0x4B9E, { 0xA6, 0x12, 0x8C, 0x0E, 0x4D, 0x91, 0xB7, 0x35 } }
  },
  { END_DEVICE_PATH_TYPE, END_ENTIRE_DEVICE_PATH_SUBTYPE, { sizeof (EFI_DEVICE_PATH_PROTOCOL), 0 } }
};

STATIC EFI_GUID  mDiagVarGuid = {
  0x6C9A4B2E, 0x1F83, 0x4D5A, { 0x94, 0x71, 0x3E, 0x52, 0x8B, 0xC0, 0x41, 0xF9 }
};

// ---------------------------------------------------------------------------
// Driver state
// ---------------------------------------------------------------------------

STATIC EFI_HANDLE                  mHandle;
STATIC EFI_EVENT                   mTimer;
STATIC EFI_EVENT                   mFsEvent;
STATIC VOID                        *mFsReg;
STATIC EFI_EVENT                   mExitEvent;

STATIC EFI_ABSOLUTE_POINTER_MODE   mAbsMode = {
  0ULL,
  0ULL,
  0ULL,
  (UINT64)ST_PANEL_W,
  (UINT64)ST_PANEL_H,
  0ULL,
  0U
};

STATIC EFI_ABSOLUTE_POINTER_STATE  mState;
STATIC BOOLEAN                     mHasNewState;
STATIC BOOLEAN                     mPrevActive;
STATIC UINT32                      mPrevX;
STATIC UINT32                      mPrevY;

STATIC BOOLEAN                     mStarted;
STATIC BOOLEAN                     mInitFailed;
STATIC BOOLEAN                     mExited;
STATIC BOOLEAN                     mHardwareTouched;
STATIC BOOLEAN                     mClocksReady;
STATIC BOOLEAN                     mGeniReady;
STATIC BOOLEAN                     mProtocolInstalled;

STATIC BOOLEAN                     mUseDma;
STATIC UINT32                      mTxFifoDepth;
STATIC UINT32                      mOversampling;
STATIC EFI_PHYSICAL_ADDRESS        mDmaPhys;
STATIC UINT8                       *mDmaTxVirt;
STATIC UINT8                       *mDmaRxVirt;
STATIC BOOLEAN                     mSmmuMapped;
STATIC BOOLEAN                     mSmmuReuse;
STATIC UINT32                      mSmmuSlot;
STATIC UINT32                      mSmmuBank;

STATIC UINT8                       *mScratchTx;
STATIC UINT8                       *mScratchRx;
STATIC UINT8                       *mFrameBuf;
STATIC ST_I16                      *mMatrixBuf;
STATIC ST_TOUCH_TRACKER            *mTracker;

STATIC UINT32                      mEventBufAddr;
STATIC UINT8                       mChipId[6];
STATIC UINT8                       mFwVer;
STATIC UINT32                      mLastCounter = 0xFFFFFFFFU;
STATIC UINT32                      mConsecErrors;
STATIC UINT32                      mInsuranceTicks;
STATIC UINT32                      mAuxRun;
STATIC UINT32                      mAuxCooldownTicks;
STATIC UINT32                      mFrameCount;

// ---------------------------------------------------------------------------
// MMIO & AArch64 cache maintenance helpers
// ---------------------------------------------------------------------------

STATIC UINT32
Rd32 (
  IN UINT64  Base,
  IN UINT32  Off
  )
{
  return *(volatile UINT32 *)(UINTN)(Base + Off);
}

STATIC VOID
Wr32 (
  IN UINT64  Base,
  IN UINT32  Off,
  IN UINT32  Val
  )
{
  *(volatile UINT32 *)(UINTN)(Base + Off) = Val;
  MemoryFence ();
}

STATIC UINTN
CacheLineSize (
  VOID
  )
{
  UINT64  Ctr;

  __asm__ volatile ("mrs %0, ctr_el0" : "=r" (Ctr));
  return (UINTN)(4ULL << ((Ctr >> 16) & 0xFULL));
}

STATIC VOID
CacheRange (
  IN VOID    *Ptr,
  IN UINTN   Len,
  IN UINT32  Op
  )
{
  UINTN  Line;
  UINTN  Addr;
  UINTN  End;

  if ((Ptr == NULL) || (Len == 0U)) {
    return;
  }

  Line = CacheLineSize ();
  Addr = (UINTN)Ptr & ~(Line - 1U);
  End  = (UINTN)Ptr + Len;
  for (; Addr < End; Addr += Line) {
    if (Op == 0U) {
      __asm__ volatile ("dc cvac, %0" :: "r" (Addr) : "memory");
    } else if (Op == 1U) {
      __asm__ volatile ("dc civac, %0" :: "r" (Addr) : "memory");
    } else {
      __asm__ volatile ("dc ivac, %0" :: "r" (Addr) : "memory");
    }
  }

  __asm__ volatile ("dsb sy" ::: "memory");
}

STATIC VOID
RecordDiag (
  IN CONST CHAR8  *Stage,
  IN INT32        Code
  )
{
  CHAR8  Buf[128];
  UINTN  Len;

  if (mExited) {
    return;
  }

  Len = AsciiSPrint (
          Buf,
          sizeof (Buf),
          "stage=%a rc=%d dma=%u id=%02x%02x%02x%02x%02x%02x fw=%02x fr=%u",
          Stage,
          (INTN)Code,
          mUseDma ? 1U : 0U,
          mChipId[0],
          mChipId[1],
          mChipId[2],
          mChipId[3],
          mChipId[4],
          mChipId[5],
          mFwVer,
          mFrameCount
          );

  (VOID)gRT->SetVariable (
               L"ShengTouchDiag",
               &mDiagVarGuid,
               EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS,
               Len + 1U,
               Buf
               );
}

// ---------------------------------------------------------------------------
// EFI_ABSOLUTE_POINTER_PROTOCOL implementation
// ---------------------------------------------------------------------------

STATIC
EFI_STATUS
EFIAPI
TouchReset (
  IN EFI_ABSOLUTE_POINTER_PROTOCOL  *This,
  IN BOOLEAN                        ExtendedVerification
  )
{
  EFI_TPL  Tpl;

  (VOID)This;
  (VOID)ExtendedVerification;
  Tpl          = gBS->RaiseTPL (TPL_NOTIFY);
  mHasNewState = FALSE;
  ZeroMem (&mState, sizeof (mState));
  gBS->RestoreTPL (Tpl);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
TouchGetState (
  IN  EFI_ABSOLUTE_POINTER_PROTOCOL  *This,
  OUT EFI_ABSOLUTE_POINTER_STATE     *State
  )
{
  EFI_TPL  Tpl;

  (VOID)This;
  if (State == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  Tpl = gBS->RaiseTPL (TPL_NOTIFY);
  if (!mHasNewState) {
    gBS->RestoreTPL (Tpl);
    return EFI_NOT_READY;
  }

  *State       = mState;
  mHasNewState = FALSE;
  gBS->RestoreTPL (Tpl);
  return EFI_SUCCESS;
}

STATIC
VOID
EFIAPI
TouchWaitNotify (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  (VOID)Context;
  if (mHasNewState) {
    gBS->SignalEvent (Event);
  }
}

STATIC EFI_ABSOLUTE_POINTER_PROTOCOL  mAbsPtr = {
  TouchReset,
  TouchGetState,
  NULL,
  &mAbsMode
};

// ---------------------------------------------------------------------------
// SM8550 GCC clocks, TLMM pins & shared apps_smmu bypass (stream 0xA3)
// ---------------------------------------------------------------------------

STATIC BOOLEAN
SetupClocks (
  OUT UINT64  LevelHz[ST_DFS_LEVELS]
  )
{
  UINT32   I;
  UINT32   L;
  BOOLEAN  Ok;

  Wr32 (ST_GCC_BASE, ST_GCC_GPLL0_ENABLE, Rd32 (ST_GCC_BASE, ST_GCC_GPLL0_ENABLE) | 1U);
  for (I = 0U; I < 5000U; I++) {
    if ((Rd32 (ST_GCC_BASE, ST_GCC_GPLL0_MODE) & (1U << 31)) != 0U) {
      break;
    }

    gBS->Stall (10U);
  }

  Wr32 (ST_GCC_BASE, ST_GCC_QUP1_VOTE, Rd32 (ST_GCC_BASE, ST_GCC_QUP1_VOTE) | ST_VOTE_QUP1_S4_ALL);

  Ok = FALSE;
  for (I = 0U; I < 2000U; I++) {
    UINT32  MAhb   = Rd32 (ST_GCC_BASE, ST_HALT_M_AHB);
    UINT32  SAhb   = Rd32 (ST_GCC_BASE, ST_HALT_S_AHB);
    UINT32  Core   = Rd32 (ST_GCC_BASE, ST_HALT_CORE);
    UINT32  Core2x = Rd32 (ST_GCC_BASE, ST_HALT_CORE_2X);
    UINT32  S4     = Rd32 (ST_GCC_BASE, ST_HALT_S4);

    if ((((MAhb & ST_CBCR_CLK_OFF) == 0U) || ((MAhb & ST_CBCR_HW_CTL) != 0U)) &&
        (((SAhb & ST_CBCR_CLK_OFF) == 0U) || ((SAhb & ST_CBCR_HW_CTL) != 0U)) &&
        ((Core & ST_CBCR_CLK_OFF) == 0U) &&
        ((Core2x & ST_CBCR_CLK_OFF) == 0U) &&
        ((S4 & ST_CBCR_CLK_OFF) == 0U))
    {
      Ok = TRUE;
      break;
    }

    gBS->Stall (10U);
  }

  if (!Ok) {
    return FALSE;
  }

  for (L = 0U; L < ST_DFS_LEVELS; L++) {
    UINT32  Cfg = Rd32 (ST_GCC_BASE, ST_RCG_PERF_CFG (L));
    UINT32  M   = Rd32 (ST_GCC_BASE, ST_RCG_PERF_M (L));
    UINT32  N   = Rd32 (ST_GCC_BASE, ST_RCG_PERF_N (L));
    LevelHz[L] = ShengTouchDfsHz (Cfg, M, N);
  }

  return TRUE;
}

STATIC VOID
SetupPins (
  VOID
  )
{
  UINT32  Pin;
  UINT32  IrqBase;
  UINT32  Cfg;

  for (Pin = ST_GPIO_SPI_MISO; Pin <= ST_GPIO_SPI_CS; Pin++) {
    Wr32 (ST_TLMM_BASE, Pin * ST_GPIO_STRIDE + TLMM_CTL, ST_PIN_QUP1_SE4_6MA);
  }

  // Latch rising edges on GPIO 25 in INTR_STATUS without enabling GIC delivery.
  IrqBase = ST_GPIO_IRQ * ST_GPIO_STRIDE;
  Wr32 (ST_TLMM_BASE, IrqBase + TLMM_INTR_CFG, Rd32 (ST_TLMM_BASE, IrqBase + TLMM_INTR_CFG) & ~1U);
  Cfg  = Rd32 (ST_TLMM_BASE, IrqBase + TLMM_INTR_CFG) & ~((7U << 5) | (3U << 2) | (1U << 1) | 1U);
  Cfg |= (3U << 5) | (1U << 2) | (1U << 1) | (1U << 4);
  Wr32 (ST_TLMM_BASE, IrqBase + TLMM_INTR_CFG, Cfg);
  Wr32 (ST_TLMM_BASE, IrqBase + TLMM_INTR_STATUS, 0U);
}

STATIC UINT32
SmmuBitsFromCode (
  IN UINT32  Code
  )
{
  switch (Code) {
    case 0U: return 32U;
    case 1U: return 36U;
    case 2U: return 40U;
    case 3U: return 42U;
    case 4U: return 44U;
    case 5U: return 48U;
    default: return 0U;
  }
}

STATIC BOOLEAN
SetupSmmuBypass (
  IN UINT64  DmaPhys,
  IN UINT64  Bytes
  )
{
  UINT32   Idr0;
  UINT32   Idr1;
  UINT32   Idr2;
  UINT32   Count;
  UINT32   Banks;
  UINT32   Pages;
  UINT32   Bank;
  UINT32   Slot;
  UINT32   Matches;
  UINT32   Sharing;
  UINT32   Shift;
  UINT32   I;
  UINT32   CbOff;
  UINT32   Sctlr;
  UINT32   Cbar;
  UINT32   Cba2r;
  BOOLEAN  Reuse;
  BOOLEAN  BankReady;

  Idr0 = Rd32 (ST_SMMU_BASE, 0x20U);
  Idr1 = Rd32 (ST_SMMU_BASE, 0x24U);
  Idr2 = Rd32 (ST_SMMU_BASE, 0x28U);

  if (((Idr0 & (1U << 30)) == 0U) || ((Idr2 & (1U << 12)) == 0U)) {
    return FALSE;
  }

  for (Shift = 0U; Shift <= 8U; Shift += 4U) {
    UINT32  Bits = SmmuBitsFromCode ((Idr2 >> Shift) & 0xFU);
    if ((Bits == 0U) || (Bytes == 0ULL)) {
      return FALSE;
    }

    if ((Bits < 64U) && ((DmaPhys >= (1ULL << Bits)) || (Bytes > ((1ULL << Bits) - DmaPhys)))) {
      return FALSE;
    }
  }

  Count = Idr0 & 255U;
  Banks = Idr1 & 255U;
  Pages = 1U << (((Idr1 >> 28) & 7U) + 1U);
  if (((Idr1 >> 31) != 0U) || (Count == 0U) || (Pages > 128U) || (Banks < 2U) || (Banks > 128U) ||
      ((Pages + Banks) * 4096U > 0xD0000U))
  {
    return FALSE;
  }

  if (Count > 128U) {
    Count = 128U;
  }

  Bank    = Banks - 1U;
  Slot    = 0xFFFFFFFFU;
  Matches = 0U;
  Sharing = 0U;
  Reuse   = FALSE;

  for (I = 0U; I < Count; I++) {
    UINT32   Smr = Rd32 (ST_SMMU_BASE, 0x800U + 4U * I);
    UINT32   S2cr;
    UINT32   Mask;
    BOOLEAN  OurBank;

    if ((Smr & 0x80000000U) == 0U) {
      if (Slot == 0xFFFFFFFFU) {
        Slot = I;
      }

      continue;
    }

    S2cr    = Rd32 (ST_SMMU_BASE, 0xC00U + 4U * I);
    Mask    = (Smr >> 16) & 0x7FFFU;
    OurBank = ((((S2cr >> 16) & 3U) == 0U) && ((S2cr & 255U) == Bank));
    if ((((Smr ^ ST_QUP1_SMMU_SID) & 0xFFFFU) & ~Mask) == 0U) {
      Matches++;
      if ((Matches > 1U) || (Mask != 0U) || !OurBank) {
        return FALSE;
      }

      Reuse = TRUE;
      Slot  = I;
    } else if (OurBank) {
      Sharing++;
    }
  }

  if (Slot == 0xFFFFFFFFU) {
    return FALSE;
  }

  CbOff     = (Pages + Bank) * 4096U;
  Sctlr     = Rd32 (ST_SMMU_BASE, CbOff);
  Cbar      = Rd32 (ST_SMMU_BASE, 0x1000U + 4U * Bank);
  Cba2r     = Rd32 (ST_SMMU_BASE, 0x1800U + 4U * Bank);
  BankReady = ((Sctlr == 0U) && (Cbar == 0x10000U) && (Cba2r == 1U));

  if (((Sctlr & 1U) != 0U) || (((Sharing != 0U) || Reuse) && !BankReady)) {
    return FALSE;
  }

  if (!BankReady) {
    Wr32 (ST_SMMU_BASE, CbOff, 0U);
    Wr32 (ST_SMMU_BASE, 0x1800U + 4U * Bank, 1U);
    Wr32 (ST_SMMU_BASE, 0x1000U + 4U * Bank, 0x10000U);
  }

  if ((Rd32 (ST_SMMU_BASE, CbOff) != 0U) ||
      (Rd32 (ST_SMMU_BASE, 0x1800U + 4U * Bank) != 1U) ||
      (Rd32 (ST_SMMU_BASE, 0x1000U + 4U * Bank) != 0x10000U))
  {
    return FALSE;
  }

  if (!Reuse) {
    Wr32 (ST_SMMU_BASE, 0xC00U + 4U * Slot, Bank);
    if (Rd32 (ST_SMMU_BASE, 0xC00U + 4U * Slot) != Bank) {
      return FALSE;
    }

    Wr32 (ST_SMMU_BASE, 0x800U + 4U * Slot, 0x80000000U | ST_QUP1_SMMU_SID);
  }

  if ((Rd32 (ST_SMMU_BASE, 0x800U + 4U * Slot) != (0x80000000U | ST_QUP1_SMMU_SID)) ||
      (Rd32 (ST_SMMU_BASE, 0xC00U + 4U * Slot) != Bank))
  {
    return FALSE;
  }

  mSmmuSlot   = Slot;
  mSmmuBank   = Bank;
  mSmmuReuse  = Reuse;
  mSmmuMapped = TRUE;
  return TRUE;
}

// ---------------------------------------------------------------------------
// Polled GENI SPI (SE DMA primary, FIFO fallback)
// ---------------------------------------------------------------------------

STATIC VOID
GeniClearIrqs (
  VOID
  )
{
  Wr32 (ST_QUP1_SE4_BASE, SE_GSI_EVENT_EN, 0U);
  Wr32 (ST_QUP1_SE4_BASE, SE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
  Wr32 (ST_QUP1_SE4_BASE, SE_GENI_S_IRQ_CLEAR, 0xFFFFFFFFU);
  Wr32 (ST_QUP1_SE4_BASE, SE_DMA_TX_IRQ_CLR, 0xFFFFFFFFU);
  Wr32 (ST_QUP1_SE4_BASE, SE_DMA_RX_IRQ_CLR, 0xFFFFFFFFU);
  Wr32 (ST_QUP1_SE4_BASE, SE_IRQ_EN, 0U);
}

STATIC VOID
GeniRecover (
  VOID
  )
{
  UINT32  Wait;

  Wr32 (ST_QUP1_SE4_BASE, SE_GENI_TX_WATERMARK, 0U);
  Wr32 (ST_QUP1_SE4_BASE, SE_GENI_M_CMD_CTRL_REG, (1U << 2));
  for (Wait = 0U; Wait < 2000U; Wait++) {
    UINT32  St = Rd32 (ST_QUP1_SE4_BASE, SE_GENI_M_IRQ_STATUS);
    if ((St & (GENI_M_CMD_CANCEL_DONE | GENI_M_CMD_DONE)) != 0U) {
      Wr32 (ST_QUP1_SE4_BASE, SE_GENI_M_IRQ_CLEAR, St);
      break;
    }

    gBS->Stall (10U);
  }

  if ((Rd32 (ST_QUP1_SE4_BASE, SE_GENI_STATUS) & 1U) != 0U) {
    Wr32 (ST_QUP1_SE4_BASE, SE_GENI_M_CMD_CTRL_REG, (1U << 1));
    for (Wait = 0U; Wait < 2000U; Wait++) {
      UINT32  St = Rd32 (ST_QUP1_SE4_BASE, SE_GENI_M_IRQ_STATUS);
      if ((St & (GENI_M_CMD_ABORT_DONE | GENI_M_CMD_DONE)) != 0U) {
        Wr32 (ST_QUP1_SE4_BASE, SE_GENI_M_IRQ_CLEAR, St);
        break;
      }

      gBS->Stall (10U);
    }
  }

  if (mUseDma) {
    Wr32 (ST_QUP1_SE4_BASE, SE_DMA_TX_FSM_RST, 1U);
    Wr32 (ST_QUP1_SE4_BASE, SE_DMA_RX_FSM_RST, 1U);
  }

  GeniClearIrqs ();
}

STATIC BOOLEAN
SetupGeniSpi (
  IN CONST UINT64  LevelHz[ST_DFS_LEVELS]
  )
{
  UINT32           FwRev;
  UINT32           Proto;
  UINT32           IfDisable;
  UINT32           HwParam0;
  UINT32           QupVer;
  UINT32           Major;
  UINT32           Minor;
  UINT32           DepthMask;
  UINT32           FifoWidth;
  ST_CLOCK_CHOICE  Clk;
  EFI_STATUS       Status;

  FwRev     = Rd32 (ST_QUP1_SE4_BASE, GENI_FW_REVISION_RO);
  Proto     = (FwRev >> 8) & 0xFFU;
  IfDisable = Rd32 (ST_QUP1_SE4_BASE, GENI_IF_DISABLE_RO);
  HwParam0  = Rd32 (ST_QUP1_SE4_BASE, SE_HW_PARAM_0);
  QupVer    = Rd32 (ST_QUP1_WRAPPER_BASE, QUPV3_HW_VER_REG);

  if (Proto != 1U) {
    return FALSE;
  }

  Major        = QupVer >> 28;
  Minor        = (QupVer >> 16) & 0xFFFU;
  DepthMask    = (((Major == 3U) && (Minor >= 10U)) || (Major > 3U)) ? 0xFF0000U : 0x3F0000U;
  mTxFifoDepth = (HwParam0 & DepthMask) >> 16;
  FifoWidth    = (HwParam0 >> 24) & 0x3FU;
  if ((mTxFifoDepth < 4U) || (FifoWidth != 32U)) {
    return FALSE;
  }

  mOversampling = ((Major == 1U) && (Minor == 0U)) ? 2U : 1U;
  mUseDma       = ((IfDisable & 1U) != 0U);

  if (mUseDma) {
    mDmaPhys = 0xFFFFFFFFULL;
    Status   = gBS->AllocatePages (AllocateMaxAddress, EfiBootServicesData, TOUCH_DMA_PAGES, &mDmaPhys);
    if (EFI_ERROR (Status)) {
      mDmaPhys = 0ULL;
      return FALSE;
    }

    mDmaTxVirt = (UINT8 *)(UINTN)mDmaPhys;
    mDmaRxVirt = mDmaTxVirt + TOUCH_DMA_BUF_BYTES;
    ZeroMem (mDmaTxVirt, (UINTN)TOUCH_DMA_PAGES * 4096U);
    CacheRange (mDmaTxVirt, (UINTN)TOUCH_DMA_PAGES * 4096U, 1U);

    if (!SetupSmmuBypass ((UINT64)mDmaPhys, (UINT64)TOUCH_DMA_PAGES * 4096ULL)) {
      return FALSE;
    }
  }

  if (!ShengTouchChooseClock (LevelHz, ST_DFS_LEVELS, mOversampling, ST_SPI_TARGET_HZ, &Clk)) {
    return FALSE;
  }

  GeniClearIrqs ();
  Wr32 (ST_QUP1_SE4_BASE, SE_GENI_CGC_CTRL, Rd32 (ST_QUP1_SE4_BASE, SE_GENI_CGC_CTRL) | 0x7FU);
  Wr32 (ST_QUP1_SE4_BASE, SE_DMA_GENERAL_CFG, Rd32 (ST_QUP1_SE4_BASE, SE_DMA_GENERAL_CFG) | 0x0FU);
  Wr32 (ST_QUP1_SE4_BASE, GENI_OUTPUT_CTRL, 0x7FU);
  Wr32 (ST_QUP1_SE4_BASE, GENI_FORCE_DEFAULT_REG, 1U);
  Wr32 (ST_QUP1_SE4_BASE, SE_GSI_EVENT_EN, 0U);
  Wr32 (ST_QUP1_SE4_BASE, SE_GENI_RX_WATERMARK, mTxFifoDepth - 3U);
  Wr32 (ST_QUP1_SE4_BASE, SE_GENI_RX_RFR_WATERMARK, mTxFifoDepth - 2U);
  Wr32 (ST_QUP1_SE4_BASE, SE_GENI_M_IRQ_EN, GENI_M_COMMON_EN);
  Wr32 (ST_QUP1_SE4_BASE, SE_GENI_S_IRQ_EN, GENI_S_COMMON_EN);

  if (mUseDma) {
    Wr32 (ST_QUP1_SE4_BASE, SE_GENI_DMA_MODE_EN, Rd32 (ST_QUP1_SE4_BASE, SE_GENI_DMA_MODE_EN) | 1U);
  } else {
    Wr32 (ST_QUP1_SE4_BASE, SE_GENI_DMA_MODE_EN, Rd32 (ST_QUP1_SE4_BASE, SE_GENI_DMA_MODE_EN) & ~1U);
    Wr32 (
      ST_QUP1_SE4_BASE,
      SE_GENI_M_IRQ_EN,
      GENI_M_COMMON_EN | GENI_M_CMD_DONE | GENI_M_TX_FIFO_WM | GENI_M_RX_FIFO_WM | GENI_M_RX_FIFO_LAST
      );
  }

  // Keep status registers pollable without exposing unhandled interrupts to GIC.
  Wr32 (ST_QUP1_SE4_BASE, SE_IRQ_EN, 0U);

  Wr32 (ST_QUP1_SE4_BASE, SE_SPI_LOOPBACK, 0U);
  Wr32 (ST_QUP1_SE4_BASE, SE_SPI_DEMUX_SEL, 0U);
  Wr32 (ST_QUP1_SE4_BASE, SE_SPI_CPHA, 0U);
  Wr32 (ST_QUP1_SE4_BASE, SE_SPI_CPOL, 0U);
  Wr32 (ST_QUP1_SE4_BASE, SE_SPI_DEMUX_OUTPUT_INV, 0U);
  Wr32 (ST_QUP1_SE4_BASE, SE_SPI_TRANS_CFG, Rd32 (ST_QUP1_SE4_BASE, SE_SPI_TRANS_CFG) & ~(1U << 1));

  // 8-bit MSB-first, 4 bytes packed per 32-bit FIFO/DMA word.
  Wr32 (ST_QUP1_SE4_BASE, SE_GENI_TX_PACKING_CFG0, 0x0007F8FEU);
  Wr32 (ST_QUP1_SE4_BASE, SE_GENI_TX_PACKING_CFG1, 0x000FFEFEU);
  Wr32 (ST_QUP1_SE4_BASE, SE_GENI_RX_PACKING_CFG0, 0x0007F8FEU);
  Wr32 (ST_QUP1_SE4_BASE, SE_GENI_RX_PACKING_CFG1, 0x000FFEFEU);
  Wr32 (ST_QUP1_SE4_BASE, SE_GENI_BYTE_GRAN, 0U);
  Wr32 (ST_QUP1_SE4_BASE, SE_SPI_WORD_LEN, 4U);

  Wr32 (ST_QUP1_SE4_BASE, SE_GENI_CLK_SEL, Clk.Level);
  Wr32 (ST_QUP1_SE4_BASE, GENI_SER_M_CLK_CFG, (Clk.Div << 4) | 1U);
  return TRUE;
}

STATIC VOID
SetSpiMode (
  IN UINT32  Mode
  )
{
  Wr32 (ST_QUP1_SE4_BASE, SE_SPI_CPHA, ((Mode & 1U) != 0U) ? 1U : 0U);
  Wr32 (ST_QUP1_SE4_BASE, SE_SPI_CPOL, ((Mode & 2U) != 0U) ? (1U << 2) : 0U);
}

STATIC BOOLEAN
SpiTransferDma (
  IN  CONST UINT8  *Tx,
  OUT UINT8        *Rx,
  IN  UINTN        Len
  )
{
  UINT32   Cmd;
  BOOLEAN  TxDone;
  BOOLEAN  RxDone;
  UINT32   Wait;
  UINT64   TxPhys;
  UINT64   RxPhys;

  if ((Len == 0U) || (Len > TOUCH_DMA_BUF_BYTES)) {
    return FALSE;
  }

  Cmd    = 0U;
  TxPhys = (UINT64)mDmaPhys;
  RxPhys = (UINT64)mDmaPhys + TOUCH_DMA_BUF_BYTES;

  if (Tx != NULL) {
    CopyMem (mDmaTxVirt, Tx, Len);
    CacheRange (mDmaTxVirt, Len, 0U);
    Cmd |= GENI_OP_TX_ONLY;
    Wr32 (ST_QUP1_SE4_BASE, SE_SPI_TX_TRANS_LEN, (UINT32)Len);
  }

  if (Rx != NULL) {
    SetMem (mDmaRxVirt, Len, 0x5AU);
    CacheRange (mDmaRxVirt, Len, 1U);
    Cmd |= GENI_OP_RX_ONLY;
    Wr32 (ST_QUP1_SE4_BASE, SE_SPI_RX_TRANS_LEN, (UINT32)Len);
  }

  if (Cmd == (GENI_OP_TX_ONLY | GENI_OP_RX_ONLY)) {
    Cmd = GENI_OP_TX_RX;
  }

  Wr32 (ST_QUP1_SE4_BASE, SE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
  Wr32 (ST_QUP1_SE4_BASE, SE_DMA_TX_IRQ_CLR, 0xFFFFFFFFU);
  Wr32 (ST_QUP1_SE4_BASE, SE_DMA_RX_IRQ_CLR, 0xFFFFFFFFU);
  Wr32 (ST_QUP1_SE4_BASE, SE_GENI_M_CMD0, Cmd << 27);

  if (Rx != NULL) {
    Wr32 (ST_QUP1_SE4_BASE, SE_DMA_RX_IRQ_EN_SET, GENI_DMA_DONE | GENI_DMA_EOT | GENI_DMA_AHB_ERR);
    Wr32 (ST_QUP1_SE4_BASE, SE_DMA_RX_PTR_L, (UINT32)RxPhys);
    Wr32 (ST_QUP1_SE4_BASE, SE_DMA_RX_PTR_H, (UINT32)(RxPhys >> 32));
    Wr32 (ST_QUP1_SE4_BASE, SE_DMA_RX_ATTR, 0U);
    Wr32 (ST_QUP1_SE4_BASE, SE_DMA_RX_LEN, (UINT32)Len);
  }

  if (Tx != NULL) {
    Wr32 (ST_QUP1_SE4_BASE, SE_DMA_TX_IRQ_EN_SET, GENI_DMA_DONE | GENI_DMA_EOT | GENI_DMA_AHB_ERR);
    Wr32 (ST_QUP1_SE4_BASE, SE_DMA_TX_PTR_L, (UINT32)TxPhys);
    Wr32 (ST_QUP1_SE4_BASE, SE_DMA_TX_PTR_H, (UINT32)(TxPhys >> 32));
    Wr32 (ST_QUP1_SE4_BASE, SE_DMA_TX_ATTR, 1U);
    Wr32 (ST_QUP1_SE4_BASE, SE_DMA_TX_LEN, (UINT32)Len);
  }

  TxDone = (Tx == NULL);
  RxDone = (Rx == NULL);
  for (Wait = 0U; Wait < SPI_POLL_TIMEOUT_US; Wait++) {
    UINT32  Ts = (Tx != NULL) ? Rd32 (ST_QUP1_SE4_BASE, SE_DMA_TX_IRQ_STAT) : 0U;
    UINT32  Rs = (Rx != NULL) ? Rd32 (ST_QUP1_SE4_BASE, SE_DMA_RX_IRQ_STAT) : 0U;
    UINT32  Ms = Rd32 (ST_QUP1_SE4_BASE, SE_GENI_M_IRQ_STATUS);

    if (Ts != 0U) {
      Wr32 (ST_QUP1_SE4_BASE, SE_DMA_TX_IRQ_CLR, Ts);
    }

    if (Rs != 0U) {
      Wr32 (ST_QUP1_SE4_BASE, SE_DMA_RX_IRQ_CLR, Rs);
    }

    if (Ms != 0U) {
      Wr32 (ST_QUP1_SE4_BASE, SE_GENI_M_IRQ_CLEAR, Ms);
    }

    if (((Ts & GENI_DMA_AHB_ERR) != 0U) ||
        ((Rs & GENI_DMA_AHB_ERR) != 0U) ||
        ((Ms & GENI_M_ERRORS) != 0U))
    {
      GeniRecover ();
      return FALSE;
    }

    if ((Ts & GENI_DMA_DONE) != 0U) {
      TxDone = TRUE;
    }

    if ((Rs & GENI_DMA_DONE) != 0U) {
      RxDone = TRUE;
    }

    if (TxDone && RxDone) {
      if (Rx != NULL) {
        CacheRange (mDmaRxVirt, Len, 2U);
        CopyMem (Rx, mDmaRxVirt, Len);
      }

      return TRUE;
    }

    gBS->Stall (1U);
  }

  GeniRecover ();
  return FALSE;
}

STATIC BOOLEAN
SpiTransferFifo (
  IN  CONST UINT8  *Tx,
  OUT UINT8        *Rx,
  IN  UINTN        Len
  )
{
  UINT32  Cmd;
  UINTN   TxRem;
  UINTN   RxRem;
  UINT32  Wait;

  Cmd   = 0U;
  TxRem = (Tx != NULL) ? Len : 0U;
  RxRem = (Rx != NULL) ? Len : 0U;

  if (Tx != NULL) {
    Cmd |= GENI_OP_TX_ONLY;
    Wr32 (ST_QUP1_SE4_BASE, SE_SPI_TX_TRANS_LEN, (UINT32)Len);
  }

  if (Rx != NULL) {
    Cmd |= GENI_OP_RX_ONLY;
    Wr32 (ST_QUP1_SE4_BASE, SE_SPI_RX_TRANS_LEN, (UINT32)Len);
  }

  if (Cmd == (GENI_OP_TX_ONLY | GENI_OP_RX_ONLY)) {
    Cmd = GENI_OP_TX_RX;
  }

  Wr32 (ST_QUP1_SE4_BASE, SE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
  Wr32 (ST_QUP1_SE4_BASE, SE_GENI_M_CMD0, Cmd << 27);
  if (TxRem > 0U) {
    Wr32 (ST_QUP1_SE4_BASE, SE_GENI_TX_WATERMARK, 1U);
  }

  for (Wait = 0U; Wait < SPI_POLL_TIMEOUT_US; Wait++) {
    UINT32  St = Rd32 (ST_QUP1_SE4_BASE, SE_GENI_M_IRQ_STATUS);
    if (St == 0U) {
      gBS->Stall (1U);
      continue;
    }

    Wr32 (ST_QUP1_SE4_BASE, SE_GENI_M_IRQ_CLEAR, St);
    if ((St & GENI_M_ERRORS) != 0U) {
      GeniRecover ();
      return FALSE;
    }

    if ((St & (GENI_M_RX_FIFO_WM | GENI_M_RX_FIFO_LAST | GENI_M_CMD_DONE)) != 0U) {
      UINT32  Rst   = Rd32 (ST_QUP1_SE4_BASE, SE_GENI_RX_FIFO_STATUS);
      UINTN   Bytes = (UINTN)(Rst & 0x01FFFFFFU) * 4U;
      UINTN   I;
      if ((Rst & (1U << 31)) != 0U) {
        UINT32  Valid = (Rst >> 28) & 7U;
        if ((Valid > 0U) && (Valid < 4U) && (Bytes >= (4U - Valid))) {
          Bytes -= (4U - Valid);
        }
      }

      if (Bytes > RxRem) {
        Bytes = RxRem;
      }

      for (I = 0U; I < Bytes; ) {
        UINT32  Word = Rd32 (ST_QUP1_SE4_BASE, SE_GENI_RX_FIFO);
        UINTN   N    = ((Bytes - I) < 4U) ? (Bytes - I) : 4U;
        UINTN   J;
        for (J = 0U; J < N; J++) {
          Rx[(Len - RxRem) + I++] = (UINT8)(Word >> (8U * J));
        }
      }

      RxRem -= Bytes;
    }

    if (((St & GENI_M_TX_FIFO_WM) != 0U) && (TxRem > 0U)) {
      UINTN  MaxBytes = (UINTN)(mTxFifoDepth - 1U) * 4U;
      UINTN  I;
      if (MaxBytes > TxRem) {
        MaxBytes = TxRem;
      }

      for (I = 0U; I < MaxBytes; ) {
        UINT32  Word = 0U;
        UINTN   N    = ((MaxBytes - I) < 4U) ? (MaxBytes - I) : 4U;
        UINTN   J;
        for (J = 0U; J < N; J++) {
          Word |= (UINT32)Tx[(Len - TxRem) + I++] << (8U * J);
        }

        Wr32 (ST_QUP1_SE4_BASE, SE_GENI_TX_FIFO, Word);
      }

      TxRem -= MaxBytes;
      if (TxRem == 0U) {
        Wr32 (ST_QUP1_SE4_BASE, SE_GENI_TX_WATERMARK, 0U);
      }
    }

    if ((St & GENI_M_CMD_DONE) != 0U) {
      Wr32 (ST_QUP1_SE4_BASE, SE_GENI_TX_WATERMARK, 0U);
      return ((TxRem == 0U) && (RxRem == 0U));
    }
  }

  GeniRecover ();
  return FALSE;
}

STATIC BOOLEAN
SpiTransfer (
  IN  CONST UINT8  *Tx,
  OUT UINT8        *Rx,
  IN  UINTN        Len
  )
{
  if (mUseDma) {
    return SpiTransferDma (Tx, Rx, Len);
  }

  return SpiTransferFifo (Tx, Rx, Len);
}

// ---------------------------------------------------------------------------
// NT36532E SPI register & firmware download protocol
// ---------------------------------------------------------------------------

STATIC VOID
DelayMs (
  IN UINT32  Ms
  )
{
  gBS->Stall ((UINTN)Ms * 1000U);
}

STATIC BOOLEAN
NvtBusWrite (
  IN UINTN  Len
  )
{
  if ((Len == 0U) || (Len > ST_NVT_XFER_CHUNK + 1U)) {
    return FALSE;
  }

  mScratchTx[0] |= 0x80U;
  return SpiTransfer (mScratchTx, NULL, Len);
}

STATIC BOOLEAN
NvtSetPage (
  IN UINT32  Addr
  )
{
  mScratchTx[0] = 0xFFU;
  mScratchTx[1] = (UINT8)((Addr >> 15) & 0xFFU);
  mScratchTx[2] = (UINT8)((Addr >> 7) & 0xFFU);
  return NvtBusWrite (3U);
}

STATIC BOOLEAN
NvtWrite (
  IN UINT32       Addr,
  IN CONST UINT8  *Data,
  IN UINTN        Len
  )
{
  if ((Len == 0U) || (Len > ST_NVT_XFER_CHUNK)) {
    return FALSE;
  }

  if (!NvtSetPage (Addr)) {
    return FALSE;
  }

  mScratchTx[0] = (UINT8)(Addr & 0x7FU);
  CopyMem (mScratchTx + 1, Data, Len);
  return NvtBusWrite (Len + 1U);
}

STATIC BOOLEAN
NvtWriteByte (
  IN UINT32  Addr,
  IN UINT8   Val
  )
{
  return NvtWrite (Addr, &Val, 1U);
}

STATIC BOOLEAN
NvtReadAt (
  IN  UINT32  Offset7,
  OUT UINT8   *Out,
  IN  UINTN   Len
  )
{
  if ((Len == 0U) || (Len > ST_NVT_READ_MAX)) {
    return FALSE;
  }

  ZeroMem (mScratchTx, Len + 2U);
  mScratchTx[0] = (UINT8)(Offset7 & 0x7FU);
  if (!SpiTransfer (mScratchTx, mScratchRx, Len + 2U)) {
    return FALSE;
  }

  CopyMem (Out, mScratchRx + 2, Len);
  return TRUE;
}

STATIC BOOLEAN
NvtRead (
  IN  UINT32  Addr,
  OUT UINT8   *Out,
  IN  UINTN   Len
  )
{
  if (!NvtSetPage (Addr)) {
    return FALSE;
  }

  return NvtReadAt (Addr & 0x7FU, Out, Len);
}

STATIC BOOLEAN
NvtWrite3 (
  IN UINT32  Addr,
  IN UINT32  Val
  )
{
  UINT8  B[3];

  B[0] = (UINT8)Val;
  B[1] = (UINT8)(Val >> 8);
  B[2] = (UINT8)(Val >> 16);
  return NvtWrite (Addr, B, 3U);
}

STATIC BOOLEAN
NvtWrite4 (
  IN UINT32  Addr,
  IN UINT32  Val
  )
{
  UINT8  B[4];

  B[0] = (UINT8)Val;
  B[1] = (UINT8)(Val >> 8);
  B[2] = (UINT8)(Val >> 16);
  B[3] = (UINT8)(Val >> 24);
  return NvtWrite (Addr, B, 4U);
}

STATIC BOOLEAN
NvtBootloaderReset (
  VOID
  )
{
  if (!NvtWriteByte (NVT_SWRST_SIF_ADDR, 0x69U)) {
    return FALSE;
  }

  DelayMs (5U);
  return TRUE;
}

STATIC BOOLEAN
NvtIdentify (
  VOID
  )
{
  STATIC CONST UINT32  Modes[4] = { 0U, 3U, 1U, 2U };
  UINT32               MIdx;

  for (MIdx = 0U; MIdx < 4U; MIdx++) {
    UINT32   Retry;
    BOOLEAN  Matched = FALSE;

    SetSpiMode (Modes[MIdx]);
    if (!NvtWriteByte (NVT_ENG_RST_ADDR, 0x5AU)) {
      continue;
    }

    DelayMs (11U);
    for (Retry = 0U; (Retry < 5U) && !Matched; Retry++) {
      if (!NvtBootloaderReset () || !NvtSetPage (NVT_CHIP_VER_TRIM)) {
        break;
      }

      ZeroMem (mScratchTx, 7U);
      mScratchTx[0] = (UINT8)(NVT_CHIP_VER_TRIM & 0x7FU);
      if (!NvtBusWrite (7U) || !NvtReadAt (NVT_CHIP_VER_TRIM & 0x7FU, mChipId, 6U)) {
        break;
      }

      Matched = ((mChipId[3] == 0x32U) && (mChipId[4] == 0x65U) && (mChipId[5] == 0x03U));
      if (!Matched) {
        DelayMs (10U);
      }
    }

    if (Matched) {
      UINT8    Casc    = 0U;
      BOOLEAN  IsE     = (mChipId[0] == 0x0EU);
      BOOLEAN  Cascade = FALSE;

      if (!NvtRead (NVT_ENB_CASC_ADDR, &Casc, 1U)) {
        return FALSE;
      }

      Cascade       = ((Casc & 0x01U) == 0U);
      mEventBufAddr = (IsE && Cascade) ? NVT_EVENT_BUF_ECASC : NVT_EVENT_BUF_SINGLE;
      return TRUE;
    }
  }

  return FALSE;
}

STATIC BOOLEAN
NvtWriteSram (
  IN CONST UINT8  *FwData,
  IN UINT32       SramAddr,
  IN UINT32       Size,
  IN UINT32       BinAddr
  )
{
  while (Size > 0U) {
    UINT32  Chunk = (Size < ST_NVT_XFER_CHUNK) ? Size : ST_NVT_XFER_CHUNK;
    if (!NvtWrite (SramAddr, FwData + BinAddr, Chunk)) {
      return FALSE;
    }

    SramAddr += Chunk;
    BinAddr  += Chunk;
    Size     -= Chunk;
  }

  return TRUE;
}

STATIC BOOLEAN
NvtDownloadFirmware (
  IN CONST ST_NVT_FW  *Fw
  )
{
  UINT32  Attempt;

  for (Attempt = 0U; Attempt < 3U; Attempt++) {
    UINT32   I;
    UINT8    Clear[7];
    BOOLEAN  Ok = TRUE;

    if (!NvtBootloaderReset ()) {
      continue;
    }

    if (!NvtWrite3 (NVT_ILM_DES_ADDR, Fw->Parts[0].SramAddr) ||
        !NvtWrite3 (NVT_ILM_LENGTH_ADDR, Fw->Parts[0].Size) ||
        !NvtWrite4 (NVT_G_ILM_CHECKSUM, Fw->Parts[0].Crc) ||
        !NvtWrite3 (NVT_DLM_DES_ADDR, Fw->Parts[1].SramAddr) ||
        !NvtWrite3 (NVT_DLM_LENGTH_ADDR, Fw->Parts[1].Size) ||
        !NvtWrite4 (NVT_G_DLM_CHECKSUM, Fw->Parts[1].Crc))
    {
      continue;
    }

    if (Fw->CascadeSecondHdr) {
      if (!NvtWriteByte (NVT_TX_AUTO_COPY_EN, 0x56U)) {
        continue;
      }
    }

    for (I = 0U; I < Fw->PartCount; I++) {
      CONST ST_NVT_PART  *P = &Fw->Parts[I];
      UINT32             WrSize;

      if (P->Size == 0U) {
        continue;
      }

      WrSize = P->Size + 1U;
      if ((UINT64)P->BinAddr + (UINT64)WrSize > (UINT64)Fw->Size) {
        WrSize = P->Size;
      }

      if (!NvtWriteSram (Fw->Data, P->SramAddr, WrSize, P->BinAddr)) {
        Ok = FALSE;
        break;
      }
    }

    if (!Ok) {
      continue;
    }

    if (Fw->CascadeSecondHdr) {
      BOOLEAN  Done = FALSE;
      for (I = 0U; I < 200U; I++) {
        UINT8  Val = 0xFFU;
        if (!NvtRead (NVT_TX_AUTO_COPY_EN, &Val, 1U)) {
          break;
        }

        if (Val == 0U) {
          Done = TRUE;
          break;
        }

        DelayMs (1U);
      }

      if (!Done) {
        continue;
      }
    }

    ZeroMem (Clear, sizeof (Clear));
    if (!NvtWrite (mEventBufAddr + NVT_EVENT_RESET_COMPLETE, Clear, sizeof (Clear)) ||
        !NvtWriteByte (mEventBufAddr + NVT_EVENT_HOST_CMD, 0xAEU) ||
        !NvtWriteByte (NVT_BOOT_RDY_ADDR, 1U))
    {
      continue;
    }

    DelayMs (5U);
    for (I = 0U; I <= 60U; I++) {
      UINT8  Rst[5];
      ZeroMem (Rst, sizeof (Rst));
      if (!NvtRead (mEventBufAddr + NVT_EVENT_RESET_COMPLETE, Rst, sizeof (Rst))) {
        break;
      }

      if ((Rst[0] >= 0xA0U) && (Rst[0] <= 0xAFU)) {
        return TRUE;
      }

      DelayMs (10U);
    }
  }

  return FALSE;
}

STATIC BOOLEAN
NvtSendCustomCmd (
  IN UINT8   Cmd,
  IN UINT16  Val
  )
{
  UINT32  Try;

  DelayMs (35U);
  for (Try = 0U; Try < 5U; Try++) {
    UINT8  Buf[5];
    UINT8  St = 0xFFU;

    Buf[0] = 0xBFU;
    Buf[1] = Cmd;
    Buf[2] = 0x00U;
    Buf[3] = (UINT8)Val;
    Buf[4] = (UINT8)(Val >> 8);
    if (!NvtWrite (mEventBufAddr + NVT_EVENT_HOST_CMD, Buf, sizeof (Buf))) {
      return FALSE;
    }

    DelayMs (20U);
    if (!NvtRead (mEventBufAddr + NVT_EVENT_HOST_CMD, &St, 1U)) {
      return FALSE;
    }

    if (St == 0U) {
      return TRUE;
    }
  }

  return FALSE;
}

STATIC BOOLEAN
NvtStartScanning (
  VOID
  )
{
  UINT32  Try;
  UINT8   Info[38];
  UINT8   DozeDelay[2] = { 120U, 0U };

  mFwVer = 0U;
  for (Try = 0U; Try < 4U; Try++) {
    if (!NvtRead (mEventBufAddr + NVT_EVENT_FWINFO, Info, sizeof (Info))) {
      return FALSE;
    }

    if ((UINT8)(Info[0] + Info[1]) == 0xFFU) {
      mFwVer = Info[0];
      break;
    }
  }

  if (!NvtSendCustomCmd (0x04U, 0x0000U)) {
    return FALSE;
  }

  if (!NvtSendCustomCmd (0x19U, 0x0000U)) {
    return FALSE;
  }

  if (!NvtWrite (NVT_DOZE_DELAY_ADDR, DozeDelay, sizeof (DozeDelay))) {
    return FALSE;
  }

  (VOID)NvtSendCustomCmd (0x01U, 0x0001U);
  (VOID)NvtSendCustomCmd (0x0FU, 0x0001U);
  return TRUE;
}

STATIC BOOLEAN
NvtReadFullFrame (
  OUT UINT8  *Frame
  )
{
  UINTN  Total = ST_NVT_THP_FRAME_LEN - 1U;
  UINTN  Done  = 0U;

  Frame[0] = 0U;
  while (Done < Total) {
    UINTN  Chunk = Total - Done;
    if (Chunk > ST_NVT_READ_MAX) {
      Chunk = ST_NVT_READ_MAX;
    }

    if (!NvtRead (mEventBufAddr + (UINT32)Done, Frame + 1U + Done, Chunk)) {
      return FALSE;
    }

    Done += Chunk;
  }

  return TRUE;
}

// ---------------------------------------------------------------------------
// Hardware teardown (shared by failure cleanup & ExitBootServices)
// ---------------------------------------------------------------------------

STATIC VOID
QuiesceHardware (
  IN BOOLEAN  InExitBootServices
  )
{
  UINT32  IrqBase;

  if (mTimer != NULL) {
    (VOID)gBS->SetTimer (mTimer, TimerCancel, 0);
  }

  if (!mHardwareTouched) {
    return;
  }

  // Stop NT36532E continuous 120 Hz scan cleanly so OS bring-up starts fresh.
  if (mStarted && mGeniReady && (mScratchTx != NULL)) {
    (VOID)NvtWriteByte (NVT_SWRST_SIF_ADDR, 0x69U);
  }

  if (mClocksReady) {
    GeniRecover ();
  }

  IrqBase = ST_GPIO_IRQ * ST_GPIO_STRIDE;
  Wr32 (ST_TLMM_BASE, IrqBase + TLMM_INTR_CFG, Rd32 (ST_TLMM_BASE, IrqBase + TLMM_INTR_CFG) & ~((1U << 4) | 1U));
  Wr32 (ST_TLMM_BASE, IrqBase + TLMM_INTR_STATUS, 0U);

  if (mSmmuMapped && !mSmmuReuse) {
    Wr32 (ST_SMMU_BASE, 0x800U + 4U * mSmmuSlot, 0U);
    Wr32 (ST_SMMU_BASE, 0xC00U + 4U * mSmmuSlot, 0U);
    mSmmuMapped = FALSE;
  }

  if (!InExitBootServices) {
    if (mDmaPhys != 0ULL) {
      gBS->FreePages (mDmaPhys, TOUCH_DMA_PAGES);
      mDmaPhys   = 0ULL;
      mDmaTxVirt = NULL;
      mDmaRxVirt = NULL;
    }
  }
}

STATIC
VOID
EFIAPI
OnExitBootServices (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  (VOID)Event;
  (VOID)Context;
  mExited = TRUE;
  QuiesceHardware (TRUE);
}

// ---------------------------------------------------------------------------
// Periodic touch polling
// ---------------------------------------------------------------------------

STATIC
VOID
EFIAPI
PollTouch (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  UINT32           IrqBase;
  BOOLEAN          Edge;
  BOOLEAN          High;
  UINT8            Peek[ST_NVT_THP_PEEK_LEN];
  UINT32           Counter;
  UINT32           Type;
  UINT32           DataType;
  ST_TOUCH_SAMPLE  Sample;

  (VOID)Event;
  (VOID)Context;

  if (mExited || !mStarted || mInitFailed) {
    return;
  }

  if (mAuxCooldownTicks > 0U) {
    mAuxCooldownTicks--;
  }

  mInsuranceTicks++;
  IrqBase = ST_GPIO_IRQ * ST_GPIO_STRIDE;
  Edge    = ((Rd32 (ST_TLMM_BASE, IrqBase + TLMM_INTR_STATUS) & 1U) != 0U);
  High    = ((Rd32 (ST_TLMM_BASE, IrqBase + TLMM_IO) & 1U) != 0U);

  if (!Edge && !High && (mInsuranceTicks < INSURANCE_POLL_TICKS)) {
    return;
  }

  if (Edge) {
    Wr32 (ST_TLMM_BASE, IrqBase + TLMM_INTR_STATUS, 0U);
  }

  mInsuranceTicks = 0U;

  if (!NvtRead (mEventBufAddr + ST_NVT_THP_HDR_LEN - 1U, Peek, sizeof (Peek))) {
    if (++mConsecErrors >= MAX_CONSEC_BUS_ERRORS) {
      (VOID)gBS->SetTimer (mTimer, TimerCancel, 0);
      RecordDiag ("poll-err", -5);
    }

    return;
  }

  mConsecErrors = 0U;
  if (!ShengNvtPeekValid (Peek)) {
    return;
  }

  Counter = ShengNvtPeekCounter (Peek);
  if (Counter == mLastCounter) {
    return;
  }

  DataType = ShengNvtPeekDataType (Peek);
  if (DataType == ST_NVT_DATA_TYPE_AUX) {
    mLastCounter = Counter;
    if ((++mAuxRun >= 4U) && (mAuxCooldownTicks == 0U)) {
      mAuxRun           = 0U;
      mAuxCooldownTicks = 32U;
      (VOID)NvtSendCustomCmd (0x04U, 0x0000U);
    }

    return;
  }

  mAuxRun = 0U;
  Type    = ShengNvtPeekType (Peek);
  if ((Type != 2U) && (Type != 4U)) {
    mLastCounter = Counter;
    return;
  }

  if (!NvtReadFullFrame (mFrameBuf)) {
    if (++mConsecErrors >= MAX_CONSEC_BUS_ERRORS) {
      (VOID)gBS->SetTimer (mTimer, TimerCancel, 0);
      RecordDiag ("frame-err", -5);
    }

    return;
  }

  if (!ShengNvtPeekValid (mFrameBuf + ST_NVT_THP_HDR_LEN)) {
    return;
  }

  Counter = ShengNvtPeekCounter (mFrameBuf + ST_NVT_THP_HDR_LEN);
  if (Counter == mLastCounter) {
    return;
  }

  mLastCounter = Counter;
  Type         = ShengNvtPeekType (mFrameBuf + ST_NVT_THP_HDR_LEN);
  if ((Type != 2U) && (Type != 4U)) {
    return;
  }

  ShengNvtExtractMatrix (mFrameBuf, mMatrixBuf);
  ShengTouchTrackerProcess (mTracker, mMatrixBuf, Type, &Sample);
  mFrameCount++;

  if (!Sample.Ready) {
    return;
  }

  if ((Sample.Active != mPrevActive) ||
      (Sample.Active && ((Sample.ScreenX != mPrevX) || (Sample.ScreenY != mPrevY))))
  {
    EFI_TPL  Tpl = gBS->RaiseTPL (TPL_NOTIFY);

    mPrevActive          = Sample.Active;
    mPrevX               = Sample.ScreenX;
    mPrevY               = Sample.ScreenY;
    mState.CurrentX      = (UINT64)Sample.ScreenX;
    mState.CurrentY      = (UINT64)Sample.ScreenY;
    mState.CurrentZ      = 0ULL;
    mState.ActiveButtons = Sample.Active ? EFI_ABSP_TouchActive : 0U;
    mHasNewState         = TRUE;
    if (mAbsPtr.WaitForInput != NULL) {
      gBS->SignalEvent (mAbsPtr.WaitForInput);
    }

    gBS->RestoreTPL (Tpl);
  }
}

// ---------------------------------------------------------------------------
// ESP firmware loader & deferred fail-safe bring-up
// ---------------------------------------------------------------------------

STATIC
EFI_STATUS
TryReadFileFromVolume (
  IN  EFI_HANDLE    Volume,
  IN  CONST CHAR16  *Path,
  OUT UINT8         **OutData,
  OUT UINTN         *OutSize
  )
{
  EFI_STATUS                       Status;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Fs;
  EFI_FILE_PROTOCOL                *Root = NULL;
  EFI_FILE_PROTOCOL                *File = NULL;
  EFI_FILE_INFO                    *Info = NULL;
  UINTN                            InfoSize = 0U;
  UINTN                            ReadSize;
  VOID                             *Buf;

  *OutData = NULL;
  *OutSize = 0U;

  Status = gBS->HandleProtocol (Volume, &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = Fs->OpenVolume (Fs, &Root);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = Root->Open (Root, &File, (CHAR16 *)Path, EFI_FILE_MODE_READ, 0);
  Root->Close (Root);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = File->GetInfo (File, &gEfiFileInfoGuid, &InfoSize, NULL);
  if ((Status != EFI_BUFFER_TOO_SMALL) || (InfoSize == 0U)) {
    File->Close (File);
    return EFI_DEVICE_ERROR;
  }

  Info = AllocatePool (InfoSize);
  if (Info == NULL) {
    File->Close (File);
    return EFI_OUT_OF_RESOURCES;
  }

  Status = File->GetInfo (File, &gEfiFileInfoGuid, &InfoSize, Info);
  if (EFI_ERROR (Status) ||
      ((Info->Attribute & EFI_FILE_DIRECTORY) != 0U) ||
      (Info->FileSize < 0x40ULL) ||
      (Info->FileSize > (UINT64)TOUCH_FW_MAX_BYTES))
  {
    FreePool (Info);
    File->Close (File);
    return EFI_NOT_FOUND;
  }

  ReadSize = (UINTN)Info->FileSize;
  FreePool (Info);

  Buf = AllocatePool (ReadSize);
  if (Buf == NULL) {
    File->Close (File);
    return EFI_OUT_OF_RESOURCES;
  }

  Status = File->Read (File, &ReadSize, Buf);
  File->Close (File);
  if (EFI_ERROR (Status) || (ReadSize < 0x40U)) {
    FreePool (Buf);
    return EFI_DEVICE_ERROR;
  }

  *OutData = (UINT8 *)Buf;
  *OutSize = ReadSize;
  return EFI_SUCCESS;
}

STATIC
VOID
FreeWorkingBuffers (
  VOID
  )
{
  if (mScratchTx != NULL) {
    FreePool (mScratchTx);
    mScratchTx = NULL;
  }

  if (mScratchRx != NULL) {
    FreePool (mScratchRx);
    mScratchRx = NULL;
  }

  if (mFrameBuf != NULL) {
    FreePool (mFrameBuf);
    mFrameBuf = NULL;
  }

  if (mMatrixBuf != NULL) {
    FreePool (mMatrixBuf);
    mMatrixBuf = NULL;
  }

  if (mTracker != NULL) {
    FreePool (mTracker);
    mTracker = NULL;
  }
}

STATIC
VOID
EFIAPI
OnSimpleFs (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  STATIC CONST CHAR16  *FwPaths[2] = {
    L"\\EFI\\UniXNU\\novatek_nt36532_n81a_fw_csot.bin",
    L"\\EFI\\UniXNU\\touch_fw.bin"
  };

  EFI_STATUS  Status;
  EFI_HANDLE  *Handles = NULL;
  UINTN       Count    = 0U;
  UINTN       Index;
  UINTN       PIdx;
  UINT8       *FwData = NULL;
  UINTN       FwSize  = 0U;
  ST_NVT_FW   Fw;
  UINT64      LevelHz[ST_DFS_LEVELS];

  (VOID)Event;
  (VOID)Context;
  if (mStarted || mInitFailed || mExited) {
    return;
  }

  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status) || (Handles == NULL)) {
    return;
  }

  for (PIdx = 0U; (PIdx < 2U) && (FwData == NULL); PIdx++) {
    for (Index = 0U; Index < Count; Index++) {
      if (!EFI_ERROR (TryReadFileFromVolume (Handles[Index], FwPaths[PIdx], &FwData, &FwSize))) {
        break;
      }
    }
  }

  FreePool (Handles);

  //
  // CRITICAL FAIL-SAFE: firmware not present on any mounted volume yet ->
  // do NOT touch clocks, GPIOs, SMMU, or SPI hardware!
  //
  if (FwData == NULL) {
    RecordDiag ("no-fw", 0);
    return;
  }

  if (!ShengNvtParseFw (&Fw, FwData, FwSize)) {
    FreePool (FwData);
    mInitFailed = TRUE;
    RecordDiag ("bad-fw", -8);
    return;
  }

  mScratchTx = AllocatePool (ST_NVT_XFER_CHUNK + 8U);
  mScratchRx = AllocatePool (ST_NVT_READ_MAX + 4U);
  mFrameBuf  = AllocatePool (ST_NVT_THP_FRAME_LEN);
  mMatrixBuf = AllocatePool (ST_NODES * sizeof (ST_I16));
  mTracker   = AllocatePool (sizeof (ST_TOUCH_TRACKER));
  if ((mScratchTx == NULL) || (mScratchRx == NULL) || (mFrameBuf == NULL) ||
      (mMatrixBuf == NULL) || (mTracker == NULL))
  {
    FreePool (FwData);
    FreeWorkingBuffers ();
    mInitFailed = TRUE;
    RecordDiag ("oom", -12);
    return;
  }

  ShengTouchTrackerInit (mTracker);

  mHardwareTouched = TRUE;
  if (!SetupClocks (LevelHz)) {
    FreePool (FwData);
    QuiesceHardware (FALSE);
    FreeWorkingBuffers ();
    mInitFailed = TRUE;
    RecordDiag ("clocks", -110);
    return;
  }

  mClocksReady = TRUE;
  SetupPins ();

  if (!SetupGeniSpi (LevelHz)) {
    FreePool (FwData);
    QuiesceHardware (FALSE);
    FreeWorkingBuffers ();
    mInitFailed = TRUE;
    RecordDiag ("geni", -19);
    return;
  }

  mGeniReady = TRUE;

  if (!NvtIdentify ()) {
    FreePool (FwData);
    QuiesceHardware (FALSE);
    FreeWorkingBuffers ();
    mInitFailed = TRUE;
    RecordDiag ("identify", -19);
    return;
  }

  if (!NvtDownloadFirmware (&Fw)) {
    FreePool (FwData);
    QuiesceHardware (FALSE);
    FreeWorkingBuffers ();
    mInitFailed = TRUE;
    RecordDiag ("download", -110);
    return;
  }

  FreePool (FwData);
  FwData = NULL;

  if (!NvtStartScanning ()) {
    QuiesceHardware (FALSE);
    FreeWorkingBuffers ();
    mInitFailed = TRUE;
    RecordDiag ("scan", -5);
    return;
  }

  Status = gBS->InstallMultipleProtocolInterfaces (
                  &mHandle,
                  &gEfiDevicePathProtocolGuid,
                  &mTouchPath,
                  &gEfiAbsolutePointerProtocolGuid,
                  &mAbsPtr,
                  NULL
                  );
  if (EFI_ERROR (Status)) {
    QuiesceHardware (FALSE);
    FreeWorkingBuffers ();
    mInitFailed = TRUE;
    RecordDiag ("install", -12);
    return;
  }

  mProtocolInstalled = TRUE;
  mStarted           = TRUE;

  Status = gBS->SetTimer (mTimer, TimerPeriodic, EFI_TIMER_PERIOD_MILLISECONDS (POLL_INTERVAL_MS));
  if (EFI_ERROR (Status)) {
    QuiesceHardware (FALSE);
    mStarted    = FALSE;
    mInitFailed = TRUE;
    RecordDiag ("timer", -12);
    return;
  }

  RecordDiag ("online", 0);
}

EFI_STATUS
EFIAPI
ShengTouchDxeEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS  Status;

  (VOID)ImageHandle;
  (VOID)SystemTable;

  Status = gBS->CreateEvent (EVT_NOTIFY_WAIT, TPL_NOTIFY, TouchWaitNotify, NULL, &mAbsPtr.WaitForInput);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = gBS->CreateEvent (EVT_TIMER | EVT_NOTIFY_SIGNAL, TPL_CALLBACK, PollTouch, NULL, &mTimer);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = gBS->CreateEventEx (
                  EVT_NOTIFY_SIGNAL,
                  TPL_CALLBACK,
                  OnExitBootServices,
                  NULL,
                  &gEfiEventExitBootServicesGuid,
                  &mExitEvent
                  );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  mFsEvent = EfiCreateProtocolNotifyEvent (
               &gEfiSimpleFileSystemProtocolGuid,
               TPL_CALLBACK,
               OnSimpleFs,
               NULL,
               &mFsReg
               );
  OnSimpleFs (NULL, NULL);
  return EFI_SUCCESS;
}
