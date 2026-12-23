/** @file
  Pure-integer core helpers for Xiaomi Pad 6S Pro (sheng) NT36532E touchscreen:
    - SM8550 GCC QUP1 SE4 DFS clock-rate calculation & divider selection
    - Novatek NT36532E host-download firmware partition parser & word CRC-32
    - THP frame header integrity check & 40x60 mutual-capacitance extractor
    - Lightweight single-pointer capacitance peak tracker & screen coordinate
      mapper (3048x2032, Y mirrored per hardware verification)

  Zero floating-point operations (AArch64 -mgeneral-regs-only safe).
  Host-testable without EDK II headers.

  Copyright (c) 2026, AloneAtWar / sheng-macos-dualboot contributors.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef SHENG_TOUCH_CORE_H_
#define SHENG_TOUCH_CORE_H_

#ifdef SHENG_TOUCH_HOST_TEST
#include <stdint.h>
#include <stddef.h>
#include <string.h>
typedef uint8_t   ST_U8;
typedef int16_t   ST_I16;
typedef uint16_t  ST_U16;
typedef int32_t   ST_I32;
typedef uint32_t  ST_U32;
typedef int64_t   ST_I64;
typedef uint64_t  ST_U64;
typedef size_t    ST_SIZE;
typedef uint8_t   ST_BOOL;
#define ST_TRUE   1
#define ST_FALSE  0
#define ST_ZERO(p, n)   memset ((p), 0, (n))
#define ST_COPY(d, s, n) memcpy ((d), (s), (n))
#else
#include <Uefi.h>
#include <Library/BaseMemoryLib.h>
typedef UINT8    ST_U8;
typedef INT16    ST_I16;
typedef UINT16   ST_U16;
typedef INT32    ST_I32;
typedef UINT32   ST_U32;
typedef INT64    ST_I64;
typedef UINT64   ST_U64;
typedef UINTN    ST_SIZE;
typedef BOOLEAN  ST_BOOL;
#define ST_TRUE   TRUE
#define ST_FALSE  FALSE
#define ST_ZERO(p, n)    ZeroMem ((p), (n))
#define ST_COPY(d, s, n) CopyMem ((d), (s), (n))
#endif

// ---------------------------------------------------------------------------
// SM8550 board constants for QUP1 SE4 (SPI4) & NT36532E TDDI panel
// ---------------------------------------------------------------------------

#define ST_GCC_BASE             0x00100000ULL
#define ST_QUP1_SE4_BASE        0x00A90000ULL
#define ST_QUP1_WRAPPER_BASE    0x00AC0000ULL
#define ST_TLMM_BASE            0x0F100000ULL
#define ST_SMMU_BASE            0x15000000ULL
#define ST_QUP1_SMMU_SID        0x00A3U

#define ST_GCC_GPLL0_MODE       0x00000U
#define ST_GCC_GPLL0_ENABLE     0x52018U
#define ST_GCC_QUP1_VOTE        0x52008U
#define ST_VOTE_WRAP1_CORE_2X   (1U << 18)
#define ST_VOTE_WRAP1_CORE      (1U << 19)
#define ST_VOTE_WRAP1_M_AHB     (1U << 20)
#define ST_VOTE_WRAP1_S_AHB     (1U << 21)
#define ST_VOTE_WRAP1_S4        (1U << 26)
#define ST_VOTE_QUP1_S4_ALL     (ST_VOTE_WRAP1_CORE_2X | ST_VOTE_WRAP1_CORE | \
                                 ST_VOTE_WRAP1_M_AHB | ST_VOTE_WRAP1_S_AHB | ST_VOTE_WRAP1_S4)
#define ST_HALT_M_AHB           0x2327CU
#define ST_HALT_S_AHB           0x23280U
#define ST_HALT_CORE            0x23284U
#define ST_HALT_CORE_2X         0x23294U
#define ST_HALT_S4              0x184E4U
#define ST_CBCR_CLK_OFF         (1U << 31)
#define ST_CBCR_HW_CTL          (1U << 1)

#define ST_S4_RCG               0x184F0U
#define ST_RCG_PERF_CFG(l)      (ST_S4_RCG + 0x1CU + 4U * (l))
#define ST_RCG_PERF_M(l)        (ST_S4_RCG + 0x5CU + 4U * (l))
#define ST_RCG_PERF_N(l)        (ST_S4_RCG + 0x9CU + 4U * (l))
#define ST_DFS_LEVELS           8U

#define ST_GPIO_STRIDE          0x1000U
#define ST_GPIO_IRQ             25U
#define ST_GPIO_SPI_MISO        44U
#define ST_GPIO_SPI_MOSI        45U
#define ST_GPIO_SPI_CLK         46U
#define ST_GPIO_SPI_CS          47U
#define ST_PIN_QUP1_SE4_6MA     ((1U << 2) | (2U << 6))

#define ST_SPI_TARGET_HZ        19200000U

// ---------------------------------------------------------------------------
// NT36532E firmware & THP frame constants (Xiaomi Pad 6S Pro N81A CSOT panel)
// ---------------------------------------------------------------------------

#define ST_NVT_MAX_PARTS        64U
#define ST_NVT_XFER_CHUNK       (63U * 1024U)
#define ST_NVT_READ_MAX         8192U
#define ST_NVT_THP_HDR_LEN      257U
#define ST_NVT_THP_PAY_LEN      5160U
#define ST_NVT_THP_FRAME_LEN    (ST_NVT_THP_HDR_LEN + ST_NVT_THP_PAY_LEN)
#define ST_NVT_THP_MATRIX_OFF   (ST_NVT_THP_HDR_LEN + 0x40U)
#define ST_NVT_THP_PEEK_LEN     64U
#define ST_NVT_THP_DATA_TYPE    0x38U
#define ST_NVT_DATA_TYPE_AUX    0x1DU

#define ST_PANEL_W              3048U
#define ST_PANEL_H              2032U
#define ST_SUPER_RES            10
#define ST_LONG_MAX             30480
#define ST_SHORT_MAX            20320

#define ST_ROWS                 40
#define ST_COLS                 60
#define ST_NODES                (ST_ROWS * ST_COLS)

// N81A official mutual-capacitance thresholds
#define ST_NOISE_THD            100
#define ST_PEAK_THD             220
#define ST_DOWN_THD             300
#define ST_UP_THD               220
#define ST_COORD_REDUCE         60
#define ST_PALM_MIN_NODES       60
#define ST_PALM_POS_THD         300
#define ST_PALM_NEG_THD         (-300)
#define ST_PALM_AREA_L1         110
#define ST_PALM_AREA_L2         70
#define ST_PALM_NEG_L1          30
#define ST_PALM_NEG_L2          30
#define ST_PALM_SUM_THD         120
#define ST_PALM_RETAIN_FRAMES   20
#define ST_EDGE_BORDER_NODES    9
#define ST_EDGE_ZONE_UNITS      (67 * ST_SUPER_RES)
#define ST_STARTUP_FRAMES       12U
#define ST_HOLD_FRAMES          3U
#define ST_REF_INTERVAL         10U
#define ST_REF_RATE             12

// ---------------------------------------------------------------------------
// SM8550 DFS clock-rate & SPI divider selection
// ---------------------------------------------------------------------------

typedef struct {
  ST_U32  Level;
  ST_U32  Div;
  ST_U64  SclkHz;
  ST_U64  ActualHz;
} ST_CLOCK_CHOICE;

static inline ST_U64
ShengTouchSrcHz (
  ST_U32  Sel
  )
{
  if (Sel == 0U) {
    return 19200000ULL;
  }

  if (Sel == 1U) {
    return 600000000ULL;
  }

  if (Sel == 6U) {
    return 300000000ULL;
  }

  return 0ULL;
}

static inline ST_U64
ShengTouchDfsHz (
  ST_U32  Cfg,
  ST_U32  MReg,
  ST_U32  NReg
  )
{
  ST_U32  Src;
  ST_U32  Mode;
  ST_U32  Hid;
  ST_U64  Rate;

  Src  = (Cfg >> 8) & 7U;
  Mode = (Cfg >> 12) & 3U;
  Hid  = Cfg & 0x1FU;
  Rate = ShengTouchSrcHz (Src);
  if (Rate == 0ULL) {
    return 0ULL;
  }

  if (Hid != 0U) {
    Rate = (Rate * 2ULL) / (ST_U64)(Hid + 1U);
  }

  if (Mode != 0U) {
    ST_U32  M = MReg & 0xFFFFU;
    ST_U32  N = ((~NReg) & 0xFFFFU) + M;
    if (N != 0U) {
      Rate = (Rate * (ST_U64)M) / (ST_U64)N;
    }
  }

  return Rate;
}

static inline ST_BOOL
ShengTouchChooseClock (
  const ST_U64     *LevelHz,
  ST_U32           Count,
  ST_U32           Oversampling,
  ST_U32           TargetHz,
  ST_CLOCK_CHOICE  *Out
  )
{
  ST_BOOL  Found = ST_FALSE;
  ST_U32   L;

  if ((LevelHz == NULL) || (Out == NULL) || (Oversampling == 0U) || (TargetHz == 0U)) {
    return ST_FALSE;
  }

  for (L = 0U; L < Count; L++) {
    ST_U64  F = LevelHz[L];
    ST_U64  Denom;
    ST_U64  Div;
    ST_U64  Actual;

    if (F == 0ULL) {
      continue;
    }

    Denom = (ST_U64)Oversampling * (ST_U64)TargetHz;
    Div   = (F + Denom - 1ULL) / Denom;
    if (Div < 1ULL) {
      Div = 1ULL;
    }

    if (Div > 0xFFFULL) {
      continue;
    }

    Actual = F / ((ST_U64)Oversampling * Div);
    if (Actual > (ST_U64)TargetHz) {
      continue;
    }

    if (!Found ||
        (Actual > Out->ActualHz) ||
        ((Actual == Out->ActualHz) && ((ST_U32)Div < Out->Div)))
    {
      Out->Level    = L;
      Out->Div      = (ST_U32)Div;
      Out->SclkHz   = F;
      Out->ActualHz = Actual;
      Found         = ST_TRUE;
    }
  }

  return Found;
}

// ---------------------------------------------------------------------------
// NT36532E firmware partition parser & word-wise CRC-32
// ---------------------------------------------------------------------------

typedef struct {
  ST_U32  BinAddr;
  ST_U32  SramAddr;
  ST_U32  Size;
  ST_U32  Crc;
} ST_NVT_PART;

typedef struct {
  const ST_U8  *Data;
  ST_SIZE      Size;
  ST_U32       PartCount;
  ST_BOOL      CascadeSecondHdr;
  ST_NVT_PART  Parts[ST_NVT_MAX_PARTS];
} ST_NVT_FW;

static inline ST_BOOL
ShengNvtReadLe32 (
  const ST_U8  *Buf,
  ST_SIZE      BufSize,
  ST_SIZE      Offset,
  ST_U32       *Out
  )
{
  if ((Offset > BufSize) || (BufSize - Offset < 4U)) {
    return ST_FALSE;
  }

  *Out = (ST_U32)Buf[Offset] |
         ((ST_U32)Buf[Offset + 1U] << 8) |
         ((ST_U32)Buf[Offset + 2U] << 16) |
         ((ST_U32)Buf[Offset + 3U] << 24);
  return ST_TRUE;
}

static inline ST_U32
ShengNvtCrc32Words (
  const ST_U8  *Data,
  ST_SIZE      Len,
  ST_SIZE      Avail
  )
{
  ST_U32   Crc   = 0xFFFFFFFFU;
  ST_SIZE  Words = (Len + 4U) / 4U;
  ST_SIZE  I;

  for (I = 0U; I < Words; I++) {
    ST_U32  Word = 0U;
    ST_U32  B;
    ST_U32  Bit;

    for (B = 0U; B < 4U; B++) {
      ST_SIZE  At = I * 4U + B;
      if (At < Avail) {
        Word |= (ST_U32)Data[At] << (8U * B);
      }
    }

    Crc ^= Word;
    for (Bit = 0U; Bit < 32U; Bit++) {
      if ((Crc & 0x80000000U) != 0U) {
        Crc = (Crc << 1) ^ 0x04C11DB7U;
      } else {
        Crc <<= 1;
      }
    }
  }

  return Crc;
}

static inline ST_BOOL
ShengNvtParseFw (
  ST_NVT_FW    *Fw,
  const ST_U8  *Data,
  ST_SIZE      Size
  )
{
  ST_U32   EndOff;
  ST_U32   InfoSecCount;
  ST_U32   Pos;
  ST_U32   OvlyInfo;
  ST_U32   OvlySecCount;
  ST_U32   TotalParts;
  ST_U32   Idx;
  ST_BOOL  FoundBinHdr;

  if ((Fw == NULL) || (Data == NULL) || (Size < 0x40U)) {
    return ST_FALSE;
  }

  ST_ZERO (Fw, sizeof (*Fw));
  Fw->Data = Data;
  Fw->Size = Size;

  if (!ShengNvtReadLe32 (Data, Size, 0U, &EndOff) || (EndOff < 0x30U) || ((ST_SIZE)EndOff > Size)) {
    return ST_FALSE;
  }

  Fw->CascadeSecondHdr = ((Data[0x20] & 0x02U) != 0U) ? ST_TRUE : ST_FALSE;

  InfoSecCount = 0U;
  Pos          = 0x30U;
  if (Fw->CascadeSecondHdr) {
    while (Pos < EndOff / 2U) {
      InfoSecCount++;
      Pos += 0x10U;
    }

    InfoSecCount += 1U;
  } else {
    while (Pos < EndOff) {
      InfoSecCount++;
      Pos += 0x10U;
    }
  }

  OvlyInfo     = (Data[0x28] >> 4) & 1U;
  OvlySecCount = (OvlyInfo != 0U) ? (Data[0x28] & 0x0FU) : 0U;
  TotalParts   = 2U + OvlySecCount + InfoSecCount;
  if ((TotalParts < 2U) || (TotalParts > ST_NVT_MAX_PARTS)) {
    return ST_FALSE;
  }

  Fw->PartCount = TotalParts;
  FoundBinHdr   = ST_FALSE;

  for (Idx = 0U; Idx < TotalParts; Idx++) {
    ST_NVT_PART  *P = &Fw->Parts[Idx];

    if (Idx < 2U) {
      if (!ShengNvtReadLe32 (Data, Size, Idx * 12U, &P->BinAddr) ||
          !ShengNvtReadLe32 (Data, Size, 4U + Idx * 12U, &P->SramAddr) ||
          !ShengNvtReadLe32 (Data, Size, 8U + Idx * 12U, &P->Size))
      {
        return ST_FALSE;
      }

      if ((P->Size == 0U) || ((ST_U64)P->BinAddr + (ST_U64)P->Size > (ST_U64)Size)) {
        return ST_FALSE;
      }

      P->Crc = ShengNvtCrc32Words (Data + P->BinAddr, P->Size, Size - P->BinAddr);
    } else if (Idx < 2U + InfoSecCount) {
      if (!FoundBinHdr) {
        Pos = 0x30U + 0x10U * (Idx - 2U);
      } else if (Fw->CascadeSecondHdr) {
        Pos = EndOff - 0x10U;
      }

      if (!ShengNvtReadLe32 (Data, Size, Pos, &P->SramAddr) ||
          !ShengNvtReadLe32 (Data, Size, Pos + 4U, &P->Size) ||
          !ShengNvtReadLe32 (Data, Size, Pos + 8U, &P->BinAddr) ||
          !ShengNvtReadLe32 (Data, Size, Pos + 12U, &P->Crc))
      {
        return ST_FALSE;
      }

      if ((P->BinAddr < EndOff) && (P->Size != 0U)) {
        FoundBinHdr = ST_TRUE;
      }
    } else {
      Pos = Fw->Parts[1].BinAddr + 0x10U * (Idx - 2U - InfoSecCount);
      if (!ShengNvtReadLe32 (Data, Size, Pos, &P->SramAddr) ||
          !ShengNvtReadLe32 (Data, Size, Pos + 4U, &P->Size) ||
          !ShengNvtReadLe32 (Data, Size, Pos + 8U, &P->BinAddr) ||
          !ShengNvtReadLe32 (Data, Size, Pos + 12U, &P->Crc))
      {
        return ST_FALSE;
      }
    }

    if ((ST_U64)P->BinAddr + (ST_U64)P->Size > (ST_U64)Size) {
      return ST_FALSE;
    }
  }

  return ST_TRUE;
}

// ---------------------------------------------------------------------------
// THP frame header & 40x60 matrix helpers
// ---------------------------------------------------------------------------

static inline ST_BOOL
ShengNvtPeekValid (
  const ST_U8  *Hdr
  )
{
  ST_U16  Crc;
  ST_U16  InvCrc;
  ST_U32  Mk;
  ST_U32  InvMk;

  if (Hdr == NULL) {
    return ST_FALSE;
  }

  Crc    = (ST_U16)((ST_U16)Hdr[4] | ((ST_U16)Hdr[5] << 8));
  InvCrc = (ST_U16)((ST_U16)Hdr[12] | ((ST_U16)Hdr[13] << 8));
  Mk     = (ST_U32)Hdr[8] | ((ST_U32)Hdr[9] << 8) | ((ST_U32)Hdr[10] << 16) | ((ST_U32)Hdr[11] << 24);
  InvMk  = (ST_U32)Hdr[16] | ((ST_U32)Hdr[17] << 8) | ((ST_U32)Hdr[18] << 16) | ((ST_U32)Hdr[19] << 24);
  return ((InvCrc == (ST_U16)(~Crc)) && (InvMk == (~Mk))) ? ST_TRUE : ST_FALSE;
}

static inline ST_U32
ShengNvtPeekCounter (
  const ST_U8  *Hdr
  )
{
  return (ST_U32)Hdr[2] | ((ST_U32)Hdr[3] << 8);
}

static inline ST_U32
ShengNvtPeekType (
  const ST_U8  *Hdr
  )
{
  return (ST_U32)Hdr[24];
}

static inline ST_U32
ShengNvtPeekDataType (
  const ST_U8  *Hdr
  )
{
  return (ST_U32)Hdr[ST_NVT_THP_DATA_TYPE];
}

static inline void
ShengNvtExtractMatrix (
  const ST_U8  *Frame,
  ST_I16       *Matrix
  )
{
  ST_U32  I;

  for (I = 0U; I < ST_NODES; I++) {
    ST_U32  Off = ST_NVT_THP_MATRIX_OFF + I * 2U;
    Matrix[I] = (ST_I16)((ST_U16)Frame[Off] | ((ST_U16)Frame[Off + 1U] << 8));
  }
}

// ---------------------------------------------------------------------------
// Panel physical sensor map & coordinate transform (3048x2032, Y mirrored)
// ---------------------------------------------------------------------------

static const ST_I32  mStRowCenter[ST_ROWS] = {
  26, 78, 130, 182, 234, 286, 338, 390, 442, 494,
  546, 598, 650, 702, 754, 806, 856, 906, 956, 1006,
  1056, 1106, 1156, 1206, 1256, 1306, 1356, 1406, 1456, 1506,
  1556, 1606, 1656, 1706, 1756, 1806, 1856, 1906, 1956, 2006
};

static const ST_I32  mStColCenter[ST_COLS] = {
  25, 75, 125, 175, 225, 275, 325, 375, 425, 476,
  528, 580, 632, 684, 736, 788, 840, 892, 944, 996,
  1048, 1099, 1149, 1199, 1249, 1299, 1349, 1399, 1449, 1499,
  1549, 1599, 1649, 1699, 1749, 1799, 1849, 1899, 1949, 2000,
  2052, 2104, 2156, 2208, 2260, 2312, 2364, 2416, 2468, 2520,
  2572, 2623, 2673, 2723, 2773, 2823, 2873, 2923, 2973, 3023
};

static inline ST_I32
ShengTouchEdgeMap (
  ST_I32   Value,
  ST_I32   Maximum,
  ST_BOOL  LowBias
  )
{
  const ST_I32  Edge     = 600;
  const ST_I32  Gain     = 4350;
  const ST_I32  Base     = 2700;
  ST_I32        EdgeEnd  = Maximum - Edge;

  if (Value < Edge) {
    ST_I32  Mapped = Gain * (Edge - Value) / Base;
    if (Mapped > Edge - 1) {
      Mapped = Edge - 1;
    }

    return Edge - Mapped - (LowBias ? 1 : 0);
  }

  if (Value > EdgeEnd) {
    ST_I32  Mapped = Gain * (Value - EdgeEnd) / Base;
    if (Mapped > Edge - 1) {
      Mapped = Edge - 1;
    }

    return EdgeEnd + Mapped;
  }

  return Value;
}

//
// Convert raw NT36532E sensor units (0.1 px: X in 0..30479, Y in 0..20319)
// into 3048x2032 landscape framebuffer coordinates.
// Hardware calibration on sheng N81A: X matches display left->right; Y is
// inverted (top of screen corresponds to raw_y near 20319).
//
static inline void
ShengTouchMapToScreen (
  ST_I32  RawX,
  ST_I32  RawY,
  ST_U32  *ScreenX,
  ST_U32  *ScreenY
  )
{
  ST_I32  ClampedX = RawX;
  ST_I32  ClampedY = RawY;
  ST_I32  MirroredY;

  if (ClampedX < 0) {
    ClampedX = 0;
  } else if (ClampedX > ST_LONG_MAX - 1) {
    ClampedX = ST_LONG_MAX - 1;
  }

  if (ClampedY < 0) {
    ClampedY = 0;
  } else if (ClampedY > ST_SHORT_MAX - 1) {
    ClampedY = ST_SHORT_MAX - 1;
  }

  MirroredY = (ST_SHORT_MAX - 1) - ClampedY;
  if (ScreenX != NULL) {
    *ScreenX = (ST_U32)(ClampedX / ST_SUPER_RES);
  }

  if (ScreenY != NULL) {
    *ScreenY = (ST_U32)(MirroredY / ST_SUPER_RES);
  }
}

// ---------------------------------------------------------------------------
// Pure integer single-touch tracker for UEFI menu interaction
// ---------------------------------------------------------------------------

typedef struct {
  ST_I16   Reference[ST_NODES];
  ST_I16   Startup[ST_STARTUP_FRAMES][ST_NODES];
  ST_I32   Delta[ST_NODES];
  ST_U8    Visited[ST_NODES];
  ST_U16   BfsQueue[ST_NODES];
  ST_BOOL  HasReference;
  ST_U32   StartupCount;
  ST_U32   QuietFrames;
  ST_U32   PalmRetain;
  ST_BOOL  Touching;
  ST_U32   MissedFrames;
  ST_U32   LastScreenX;
  ST_U32   LastScreenY;
} ST_TOUCH_TRACKER;

typedef struct {
  ST_BOOL  Ready;
  ST_BOOL  Active;
  ST_U32   ScreenX;
  ST_U32   ScreenY;
  ST_I32   Peak;
  ST_U32   Area;
} ST_TOUCH_SAMPLE;

static inline void
ShengTouchTrackerInit (
  ST_TOUCH_TRACKER  *Tracker
  )
{
  if (Tracker != NULL) {
    ST_ZERO (Tracker, sizeof (*Tracker));
  }
}

static inline void
ShengTouchSortI16 (
  ST_I16  *Arr,
  ST_U32  Count
  )
{
  ST_U32  I;

  for (I = 1U; I < Count; I++) {
    ST_I16  Key = Arr[I];
    ST_U32  J   = I;
    while ((J > 0U) && (Arr[J - 1U] > Key)) {
      Arr[J] = Arr[J - 1U];
      J--;
    }

    Arr[J] = Key;
  }
}

//
// Process one 40x60 mutual-capacitance frame and report single-pointer touch
// state in 3048x2032 screen coordinates.
//
static inline void
ShengTouchTrackerProcess (
  ST_TOUCH_TRACKER  *T,
  const ST_I16      *Matrix,
  ST_U32            FrameType,
  ST_TOUCH_SAMPLE   *Out
  )
{
  ST_I32   MinVal;
  ST_I32   MaxVal;
  ST_U32   I;
  ST_I32   Pos300;
  ST_I32   Neg300;
  ST_BOOL  PeakActive;
  ST_BOOL  FramePalm;
  ST_I32   BestPeak;
  ST_I32   BestRawX;
  ST_I32   BestRawY;
  ST_U32   BestArea;
  ST_BOOL  FoundContact;
  ST_I32   EnterThd;

  ST_ZERO (Out, sizeof (*Out));
  if ((T == NULL) || (Matrix == NULL)) {
    return;
  }

  if ((FrameType != 2U) && (FrameType != 4U)) {
    Out->Ready   = T->HasReference;
    Out->Active  = T->Touching;
    Out->ScreenX = T->LastScreenX;
    Out->ScreenY = T->LastScreenY;
    return;
  }

  // Reject corrupt non-matrix frames (N81A mutual-cap values sit near ~10000).
  MinVal = Matrix[0];
  MaxVal = Matrix[0];
  for (I = 1U; I < ST_NODES; I++) {
    if (Matrix[I] < MinVal) {
      MinVal = Matrix[I];
    }

    if (Matrix[I] > MaxVal) {
      MaxVal = Matrix[I];
    }
  }

  if ((MinVal < 0) || (MaxVal > 25000)) {
    Out->Ready   = T->HasReference;
    Out->Active  = T->Touching;
    Out->ScreenX = T->LastScreenX;
    Out->ScreenY = T->LastScreenY;
    return;
  }

  // Establish baseline immediately on type-2 baseline frame or via fast median.
  if (!T->HasReference) {
    if (FrameType == 2U) {
      ST_COPY (T->Reference, Matrix, sizeof (T->Reference));
      T->HasReference = ST_TRUE;
      T->StartupCount = 0U;
      return;
    }

    ST_COPY (T->Startup[T->StartupCount++], Matrix, sizeof (T->Reference));
    if (T->StartupCount >= ST_STARTUP_FRAMES) {
      ST_I16  Col[ST_STARTUP_FRAMES];
      ST_U32  Node;
      ST_U32  S;

      for (Node = 0U; Node < ST_NODES; Node++) {
        for (S = 0U; S < ST_STARTUP_FRAMES; S++) {
          Col[S] = T->Startup[S][Node];
        }

        ShengTouchSortI16 (Col, ST_STARTUP_FRAMES);
        T->Reference[Node] = (ST_I16)(((ST_I32)Col[ST_STARTUP_FRAMES / 2U - 1U] +
                                       (ST_I32)Col[ST_STARTUP_FRAMES / 2U]) / 2);
      }

      T->HasReference = ST_TRUE;
      T->StartupCount = 0U;
    }

    return;
  }

  Out->Ready = ST_TRUE;

  Pos300     = 0;
  Neg300     = 0;
  PeakActive = ST_FALSE;
  for (I = 0U; I < ST_NODES; I++) {
    ST_I32  D = (ST_I32)Matrix[I] - (ST_I32)T->Reference[I];
    T->Delta[I]   = D;
    T->Visited[I] = 0U;
    if (D >= ST_PEAK_THD) {
      PeakActive = ST_TRUE;
    }

    if (D >= ST_PALM_POS_THD) {
      Pos300++;
    } else if (D <= ST_PALM_NEG_THD) {
      Neg300++;
    }
  }

  FramePalm = ((Pos300 >= ST_PALM_AREA_L1) ||
               ((Pos300 >= ST_PALM_AREA_L2) && (Neg300 >= ST_PALM_NEG_L2)) ||
               (((Pos300 + Neg300) >= ST_PALM_SUM_THD) && (Neg300 >= ST_PALM_NEG_L1)))
              ? ST_TRUE : ST_FALSE;

  if (FramePalm) {
    T->PalmRetain = ST_PALM_RETAIN_FRAMES;
  } else if (T->PalmRetain > 0U) {
    if ((Pos300 == 0) && !PeakActive) {
      T->PalmRetain = 0U;
    } else {
      T->PalmRetain--;
    }
  }

  if (T->PalmRetain > 0U) {
    T->Touching     = ST_FALSE;
    T->MissedFrames = 0U;
    T->QuietFrames  = 0U;
    Out->Active     = ST_FALSE;
    Out->ScreenX    = T->LastScreenX;
    Out->ScreenY    = T->LastScreenY;
    return;
  }

  // Connected-component blob extraction above ST_NOISE_THD.
  EnterThd     = T->Touching ? ST_UP_THD : ST_DOWN_THD;
  FoundContact = ST_FALSE;
  BestPeak     = 0;
  BestRawX     = 0;
  BestRawY     = 0;
  BestArea     = 0U;

  for (I = 0U; I < ST_NODES; I++) {
    ST_U32  QHead;
    ST_U32  QTail;
    ST_I32  BlobPeak;
    ST_U32  BlobArea;
    ST_U32  EdgeLen;
    ST_U32  K;
    ST_I32  Floor;
    ST_I64  SumW;
    ST_I64  SumRow;
    ST_I64  SumCol;
    ST_I32  RawX;
    ST_I32  RawY;
    ST_BOOL InEdge;

    if ((T->Visited[I] != 0U) || (T->Delta[I] < ST_NOISE_THD)) {
      continue;
    }

    QHead             = 0U;
    QTail             = 0U;
    T->Visited[I]     = 1U;
    T->BfsQueue[QTail++] = (ST_U16)I;
    BlobPeak          = T->Delta[I];
    EdgeLen           = 0U;

    while (QHead < QTail) {
      ST_U32  Cur = (ST_U32)T->BfsQueue[QHead++];
      ST_I32  R   = (ST_I32)(Cur / ST_COLS);
      ST_I32  C   = (ST_I32)(Cur % ST_COLS);
      ST_I32  Dr;
      ST_I32  Dc;

      if (T->Delta[Cur] > BlobPeak) {
        BlobPeak = T->Delta[Cur];
      }

      if ((R == 0) || (R == ST_ROWS - 1) || (C == 0) || (C == ST_COLS - 1)) {
        EdgeLen++;
      }

      for (Dr = -1; Dr <= 1; Dr++) {
        for (Dc = -1; Dc <= 1; Dc++) {
          ST_I32  Nr = R + Dr;
          ST_I32  Nc = C + Dc;
          ST_U32  Ni;

          if ((Dr == 0) && (Dc == 0)) {
            continue;
          }

          if ((Nr < 0) || (Nr >= ST_ROWS) || (Nc < 0) || (Nc >= ST_COLS)) {
            continue;
          }

          Ni = (ST_U32)(Nr * ST_COLS + Nc);
          if ((T->Visited[Ni] == 0U) && (T->Delta[Ni] >= ST_NOISE_THD)) {
            T->Visited[Ni]       = 1U;
            T->BfsQueue[QTail++] = (ST_U16)Ni;
          }
        }
      }
    }

    BlobArea = QTail;
    if ((BlobArea >= ST_PALM_MIN_NODES) || (BlobPeak < EnterThd)) {
      continue;
    }

    if (!T->Touching && (BlobArea < 2U)) {
      continue;
    }

    Floor = BlobPeak / 10;
    if (Floor < ST_COORD_REDUCE) {
      Floor = ST_COORD_REDUCE;
    }

    SumW   = 0;
    SumRow = 0;
    SumCol = 0;
    for (K = 0U; K < BlobArea; K++) {
      ST_U32  Node = (ST_U32)T->BfsQueue[K];
      ST_I32  W    = T->Delta[Node] - Floor;
      if (W > 0) {
        ST_U32  R = Node / ST_COLS;
        ST_U32  C = Node % ST_COLS;
        SumW   += W;
        SumRow += (ST_I64)W * (ST_I64)mStRowCenter[R] * (ST_I64)ST_SUPER_RES;
        SumCol += (ST_I64)W * (ST_I64)mStColCenter[C] * (ST_I64)ST_SUPER_RES;
      }
    }

    if (SumW <= 0) {
      continue;
    }

    RawX = (ST_I32)((SumCol + SumW / 2) / SumW);
    RawY = (ST_I32)((SumRow + SumW / 2) / SumW);
    if (RawX < 0) {
      RawX = 0;
    } else if (RawX > ST_LONG_MAX - 1) {
      RawX = ST_LONG_MAX - 1;
    }

    if (RawY < 0) {
      RawY = 0;
    } else if (RawY > ST_SHORT_MAX - 1) {
      RawY = ST_SHORT_MAX - 1;
    }

    RawX = ShengTouchEdgeMap (RawX, ST_LONG_MAX, ST_FALSE);
    RawY = ShengTouchEdgeMap (RawY, ST_SHORT_MAX, ST_TRUE);

    // Suppress wide bezel-grip contacts near the panel edge.
    InEdge = ((RawX <= ST_EDGE_ZONE_UNITS) ||
              (RawX >= (ST_LONG_MAX - 1) - ST_EDGE_ZONE_UNITS) ||
              (RawY <= ST_EDGE_ZONE_UNITS) ||
              (RawY >= (ST_SHORT_MAX - 1) - ST_EDGE_ZONE_UNITS))
             ? ST_TRUE : ST_FALSE;
    if (InEdge && (EdgeLen >= ST_EDGE_BORDER_NODES)) {
      continue;
    }

    if (!FoundContact || (BlobPeak > BestPeak)) {
      FoundContact = ST_TRUE;
      BestPeak     = BlobPeak;
      BestRawX     = RawX;
      BestRawY     = RawY;
      BestArea     = BlobArea;
    }
  }

  if (FoundContact) {
    ST_U32  Sx = 0U;
    ST_U32  Sy = 0U;

    ShengTouchMapToScreen (BestRawX, BestRawY, &Sx, &Sy);
    T->Touching     = ST_TRUE;
    T->MissedFrames = 0U;
    T->QuietFrames  = 0U;
    T->LastScreenX  = Sx;
    T->LastScreenY  = Sy;

    Out->Active  = ST_TRUE;
    Out->ScreenX = Sx;
    Out->ScreenY = Sy;
    Out->Peak    = BestPeak;
    Out->Area    = BestArea;
    return;
  }

  // Gentle baseline tracking during quiet scans (no active peak).
  if (!PeakActive) {
    T->QuietFrames++;
    if (T->QuietFrames >= ST_REF_INTERVAL) {
      T->QuietFrames = 0U;
      for (I = 0U; I < ST_NODES; I++) {
        ST_I32  D = T->Delta[I];
        if (D < -700) {
          continue;
        }

        if (D != 0) {
          ST_I32  Step = D / ST_REF_RATE;
          if (Step == 0) {
            Step = (D > 0) ? 1 : -1;
          }

          T->Reference[I] = (ST_I16)(T->Reference[I] + Step);
        }
      }
    }
  } else {
    T->QuietFrames = 0U;
  }

  // Hold through brief partial dropouts, but release immediately on quiet scan.
  if (T->Touching) {
    T->MissedFrames++;
    if (PeakActive && (T->MissedFrames <= ST_HOLD_FRAMES)) {
      Out->Active  = ST_TRUE;
      Out->ScreenX = T->LastScreenX;
      Out->ScreenY = T->LastScreenY;
      return;
    }

    T->Touching     = ST_FALSE;
    T->MissedFrames = 0U;
  }

  Out->Active  = ST_FALSE;
  Out->ScreenX = T->LastScreenX;
  Out->ScreenY = T->LastScreenY;
}

#endif
