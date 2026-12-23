/** @file
  Modern minimalist tablet boot menu renderer (theme = "modern") for UniXNU.

  Pure integer fixed-point rendering (zero floating-point operations) for
  AArch64 EDK II compatibility (-mgeneral-regs-only). Supports:
    - Optional ESP BMP wallpaper (\EFI\UniXNU\wallpaper.bmp, 24/32-bit BI_RGB)
      with aspect-fill center-crop, integer bilinear scaling, dark scrim & vignette
    - Default atmospheric midnight obsidian background with 4x4 Bayer dithering
    - Analytical integer SDF subpixel anti-aliased glass cards & glowing focus borders
    - Anti-aliased proportional typography with kerning & duotone vector icons
    - Hero OS cards + compact utility dock layout, with automatic vertical card
      list fallback for portrait mode, Tools submenus, or >3 OS entries

  Copyright (c) 2026, AloneAtWar / sheng-macos-dualboot contributors.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifdef UNIXNU_HOST_PREVIEW
#include "HostUefiMock.h"
#else
#include "Internal.h"
#include <Guid/FileInfo.h>
#endif

#include "UiModernFont.h"
#include "UiModernIcons.h"

#define MODERN_WALLPAPER_PATH       L"\\EFI\\UniXNU\\wallpaper.bmp"
#define MODERN_WALLPAPER_MAX_BYTES  (32U * 1024U * 1024U)
#define MODERN_WALLPAPER_MAX_DIM    8192U
#define MODERN_MAX_ENTRIES          16U

#define MODERN_PX(r, g, b)  ((EFI_GRAPHICS_OUTPUT_BLT_PIXEL){ (UINT8)(b), (UINT8)(g), (UINT8)(r), 0 })

//
// Palette: refined midnight obsidian & luminous sky-blue accent.
//
STATIC CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  mColBgTop          = { 0x26, 0x17, 0x10, 0 }; // #101726
STATIC CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  mColBgBot          = { 0x0E, 0x0A, 0x07, 0 }; // #070A0E
STATIC CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  mColScrim          = { 0x12, 0x0C, 0x09, 0 }; // #090C12
STATIC CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  mColCardOff        = { 0x22, 0x18, 0x13, 0 }; // #131822
STATIC CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  mColCardOn         = { 0x34, 0x23, 0x1A, 0 }; // #1A2334
STATIC CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  mColCardOnTop      = { 0x46, 0x2E, 0x20, 0 }; // #202E46
STATIC CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  mColBorderOff      = { 0x54, 0x3D, 0x2F, 0 }; // #2F3D54
STATIC CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  mColBorderSubtle   = { 0x62, 0x47, 0x37, 0 }; // #374762
STATIC CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  mColAccent         = { 0xFF, 0x9B, 0x5A, 0 }; // #5A9BFF
STATIC CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  mColAccentHi       = { 0xFF, 0xC2, 0x8A, 0 }; // #8AC2FF
STATIC CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  mColTrack          = { 0x3A, 0x28, 0x1D, 0 }; // #1D283A
STATIC CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  mColKeycapOff      = { 0x33, 0x24, 0x1B, 0 }; // #1B2433
STATIC CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  mColKeycapOn       = { 0x5A, 0x37, 0x21, 0 }; // #21375A
STATIC CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  mColBadgeBg        = { 0x52, 0x31, 0x1C, 0 }; // #1C3152
STATIC CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  mColBadgeBorder    = { 0xB8, 0x74, 0x46, 0 }; // #4674B8
STATIC CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  mColHaloOff        = { 0x34, 0x24, 0x1B, 0 }; // #1B2434
STATIC CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  mColHaloOn         = { 0x4C, 0x31, 0x1F, 0 }; // #1F314C
STATIC CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  mColTextWhite      = { 0xFC, 0xFA, 0xF8, 0 }; // #F8FAFC
STATIC CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  mColTextTitle      = { 0xF0, 0xE6, 0xDC, 0 }; // #DCE6F0
STATIC CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  mColTextSoft       = { 0xDB, 0xCB, 0xBE, 0 }; // #BECBDB
STATIC CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  mColTextMuted      = { 0xA8, 0x92, 0x80, 0 }; // #8092A8
STATIC CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  mColTextDim        = { 0x96, 0x82, 0x72, 0 }; // #728296
STATIC CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  mColNotice         = { 0x88, 0xB8, 0xF8, 0 }; // #F8B888
STATIC CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  mColError          = { 0x80, 0x8A, 0xFF, 0 }; // #FF8A80
STATIC CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  mColWhite          = { 0xFF, 0xFF, 0xFF, 0 };
STATIC CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  mColBlack          = { 0x00, 0x00, 0x00, 0 };

//
// 4x4 Bayer ordered dithering matrix (values 0..15).
//
STATIC CONST UINT8  mBayer4x4[4][4] = {
  {  0,  8,  2, 10 },
  { 12,  4, 14,  6 },
  {  3, 11,  1,  9 },
  { 15,  7, 13,  5 }
};

typedef struct {
  UINT32   X;
  UINT32   Y;
  UINT32   W;
  UINT32   H;
  BOOLEAN  IsHero;
  BOOLEAN  Selected;
} MODERN_ENTRY_BOX;

typedef struct {
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *BgBuf;
  UINT32                         BgW;
  UINT32                         BgH;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *BarTileBuf;
  UINTN                          BarTileCap;
  BOOLEAN                        HasWallpaper;
  UINT32                         Scale1000;
  BOOLEAN                        HeroDockMode;
  UINTN                          EntryCount;
  UINTN                          DefaultIndex;
  UINTN                          CountdownIndex;
  UINTN                          TotalTimeoutSec;
  INTN                           ActiveCountdownSec;
  INTN                           ProgressRemainingMs;
  INTN                           ProgressTotalMs;
  BOOLEAN                        CountdownActive;
  BOOLEAN                        HasPreciseProgress;
  INT32                          LastCardFill256;
  CONST UNIXNU_CONFIG            *LastConfig;
  MODERN_ENTRY_BOX               Boxes[MODERN_MAX_ENTRIES];
  UINT32                         BrandY;
  UINT32                         StatusY;
  UINT32                         StatusH;
  UINT32                         NoticeY;
  UINT32                         NoticeH;
  UINT32                         KeybindY;
  UINT32                         KeybindH;
} MODERN_STATE;

STATIC MODERN_STATE  mModern;

// ---------------------------------------------------------------------------
// Pure integer math helpers
// ---------------------------------------------------------------------------

STATIC
UINT32
ModernScale (
  IN UINT32  RefPx
  )
{
  UINT32  V;

  if (RefPx == 0U) {
    return 0U;
  }

  V = (UINT32)(((UINT64)RefPx * mModern.Scale1000 + 500ULL) / 1000ULL);
  return (V > 0U) ? V : 1U;
}

STATIC
UINT32
ISqrt64 (
  IN UINT64  Val
  )
{
  UINT64  Op;
  UINT64  Res;
  UINT64  One;

  if (Val == 0ULL) {
    return 0U;
  }

  Op  = Val;
  Res = 0ULL;
  One = 1ULL << 62;
  while (One > Op) {
    One >>= 2;
  }

  while (One != 0ULL) {
    if (Op >= Res + One) {
      Op  -= Res + One;
      Res  = (Res >> 1) + One;
    } else {
      Res >>= 1;
    }

    One >>= 2;
  }

  return (UINT32)Res;
}

STATIC
UINT8
ClampU8 (
  IN INT32  V
  )
{
  if (V < 0) {
    return 0;
  }

  if (V > 255) {
    return 255;
  }

  return (UINT8)V;
}

STATIC
EFI_GRAPHICS_OUTPUT_BLT_PIXEL
BlendPixel (
  IN EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Dst,
  IN EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Src,
  IN UINT32                         Alpha
  )
{
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Out;
  UINT32                         Inv;

  if (Alpha == 0U) {
    return Dst;
  }

  if (Alpha >= 255U) {
    return Src;
  }

  Inv          = 255U - Alpha;
  Out.Blue     = (UINT8)((Dst.Blue  * Inv + Src.Blue  * Alpha + 127U) / 255U);
  Out.Green    = (UINT8)((Dst.Green * Inv + Src.Green * Alpha + 127U) / 255U);
  Out.Red      = (UINT8)((Dst.Red   * Inv + Src.Red   * Alpha + 127U) / 255U);
  Out.Reserved = 0;
  return Out;
}

STATIC
EFI_GRAPHICS_OUTPUT_BLT_PIXEL
LerpPixel (
  IN EFI_GRAPHICS_OUTPUT_BLT_PIXEL  A,
  IN EFI_GRAPHICS_OUTPUT_BLT_PIXEL  B,
  IN UINT32                         T256
  )
{
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Out;
  UINT32                         Inv;

  if (T256 >= 256U) {
    return B;
  }

  Inv          = 256U - T256;
  Out.Blue     = (UINT8)((A.Blue  * Inv + B.Blue  * T256 + 128U) >> 8);
  Out.Green    = (UINT8)((A.Green * Inv + B.Green * T256 + 128U) >> 8);
  Out.Red      = (UINT8)((A.Red   * Inv + B.Red   * T256 + 128U) >> 8);
  Out.Reserved = 0;
  return Out;
}

STATIC
UINT16
ReadU16LE (
  IN CONST UINT8  *P
  )
{
  return (UINT16)((UINT16)P[0] | ((UINT16)P[1] << 8));
}

STATIC
UINT32
ReadU32LE (
  IN CONST UINT8  *P
  )
{
  return (UINT32)P[0] |
         ((UINT32)P[1] << 8) |
         ((UINT32)P[2] << 16) |
         ((UINT32)P[3] << 24);
}

STATIC
INT32
ReadI32LE (
  IN CONST UINT8  *P
  )
{
  return (INT32)ReadU32LE (P);
}

// ---------------------------------------------------------------------------
// Background generation & optional ESP BMP wallpaper loader
// ---------------------------------------------------------------------------

STATIC
VOID
BuildDefaultBackground (
  OUT EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Buf,
  IN  UINT32                         W,
  IN  UINT32                         H
  )
{
  UINT32  Y;
  UINT32  X;
  INT32   Cx;
  INT32   Cy1;
  INT32   Rx1;
  INT32   Ry1;
  INT32   Cy2;
  INT32   Rx2;
  INT32   Ry2;

  Cx  = (INT32)(W / 2U);
  Cy1 = (INT32)((W > H) ? (H * 19U / 100U) : (H * 15U / 100U));
  Rx1 = (INT32)MAX (1U, W * 56U / 100U);
  Ry1 = (INT32)MAX (1U, H * 54U / 100U);

  Cy2 = (INT32)(H * 50U / 100U);
  Rx2 = (INT32)MAX (1U, W * 46U / 100U);
  Ry2 = (INT32)MAX (1U, H * 36U / 100U);

  for (Y = 0; Y < H; Y++) {
    UINT32  Ty;
    INT32   BaseR16;
    INT32   BaseG16;
    INT32   BaseB16;
    INT32   Dy1;
    INT32   Dy2;
    INT32   Ny1Sq;
    INT32   Ny2Sq;

    Ty      = (H > 1U) ? (UINT32)(((UINT64)Y * 256ULL) / (H - 1U)) : 0U;
    BaseR16 = ((INT32)mColBgTop.Red   * (256 - (INT32)Ty) + (INT32)mColBgBot.Red   * (INT32)Ty) >> 4;
    BaseG16 = ((INT32)mColBgTop.Green * (256 - (INT32)Ty) + (INT32)mColBgBot.Green * (INT32)Ty) >> 4;
    BaseB16 = ((INT32)mColBgTop.Blue  * (256 - (INT32)Ty) + (INT32)mColBgBot.Blue  * (INT32)Ty) >> 4;

    Dy1   = ((INT32)Y - Cy1) * 256 / Ry1;
    Ny1Sq = Dy1 * Dy1;

    Dy2   = ((INT32)Y - Cy2) * 256 / Ry2;
    Ny2Sq = Dy2 * Dy2;

    for (X = 0; X < W; X++) {
      INT32  R16;
      INT32  G16;
      INT32  B16;
      INT32  Dx1;
      INT32  D1Sq;
      INT32  Dith;

      R16 = BaseR16;
      G16 = BaseG16;
      B16 = BaseB16;

      if (Ny1Sq < 65536) {
        Dx1  = ((INT32)X - Cx) * 256 / Rx1;
        D1Sq = Dx1 * Dx1 + Ny1Sq;
        if (D1Sq < 65536) {
          INT32  W1;
          INT32  G1;

          W1   = (65536 - D1Sq) >> 8;
          G1   = (W1 * W1) >> 8;
          R16 += (14 * 16 * G1) >> 8;
          G16 += (26 * 16 * G1) >> 8;
          B16 += (52 * 16 * G1) >> 8;
        }
      }

      if (Ny2Sq < 65536) {
        INT32  Dx2;
        INT32  D2Sq;

        Dx2  = ((INT32)X - Cx) * 256 / Rx2;
        D2Sq = Dx2 * Dx2 + Ny2Sq;
        if (D2Sq < 65536) {
          INT32  W2;
          INT32  G2;

          W2   = (65536 - D2Sq) >> 8;
          G2   = (W2 * W2) >> 8;
          R16 += (6 * 16 * G2) >> 8;
          G16 += (13 * 16 * G2) >> 8;
          B16 += (28 * 16 * G2) >> 8;
        }
      }

      Dith = (INT32)mBayer4x4[Y & 3U][X & 3U];
      Buf[(UINTN)Y * W + X].Red      = ClampU8 ((R16 + Dith) >> 4);
      Buf[(UINTN)Y * W + X].Green    = ClampU8 ((G16 + Dith) >> 4);
      Buf[(UINTN)Y * W + X].Blue     = ClampU8 ((B16 + Dith) >> 4);
      Buf[(UINTN)Y * W + X].Reserved = 0;
    }
  }
}

STATIC
BOOLEAN
DecodeAndScaleBmp (
  IN  CONST UINT8                    *Data,
  IN  UINTN                          Size,
  OUT EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Dst,
  IN  UINT32                         DstW,
  IN  UINT32                         DstH
  )
{
  UINT32  PixelOffset;
  UINT32  DibSize;
  INT32   RawW;
  INT32   RawH;
  UINT32  BmpW;
  UINT32  BmpH;
  BOOLEAN TopDown;
  UINT16  Planes;
  UINT16  Bpp;
  UINT32  Compression;
  UINT32  BytesPerPx;
  UINT64  Stride;
  UINT64  NeededBytes;
  UINT32  CropX;
  UINT32  CropY;
  UINT32  CropW;
  UINT32  CropH;
  UINT32  X;
  UINT32  Y;
  UINT32  *MapX;
  UINT8   *FracX;

  if ((Data == NULL) || (Size < 54U) || (DstW == 0U) || (DstH == 0U)) {
    return FALSE;
  }

  if ((Data[0] != 'B') || (Data[1] != 'M')) {
    return FALSE;
  }

  PixelOffset = ReadU32LE (Data + 10);
  DibSize     = ReadU32LE (Data + 14);
  if ((DibSize < 40U) || (PixelOffset < 54U) || (PixelOffset >= Size)) {
    return FALSE;
  }

  RawW        = ReadI32LE (Data + 18);
  RawH        = ReadI32LE (Data + 22);
  Planes      = ReadU16LE (Data + 26);
  Bpp         = ReadU16LE (Data + 28);
  Compression = ReadU32LE (Data + 30);

  if ((RawW <= 0) || (RawH == 0) || (Planes != 1U) || (Compression != 0U)) {
    return FALSE;
  }

  if ((Bpp != 24U) && (Bpp != 32U)) {
    return FALSE;
  }

  TopDown = (RawH < 0);
  BmpW    = (UINT32)RawW;
  BmpH    = TopDown ? (UINT32)(-RawH) : (UINT32)RawH;
  if ((BmpW > MODERN_WALLPAPER_MAX_DIM) || (BmpH > MODERN_WALLPAPER_MAX_DIM)) {
    return FALSE;
  }

  BytesPerPx  = (UINT32)(Bpp / 8U);
  Stride      = (((UINT64)BmpW * BytesPerPx) + 3ULL) & ~3ULL;
  NeededBytes = (UINT64)PixelOffset + Stride * (UINT64)BmpH;
  if (NeededBytes > (UINT64)Size) {
    return FALSE;
  }

  //
  // Aspect-fill center-crop.
  //
  if ((UINT64)BmpW * (UINT64)DstH > (UINT64)DstW * (UINT64)BmpH) {
    CropH = BmpH;
    CropW = (UINT32)(((UINT64)DstW * (UINT64)BmpH) / (UINT64)DstH);
    if (CropW < 1U) {
      CropW = 1U;
    }

    CropX = (BmpW - CropW) / 2U;
    CropY = 0U;
  } else {
    CropW = BmpW;
    CropH = (UINT32)(((UINT64)BmpW * (UINT64)DstH) / (UINT64)DstW);
    if (CropH < 1U) {
      CropH = 1U;
    }

    CropX = 0U;
    CropY = (BmpH - CropH) / 2U;
  }

  MapX  = AllocatePool ((UINTN)DstW * sizeof (UINT32));
  FracX = AllocatePool ((UINTN)DstW * sizeof (UINT8));
  if ((MapX == NULL) || (FracX == NULL)) {
    if (MapX != NULL) {
      FreePool (MapX);
    }

    if (FracX != NULL) {
      FreePool (FracX);
    }

    return FALSE;
  }

  for (X = 0; X < DstW; X++) {
    UINT64  SxFp;

    if ((DstW > 1U) && (CropW > 1U)) {
      SxFp = ((UINT64)CropX << 16) +
             (((UINT64)X * ((UINT64)(CropW - 1U) << 16)) / (UINT64)(DstW - 1U));
    } else {
      SxFp = ((UINT64)CropX << 16);
    }

    MapX[X]  = (UINT32)(SxFp >> 16);
    FracX[X] = (UINT8)((SxFp >> 8) & 0xFFU);
  }

  for (Y = 0; Y < DstH; Y++) {
    UINT64       SyFp;
    UINT32       Iy0;
    UINT32       Iy1;
    UINT32       Fy;
    UINT32       InvFy;
    UINT32       Row0;
    UINT32       Row1;
    CONST UINT8  *SrcRow0;
    CONST UINT8  *SrcRow1;
    INT32        Vy;
    UINT32       ScrimAlpha;
    UINT32       InvScrim;

    if ((DstH > 1U) && (CropH > 1U)) {
      SyFp = ((UINT64)CropY << 16) +
             (((UINT64)Y * ((UINT64)(CropH - 1U) << 16)) / (UINT64)(DstH - 1U));
    } else {
      SyFp = ((UINT64)CropY << 16);
    }

    Iy0   = (UINT32)(SyFp >> 16);
    Iy1   = (Iy0 + 1U < BmpH) ? (Iy0 + 1U) : Iy0;
    Fy    = (UINT32)((SyFp >> 8) & 0xFFU);
    InvFy = 256U - Fy;

    Row0    = TopDown ? Iy0 : (BmpH - 1U - Iy0);
    Row1    = TopDown ? Iy1 : (BmpH - 1U - Iy1);
    SrcRow0 = Data + PixelOffset + (UINTN)(Stride * Row0);
    SrcRow1 = Data + PixelOffset + (UINTN)(Stride * Row1);

    //
    // Refined dark slate scrim (~46% center, ~66% top/bottom vignette).
    //
    Vy = ((INT32)(Y * 2U) - (INT32)DstH) * 256 / (INT32)DstH;
    if (Vy < 0) {
      Vy = -Vy;
    }

    ScrimAlpha = 116U + (UINT32)((Vy * Vy * 52) >> 16);
    if (ScrimAlpha > 192U) {
      ScrimAlpha = 192U;
    }

    InvScrim = 256U - ScrimAlpha;

    for (X = 0; X < DstW; X++) {
      UINT32       Ix0;
      UINT32       Ix1;
      UINT32       Fx;
      UINT32       InvFx;
      CONST UINT8  *P00;
      CONST UINT8  *P10;
      CONST UINT8  *P01;
      CONST UINT8  *P11;
      UINT32       B;
      UINT32       G;
      UINT32       R;
      UINT32       Dith;

      Ix0   = MapX[X];
      Ix1   = (Ix0 + 1U < BmpW) ? (Ix0 + 1U) : Ix0;
      Fx    = FracX[X];
      InvFx = 256U - Fx;

      P00 = SrcRow0 + (UINTN)Ix0 * BytesPerPx;
      P10 = SrcRow0 + (UINTN)Ix1 * BytesPerPx;
      P01 = SrcRow1 + (UINTN)Ix0 * BytesPerPx;
      P11 = SrcRow1 + (UINTN)Ix1 * BytesPerPx;

      B = (((UINT32)P00[0] * InvFx + (UINT32)P10[0] * Fx) * InvFy +
           ((UINT32)P01[0] * InvFx + (UINT32)P11[0] * Fx) * Fy + 32768U) >> 16;
      G = (((UINT32)P00[1] * InvFx + (UINT32)P10[1] * Fx) * InvFy +
           ((UINT32)P01[1] * InvFx + (UINT32)P11[1] * Fx) * Fy + 32768U) >> 16;
      R = (((UINT32)P00[2] * InvFx + (UINT32)P10[2] * Fx) * InvFy +
           ((UINT32)P01[2] * InvFx + (UINT32)P11[2] * Fx) * Fy + 32768U) >> 16;

      Dith = mBayer4x4[Y & 3U][X & 3U];
      Dst[(UINTN)Y * DstW + X].Blue     = ClampU8 ((INT32)((B * InvScrim + (UINT32)mColScrim.Blue  * ScrimAlpha + (Dith << 4)) >> 8));
      Dst[(UINTN)Y * DstW + X].Green    = ClampU8 ((INT32)((G * InvScrim + (UINT32)mColScrim.Green * ScrimAlpha + (Dith << 4)) >> 8));
      Dst[(UINTN)Y * DstW + X].Red      = ClampU8 ((INT32)((R * InvScrim + (UINT32)mColScrim.Red   * ScrimAlpha + (Dith << 4)) >> 8));
      Dst[(UINTN)Y * DstW + X].Reserved = 0;
    }
  }

  FreePool (MapX);
  FreePool (FracX);
  return TRUE;
}

#ifndef UNIXNU_HOST_PREVIEW
STATIC
BOOLEAN
TryReadWallpaperFromVolume (
  IN  EFI_HANDLE  Volume,
  OUT UINT8       **BufferOut,
  OUT UINTN       *SizeOut
  )
{
  EFI_STATUS                       Status;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Fs;
  EFI_FILE_PROTOCOL                *Root;
  EFI_FILE_PROTOCOL                *File;
  EFI_FILE_INFO                    *Info;
  UINTN                            InfoSize;
  UINTN                            ReadSize;
  UINT8                            *Buf;

  *BufferOut = NULL;
  *SizeOut   = 0;

  if (Volume == NULL) {
    return FALSE;
  }

  Status = gBS->HandleProtocol (Volume, &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs);
  if (EFI_ERROR (Status) || (Fs == NULL)) {
    return FALSE;
  }

  Status = Fs->OpenVolume (Fs, &Root);
  if (EFI_ERROR (Status) || (Root == NULL)) {
    return FALSE;
  }

  Status = Root->Open (Root, &File, MODERN_WALLPAPER_PATH, EFI_FILE_MODE_READ, 0);
  Root->Close (Root);
  if (EFI_ERROR (Status) || (File == NULL)) {
    return FALSE;
  }

  InfoSize = 0;
  Status   = File->GetInfo (File, &gEfiFileInfoGuid, &InfoSize, NULL);
  if ((Status != EFI_BUFFER_TOO_SMALL) || (InfoSize == 0U)) {
    File->Close (File);
    return FALSE;
  }

  Info = AllocatePool (InfoSize);
  if (Info == NULL) {
    File->Close (File);
    return FALSE;
  }

  Status = File->GetInfo (File, &gEfiFileInfoGuid, &InfoSize, Info);
  if (EFI_ERROR (Status) ||
      ((Info->Attribute & EFI_FILE_DIRECTORY) != 0U) ||
      (Info->FileSize < 54ULL) ||
      (Info->FileSize > (UINT64)MODERN_WALLPAPER_MAX_BYTES))
  {
    FreePool (Info);
    File->Close (File);
    return FALSE;
  }

  ReadSize = (UINTN)Info->FileSize;
  FreePool (Info);

  Buf = AllocatePool (ReadSize);
  if (Buf == NULL) {
    File->Close (File);
    return FALSE;
  }

  Status = File->Read (File, &ReadSize, Buf);
  File->Close (File);
  if (EFI_ERROR (Status) || (ReadSize < 54U)) {
    FreePool (Buf);
    return FALSE;
  }

  *BufferOut = Buf;
  *SizeOut   = ReadSize;
  return TRUE;
}
#endif

STATIC
BOOLEAN
LoadEspWallpaper (
  IN  UNIXNU_CONFIG                  *Config,
  OUT EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Dst,
  IN  UINT32                         DstW,
  IN  UINT32                         DstH
  )
{
  UINT8    *Raw;
  UINTN    RawSize;
  BOOLEAN  Ok;

  Raw     = NULL;
  RawSize = 0;
  Ok      = FALSE;

#ifdef UNIXNU_HOST_PREVIEW
  (VOID)Config;
  if (HostLoadWallpaper (&Raw, &RawSize) && (Raw != NULL)) {
    if ((RawSize >= 54U) && (RawSize <= MODERN_WALLPAPER_MAX_BYTES)) {
      Ok = DecodeAndScaleBmp (Raw, RawSize, Dst, DstW, DstH);
    }

    FreePool (Raw);
  }
#else
  if ((Config != NULL) && (Config->Volume != NULL) &&
      TryReadWallpaperFromVolume (Config->Volume, &Raw, &RawSize))
  {
    Ok = DecodeAndScaleBmp (Raw, RawSize, Dst, DstW, DstH);
    FreePool (Raw);
    if (Ok) {
      return TRUE;
    }
  }

  {
    EFI_HANDLE  *Handles;
    UINTN       Count;
    UINTN       Index;

    Handles = NULL;
    Count   = 0;
    if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &Count, &Handles))) {
      for (Index = 0; Index < Count; Index++) {
        if ((Config != NULL) && (Handles[Index] == Config->Volume)) {
          continue;
        }

        if (TryReadWallpaperFromVolume (Handles[Index], &Raw, &RawSize)) {
          Ok = DecodeAndScaleBmp (Raw, RawSize, Dst, DstW, DstH);
          FreePool (Raw);
          if (Ok) {
            break;
          }
        }
      }

      if (Handles != NULL) {
        FreePool (Handles);
      }
    }
  }
#endif

  return Ok;
}

// ---------------------------------------------------------------------------
// Tile framebuffer helpers (flicker-free compositing over cached background)
// ---------------------------------------------------------------------------

STATIC
EFI_GRAPHICS_OUTPUT_BLT_PIXEL *
GetBarTileBuf (
  IN UINTN  Pixels
  )
{
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Buf;

  if (Pixels == 0U) {
    return NULL;
  }

  if ((mModern.BarTileBuf != NULL) && (mModern.BarTileCap >= Pixels)) {
    return mModern.BarTileBuf;
  }

  Buf = AllocatePool (Pixels * sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL));
  if (Buf == NULL) {
    return NULL;
  }

  if (mModern.BarTileBuf != NULL) {
    FreePool (mModern.BarTileBuf);
  }

  mModern.BarTileBuf = Buf;
  mModern.BarTileCap = Pixels;
  return Buf;
}

STATIC
VOID
CopyBgStrip (
  OUT EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Tile,
  IN  UINT32                         X,
  IN  UINT32                         Y,
  IN  UINT32                         W,
  IN  UINT32                         H
  )
{
  UINT32  Row;

  if ((mModern.BgBuf != NULL) && (X + W <= mModern.BgW) && (Y + H <= mModern.BgH)) {
    for (Row = 0; Row < H; Row++) {
      CopyMem (
        Tile + (UINTN)Row * W,
        mModern.BgBuf + (UINTN)(Y + Row) * mModern.BgW + X,
        (UINTN)W * sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL)
        );
    }
  } else {
    UINTN  Idx;
    UINTN  Total;

    Total = (UINTN)W * H;
    for (Idx = 0; Idx < Total; Idx++) {
      Tile[Idx] = mColBgBot;
    }
  }
}

STATIC
EFI_GRAPHICS_OUTPUT_BLT_PIXEL *
BeginTile (
  IN UINT32  X,
  IN UINT32  Y,
  IN UINT32  W,
  IN UINT32  H
  )
{
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Tile;

  if ((W == 0U) || (H == 0U)) {
    return NULL;
  }

  Tile = AllocatePool ((UINTN)W * H * sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL));
  if (Tile == NULL) {
    return NULL;
  }

  CopyBgStrip (Tile, X, Y, W, H);
  return Tile;
}

STATIC
VOID
CommitTile (
  IN UNIXNU_UI                      *Ui,
  IN EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Tile,
  IN UINT32                         X,
  IN UINT32                         Y,
  IN UINT32                         W,
  IN UINT32                         H
  )
{
  if ((Tile == NULL) || (Ui == NULL) || (Ui->Gop == NULL)) {
    return;
  }

  Ui->Gop->Blt (Ui->Gop, Tile, EfiBltBufferToVideo, 0, 0, X, Y, W, H, 0);
  FreePool (Tile);
}

// ---------------------------------------------------------------------------
// Analytical Integer SDF Rounded Rectangle & Glass Card Renderer
// ---------------------------------------------------------------------------

//
// Returns signed distance in 1/256th pixel units (negative inside, positive outside).
//
STATIC
INT32
SdfRoundedRect256 (
  IN INT32  Px,
  IN INT32  Py,
  IN INT32  Rx,
  IN INT32  Ry,
  IN INT32  Rw,
  IN INT32  Rh,
  IN INT32  Radius
  )
{
  INT32  Dx2;
  INT32  Dy2;
  INT32  Bx2;
  INT32  By2;
  INT32  Qx2;
  INT32  Qy2;

  if (Radius * 2 > Rw) {
    Radius = Rw / 2;
  }

  if (Radius * 2 > Rh) {
    Radius = Rh / 2;
  }

  Dx2 = (Px * 2 + 1) - (Rx * 2 + Rw);
  if (Dx2 < 0) {
    Dx2 = -Dx2;
  }

  Dy2 = (Py * 2 + 1) - (Ry * 2 + Rh);
  if (Dy2 < 0) {
    Dy2 = -Dy2;
  }

  Bx2 = Rw - Radius * 2;
  By2 = Rh - Radius * 2;
  Qx2 = Dx2 - Bx2;
  Qy2 = Dy2 - By2;

  if ((Qx2 > 0) && (Qy2 > 0)) {
    UINT64  DistSq;
    UINT32  Dist;

    DistSq = (UINT64)Qx2 * (UINT64)Qx2 * 16384ULL + (UINT64)Qy2 * (UINT64)Qy2 * 16384ULL;
    Dist   = ISqrt64 (DistSq);
    return (INT32)Dist - Radius * 256;
  }

  {
    INT32  EdgeX;
    INT32  EdgeY;
    INT32  EdgeMax;

    EdgeX   = Dx2 - Rw;
    EdgeY   = Dy2 - Rh;
    EdgeMax = (EdgeX > EdgeY) ? EdgeX : EdgeY;
    return EdgeMax * 128;
  }
}

STATIC
UINT32
CoverageFromSdf (
  IN INT32  Sd256
  )
{
  if (Sd256 <= -128) {
    return 255U;
  }

  if (Sd256 >= 128) {
    return 0U;
  }

  return (UINT32)(((128 - Sd256) * 255 + 128) >> 8);
}

STATIC
VOID
DrawSdfPill (
  IN OUT EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Tile,
  IN     UINT32                         TileW,
  IN     UINT32                         TileH,
  IN     INT32                          Rx,
  IN     INT32                          Ry,
  IN     INT32                          Rw,
  IN     INT32                          Rh,
  IN     INT32                          Radius,
  IN     EFI_GRAPHICS_OUTPUT_BLT_PIXEL  FillColor,
  IN     UINT32                         FillAlpha,
  IN     EFI_GRAPHICS_OUTPUT_BLT_PIXEL  BorderColor,
  IN     UINT32                         BorderAlpha,
  IN     INT32                          BorderWidth256
  )
{
  INT32  X0;
  INT32  Y0;
  INT32  X1;
  INT32  Y1;
  INT32  X;
  INT32  Y;

  if ((Rw <= 0) || (Rh <= 0)) {
    return;
  }

  X0 = MAX (0, Rx - 2);
  Y0 = MAX (0, Ry - 2);
  X1 = MIN ((INT32)TileW, Rx + Rw + 2);
  Y1 = MIN ((INT32)TileH, Ry + Rh + 2);

  for (Y = Y0; Y < Y1; Y++) {
    for (X = X0; X < X1; X++) {
      INT32                          Sd;
      UINT32                         CovOut;
      UINT32                         CovIn;
      UINT32                         A;
      EFI_GRAPHICS_OUTPUT_BLT_PIXEL  P;

      Sd     = SdfRoundedRect256 (X, Y, Rx, Ry, Rw, Rh, Radius);
      CovOut = CoverageFromSdf (Sd);
      if (CovOut == 0U) {
        continue;
      }

      P = Tile[(UINTN)Y * TileW + (UINTN)X];
      if (FillAlpha > 0U) {
        A = (CovOut * FillAlpha + 127U) / 255U;
        P = BlendPixel (P, FillColor, A);
      }

      if ((BorderAlpha > 0U) && (BorderWidth256 > 0)) {
        CovIn = CoverageFromSdf (Sd + BorderWidth256);
        if (CovOut > CovIn) {
          A = ((CovOut - CovIn) * BorderAlpha + 127U) / 255U;
          P = BlendPixel (P, BorderColor, A);
        }
      }

      Tile[(UINTN)Y * TileW + (UINTN)X] = P;
    }
  }
}

STATIC
INT32
SdfRoundedRectCenteredFp256 (
  IN INT32  Px,
  IN INT32  Py,
  IN INT32  Cx2,
  IN INT32  Cy2,
  IN INT32  Rw256,
  IN INT32  Rh256,
  IN INT32  Rad256
  )
{
  INT32  Dx2;
  INT32  Dy2;
  INT32  Bx2;
  INT32  By2;
  INT32  Qx2;
  INT32  Qy2;

  if (Rad256 * 2 > Rw256) {
    Rad256 = Rw256 / 2;
  }

  if (Rad256 * 2 > Rh256) {
    Rad256 = Rh256 / 2;
  }

  Dx2 = (Px * 512 + 256) - Cx2;
  if (Dx2 < 0) {
    Dx2 = -Dx2;
  }

  Dy2 = (Py * 512 + 256) - Cy2;
  if (Dy2 < 0) {
    Dy2 = -Dy2;
  }

  Bx2 = Rw256 - Rad256 * 2;
  By2 = Rh256 - Rad256 * 2;
  Qx2 = Dx2 - Bx2;
  Qy2 = Dy2 - By2;

  if ((Qx2 > 0) && (Qy2 > 0)) {
    UINT64  DistSq;
    UINT32  Dist2;

    DistSq = (UINT64)Qx2 * (UINT64)Qx2 + (UINT64)Qy2 * (UINT64)Qy2;
    Dist2  = ISqrt64 (DistSq);
    return (INT32)(Dist2 >> 1) - Rad256;
  }

  {
    INT32  EdgeX2;
    INT32  EdgeY2;
    INT32  EdgeMax2;

    EdgeX2   = Dx2 - Rw256;
    EdgeY2   = Dy2 - Rh256;
    EdgeMax2 = (EdgeX2 > EdgeY2) ? EdgeX2 : EdgeY2;
    return (EdgeMax2 >= 0) ? (EdgeMax2 >> 1) : -((-EdgeMax2) >> 1);
  }
}

STATIC
VOID
DrawSdfPillCenteredFp (
  IN OUT EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Tile,
  IN     UINT32                         TileW,
  IN     UINT32                         TileH,
  IN     INT32                          TrackX,
  IN     INT32                          TrackY,
  IN     INT32                          TrackW,
  IN     INT32                          FillW256,
  IN     INT32                          Rh,
  IN     INT32                          Rad256,
  IN     EFI_GRAPHICS_OUTPUT_BLT_PIXEL  FillColor,
  IN     UINT32                         FillAlpha,
  IN     EFI_GRAPHICS_OUTPUT_BLT_PIXEL  BorderColor,
  IN     UINT32                         BorderAlpha,
  IN     INT32                          BorderWidth256
  )
{
  INT32  Cx2;
  INT32  Cy2;
  INT32  Left256;
  INT32  Right256;
  INT32  X0;
  INT32  Y0;
  INT32  X1;
  INT32  Y1;
  INT32  X;
  INT32  Y;

  if ((FillW256 <= 0) || (Rh <= 0)) {
    return;
  }

  Cx2      = TrackX * 512 + TrackW * 256;
  Cy2      = TrackY * 512 + Rh * 256;
  Left256  = (Cx2 - FillW256) / 2;
  Right256 = (Cx2 + FillW256) / 2;
  X0       = MAX (0, (Left256 / 256) - 2);
  Y0       = MAX (0, TrackY - 2);
  X1       = MIN ((INT32)TileW, ((Right256 + 255) / 256) + 2);
  Y1       = MIN ((INT32)TileH, TrackY + Rh + 2);

  for (Y = Y0; Y < Y1; Y++) {
    for (X = X0; X < X1; X++) {
      INT32                          Sd;
      UINT32                         CovOut;
      UINT32                         CovIn;
      UINT32                         A;
      EFI_GRAPHICS_OUTPUT_BLT_PIXEL  P;

      Sd     = SdfRoundedRectCenteredFp256 (X, Y, Cx2, Cy2, FillW256, Rh * 256, Rad256);
      CovOut = CoverageFromSdf (Sd);
      if (CovOut == 0U) {
        continue;
      }

      P = Tile[(UINTN)Y * TileW + (UINTN)X];
      if (FillAlpha > 0U) {
        A = (CovOut * FillAlpha + 127U) / 255U;
        P = BlendPixel (P, FillColor, A);
      }

      if ((BorderAlpha > 0U) && (BorderWidth256 > 0)) {
        CovIn = CoverageFromSdf (Sd + BorderWidth256);
        if (CovOut > CovIn) {
          A = ((CovOut - CovIn) * BorderAlpha + 127U) / 255U;
          P = BlendPixel (P, BorderColor, A);
        }
      }

      Tile[(UINTN)Y * TileW + (UINTN)X] = P;
    }
  }
}

STATIC
VOID
DrawGlassCard (
  IN OUT EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Tile,
  IN     UINT32                         TileW,
  IN     UINT32                         TileH,
  IN     INT32                          Rx,
  IN     INT32                          Ry,
  IN     INT32                          Rw,
  IN     INT32                          Rh,
  IN     INT32                          Radius,
  IN     BOOLEAN                        Selected
  )
{
  INT32                          GlowPx;
  INT32                          Glow256;
  INT32                          BorderW256;
  UINT32                         SurfAlpha;
  UINT32                         BorderAlpha;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  SurfBot;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  SurfTop;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  BorderCol;
  INT32                          X;
  INT32                          Y;

  GlowPx      = (INT32)ModernScale (Selected ? 28U : 18U);
  Glow256     = GlowPx * 256;
  BorderW256  = (INT32)ModernScale (Selected ? 520U : 360U);
  SurfAlpha   = Selected ? 234U : 210U;
  BorderAlpha = Selected ? 245U : 205U;
  SurfBot     = Selected ? mColCardOn : mColCardOff;
  SurfTop     = Selected ? mColCardOnTop : MODERN_PX (0x18, 0x20, 0x2E);
  BorderCol   = Selected ? mColAccent : mColBorderOff;

  for (Y = 0; Y < (INT32)TileH; Y++) {
    UINT32                         GradT;
    EFI_GRAPHICS_OUTPUT_BLT_PIXEL  RowSurf;

    if (Y <= Ry) {
      GradT = 0U;
    } else if (Y >= Ry + Rh) {
      GradT = 256U;
    } else {
      GradT = (UINT32)(((Y - Ry) * 256) / Rh);
    }

    RowSurf = LerpPixel (SurfTop, SurfBot, GradT);

    for (X = 0; X < (INT32)TileW; X++) {
      INT32                          Sd;
      UINT32                         CovOut;
      EFI_GRAPHICS_OUTPUT_BLT_PIXEL  P;

      Sd = SdfRoundedRect256 (X, Y, Rx, Ry, Rw, Rh, Radius);
      if (Sd >= Glow256) {
        continue;
      }

      P = Tile[(UINTN)Y * TileW + (UINTN)X];

      //
      // Outer soft shadow (unselected) or luminous accent halo (selected).
      //
      if ((Sd > -128) && (Glow256 > 0)) {
        INT32   DistOut;
        UINT32  T;
        UINT32  Fall;
        UINT32  Peak;

        DistOut = (Sd > 0) ? Sd : 0;
        T       = (UINT32)((Glow256 - DistOut) * 255 / Glow256);
        Fall    = (T * T) >> 8;
        Peak    = Selected ? 46U : (mModern.HasWallpaper ? 76U : 50U);
        P       = BlendPixel (P, Selected ? mColAccent : mColBlack, (Fall * Peak) >> 8);
      }

      CovOut = CoverageFromSdf (Sd);
      if (CovOut > 0U) {
        UINT32  CovIn;

        P = BlendPixel (P, RowSurf, (CovOut * SurfAlpha + 127U) / 255U);

        //
        // Subtle top-edge inner specular highlight for glass depth.
        //
        if ((Y >= Ry) && (Y < Ry + (INT32)ModernScale (4U)) && (Sd < -128)) {
          UINT32  SpecA;

          SpecA = Selected ? 38U : 18U;
          if (Y > Ry + 1) {
            SpecA >>= 1;
          }

          P = BlendPixel (P, mColWhite, (CovOut * SpecA) / 255U);
        }

        //
        // Crisp anti-aliased border ring.
        //
        CovIn = CoverageFromSdf (Sd + BorderW256);
        if (CovOut > CovIn) {
          UINT32                         Ba;
          EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Bc;

          Bc = Selected ? LerpPixel (mColAccentHi, BorderCol, GradT) : BorderCol;
          Ba = ((CovOut - CovIn) * BorderAlpha + 127U) / 255U;
          P  = BlendPixel (P, Bc, Ba);
        }
      }

      Tile[(UINTN)Y * TileW + (UINTN)X] = P;
    }
  }
}

// ---------------------------------------------------------------------------
// Typography: anti-aliased proportional font renderer with kerning
// ---------------------------------------------------------------------------

STATIC
UINT8
ModernCharToGlyph (
  IN CHAR16  C
  )
{
  if ((C >= 0x20) && (C <= 0x7E)) {
    return (UINT8)(C - 0x20);
  }

  if (C == 0x00B7) {
    return MODERN_FONT_MIDDOT_IDX;
  }

  return (UINT8)('?' - 0x20);
}

STATIC
INT32
LookupKern (
  IN CONST MODERN_FONT  *Font,
  IN UINT8              Left,
  IN UINT8              Right
  )
{
  UINT32  Lo;
  UINT32  Hi;
  UINT32  Key;

  if ((Font->Kerning == NULL) || (Font->KernCount == 0U)) {
    return 0;
  }

  Key = ((UINT32)Left << 8) | (UINT32)Right;
  Lo  = 0U;
  Hi  = Font->KernCount;
  while (Lo < Hi) {
    UINT32  Mid;
    UINT32  MKey;

    Mid  = Lo + ((Hi - Lo) >> 1);
    MKey = ((UINT32)Font->Kerning[Mid].Left << 8) | (UINT32)Font->Kerning[Mid].Right;
    if (MKey == Key) {
      return Font->Kerning[Mid].Delta;
    }

    if (MKey < Key) {
      Lo = Mid + 1U;
    } else {
      Hi = Mid;
    }
  }

  return 0;
}

STATIC
UINT32
MeasureModernTextRaw (
  IN CONST MODERN_FONT  *Font,
  IN CONST CHAR16       *Text
  )
{
  INT32  Pen;
  UINTN  Idx;
  UINT8  Prev;

  if ((Font == NULL) || (Text == NULL) || (Text[0] == L'\0')) {
    return 0U;
  }

  Pen  = 0;
  Prev = 0xFF;
  for (Idx = 0; Text[Idx] != L'\0'; Idx++) {
    UINT8  G;

    G = ModernCharToGlyph (Text[Idx]);
    if (Prev != 0xFF) {
      Pen += LookupKern (Font, Prev, G);
    }

    Pen += Font->Glyphs[G].Advance;
    Prev = G;
  }

  return (Pen > 0) ? (UINT32)Pen : 0U;
}

STATIC
UINT32
MeasureModernText (
  IN CONST MODERN_FONT  *Font,
  IN CONST CHAR16       *Text
  )
{
  UINT32  Raw;

  Raw = MeasureModernTextRaw (Font, Text);
  if (mModern.Scale1000 == 1000U) {
    return Raw;
  }

  return (UINT32)(((UINT64)Raw * mModern.Scale1000 + 500ULL) / 1000ULL);
}

STATIC
UINT32
ModernFontHeight (
  IN CONST MODERN_FONT  *Font
  )
{
  if (mModern.Scale1000 == 1000U) {
    return Font->LineHeight;
  }

  return ModernScale (Font->LineHeight);
}

//
// Computes the optical top offset inside a box of height BoxH so that the actual
// rendered ink bounds of Text sit dead-center vertically (essential for digits & uppercase pills).
//
STATIC
INT32
OpticalCenterTextY (
  IN CONST MODERN_FONT  *Font,
  IN CONST CHAR16       *Text,
  IN INT32              BoxY,
  IN INT32              BoxH
  )
{
  INT32    MinY;
  INT32    MaxY;
  BOOLEAN  Found;
  UINTN    Idx;

  MinY  = 10000;
  MaxY  = -10000;
  Found = FALSE;

  if ((Font != NULL) && (Text != NULL)) {
    for (Idx = 0; Text[Idx] != L'\0'; Idx++) {
      CONST MODERN_GLYPH  *Gl;
      INT32               Gy0;
      INT32               Gy1;

      Gl = &Font->Glyphs[ModernCharToGlyph (Text[Idx])];
      if ((Gl->Width == 0U) || (Gl->Height == 0U)) {
        continue;
      }

      Gy0 = Gl->BearingY;
      Gy1 = Gl->BearingY + (INT32)Gl->Height;
      if (!Found || (Gy0 < MinY)) {
        MinY = Gy0;
      }

      if (!Found || (Gy1 > MaxY)) {
        MaxY = Gy1;
      }

      Found = TRUE;
    }
  }

  if (!Found) {
    return BoxY + (BoxH - (INT32)ModernFontHeight (Font)) / 2;
  }

  if (mModern.Scale1000 != 1000U) {
    MinY = (INT32)(((INT64)MinY * (INT64)mModern.Scale1000) / 1000LL);
    MaxY = (INT32)(((INT64)MaxY * (INT64)mModern.Scale1000) / 1000LL);
  }

  return BoxY + (BoxH - (MaxY - MinY)) / 2 - MinY;
}

STATIC
VOID
DrawModernText (
  IN OUT EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Tile,
  IN     UINT32                         TileW,
  IN     UINT32                         TileH,
  IN     INT32                          StartX,
  IN     INT32                          StartY,
  IN     CONST MODERN_FONT              *Font,
  IN     CONST CHAR16                   *Text,
  IN     EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Color,
  IN     UINT32                         Opacity,
  IN     UINT32                         MaxWidth
  )
{
  INT32   PenRaw;
  UINTN   Idx;
  UINT8   Prev;
  UINT32  Scale;

  if ((Tile == NULL) || (Font == NULL) || (Text == NULL) || (Opacity == 0U)) {
    return;
  }

  Scale  = mModern.Scale1000;
  PenRaw = 0;
  Prev   = 0xFF;

  for (Idx = 0; Text[Idx] != L'\0'; Idx++) {
    UINT8               GIdx;
    CONST MODERN_GLYPH  *Gl;
    CONST UINT8         *Bmp;
    INT32               Gx;
    INT32               Gy;

    GIdx = ModernCharToGlyph (Text[Idx]);
    if (Prev != 0xFF) {
      PenRaw += LookupKern (Font, Prev, GIdx);
    }

    Gl = &Font->Glyphs[GIdx];
    if ((MaxWidth > 0U) &&
        ((UINT32)(((UINT64)(PenRaw + Gl->Advance) * Scale) / 1000ULL) > MaxWidth))
    {
      break;
    }

    if ((Gl->Width > 0U) && (Gl->Height > 0U)) {
      Bmp = Font->Bitmap + Gl->Offset;
      if (Scale == 1000U) {
        UINT32  Row;
        UINT32  Col;

        Gx = StartX + PenRaw + Gl->BearingX;
        Gy = StartY + Gl->BearingY;
        for (Row = 0; Row < Gl->Height; Row++) {
          INT32  Dy;

          Dy = Gy + (INT32)Row;
          if ((Dy < 0) || (Dy >= (INT32)TileH)) {
            continue;
          }

          for (Col = 0; Col < Gl->Width; Col++) {
            INT32   Dx;
            UINT32  A;

            Dx = Gx + (INT32)Col;
            if ((Dx < 0) || (Dx >= (INT32)TileW)) {
              continue;
            }

            A = Bmp[Row * Gl->Width + Col];
            if (A == 0U) {
              continue;
            }

            if (Opacity < 255U) {
              A = (A * Opacity + 127U) / 255U;
            }

            Tile[(UINTN)Dy * TileW + (UINTN)Dx] = BlendPixel (Tile[(UINTN)Dy * TileW + (UINTN)Dx], Color, A);
          }
        }
      } else {
        UINT32  Dw;
        UINT32  Dh;
        UINT32  Row;
        UINT32  Col;

        Gx = StartX + (INT32)(((INT64)(PenRaw + Gl->BearingX) * (INT64)Scale) / 1000LL);
        Gy = StartY + (INT32)(((INT64)Gl->BearingY * (INT64)Scale) / 1000LL);
        Dw = MAX (1U, (UINT32)(((UINT64)Gl->Width  * Scale + 500ULL) / 1000ULL));
        Dh = MAX (1U, (UINT32)(((UINT64)Gl->Height * Scale + 500ULL) / 1000ULL));

        for (Row = 0; Row < Dh; Row++) {
          INT32   Dy;
          UINT32  SyFp;
          UINT32  Iy0;
          UINT32  Iy1;
          UINT32  Fy;
          UINT32  InvFy;

          Dy = Gy + (INT32)Row;
          if ((Dy < 0) || (Dy >= (INT32)TileH)) {
            continue;
          }

          SyFp  = (Dh > 1U) ? (UINT32)(((UINT64)Row * ((UINT64)(Gl->Height - 1U) << 8)) / (Dh - 1U)) : 0U;
          Iy0   = SyFp >> 8;
          Iy1   = (Iy0 + 1U < Gl->Height) ? (Iy0 + 1U) : Iy0;
          Fy    = SyFp & 0xFFU;
          InvFy = 256U - Fy;

          for (Col = 0; Col < Dw; Col++) {
            INT32   Dx;
            UINT32  SxFp;
            UINT32  Ix0;
            UINT32  Ix1;
            UINT32  Fx;
            UINT32  InvFx;
            UINT32  A;

            Dx = Gx + (INT32)Col;
            if ((Dx < 0) || (Dx >= (INT32)TileW)) {
              continue;
            }

            SxFp  = (Dw > 1U) ? (UINT32)(((UINT64)Col * ((UINT64)(Gl->Width - 1U) << 8)) / (Dw - 1U)) : 0U;
            Ix0   = SxFp >> 8;
            Ix1   = (Ix0 + 1U < Gl->Width) ? (Ix0 + 1U) : Ix0;
            Fx    = SxFp & 0xFFU;
            InvFx = 256U - Fx;

            A = (((UINT32)Bmp[Iy0 * Gl->Width + Ix0] * InvFx + (UINT32)Bmp[Iy0 * Gl->Width + Ix1] * Fx) * InvFy +
                 ((UINT32)Bmp[Iy1 * Gl->Width + Ix0] * InvFx + (UINT32)Bmp[Iy1 * Gl->Width + Ix1] * Fx) * Fy + 32768U) >> 16;
            if (A == 0U) {
              continue;
            }

            if (Opacity < 255U) {
              A = (A * Opacity + 127U) / 255U;
            }

            Tile[(UINTN)Dy * TileW + (UINTN)Dx] = BlendPixel (Tile[(UINTN)Dy * TileW + (UINTN)Dx], Color, A);
          }
        }
      }
    }

    PenRaw += Gl->Advance;
    Prev    = GIdx;
  }
}

// ---------------------------------------------------------------------------
// Duotone hero icon & monochrome dock icon blitters
// ---------------------------------------------------------------------------

STATIC
VOID
DrawDuotoneIcon (
  IN OUT EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Tile,
  IN     UINT32                         TileW,
  IN     UINT32                         TileH,
  IN     INT32                          DestX,
  IN     INT32                          DestY,
  IN     CONST UINT8                    *Icon,
  IN     UINT32                         SrcSize,
  IN     UINT32                         DstSize,
  IN     EFI_GRAPHICS_OUTPUT_BLT_PIXEL  PrimaryCol,
  IN     EFI_GRAPHICS_OUTPUT_BLT_PIXEL  AccentCol
  )
{
  UINT32  Row;
  UINT32  Col;

  if ((Tile == NULL) || (Icon == NULL) || (DstSize == 0U)) {
    return;
  }

  for (Row = 0; Row < DstSize; Row++) {
    INT32   Dy;
    UINT32  SyFp;
    UINT32  Iy0;
    UINT32  Iy1;
    UINT32  Fy;
    UINT32  InvFy;

    Dy = DestY + (INT32)Row;
    if ((Dy < 0) || (Dy >= (INT32)TileH)) {
      continue;
    }

    if (DstSize == SrcSize) {
      Iy0   = Row;
      Iy1   = Row;
      Fy    = 0U;
      InvFy = 256U;
    } else {
      SyFp  = (DstSize > 1U) ? (UINT32)(((UINT64)Row * ((UINT64)(SrcSize - 1U) << 8)) / (DstSize - 1U)) : 0U;
      Iy0   = SyFp >> 8;
      Iy1   = (Iy0 + 1U < SrcSize) ? (Iy0 + 1U) : Iy0;
      Fy    = SyFp & 0xFFU;
      InvFy = 256U - Fy;
    }

    for (Col = 0; Col < DstSize; Col++) {
      INT32                          Dx;
      UINT32                         Ap;
      UINT32                         Aa;
      EFI_GRAPHICS_OUTPUT_BLT_PIXEL  P;

      Dx = DestX + (INT32)Col;
      if ((Dx < 0) || (Dx >= (INT32)TileW)) {
        continue;
      }

      if (DstSize == SrcSize) {
        UINTN  Off;

        Off = ((UINTN)Iy0 * SrcSize + Col) * 2U;
        Ap  = Icon[Off];
        Aa  = Icon[Off + 1U];
      } else {
        UINT32  SxFp;
        UINT32  Ix0;
        UINT32  Ix1;
        UINT32  Fx;
        UINT32  InvFx;
        UINTN   O00;
        UINTN   O10;
        UINTN   O01;
        UINTN   O11;

        SxFp  = (DstSize > 1U) ? (UINT32)(((UINT64)Col * ((UINT64)(SrcSize - 1U) << 8)) / (DstSize - 1U)) : 0U;
        Ix0   = SxFp >> 8;
        Ix1   = (Ix0 + 1U < SrcSize) ? (Ix0 + 1U) : Ix0;
        Fx    = SxFp & 0xFFU;
        InvFx = 256U - Fx;

        O00 = ((UINTN)Iy0 * SrcSize + Ix0) * 2U;
        O10 = ((UINTN)Iy0 * SrcSize + Ix1) * 2U;
        O01 = ((UINTN)Iy1 * SrcSize + Ix0) * 2U;
        O11 = ((UINTN)Iy1 * SrcSize + Ix1) * 2U;

        Ap = ((((UINT32)Icon[O00] * InvFx + (UINT32)Icon[O10] * Fx) * InvFy +
               ((UINT32)Icon[O01] * InvFx + (UINT32)Icon[O11] * Fx) * Fy + 32768U) >> 16);
        Aa = ((((UINT32)Icon[O00 + 1U] * InvFx + (UINT32)Icon[O10 + 1U] * Fx) * InvFy +
               ((UINT32)Icon[O01 + 1U] * InvFx + (UINT32)Icon[O11 + 1U] * Fx) * Fy + 32768U) >> 16);
      }

      if ((Ap == 0U) && (Aa == 0U)) {
        continue;
      }

      P = Tile[(UINTN)Dy * TileW + (UINTN)Dx];
      if (Aa > 0U) {
        P = BlendPixel (P, AccentCol, Aa);
      }

      if (Ap > 0U) {
        P = BlendPixel (P, PrimaryCol, Ap);
      }

      Tile[(UINTN)Dy * TileW + (UINTN)Dx] = P;
    }
  }
}

STATIC
VOID
DrawMonoIcon (
  IN OUT EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Tile,
  IN     UINT32                         TileW,
  IN     UINT32                         TileH,
  IN     INT32                          DestX,
  IN     INT32                          DestY,
  IN     CONST UINT8                    *Icon,
  IN     UINT32                         SrcSize,
  IN     UINT32                         DstSize,
  IN     EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Color
  )
{
  UINT32  Row;
  UINT32  Col;

  if ((Tile == NULL) || (Icon == NULL) || (DstSize == 0U)) {
    return;
  }

  for (Row = 0; Row < DstSize; Row++) {
    INT32   Dy;
    UINT32  SyFp;
    UINT32  Iy0;
    UINT32  Iy1;
    UINT32  Fy;
    UINT32  InvFy;

    Dy = DestY + (INT32)Row;
    if ((Dy < 0) || (Dy >= (INT32)TileH)) {
      continue;
    }

    if (DstSize == SrcSize) {
      Iy0   = Row;
      Iy1   = Row;
      Fy    = 0U;
      InvFy = 256U;
    } else {
      SyFp  = (DstSize > 1U) ? (UINT32)(((UINT64)Row * ((UINT64)(SrcSize - 1U) << 8)) / (DstSize - 1U)) : 0U;
      Iy0   = SyFp >> 8;
      Iy1   = (Iy0 + 1U < SrcSize) ? (Iy0 + 1U) : Iy0;
      Fy    = SyFp & 0xFFU;
      InvFy = 256U - Fy;
    }

    for (Col = 0; Col < DstSize; Col++) {
      INT32   Dx;
      UINT32  A;

      Dx = DestX + (INT32)Col;
      if ((Dx < 0) || (Dx >= (INT32)TileW)) {
        continue;
      }

      if (DstSize == SrcSize) {
        A = Icon[Iy0 * SrcSize + Col];
      } else {
        UINT32  SxFp;
        UINT32  Ix0;
        UINT32  Ix1;
        UINT32  Fx;
        UINT32  InvFx;

        SxFp  = (DstSize > 1U) ? (UINT32)(((UINT64)Col * ((UINT64)(SrcSize - 1U) << 8)) / (DstSize - 1U)) : 0U;
        Ix0   = SxFp >> 8;
        Ix1   = (Ix0 + 1U < SrcSize) ? (Ix0 + 1U) : Ix0;
        Fx    = SxFp & 0xFFU;
        InvFx = 256U - Fx;

        A = (((UINT32)Icon[Iy0 * SrcSize + Ix0] * InvFx + (UINT32)Icon[Iy0 * SrcSize + Ix1] * Fx) * InvFy +
             ((UINT32)Icon[Iy1 * SrcSize + Ix0] * InvFx + (UINT32)Icon[Iy1 * SrcSize + Ix1] * Fx) * Fy + 32768U) >> 16;
      }

      if (A == 0U) {
        continue;
      }

      Tile[(UINTN)Dy * TileW + (UINTN)Dx] = BlendPixel (Tile[(UINTN)Dy * TileW + (UINTN)Dx], Color, A);
    }
  }
}

// ---------------------------------------------------------------------------
// Entry classification & metadata
// ---------------------------------------------------------------------------

STATIC
BOOLEAN
IsHeroEntry (
  IN CONST UNIXNU_ENTRY  *Entry
  )
{
  if ((Entry->Type == UniXNUEntryXnu) || (Entry->Type == UniXNUEntryLinux)) {
    return TRUE;
  }

  if ((Entry->Type == UniXNUEntryAction) && (Entry->Action == UniXNUActionAndroid)) {
    return TRUE;
  }

  if ((Entry->Id != NULL) &&
      ((AsciiStriCmp (Entry->Id, "android") == 0) ||
       (AsciiStriCmp (Entry->Id, "macos") == 0) ||
       (AsciiStriCmp (Entry->Id, "linux") == 0)))
  {
    return TRUE;
  }

  return FALSE;
}

STATIC
CONST UINT8 *
SelectHeroIcon (
  IN  CONST UNIXNU_ENTRY             *Entry,
  IN  BOOLEAN                        Selected,
  OUT EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *PrimaryOut,
  OUT EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *AccentOut
  )
{
  if (((Entry->Type == UniXNUEntryAction) && (Entry->Action == UniXNUActionAndroid)) ||
      ((Entry->Id != NULL) && (AsciiStriCmp (Entry->Id, "android") == 0)))
  {
    //
    // Classic Xiaomi 'MI' logo: vibrant Xiaomi Orange (#FF6900) squircle + pure white MI
    // when selected; gently toned warm orange + soft white when unselected.
    //
    *PrimaryOut = Selected ? MODERN_PX (0xFF, 0xFF, 0xFF) : MODERN_PX (0xD8, 0xDF, 0xEA);
    *AccentOut  = Selected ? MODERN_PX (0xFF, 0x69, 0x00) : MODERN_PX (0xAD, 0x4E, 0x16);
    return mModernHeroIconHyperOS;
  }

  if ((Entry->Type == UniXNUEntryXnu) ||
      ((Entry->Id != NULL) && (AsciiStriCmp (Entry->Id, "macos") == 0)))
  {
    //
    // Classic Apple logo: crisp metallic pearl white (#F4F7FC) when selected,
    // refined soft silver gray (#9CA6B8) when unselected.
    //
    *PrimaryOut = Selected ? MODERN_PX (0xF4, 0xF7, 0xFC) : MODERN_PX (0x9C, 0xA6, 0xB8);
    *AccentOut  = MODERN_PX (0x00, 0x00, 0x00);
    return mModernHeroIconMacOS;
  }

  if ((Entry->Type == UniXNUEntryLinux) ||
      ((Entry->Id != NULL) && (AsciiStriCmp (Entry->Id, "linux") == 0)))
  {
    *PrimaryOut = Selected ? mColTextWhite : MODERN_PX (0xB8, 0xC6, 0xDA);
    *AccentOut  = Selected ? MODERN_PX (0x34, 0xD3, 0x99) : MODERN_PX (0x3B, 0x7A, 0x68);
    return mModernHeroIconLinux;
  }

  *PrimaryOut = Selected ? mColTextWhite : MODERN_PX (0xB8, 0xC6, 0xDA);
  *AccentOut  = Selected ? MODERN_PX (0x93, 0xC5, 0xFD) : MODERN_PX (0x52, 0x76, 0xA8);
  return mModernHeroIconEfi;
}

STATIC
CONST CHAR16 *
SelectHeroSubtitle (
  IN CONST UNIXNU_ENTRY  *Entry
  )
{
  if (((Entry->Type == UniXNUEntryAction) && (Entry->Action == UniXNUActionAndroid)) ||
      ((Entry->Id != NULL) && (AsciiStriCmp (Entry->Id, "android") == 0)))
  {
    return L"Native Android";
  }

  if ((Entry->Type == UniXNUEntryXnu) ||
      ((Entry->Id != NULL) && (AsciiStriCmp (Entry->Id, "macos") == 0)))
  {
    return L"Darwin \x00B7 XNU";
  }

  if ((Entry->Type == UniXNUEntryLinux) ||
      ((Entry->Id != NULL) && (AsciiStriCmp (Entry->Id, "linux") == 0)))
  {
    return L"Linux Kernel";
  }

  return L"UEFI Application";
}

STATIC
CONST UINT8 *
SelectDockIcon (
  IN CONST UNIXNU_ENTRY  *Entry
  )
{
  if (Entry->Type == UniXNUEntryAction) {
    switch (Entry->Action) {
      case UniXNUActionFastboot:
        return mModernDockIconFastboot;
      case UniXNUActionReset:
        return mModernDockIconRestart;
      case UniXNUActionShutdown:
        return mModernDockIconShutdown;
      case UniXNUActionTools:
        return mModernDockIconTools;
      case UniXNUActionExit:
        return mModernDockIconExit;
      default:
        break;
    }
  }

  if (Entry->Id != NULL) {
    if (AsciiStriCmp (Entry->Id, "fastboot") == 0) {
      return mModernDockIconFastboot;
    }

    if (AsciiStriCmp (Entry->Id, "reset") == 0) {
      return mModernDockIconRestart;
    }

    if (AsciiStriCmp (Entry->Id, "shutdown") == 0) {
      return mModernDockIconShutdown;
    }

    if (AsciiStriCmp (Entry->Id, "tools") == 0) {
      return mModernDockIconTools;
    }
  }

  return mModernDockIconExit;
}

STATIC
CONST CHAR16 *
SelectListTag (
  IN CONST UNIXNU_ENTRY  *Entry
  )
{
  if (Entry->Type == UniXNUEntryXnu) {
    return L"macOS";
  }

  if (Entry->Type == UniXNUEntryLinux) {
    return L"Linux";
  }

  if (Entry->Type == UniXNUEntryAction) {
    if (Entry->Action == UniXNUActionAndroid) {
      return L"Android";
    }

    return L"System";
  }

  return L"EFI";
}

// ---------------------------------------------------------------------------
// Countdown progress bar parser & drawing
// ---------------------------------------------------------------------------

STATIC
BOOLEAN
ParseCountdownSeconds (
  IN  CONST CHAR16  *Text,
  OUT UINTN         *SecondsOut
  )
{
  UINTN  Len;
  UINTN  Pos;
  UINTN  Val;
  UINTN  Digits;

  if (Text == NULL) {
    return FALSE;
  }

  Len = StrLen (Text);
  if ((Len < 12U) || (Text[0] != L'B') || (Text[1] != L'o') || (Text[2] != L'o') || (Text[3] != L't')) {
    return FALSE;
  }

  if ((Text[Len - 2U] != L' ') || (Text[Len - 1U] != L's')) {
    return FALSE;
  }

  Pos = Len - 2U;
  while ((Pos > 0U) && (Text[Pos - 1U] >= L'0') && (Text[Pos - 1U] <= L'9')) {
    Pos--;
  }

  Digits = (Len - 2U) - Pos;
  if ((Digits == 0U) || (Pos < 4U) ||
      (Text[Pos - 4U] != L' ') || (Text[Pos - 3U] != L'i') || (Text[Pos - 2U] != L'n') || (Text[Pos - 1U] != L' '))
  {
    return FALSE;
  }

  Val = 0;
  while (Pos < Len - 2U) {
    Val = Val * 10U + (UINTN)(Text[Pos] - L'0');
    Pos++;
  }

  *SecondsOut = Val;
  return TRUE;
}

STATIC
INT32
ComputeProgressFill256 (
  IN INT32  BarW,
  IN INTN   RemainMs,
  IN INTN   TotalMs
  )
{
  UINT64  Num;

  if ((BarW <= 0) || (RemainMs <= 0) || (TotalMs <= 0)) {
    return 0;
  }

  if (RemainMs >= TotalMs) {
    return BarW * 256;
  }

  Num = (UINT64)BarW * 256ULL * (UINT64)RemainMs + ((UINT64)TotalMs / 2ULL);
  return (INT32)(Num / (UINT64)TotalMs);
}

STATIC
VOID
DrawProgressBarFp (
  IN OUT EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Tile,
  IN     UINT32                         TileW,
  IN     UINT32                         TileH,
  IN     INT32                          BarX,
  IN     INT32                          BarY,
  IN     INT32                          BarW,
  IN     INT32                          BarH,
  IN     INT32                          FillW256
  )
{
  INT32  Radius;
  INT32  Radius256;

  if ((BarW <= 0) || (BarH <= 0)) {
    return;
  }

  if (FillW256 < 0) {
    FillW256 = 0;
  } else if (FillW256 > BarW * 256) {
    FillW256 = BarW * 256;
  }

  Radius    = BarH / 2;
  Radius256 = BarH * 128;
  DrawSdfPill (Tile, TileW, TileH, BarX, BarY, BarW, BarH, Radius, mColTrack, 220U, mColBorderOff, 90U, 256);

  if (FillW256 > 0) {
    DrawSdfPillCenteredFp (Tile, TileW, TileH, BarX, BarY, BarW, FillW256, BarH, Radius256, mColAccent, 255U, mColAccentHi, 110U, 256);
  }
}

typedef enum {
  ModernCardIndNone,
  ModernCardIndPaused,
  ModernCardIndProgress
} MODERN_CARD_INDICATOR;

STATIC
VOID
BlitCardIndicator (
  IN UNIXNU_UI              *Ui,
  IN UINTN                  Index,
  IN MODERN_CARD_INDICATOR  Mode,
  IN INT32                  FillW256
  )
{
  CONST MODERN_ENTRY_BOX         *Box;
  INT32                          BarInset;
  INT32                          BarW;
  INT32                          BarH;
  INT32                          BarX;
  INT32                          BarY;
  INT32                          PadX;
  INT32                          PadTop;
  INT32                          PadBot;
  UINT32                         Sx;
  UINT32                         Sy;
  UINT32                         Sw;
  UINT32                         Sh;
  UINT32                         SurfAlpha;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  SurfTop;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  SurfBot;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Tile;
  UINT32                         Row;
  UINT32                         Col;

  if ((Ui == NULL) || (Ui->Gop == NULL) || !mModern.HeroDockMode ||
      (Index >= mModern.EntryCount) || (Index >= MODERN_MAX_ENTRIES))
  {
    return;
  }

  Box = &mModern.Boxes[Index];
  if (!Box->IsHero || (Box->W == 0U) || (Box->H == 0U)) {
    return;
  }

  BarInset = (INT32)ModernScale (64U);
  BarH     = (INT32)ModernScale (6U);
  BarW     = (INT32)Box->W - BarInset * 2;
  BarX     = (INT32)Box->X + BarInset;
  BarY     = (INT32)Box->Y + (INT32)Box->H - (INT32)ModernScale (48U);
  PadX     = 2;
  PadTop   = 2;
  PadBot   = 2 + (INT32)ModernScale (3U);
  if (BarW <= 0) {
    return;
  }

  Sx = (UINT32)MAX (0, BarX - PadX);
  Sy = (UINT32)MAX (0, BarY - PadTop);
  Sw = MIN (Ui->Width - Sx, (UINT32)(BarW + PadX * 2));
  Sh = MIN (Ui->Height - Sy, (UINT32)(BarH + PadTop + PadBot));
  if ((Sw == 0U) || (Sh == 0U)) {
    return;
  }

  Tile = GetBarTileBuf ((UINTN)Sw * Sh);
  if (Tile == NULL) {
    return;
  }

  //
  // Reconstruct the exact glass card interior pixels behind the bottom indicator
  // (matches DrawGlassCard bit-for-bit without redrawing the full card).
  //
  CopyBgStrip (Tile, Sx, Sy, Sw, Sh);
  SurfAlpha = Box->Selected ? 234U : 210U;
  SurfBot   = Box->Selected ? mColCardOn : mColCardOff;
  SurfTop   = Box->Selected ? mColCardOnTop : MODERN_PX (0x18, 0x20, 0x2E);

  for (Row = 0; Row < Sh; Row++) {
    INT32                          RelY;
    UINT32                         GradT;
    EFI_GRAPHICS_OUTPUT_BLT_PIXEL  RowSurf;

    RelY = (INT32)(Sy + Row) - (INT32)Box->Y;
    if (RelY <= 0) {
      GradT = 0U;
    } else if (RelY >= (INT32)Box->H) {
      GradT = 256U;
    } else {
      GradT = (UINT32)((RelY * 256) / (INT32)Box->H);
    }

    RowSurf = LerpPixel (SurfTop, SurfBot, GradT);
    for (Col = 0; Col < Sw; Col++) {
      UINTN  Idx;

      Idx       = (UINTN)Row * Sw + Col;
      Tile[Idx] = BlendPixel (Tile[Idx], RowSurf, SurfAlpha);
    }
  }

  if (Mode == ModernCardIndProgress) {
    DrawProgressBarFp (Tile, Sw, Sh, BarX - (INT32)Sx, BarY - (INT32)Sy, BarW, BarH, FillW256);
  } else if (Mode == ModernCardIndPaused) {
    INT32  IndW;
    INT32  IndH;
    INT32  IndX;
    INT32  IndY;

    IndW = (INT32)ModernScale (84U);
    IndH = (INT32)ModernScale (5U);
    IndX = (INT32)Box->X + ((INT32)Box->W - IndW) / 2 - (INT32)Sx;
    IndY = (INT32)Box->Y + (INT32)Box->H - (INT32)ModernScale (46U) - (INT32)Sy;
    DrawSdfPill (Tile, Sw, Sh, IndX, IndY, IndW, IndH, IndH / 2, mColAccent, 245U, mColAccentHi, 100U, 256);
  }

  Ui->Gop->Blt (Ui->Gop, Tile, EfiBltBufferToVideo, 0, 0, Sx, Sy, Sw, Sh, 0);
}

// ---------------------------------------------------------------------------
// Hero Card, Dock Pill, and Vertical Fallback Card renderers
// ---------------------------------------------------------------------------

STATIC
VOID
RenderHeroCard (
  IN UNIXNU_UI            *Ui,
  IN CONST UNIXNU_CONFIG  *Config,
  IN UINTN                Index,
  IN BOOLEAN              Selected
  )
{
  CONST UNIXNU_ENTRY             *Entry;
  CONST MODERN_ENTRY_BOX         *Box;
  UINT32                         Margin;
  UINT32                         Tx;
  UINT32                         Ty;
  UINT32                         Tw;
  UINT32                         Th;
  INT32                          Cx;
  INT32                          Cy;
  INT32                          Cw;
  INT32                          Ch;
  INT32                          Radius;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Tile;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  IconPrimary;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  IconAccent;
  CONST UINT8                    *IconData;
  CONST CHAR16                   *Sub;
  CHAR16                         KeyStr[4];
  UINT32                         KeySz;
  UINT32                         KeyW;
  UINT32                         HaloSz;
  UINT32                         IconSz;
  UINT32                         TitleW;
  UINT32                         SubW;

  Entry = &Config->Entries[Index];
  Box   = &mModern.Boxes[Index];

  Margin = ModernScale (32U);
  Tx     = (Box->X > Margin) ? (Box->X - Margin) : 0U;
  Ty     = (Box->Y > Margin) ? (Box->Y - Margin) : 0U;
  Tw     = MIN (Ui->Width - Tx, Box->W + (Box->X - Tx) + Margin);
  Th     = MIN (Ui->Height - Ty, Box->H + (Box->Y - Ty) + Margin);

  Tile = BeginTile (Tx, Ty, Tw, Th);
  if (Tile == NULL) {
    return;
  }

  Cx     = (INT32)(Box->X - Tx);
  Cy     = (INT32)(Box->Y - Ty);
  Cw     = (INT32)Box->W;
  Ch     = (INT32)Box->H;
  Radius = (INT32)ModernScale (36U);

  DrawGlassCard (Tile, Tw, Th, Cx, Cy, Cw, Ch, Radius, Selected);

  //
  // Top-left shortcut keycap badge (1..9).
  //
  if (Index < 9U) {
    INT32  Kx;
    INT32  Ky;

    KeySz = ModernScale (44U);
    Kx    = Cx + (INT32)ModernScale (34U);
    Ky    = Cy + (INT32)ModernScale (32U);
    UnicodeSPrint (KeyStr, sizeof (KeyStr), L"%u", (UINT32)(Index + 1U));
    DrawSdfPill (
      Tile,
      Tw,
      Th,
      Kx,
      Ky,
      (INT32)KeySz,
      (INT32)KeySz,
      (INT32)ModernScale (12U),
      Selected ? mColKeycapOn : mColKeycapOff,
      235U,
      Selected ? mColAccent : mColBorderSubtle,
      Selected ? 200U : 175U,
      280
      );
    KeyW = MeasureModernText (&mModernFontCaption, KeyStr);
    DrawModernText (
      Tile,
      Tw,
      Th,
      Kx + ((INT32)KeySz - (INT32)KeyW) / 2,
      OpticalCenterTextY (&mModernFontCaption, KeyStr, Ky, (INT32)KeySz),
      &mModernFontCaption,
      KeyStr,
      Selected ? mColAccentHi : mColTextSoft,
      255U,
      KeySz
      );
  }

  //
  // Top-right DEFAULT pill badge on configured default entry.
  //
  if (Index == Config->DefaultIndex) {
    CONST CHAR16  *DefText;
    UINT32        DefTw;
    UINT32        PillW;
    UINT32        PillH;
    INT32         PillX;
    INT32         PillY;

    DefText = L"DEFAULT";
    DefTw   = MeasureModernText (&mModernFontCaption, DefText);
    PillW   = DefTw + ModernScale (34U);
    PillH   = ModernScale (40U);
    PillX   = Cx + Cw - (INT32)ModernScale (34U) - (INT32)PillW;
    PillY   = Cy + (INT32)ModernScale (34U);

    DrawSdfPill (
      Tile,
      Tw,
      Th,
      PillX,
      PillY,
      (INT32)PillW,
      (INT32)PillH,
      (INT32)(PillH / 2U),
      Selected ? mColBadgeBg : mColKeycapOff,
      235U,
      Selected ? mColBadgeBorder : mColBorderSubtle,
      Selected ? 220U : 175U,
      280
      );
    DrawModernText (
      Tile,
      Tw,
      Th,
      PillX + ((INT32)PillW - (INT32)DefTw) / 2,
      OpticalCenterTextY (&mModernFontCaption, DefText, PillY, (INT32)PillH),
      &mModernFontCaption,
      DefText,
      Selected ? mColAccentHi : mColTextSoft,
      255U,
      PillW
      );
  }

  //
  // Centered OS emblem backdrop + duotone vector icon.
  //
  HaloSz = ModernScale (200U);
  IconSz = ModernScale (MODERN_HERO_ICON_SIZE);
  {
    INT32  HaloX;
    INT32  HaloY;

    HaloX = Cx + (Cw - (INT32)HaloSz) / 2;
    HaloY = Cy + (INT32)ModernScale (148U);

    DrawSdfPill (
      Tile,
      Tw,
      Th,
      HaloX,
      HaloY,
      (INT32)HaloSz,
      (INT32)HaloSz,
      (INT32)ModernScale (54U),
      Selected ? mColHaloOn : mColHaloOff,
      Selected ? 225U : 185U,
      Selected ? mColAccent : mColBorderOff,
      Selected ? 120U : 95U,
      280
      );

    IconData = SelectHeroIcon (Entry, Selected, &IconPrimary, &IconAccent);
    DrawDuotoneIcon (
      Tile,
      Tw,
      Th,
      HaloX + ((INT32)HaloSz - (INT32)IconSz) / 2,
      HaloY + ((INT32)HaloSz - (INT32)IconSz) / 2,
      IconData,
      MODERN_HERO_ICON_SIZE,
      IconSz,
      IconPrimary,
      IconAccent
      );
  }

  //
  // OS Title & clean subtitle.
  //
  TitleW = MeasureModernText (&mModernFontHero, Entry->Title);
  DrawModernText (
    Tile,
    Tw,
    Th,
    Cx + (Cw - (INT32)MIN (TitleW, (UINT32)Cw - ModernScale (48U))) / 2,
    Cy + (INT32)ModernScale (404U),
    &mModernFontHero,
    Entry->Title,
    Selected ? mColTextWhite : mColTextSoft,
    255U,
    (UINT32)Cw - ModernScale (48U)
    );

  Sub  = SelectHeroSubtitle (Entry);
  SubW = MeasureModernText (&mModernFontBody, Sub);
  DrawModernText (
    Tile,
    Tw,
    Th,
    Cx + (Cw - (INT32)SubW) / 2,
    Cy + (INT32)ModernScale (478U),
    &mModernFontBody,
    Sub,
    Selected ? MODERN_PX (0x9C, 0xB8, 0xDC) : mColTextDim,
    255U,
    (UINT32)Cw - ModernScale (48U)
    );

  //
  // Bottom accent indicator:
  //   - Slim animated 50 FPS center-converging progress bar on the active countdown card
  //   - Subtle centered luminous accent pill on the active card when paused
  //
  if (mModern.CountdownActive && (Index == mModern.CountdownIndex) &&
      (mModern.HasPreciseProgress || (mModern.ActiveCountdownSec >= 0)))
  {
    INT32  BarInset;
    INT32  BarH;
    INTN   RemainMs;
    INTN   TotMs;
    INT32  FillW256;

    BarInset = (INT32)ModernScale (64U);
    BarH     = (INT32)ModernScale (6U);
    if (mModern.HasPreciseProgress) {
      RemainMs = mModern.ProgressRemainingMs;
      TotMs    = mModern.ProgressTotalMs;
    } else {
      RemainMs = mModern.ActiveCountdownSec * 1000;
      TotMs    = (INTN)((mModern.TotalTimeoutSec > 0U) ? mModern.TotalTimeoutSec : 1U) * 1000;
    }

    FillW256 = ComputeProgressFill256 (Cw - BarInset * 2, RemainMs, TotMs);
    DrawProgressBarFp (
      Tile,
      Tw,
      Th,
      Cx + BarInset,
      Cy + Ch - (INT32)ModernScale (48U),
      Cw - BarInset * 2,
      BarH,
      FillW256
      );
    mModern.LastCardFill256 = FillW256;
  } else if (Selected) {
    INT32  IndW;
    INT32  IndH;

    IndW = (INT32)ModernScale (84U);
    IndH = (INT32)ModernScale (5U);
    DrawSdfPill (
      Tile,
      Tw,
      Th,
      Cx + (Cw - IndW) / 2,
      Cy + Ch - (INT32)ModernScale (46U),
      IndW,
      IndH,
      IndH / 2,
      mColAccent,
      245U,
      mColAccentHi,
      100U,
      256
      );
  }

  CommitTile (Ui, Tile, Tx, Ty, Tw, Th);
}

STATIC
VOID
RenderDockPill (
  IN UNIXNU_UI            *Ui,
  IN CONST UNIXNU_CONFIG  *Config,
  IN UINTN                Index,
  IN BOOLEAN              Selected
  )
{
  CONST UNIXNU_ENTRY             *Entry;
  CONST MODERN_ENTRY_BOX         *Box;
  UINT32                         Margin;
  UINT32                         Tx;
  UINT32                         Ty;
  UINT32                         Tw;
  UINT32                         Th;
  INT32                          Cx;
  INT32                          Cy;
  INT32                          Cw;
  INT32                          Ch;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Tile;
  CHAR16                         KeyStr[4];
  UINT32                         KeySz;
  UINT32                         IconSz;
  UINT32                         LabelW;
  UINT32                         Gap1;
  UINT32                         Gap2;
  UINT32                         ContentW;
  INT32                          CurX;

  Entry = &Config->Entries[Index];
  Box   = &mModern.Boxes[Index];

  Margin = ModernScale (28U);
  Tx     = (Box->X > Margin) ? (Box->X - Margin) : 0U;
  Ty     = (Box->Y > Margin) ? (Box->Y - Margin) : 0U;
  Tw     = MIN (Ui->Width - Tx, Box->W + (Box->X - Tx) + Margin);
  Th     = MIN (Ui->Height - Ty, Box->H + (Box->Y - Ty) + Margin);

  Tile = BeginTile (Tx, Ty, Tw, Th);
  if (Tile == NULL) {
    return;
  }

  Cx = (INT32)(Box->X - Tx);
  Cy = (INT32)(Box->Y - Ty);
  Cw = (INT32)Box->W;
  Ch = (INT32)Box->H;

  DrawGlassCard (Tile, Tw, Th, Cx, Cy, Cw, Ch, (INT32)ModernScale (26U), Selected);

  KeySz    = ModernScale (34U);
  IconSz   = ModernScale (MODERN_DOCK_ICON_SIZE);
  LabelW   = MeasureModernText (&mModernFontTitle, Entry->Title);
  Gap1     = ModernScale (16U);
  Gap2     = ModernScale (14U);
  ContentW = ((Index < 9U) ? (KeySz + Gap1) : 0U) + IconSz + Gap2 + LabelW;
  CurX     = Cx + MAX ((INT32)ModernScale (22U), (Cw - (INT32)ContentW) / 2);

  if (Index < 9U) {
    UINT32  Kw;
    INT32   Ky;

    Ky = Cy + (Ch - (INT32)KeySz) / 2;
    UnicodeSPrint (KeyStr, sizeof (KeyStr), L"%u", (UINT32)(Index + 1U));
    DrawSdfPill (
      Tile,
      Tw,
      Th,
      CurX,
      Ky,
      (INT32)KeySz,
      (INT32)KeySz,
      (INT32)ModernScale (10U),
      Selected ? mColKeycapOn : mColKeycapOff,
      235U,
      Selected ? mColAccent : mColBorderSubtle,
      Selected ? 195U : 165U,
      256
      );
    Kw = MeasureModernText (&mModernFontCaption, KeyStr);
    DrawModernText (
      Tile,
      Tw,
      Th,
      CurX + ((INT32)KeySz - (INT32)Kw) / 2,
      OpticalCenterTextY (&mModernFontCaption, KeyStr, Ky, (INT32)KeySz),
      &mModernFontCaption,
      KeyStr,
      Selected ? mColAccentHi : mColTextSoft,
      255U,
      KeySz
      );
    CurX += (INT32)(KeySz + Gap1);
  }

  DrawMonoIcon (
    Tile,
    Tw,
    Th,
    CurX,
    Cy + (Ch - (INT32)IconSz) / 2,
    SelectDockIcon (Entry),
    MODERN_DOCK_ICON_SIZE,
    IconSz,
    Selected ? mColAccentHi : mColTextMuted
    );
  CurX += (INT32)(IconSz + Gap2);

  DrawModernText (
    Tile,
    Tw,
    Th,
    CurX,
    OpticalCenterTextY (&mModernFontTitle, Entry->Title, Cy, Ch),
    &mModernFontTitle,
    Entry->Title,
    Selected ? mColTextWhite : mColTextSoft,
    255U,
    (UINT32)MAX (0, (Cx + Cw - (INT32)ModernScale (20U)) - CurX)
    );

  CommitTile (Ui, Tile, Tx, Ty, Tw, Th);
}

STATIC
VOID
RenderListCard (
  IN UNIXNU_UI            *Ui,
  IN CONST UNIXNU_CONFIG  *Config,
  IN UINTN                Index,
  IN BOOLEAN              Selected
  )
{
  CONST UNIXNU_ENTRY             *Entry;
  CONST MODERN_ENTRY_BOX         *Box;
  UINT32                         Margin;
  UINT32                         Tx;
  UINT32                         Ty;
  UINT32                         Tw;
  UINT32                         Th;
  INT32                          Cx;
  INT32                          Cy;
  INT32                          Cw;
  INT32                          Ch;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Tile;
  CHAR16                         KeyStr[4];
  UINT32                         KeySz;
  CONST CHAR16                   *Tag;
  UINT32                         TagW;
  INT32                          TextX;

  Entry = &Config->Entries[Index];
  Box   = &mModern.Boxes[Index];

  Margin = ModernScale (24U);
  Tx     = (Box->X > Margin) ? (Box->X - Margin) : 0U;
  Ty     = (Box->Y > Margin) ? (Box->Y - Margin) : 0U;
  Tw     = MIN (Ui->Width - Tx, Box->W + (Box->X - Tx) + Margin);
  Th     = MIN (Ui->Height - Ty, Box->H + (Box->Y - Ty) + Margin);

  Tile = BeginTile (Tx, Ty, Tw, Th);
  if (Tile == NULL) {
    return;
  }

  Cx = (INT32)(Box->X - Tx);
  Cy = (INT32)(Box->Y - Ty);
  Cw = (INT32)Box->W;
  Ch = (INT32)Box->H;

  DrawGlassCard (Tile, Tw, Th, Cx, Cy, Cw, Ch, (INT32)ModernScale (24U), Selected);

  KeySz = ModernScale (40U);
  TextX = Cx + (INT32)ModernScale (32U);
  if (Index < 9U) {
    UINT32  Kw;
    INT32   Ky;

    Ky = Cy + (Ch - (INT32)KeySz) / 2;
    UnicodeSPrint (KeyStr, sizeof (KeyStr), L"%u", (UINT32)(Index + 1U));
    DrawSdfPill (
      Tile,
      Tw,
      Th,
      TextX,
      Ky,
      (INT32)KeySz,
      (INT32)KeySz,
      (INT32)ModernScale (11U),
      Selected ? mColKeycapOn : mColKeycapOff,
      235U,
      Selected ? mColAccent : mColBorderSubtle,
      Selected ? 195U : 165U,
      256
      );
    Kw = MeasureModernText (&mModernFontCaption, KeyStr);
    DrawModernText (
      Tile,
      Tw,
      Th,
      TextX + ((INT32)KeySz - (INT32)Kw) / 2,
      OpticalCenterTextY (&mModernFontCaption, KeyStr, Ky, (INT32)KeySz),
      &mModernFontCaption,
      KeyStr,
      Selected ? mColAccentHi : mColTextSoft,
      255U,
      KeySz
      );
    TextX += (INT32)(KeySz + ModernScale (22U));
  }

  Tag  = (Index == Config->DefaultIndex) ? L"DEFAULT" : SelectListTag (Entry);
  TagW = MeasureModernText (&mModernFontCaption, Tag);
  DrawModernText (
    Tile,
    Tw,
    Th,
    Cx + Cw - (INT32)ModernScale (32U) - (INT32)TagW,
    OpticalCenterTextY (&mModernFontCaption, Tag, Cy, Ch),
    &mModernFontCaption,
    Tag,
    Selected ? mColAccentHi : mColTextDim,
    255U,
    TagW + 4U
    );

  DrawModernText (
    Tile,
    Tw,
    Th,
    TextX,
    OpticalCenterTextY (&mModernFontTitle, Entry->Title, Cy, Ch),
    &mModernFontTitle,
    Entry->Title,
    Selected ? mColTextWhite : mColTextSoft,
    255U,
    (UINT32)MAX (0, (Cx + Cw - (INT32)ModernScale (56U) - (INT32)TagW) - TextX)
    );

  CommitTile (Ui, Tile, Tx, Ty, Tw, Th);
}

// ---------------------------------------------------------------------------
// Public entry points wired from Ui.c
// ---------------------------------------------------------------------------

VOID
UniXNUUiModernInit (
  IN  UNIXNU_CONFIG  *Config,
  OUT UNIXNU_UI      *Ui
  )
{
  UINT32  Sx;
  UINT32  Sy;

  if (mModern.BgBuf != NULL) {
    FreePool (mModern.BgBuf);
  }

  if (mModern.BarTileBuf != NULL) {
    FreePool (mModern.BarTileBuf);
  }

  ZeroMem (&mModern, sizeof (mModern));
  mModern.ActiveCountdownSec  = -1;
  mModern.ProgressRemainingMs = -1;
  mModern.LastCardFill256     = -1;

  Sx = (UINT32)(((UINT64)Ui->Width  * 1000ULL) / 3048ULL);
  Sy = (UINT32)(((UINT64)Ui->Height * 1000ULL) / 2032ULL);
  if (Ui->Portrait) {
    mModern.Scale1000 = MAX (400U, MIN (1400U, (UINT32)(((UINT64)Ui->Width * 1000ULL) / 1440ULL)));
  } else {
    mModern.Scale1000 = MAX (320U, MIN (1600U, MIN (Sx, Sy)));
  }

  Ui->Scale = MAX (1U, mModern.Scale1000 / 400U);

  mModern.BgBuf = AllocatePool ((UINTN)Ui->Width * Ui->Height * sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL));
  if (mModern.BgBuf != NULL) {
    mModern.BgW = Ui->Width;
    mModern.BgH = Ui->Height;
    if (LoadEspWallpaper (Config, mModern.BgBuf, Ui->Width, Ui->Height)) {
      mModern.HasWallpaper = TRUE;
      UniXNULog ("ui-modern: loaded ESP wallpaper %s (%ux%u)", MODERN_WALLPAPER_PATH, Ui->Width, Ui->Height);
    } else {
      mModern.HasWallpaper = FALSE;
      BuildDefaultBackground (mModern.BgBuf, Ui->Width, Ui->Height);
    }
  }
}

VOID
UniXNUUiModernDrawFrame (
  IN UNIXNU_UI      *Ui,
  IN UNIXNU_CONFIG  *Config
  )
{
  UINTN                          Index;
  UINTN                          Count;
  UINTN                          HeroIndices[MODERN_MAX_ENTRIES];
  UINTN                          UtilIndices[MODERN_MAX_ENTRIES];
  UINTN                          HeroCount;
  UINTN                          UtilCount;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Tile;
  CONST CHAR16                   *Brand;
  UINT32                         BrandW;
  UINT32                         BrandH;

  Count = MIN (Config->EntryCount, (UINTN)MODERN_MAX_ENTRIES);
  mModern.EntryCount          = Count;
  mModern.DefaultIndex        = Config->DefaultIndex;
  mModern.CountdownIndex      = Config->DefaultIndex;
  mModern.TotalTimeoutSec     = (Config->Timeout > 0) ? (UINTN)Config->Timeout : Config->FallbackTimeout;
  mModern.ActiveCountdownSec  = -1;
  mModern.ProgressRemainingMs = -1;
  mModern.ProgressTotalMs     = 0;
  mModern.CountdownActive     = FALSE;
  mModern.HasPreciseProgress  = FALSE;
  mModern.LastCardFill256     = -1;
  mModern.LastConfig          = Config;
  Ui->VisibleRows             = Count;

  //
  // Blit cached atmospheric or wallpaper background in one call.
  //
  if ((mModern.BgBuf != NULL) && (mModern.BgW == Ui->Width) && (mModern.BgH == Ui->Height)) {
    Ui->Gop->Blt (Ui->Gop, mModern.BgBuf, EfiBltBufferToVideo, 0, 0, 0, 0, Ui->Width, Ui->Height, 0);
  } else {
    EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Fill;

    Fill = mColBgBot;
    Ui->Gop->Blt (Ui->Gop, &Fill, EfiBltVideoFill, 0, 0, 0, 0, Ui->Width, Ui->Height, 0);
  }

  //
  // Classify entries into primary OS Hero cards vs Utility dock pills.
  //
  HeroCount = 0;
  UtilCount = 0;
  for (Index = 0; Index < Count; Index++) {
    ZeroMem (&mModern.Boxes[Index], sizeof (mModern.Boxes[Index]));
    if (IsHeroEntry (&Config->Entries[Index])) {
      HeroIndices[HeroCount++] = Index;
    } else {
      UtilIndices[UtilCount++] = Index;
    }
  }

  mModern.HeroDockMode = (!Ui->Portrait && (HeroCount >= 1U) && (HeroCount <= 3U) && (UtilCount <= 5U));

  //
  // Compute vertical bands for header, content, notice, and keybind footer.
  //
  BrandH            = ModernFontHeight (&mModernFontBrand);
  mModern.BrandY    = ModernScale (164U);
  mModern.StatusY   = mModern.BrandY + BrandH + ModernScale (16U);
  mModern.StatusH   = ModernFontHeight (&mModernFontBody) + ModernScale (16U);
  mModern.KeybindH  = ModernFontHeight (&mModernFontCaption) + ModernScale (28U);
  mModern.KeybindY  = Ui->Height - ModernScale (130U);
  mModern.NoticeH   = ModernFontHeight (&mModernFontBody) + ModernScale (44U);
  mModern.NoticeY   = mModern.KeybindY - mModern.NoticeH - ModernScale (24U);

  Ui->ContentTop    = mModern.StatusY + mModern.StatusH + ModernScale (24U);
  Ui->ContentBottom = mModern.NoticeY - ModernScale (16U);
  Ui->FooterTop     = mModern.NoticeY;

  //
  // Draw centered Brand Title in Top Header.
  //
  Brand = (Config->Title != NULL && Config->Title[0] != L'\0') ? Config->Title : L"UniXNU";
  {
    UINT32  HdrH;

    HdrH = BrandH + ModernScale (16U);
    Tile = BeginTile (0U, mModern.BrandY, Ui->Width, HdrH);
    if (Tile != NULL) {
      BrandW = MeasureModernText (&mModernFontBrand, Brand);
      DrawModernText (
        Tile,
        Ui->Width,
        HdrH,
        ((INT32)Ui->Width - (INT32)BrandW) / 2,
        0,
        &mModernFontBrand,
        Brand,
        mColTextTitle,
        255U,
        Ui->Width - ModernScale (160U)
        );
      CommitTile (Ui, Tile, 0U, mModern.BrandY, Ui->Width, HdrH);
    }
  }

  //
  // Compute geometry for Hero + Dock or Fallback Vertical Card List.
  //
  if (mModern.HeroDockMode) {
    UINT32  CardW;
    UINT32  CardH;
    UINT32  CardGap;
    UINT32  RowW;
    UINT32  StartX;
    UINT32  HeroY;
    UINT32  DockY;
    UINT32  PillH;
    UINT32  PillGap;
    UINT32  PillWidths[MODERN_MAX_ENTRIES];
    UINT32  DockW;
    UINT32  CurX;

    CardW   = ModernScale ((HeroCount == 3U) ? 620U : ((HeroCount == 1U) ? 740U : 680U));
    CardH   = ModernScale (640U);
    CardGap = ModernScale ((HeroCount == 3U) ? 64U : 92U);
    RowW    = (UINT32)HeroCount * CardW + (UINT32)(HeroCount - 1U) * CardGap;
    StartX  = (Ui->Width > RowW) ? ((Ui->Width - RowW) / 2U) : 0U;

    PillH   = ModernScale (88U);
    PillGap = ModernScale (34U);

    //
    // Vertically center the (Hero + gap + Dock) composition between header and notice band.
    //
    {
      UINT32  DockGap;
      UINT32  GroupH;
      UINT32  AvailTop;
      UINT32  AvailBot;

      DockGap  = ModernScale (92U);
      GroupH   = CardH + ((UtilCount > 0U) ? (DockGap + PillH) : 0U);
      AvailTop = mModern.StatusY + mModern.StatusH + ModernScale (24U);
      AvailBot = mModern.NoticeY - ModernScale (20U);
      if (AvailBot > AvailTop + GroupH) {
        HeroY = AvailTop + (AvailBot - AvailTop - GroupH) / 2U;
      } else {
        HeroY = AvailTop;
      }

      DockY = HeroY + CardH + DockGap;
    }

    for (Index = 0; Index < HeroCount; Index++) {
      UINTN  EIdx;

      EIdx = HeroIndices[Index];
      mModern.Boxes[EIdx].X      = StartX + (UINT32)Index * (CardW + CardGap);
      mModern.Boxes[EIdx].Y      = HeroY;
      mModern.Boxes[EIdx].W      = CardW;
      mModern.Boxes[EIdx].H      = CardH;
      mModern.Boxes[EIdx].IsHero = TRUE;
    }

    DockW = 0U;
    for (Index = 0; Index < UtilCount; Index++) {
      UINTN   EIdx;
      UINT32  Lw;
      UINT32  Pw;

      EIdx = UtilIndices[Index];
      Lw   = MeasureModernText (&mModernFontTitle, Config->Entries[EIdx].Title);
      Pw   = MAX (ModernScale (260U), Lw + ModernScale (152U));
      PillWidths[Index] = Pw;
      DockW            += Pw;
    }

    if (UtilCount > 1U) {
      DockW += (UINT32)(UtilCount - 1U) * PillGap;
    }

    CurX = (Ui->Width > DockW) ? ((Ui->Width - DockW) / 2U) : 0U;
    for (Index = 0; Index < UtilCount; Index++) {
      UINTN  EIdx;

      EIdx = UtilIndices[Index];
      mModern.Boxes[EIdx].X      = CurX;
      mModern.Boxes[EIdx].Y      = DockY;
      mModern.Boxes[EIdx].W      = PillWidths[Index];
      mModern.Boxes[EIdx].H      = PillH;
      mModern.Boxes[EIdx].IsHero = FALSE;
      CurX                      += PillWidths[Index] + PillGap;
    }
  } else {
    UINT32  ListW;
    UINT32  CardH;
    UINT32  Gap;
    UINT32  TotalH;
    UINT32  StartY;
    UINT32  AvailTop;
    UINT32  AvailBot;

    ListW    = Ui->Portrait ? (Ui->Width * 84U / 100U) : MIN (ModernScale (1120U), Ui->Width * 76U / 100U);
    CardH    = ModernScale (96U);
    Gap      = ModernScale (22U);
    AvailTop = mModern.StatusY + mModern.StatusH + ModernScale (24U);
    AvailBot = mModern.NoticeY - ModernScale (24U);
    if ((Count > 0U) && (AvailBot > AvailTop)) {
      UINT32  MaxPer;

      MaxPer = (AvailBot - AvailTop + Gap) / (UINT32)Count;
      if (MaxPer < CardH + Gap) {
        CardH = MAX (ModernScale (56U), (MaxPer > Gap) ? (MaxPer - Gap) : ModernScale (56U));
      }
    }

    TotalH = (Count > 0U) ? ((UINT32)Count * CardH + (UINT32)(Count - 1U) * Gap) : 0U;
    StartY = (AvailBot > AvailTop + TotalH) ? (AvailTop + (AvailBot - AvailTop - TotalH) / 2U) : AvailTop;

    for (Index = 0; Index < Count; Index++) {
      mModern.Boxes[Index].X      = (Ui->Width - ListW) / 2U;
      mModern.Boxes[Index].Y      = StartY + (UINT32)Index * (CardH + Gap);
      mModern.Boxes[Index].W      = ListW;
      mModern.Boxes[Index].H      = CardH;
      mModern.Boxes[Index].IsHero = FALSE;
    }
  }

  //
  // Render config error / notice subtly if present.
  //
  if (Config->Error[0] != '\0') {
    CHAR16  ErrBuf[192];

    UnicodeSPrint (ErrBuf, sizeof (ErrBuf), L"Config error: %a", Config->Error);
    UniXNUUiModernDrawStatus (Ui, 2, ErrBuf);
  } else if (Config->Notice[0] != '\0') {
    CHAR16  NoteBuf[128];

    UnicodeSPrint (NoteBuf, sizeof (NoteBuf), L"%a", Config->Notice);
    UniXNUUiModernDrawStatus (Ui, 2, NoteBuf);
  }
}

VOID
UniXNUUiModernDrawEntry (
  IN UNIXNU_UI      *Ui,
  IN UNIXNU_CONFIG  *Config,
  IN UINTN          Index,
  IN BOOLEAN        Selected
  )
{
  if ((Index >= mModern.EntryCount) || (Index >= MODERN_MAX_ENTRIES)) {
    return;
  }

  mModern.Boxes[Index].Selected = Selected;
  mModern.LastConfig            = Config;

  if (mModern.HeroDockMode) {
    if (mModern.Boxes[Index].IsHero) {
      RenderHeroCard (Ui, Config, Index, Selected);
    } else {
      RenderDockPill (Ui, Config, Index, Selected);
    }
  } else {
    RenderListCard (Ui, Config, Index, Selected);
  }
}

VOID
UniXNUUiModernUpdateProgress (
  IN UNIXNU_UI            *Ui,
  IN CONST UNIXNU_CONFIG  *Config,
  IN UINTN                TargetIndex,
  IN INTN                 RemainingMs,
  IN INTN                 TotalMs
  )
{
  BOOLEAN  WasActive;
  UINTN    PrevIndex;

  if ((Ui == NULL) || (Ui->Gop == NULL)) {
    return;
  }

  if (Config != NULL) {
    mModern.LastConfig = Config;
  }

  WasActive = mModern.CountdownActive;
  PrevIndex = mModern.CountdownIndex;

  //
  // Pause / hide countdown progress bar (user pressed Esc, moved to utility, or no timeout).
  //
  if ((RemainingMs < 0) || (TotalMs <= 0)) {
    mModern.CountdownActive     = FALSE;
    mModern.HasPreciseProgress  = FALSE;
    mModern.ProgressRemainingMs = -1;
    mModern.ProgressTotalMs     = 0;
    mModern.ActiveCountdownSec  = -1;
    mModern.LastCardFill256     = -1;

    if (WasActive &&
        mModern.HeroDockMode &&
        (PrevIndex < mModern.EntryCount) &&
        (PrevIndex < MODERN_MAX_ENTRIES) &&
        mModern.Boxes[PrevIndex].IsHero)
    {
      BlitCardIndicator (
        Ui,
        PrevIndex,
        mModern.Boxes[PrevIndex].Selected ? ModernCardIndPaused : ModernCardIndNone,
        0
        );
    }

    return;
  }

  if (RemainingMs > TotalMs) {
    RemainingMs = TotalMs;
  }

  if (TargetIndex >= mModern.EntryCount) {
    TargetIndex = mModern.DefaultIndex;
  }

  //
  // If countdown moved away from another hero card, cleanly clear the previous card's indicator.
  //
  if (WasActive &&
      (PrevIndex != TargetIndex) &&
      mModern.HeroDockMode &&
      (PrevIndex < mModern.EntryCount) &&
      (PrevIndex < MODERN_MAX_ENTRIES) &&
      mModern.Boxes[PrevIndex].IsHero)
  {
    BlitCardIndicator (
      Ui,
      PrevIndex,
      mModern.Boxes[PrevIndex].Selected ? ModernCardIndPaused : ModernCardIndNone,
      0
      );
  }

  mModern.CountdownActive     = TRUE;
  mModern.HasPreciseProgress  = TRUE;
  mModern.CountdownIndex      = TargetIndex;
  mModern.ProgressRemainingMs = RemainingMs;
  mModern.ProgressTotalMs     = TotalMs;
  mModern.ActiveCountdownSec  = (RemainingMs + 999) / 1000;

  if (mModern.HeroDockMode &&
      (TargetIndex < mModern.EntryCount) &&
      (TargetIndex < MODERN_MAX_ENTRIES) &&
      mModern.Boxes[TargetIndex].IsHero)
  {
    INT32  CardBarW;
    INT32  CardFill256;

    CardBarW    = (INT32)mModern.Boxes[TargetIndex].W - (INT32)ModernScale (64U) * 2;
    CardFill256 = ComputeProgressFill256 (CardBarW, RemainingMs, TotalMs);
    if (!WasActive || (PrevIndex != TargetIndex) || (CardFill256 != mModern.LastCardFill256)) {
      BlitCardIndicator (Ui, TargetIndex, ModernCardIndProgress, CardFill256);
      mModern.LastCardFill256 = CardFill256;
    }
  } else {
    mModern.LastCardFill256 = -1;
  }
}

STATIC
BOOLEAN
IsTransitionStatus (
  IN CONST CHAR16  *Text
  )
{
  if (Text == NULL) {
    return FALSE;
  }

  return ((Text[0] == L'L') && (Text[1] == L'o') && (Text[2] == L'a') &&
          (Text[3] == L'd') && (Text[4] == L'i') && (Text[5] == L'n') &&
          (Text[6] == L'g') && (Text[7] == L' ')) ||
         ((Text[0] == L'S') && (Text[1] == L't') && (Text[2] == L'a') &&
          (Text[3] == L'r') && (Text[4] == L't') && (Text[5] == L'i') &&
          (Text[6] == L'n') && (Text[7] == L'g') && (Text[8] == L' '));
}

VOID
UniXNUUiModernDrawStatus (
  IN UNIXNU_UI      *Ui,
  IN UINTN          Line,
  IN CONST CHAR16   *Text
  )
{
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Tile;
  UINT32                         Tw;

  if ((Ui == NULL) || (Ui->Gop == NULL)) {
    return;
  }

  if (Text == NULL) {
    Text = L"";
  }

  if (Line == 0U) {
    UINTN    RemainSec;
    BOOLEAN  IsCountdownText;
    BOOLEAN  WasActive;
    INTN     PrevSec;
    UINT32   BandH;

    WasActive       = mModern.CountdownActive;
    PrevSec         = mModern.ActiveCountdownSec;
    IsCountdownText = ParseCountdownSeconds (Text, &RemainSec);
    BandH           = mModern.StatusH;

    //
    // When millisecond-precise progress is actively driven by UpdateProgress,
    // redraw ONLY the status text strip so integer-second flips never touch the
    // card progress bar.
    //
    if (IsCountdownText && mModern.HasPreciseProgress && mModern.CountdownActive) {
      mModern.ActiveCountdownSec = (INTN)RemainSec;
      Tile                       = BeginTile (0U, mModern.StatusY, Ui->Width, BandH);
      if (Tile != NULL) {
        if (Text[0] != L'\0') {
          Tw = MeasureModernText (&mModernFontBody, Text);
          DrawModernText (
            Tile,
            Ui->Width,
            BandH,
            ((INT32)Ui->Width - (INT32)MIN (Tw, Ui->Width - ModernScale (160U))) / 2,
            0,
            &mModernFontBody,
            Text,
            mColTextSoft,
            255U,
            Ui->Width - ModernScale (160U)
            );
        }

        CommitTile (Ui, Tile, 0U, mModern.StatusY, Ui->Width, BandH);
      }

      return;
    }

    if (IsCountdownText) {
      mModern.CountdownActive     = TRUE;
      mModern.HasPreciseProgress  = FALSE;
      mModern.ActiveCountdownSec  = (INTN)RemainSec;
      if (RemainSec > mModern.TotalTimeoutSec) {
        mModern.TotalTimeoutSec = RemainSec;
      }

      mModern.ProgressRemainingMs = (INTN)RemainSec * 1000;
      mModern.ProgressTotalMs     = (INTN)((mModern.TotalTimeoutSec > 0U) ? mModern.TotalTimeoutSec : 1U) * 1000;
    } else {
      mModern.CountdownActive     = FALSE;
      mModern.HasPreciseProgress  = FALSE;
      mModern.ActiveCountdownSec  = -1;
      mModern.ProgressRemainingMs = -1;
      mModern.ProgressTotalMs     = 0;
      mModern.LastCardFill256     = -1;
    }

    Tile = BeginTile (0U, mModern.StatusY, Ui->Width, BandH);
    if (Tile != NULL) {
      if (Text[0] != L'\0') {
        Tw = MeasureModernText (&mModernFontBody, Text);
        DrawModernText (
          Tile,
          Ui->Width,
          BandH,
          ((INT32)Ui->Width - (INT32)MIN (Tw, Ui->Width - ModernScale (160U))) / 2,
          0,
          &mModernFontBody,
          Text,
          (mModern.CountdownActive || IsTransitionStatus (Text)) ? mColTextSoft : mColTextMuted,
          255U,
          Ui->Width - ModernScale (160U)
          );
      }

      CommitTile (Ui, Tile, 0U, mModern.StatusY, Ui->Width, BandH);
    }

    //
    // Fallback sync for the single card bottom indicator when UpdateProgress
    // was not driving millisecond updates directly.
    //
    if (mModern.HeroDockMode &&
        (mModern.CountdownIndex < mModern.EntryCount) &&
        (mModern.CountdownIndex < MODERN_MAX_ENTRIES) &&
        mModern.Boxes[mModern.CountdownIndex].IsHero &&
        ((WasActive != mModern.CountdownActive) || (PrevSec != mModern.ActiveCountdownSec)))
    {
      if (mModern.CountdownActive && (mModern.ActiveCountdownSec >= 0)) {
        INT32  CardBarW;
        INT32  CardFill256;

        CardBarW    = (INT32)mModern.Boxes[mModern.CountdownIndex].W - (INT32)ModernScale (64U) * 2;
        CardFill256 = ComputeProgressFill256 (CardBarW, mModern.ProgressRemainingMs, mModern.ProgressTotalMs);
        BlitCardIndicator (Ui, mModern.CountdownIndex, ModernCardIndProgress, CardFill256);
        mModern.LastCardFill256 = CardFill256;
      } else {
        BlitCardIndicator (
          Ui,
          mModern.CountdownIndex,
          mModern.Boxes[mModern.CountdownIndex].Selected ? ModernCardIndPaused : ModernCardIndNone,
          0
          );
      }
    }

    return;
  }

  if (Line == 1U) {
    CHAR16        Formatted[160];
    CONST CHAR16  *Display;

    //
    // Confirmation choice pill (`<  Cancel  >` / `<  ...  >`) renders in the Notice band.
    //
    if (Text[0] == L'<') {
      Tile = BeginTile (0U, mModern.NoticeY, Ui->Width, mModern.NoticeH);
      if (Tile != NULL) {
        UINT32  PillW;
        UINT32  PillH;
        UINT32  TextH;
        INT32   PillX;
        INT32   PillY;

        Tw    = MeasureModernText (&mModernFontTitle, Text);
        TextH = ModernFontHeight (&mModernFontTitle);
        PillW = MIN (Ui->Width - ModernScale (120U), Tw + ModernScale (84U));
        PillH = ModernScale (64U);
        PillX = ((INT32)Ui->Width - (INT32)PillW) / 2;
        PillY = ((INT32)mModern.NoticeH - (INT32)PillH) / 2;

        DrawSdfPill (
          Tile,
          Ui->Width,
          mModern.NoticeH,
          PillX,
          PillY,
          (INT32)PillW,
          (INT32)PillH,
          (INT32)(PillH / 2U),
          mColCardOn,
          235U,
          mColAccent,
          235U,
          384
          );
        DrawModernText (
          Tile,
          Ui->Width,
          mModern.NoticeH,
          PillX + ((INT32)PillW - (INT32)MIN (Tw, PillW - ModernScale (32U))) / 2,
          PillY + ((INT32)PillH - (INT32)TextH) / 2,
          &mModernFontTitle,
          Text,
          mColTextWhite,
          255U,
          PillW - ModernScale (32U)
          );
        CommitTile (Ui, Tile, 0U, mModern.NoticeY, Ui->Width, mModern.NoticeH);
      }

      return;
    }

    if (Text[0] == L'\0') {
      Tile = BeginTile (0U, mModern.NoticeY, Ui->Width, mModern.NoticeH);
      if (Tile != NULL) {
        CommitTile (Ui, Tile, 0U, mModern.NoticeY, Ui->Width, mModern.NoticeH);
      }

      return;
    }

    //
    // Replace generic default menu keybind text with refined tablet keybind bar.
    //
    if ((Text[0] == L'U') && (Text[1] == L'p') && (Text[2] == L'/')) {
      UINTN  MaxKey;

      MaxKey = MIN (mModern.EntryCount, (UINTN)9U);
      if (MaxKey < 2U) {
        MaxKey = 9U;
      }

      UnicodeSPrint (
        Formatted,
        sizeof (Formatted),
        L"Touch / Vol +/- / Arrows: Select   \x00B7   Tap again / Enter: Boot   \x00B7   1-%u: Quick Boot   \x00B7   Esc: Pause",
        (UINT32)MaxKey
        );
      Display = Formatted;
    } else {
      Display = Text;
    }

    Tile = BeginTile (0U, mModern.KeybindY, Ui->Width, mModern.KeybindH);
    if (Tile != NULL) {
      if (Display[0] != L'\0') {
        UINT32  Kh;

        Tw = MeasureModernText (&mModernFontCaption, Display);
        Kh = ModernFontHeight (&mModernFontCaption);
        DrawModernText (
          Tile,
          Ui->Width,
          mModern.KeybindH,
          ((INT32)Ui->Width - (INT32)MIN (Tw, Ui->Width - ModernScale (120U))) / 2,
          ((INT32)mModern.KeybindH - (INT32)Kh) / 2,
          &mModernFontCaption,
          Display,
          mColTextDim,
          255U,
          Ui->Width - ModernScale (120U)
          );
      }

      CommitTile (Ui, Tile, 0U, mModern.KeybindY, Ui->Width, mModern.KeybindH);
    }

    return;
  }

  if (Line == 2U) {
    //
    // Confirmation help hints ("Volume keys: ..." / "Power key = ...") sit in the bottom keybind bar.
    //
    if (((Text[0] == L'V') && (Text[1] == L'o') && (Text[2] == L'l')) ||
        ((Text[0] == L'P') && (Text[1] == L'o') && (Text[2] == L'w')))
    {
      Tile = BeginTile (0U, mModern.KeybindY, Ui->Width, mModern.KeybindH);
      if (Tile != NULL) {
        UINT32  Kh;

        Tw = MeasureModernText (&mModernFontCaption, Text);
        Kh = ModernFontHeight (&mModernFontCaption);
        DrawModernText (
          Tile,
          Ui->Width,
          mModern.KeybindH,
          ((INT32)Ui->Width - (INT32)MIN (Tw, Ui->Width - ModernScale (120U))) / 2,
          ((INT32)mModern.KeybindH - (INT32)Kh) / 2,
          &mModernFontCaption,
          Text,
          mColTextSoft,
          255U,
          Ui->Width - ModernScale (120U)
          );
        CommitTile (Ui, Tile, 0U, mModern.KeybindY, Ui->Width, mModern.KeybindH);
      }

      return;
    }

    Tile = BeginTile (0U, mModern.NoticeY, Ui->Width, mModern.NoticeH);
    if (Tile != NULL) {
      if (Text[0] != L'\0') {
        UINT32                         Nh;
        EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Col;

        Col = ((Text[0] == L'C') && (Text[1] == L'o') && (Text[2] == L'n')) ? mColError : mColNotice;
        Tw  = MeasureModernText (&mModernFontBody, Text);
        Nh  = ModernFontHeight (&mModernFontBody);
        DrawModernText (
          Tile,
          Ui->Width,
          mModern.NoticeH,
          ((INT32)Ui->Width - (INT32)MIN (Tw, Ui->Width - ModernScale (160U))) / 2,
          ((INT32)mModern.NoticeH - (INT32)Nh) / 2,
          &mModernFontBody,
          Text,
          Col,
          255U,
          Ui->Width - ModernScale (160U)
          );
      }

      CommitTile (Ui, Tile, 0U, mModern.NoticeY, Ui->Width, mModern.NoticeH);
    }
  }
}

INTN
UniXNUUiModernHitTest (
  IN UNIXNU_UI            *Ui,
  IN CONST UNIXNU_CONFIG  *Config,
  IN UINTN                X,
  IN UINTN                Y
  )
{
  UINTN  Count;
  UINTN  Index;

  if ((Ui == NULL) || (Ui->Mode != UniXNUUiGraphics) || (Config == NULL)) {
    return -1;
  }

  Count = MIN (mModern.EntryCount, Config->EntryCount);
  if (Count > MODERN_MAX_ENTRIES) {
    Count = MODERN_MAX_ENTRIES;
  }

  for (Index = 0; Index < Count; Index++) {
    CONST MODERN_ENTRY_BOX  *Box = &mModern.Boxes[Index];

    if ((Box->W == 0U) || (Box->H == 0U)) {
      continue;
    }

    if ((X >= (UINTN)Box->X) && (X < (UINTN)Box->X + (UINTN)Box->W) &&
        (Y >= (UINTN)Box->Y) && (Y < (UINTN)Box->Y + (UINTN)Box->H))
    {
      return (INTN)Index;
    }
  }

  return -1;
}

VOID
UniXNUUiModernDrawBootSplash (
  IN UNIXNU_UI           *Ui,
  IN CONST UNIXNU_ENTRY  *Entry
  )
{
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Black;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Tile;
  UINT32                         DrawSize;
  UINT32                         DestX;
  UINT32                         DestY;
  UINT32                         Row;
  UINT32                         Col;

  if ((Ui == NULL) || (Ui->Mode != UniXNUUiGraphics) || (Ui->Gop == NULL) ||
      (Entry == NULL) || (Entry->Type != UniXNUEntryXnu))
  {
    return;
  }

#ifndef UNIXNU_HOST_PREVIEW
  if (gST->ConOut != NULL) {
    gST->ConOut->EnableCursor (gST->ConOut, FALSE);
  }
#endif

  //
  // Reset transient countdown/progress state so returning to UniXNUUiModernDrawFrame
  // on any boot error starts cleanly without stale bar state.
  //
  mModern.CountdownActive     = FALSE;
  mModern.HasPreciseProgress  = FALSE;
  mModern.ActiveCountdownSec  = -1;
  mModern.ProgressRemainingMs = -1;
  mModern.ProgressTotalMs     = 0;
  mModern.LastCardFill256     = -1;

  //
  // Fill entire framebuffer with pure black (#000000) to match native macOS boot handoff.
  //
  Black = mColBlack;
  Ui->Gop->Blt (Ui->Gop, &Black, EfiBltVideoFill, 0, 0, 0, 0, Ui->Width, Ui->Height, 0);

  //
  // Render 1:1 256x256 Retina pure-white Apple logo at 3048x2032 (~225px tall),
  // or integer-scaled proportionately on other display resolutions.
  //
  if ((mModern.Scale1000 == 0U) || (mModern.Scale1000 == 1000U)) {
    DrawSize = MODERN_BOOT_APPLE_SIZE;
  } else {
    DrawSize = ModernScale (MODERN_BOOT_APPLE_SIZE);
  }

  if (DrawSize > Ui->Width) {
    DrawSize = Ui->Width;
  }

  if (DrawSize > Ui->Height) {
    DrawSize = Ui->Height;
  }

  if (DrawSize == 0U) {
    return;
  }

  Tile = AllocatePool ((UINTN)DrawSize * DrawSize * sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL));
  if (Tile == NULL) {
    return;
  }

  for (Row = 0; Row < DrawSize; Row++) {
    UINT32  SyFp;
    UINT32  Iy0;
    UINT32  Iy1;
    UINT32  Fy;
    UINT32  InvFy;

    if (DrawSize == MODERN_BOOT_APPLE_SIZE) {
      Iy0   = Row;
      Iy1   = Row;
      Fy    = 0U;
      InvFy = 256U;
    } else {
      SyFp  = (DrawSize > 1U) ? (UINT32)(((UINT64)Row * ((UINT64)(MODERN_BOOT_APPLE_SIZE - 1U) << 8)) / (DrawSize - 1U)) : 0U;
      Iy0   = SyFp >> 8;
      Iy1   = (Iy0 + 1U < MODERN_BOOT_APPLE_SIZE) ? (Iy0 + 1U) : Iy0;
      Fy    = SyFp & 0xFFU;
      InvFy = 256U - Fy;
    }

    for (Col = 0; Col < DrawSize; Col++) {
      UINT8  Alpha;

      if (DrawSize == MODERN_BOOT_APPLE_SIZE) {
        Alpha = mModernBootAppleLogo[(UINTN)Iy0 * MODERN_BOOT_APPLE_SIZE + Col];
      } else {
        UINT32  SxFp;
        UINT32  Ix0;
        UINT32  Ix1;
        UINT32  Fx;
        UINT32  InvFx;
        UINT32  A;

        SxFp  = (DrawSize > 1U) ? (UINT32)(((UINT64)Col * ((UINT64)(MODERN_BOOT_APPLE_SIZE - 1U) << 8)) / (DrawSize - 1U)) : 0U;
        Ix0   = SxFp >> 8;
        Ix1   = (Ix0 + 1U < MODERN_BOOT_APPLE_SIZE) ? (Ix0 + 1U) : Ix0;
        Fx    = SxFp & 0xFFU;
        InvFx = 256U - Fx;

        A = ((((UINT32)mModernBootAppleLogo[(UINTN)Iy0 * MODERN_BOOT_APPLE_SIZE + Ix0] * InvFx +
               (UINT32)mModernBootAppleLogo[(UINTN)Iy0 * MODERN_BOOT_APPLE_SIZE + Ix1] * Fx) * InvFy +
              ((UINT32)mModernBootAppleLogo[(UINTN)Iy1 * MODERN_BOOT_APPLE_SIZE + Ix0] * InvFx +
               (UINT32)mModernBootAppleLogo[(UINTN)Iy1 * MODERN_BOOT_APPLE_SIZE + Ix1] * Fx) * Fy + 32768U) >> 16);
        Alpha = (UINT8)((A > 255U) ? 255U : A);
      }

      //
      // Pure white (#FFFFFF) over pure black (#000000) evaluates directly to (Alpha, Alpha, Alpha).
      //
      Tile[(UINTN)Row * DrawSize + Col].Blue     = Alpha;
      Tile[(UINTN)Row * DrawSize + Col].Green    = Alpha;
      Tile[(UINTN)Row * DrawSize + Col].Red      = Alpha;
      Tile[(UINTN)Row * DrawSize + Col].Reserved = 0;
    }
  }

  DestX = (Ui->Width  - DrawSize) / 2U;
  DestY = (Ui->Height - DrawSize) / 2U;
  Ui->Gop->Blt (Ui->Gop, Tile, EfiBltBufferToVideo, 0, 0, DestX, DestY, DrawSize, DrawSize, 0);
  FreePool (Tile);
}
