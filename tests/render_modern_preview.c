/** @file
  Host pixel-accurate preview harness for UniXNU theme = "modern".

  Compiles and executes the EXACT assets/modern-ui/UiModern.c code against an
  in-memory 3048x2032 GOP framebuffer, writing raw 24-bit PPM frames that are
  converted losslessly to PNG.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#define UNIXNU_HOST_PREVIEW
#include "../assets/modern-ui/UiModern.c"
#include "../assets/modern-ui/UiTouchState.h"

#define FB_W  3048U
#define FB_H  2032U

static EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *gFb = NULL;
static const char                     *gWallpaperPath = NULL;
static UINTN                          gBltCallCount = 0;
static UINTN                          gBltMaxPixels = 0;
static UINTN                          gBltTotalPixels = 0;

BOOLEAN
HostLoadWallpaper (
  OUT UINT8  **BufOut,
  OUT UINTN  *SizeOut
  )
{
  FILE   *Fp;
  long   Len;
  UINT8  *Buf;

  *BufOut  = NULL;
  *SizeOut = 0;
  if (gWallpaperPath == NULL) {
    return FALSE;
  }

  Fp = fopen (gWallpaperPath, "rb");
  if (Fp == NULL) {
    fprintf (stderr, "WARN: could not open wallpaper %s\n", gWallpaperPath);
    return FALSE;
  }

  fseek (Fp, 0, SEEK_END);
  Len = ftell (Fp);
  fseek (Fp, 0, SEEK_SET);
  if (Len <= 0) {
    fclose (Fp);
    return FALSE;
  }

  Buf = (UINT8 *)malloc ((size_t)Len);
  if (Buf == NULL) {
    fclose (Fp);
    return FALSE;
  }

  if (fread (Buf, 1, (size_t)Len, Fp) != (size_t)Len) {
    free (Buf);
    fclose (Fp);
    return FALSE;
  }

  fclose (Fp);
  *BufOut  = Buf;
  *SizeOut = (UINTN)Len;
  return TRUE;
}

static EFI_STATUS
MockGopBlt (
  IN EFI_GRAPHICS_OUTPUT_PROTOCOL       *This,
  IN OUT EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *BltBuffer,
  IN EFI_GRAPHICS_OUTPUT_BLT_OPERATION  BltOperation,
  IN UINTN                              SourceX,
  IN UINTN                              SourceY,
  IN UINTN                              DestinationX,
  IN UINTN                              DestinationY,
  IN UINTN                              Width,
  IN UINTN                              Height,
  IN UINTN                              Delta
  )
{
  UINTN  Row;
  UINTN  Col;
  UINTN  SrcStride;

  (VOID)This;
  SrcStride = (Delta != 0) ? (Delta / sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL)) : Width;
  gBltCallCount++;
  if (Width * Height > gBltMaxPixels) {
    gBltMaxPixels = Width * Height;
  }
  gBltTotalPixels += Width * Height;

  if (BltOperation == EfiBltVideoFill) {
    for (Row = 0; Row < Height; Row++) {
      UINTN  Dy = DestinationY + Row;
      if (Dy >= FB_H) {
        break;
      }
      for (Col = 0; Col < Width; Col++) {
        UINTN  Dx = DestinationX + Col;
        if (Dx >= FB_W) {
          break;
        }
        gFb[Dy * FB_W + Dx] = *BltBuffer;
      }
    }
  } else if (BltOperation == EfiBltBufferToVideo) {
    for (Row = 0; Row < Height; Row++) {
      UINTN  Dy = DestinationY + Row;
      if (Dy >= FB_H) {
        break;
      }
      for (Col = 0; Col < Width; Col++) {
        UINTN  Dx = DestinationX + Col;
        if (Dx >= FB_W) {
          break;
        }
        gFb[Dy * FB_W + Dx] = BltBuffer[(SourceY + Row) * SrcStride + (SourceX + Col)];
      }
    }
  }

  return EFI_SUCCESS;
}

static int
WritePpm (
  const char  *Path
  )
{
  FILE   *Fp;
  UINT8  *RowBuf;
  UINT32 Y;
  UINT32 X;

  Fp = fopen (Path, "wb");
  if (Fp == NULL) {
    fprintf (stderr, "ERROR: cannot write %s\n", Path);
    return 1;
  }

  fprintf (Fp, "P6\n%u %u\n255\n", FB_W, FB_H);
  RowBuf = (UINT8 *)malloc (FB_W * 3U);
  for (Y = 0; Y < FB_H; Y++) {
    for (X = 0; X < FB_W; X++) {
      EFI_GRAPHICS_OUTPUT_BLT_PIXEL  P = gFb[(UINTN)Y * FB_W + X];
      RowBuf[X * 3U + 0U] = P.Red;
      RowBuf[X * 3U + 1U] = P.Green;
      RowBuf[X * 3U + 2U] = P.Blue;
    }
    fwrite (RowBuf, 1, FB_W * 3U, Fp);
  }

  free (RowBuf);
  fclose (Fp);
  return 0;
}

static void
SetupStandardConfig (
  OUT EFI_GRAPHICS_OUTPUT_PROTOCOL  *Gop,
  OUT UNIXNU_UI                     *Ui,
  OUT UNIXNU_CONFIG                 *Config,
  OUT UNIXNU_ENTRY                  Entries[5]
  )
{
  static CHAR16  TitleBrand[]    = L"Xiaomi Pad 6S Pro";
  static CHAR16  TitleHyper[]    = L"HyperOS 3";
  static CHAR16  TitleMac[]      = L"macOS 27.3";
  static CHAR16  TitleFastboot[] = L"Fastboot";
  static CHAR16  TitleRestart[]  = L"Restart";
  static CHAR16  TitlePowerOff[] = L"Power off";

  Gop->Blt = MockGopBlt;
  ZeroMem (Ui, sizeof (*Ui));
  Ui->Mode     = UniXNUUiGraphics;
  Ui->Gop      = Gop;
  Ui->Width    = FB_W;
  Ui->Height   = FB_H;
  Ui->Portrait = FALSE;
  Ui->Theme    = UniXNUThemeModern;

  ZeroMem (Entries, sizeof (UNIXNU_ENTRY) * 5U);
  Entries[0].Id     = "android";
  Entries[0].Title  = TitleHyper;
  Entries[0].Type   = UniXNUEntryAction;
  Entries[0].Action = UniXNUActionAndroid;

  Entries[1].Id     = "macos";
  Entries[1].Title  = TitleMac;
  Entries[1].Type   = UniXNUEntryXnu;
  Entries[1].Action = UniXNUActionNone;

  Entries[2].Id     = "fastboot";
  Entries[2].Title  = TitleFastboot;
  Entries[2].Type   = UniXNUEntryAction;
  Entries[2].Action = UniXNUActionFastboot;

  Entries[3].Id     = "reset";
  Entries[3].Title  = TitleRestart;
  Entries[3].Type   = UniXNUEntryAction;
  Entries[3].Action = UniXNUActionReset;

  Entries[4].Id     = "shutdown";
  Entries[4].Title  = TitlePowerOff;
  Entries[4].Type   = UniXNUEntryAction;
  Entries[4].Action = UniXNUActionShutdown;

  ZeroMem (Config, sizeof (*Config));
  Config->Timeout         = 8;
  Config->FallbackTimeout = 8;
  Config->DefaultIndex    = 0;
  Config->Title           = TitleBrand;
  Config->Theme           = UniXNUThemeModern;
  Config->Entries         = Entries;
  Config->EntryCount      = 5;
}

//
// Measure centered horizontal accent fill span [FirstX..LastX], active width,
// and total blue-accent intensity along the centerline of a progress bar.
//
static void
MeasureBarPixels (
  IN  UINT32  BarX,
  IN  UINT32  BarY,
  IN  UINT32  BarW,
  IN  UINT32  BarH,
  OUT UINT32  *ActiveWidthOut,
  OUT UINT32  *FirstXOut,
  OUT UINT32  *LastXOut,
  OUT UINT64  *BlueSumOut
  )
{
  UINT32  MidY;
  UINT32  X;
  UINT32  FirstX;
  UINT32  LastX;
  UINT32  Count;
  UINT64  Sum;

  MidY   = BarY + BarH / 2U;
  FirstX = BarW;
  LastX  = 0U;
  Count  = 0U;
  Sum    = 0ULL;
  for (X = 0U; X < BarW; X++) {
    EFI_GRAPHICS_OUTPUT_BLT_PIXEL  P;
    INT32                          ExcessB;

    P = gFb[(UINTN)MidY * FB_W + (BarX + X)];
    if (P.Blue >= 150U) {
      if (Count == 0U) {
        FirstX = X;
      }

      LastX = X;
      Count++;
    }

    ExcessB = (INT32)P.Blue - 70;
    if (ExcessB > 0) {
      Sum += (UINT64)ExcessB;
    }
  }

  *ActiveWidthOut = (Count > 0U) ? (LastX - FirstX + 1U) : 0U;
  if (FirstXOut != NULL) {
    *FirstXOut = FirstX;
  }

  if (LastXOut != NULL) {
    *LastXOut = LastX;
  }

  *BlueSumOut = Sum;
}

static UINT32
MaxRegionDiffVsBuf (
  IN CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *RefBuf,
  IN UINT32                               Rx,
  IN UINT32                               Ry,
  IN UINT32                               Rw,
  IN UINT32                               Rh
  )
{
  UINT32  MaxDiff;
  UINT32  Y;
  UINT32  X;

  MaxDiff = 0U;
  for (Y = Ry; Y < Ry + Rh; Y++) {
    for (X = Rx; X < Rx + Rw; X++) {
      EFI_GRAPHICS_OUTPUT_BLT_PIXEL  A = gFb[(UINTN)Y * FB_W + X];
      EFI_GRAPHICS_OUTPUT_BLT_PIXEL  B = RefBuf[(UINTN)Y * FB_W + X];
      UINT32                         Dr = (A.Red > B.Red) ? (A.Red - B.Red) : (B.Red - A.Red);
      UINT32                         Dg = (A.Green > B.Green) ? (A.Green - B.Green) : (B.Green - A.Green);
      UINT32                         Db = (A.Blue > B.Blue) ? (A.Blue - B.Blue) : (B.Blue - A.Blue);

      if (Dr > MaxDiff) MaxDiff = Dr;
      if (Dg > MaxDiff) MaxDiff = Dg;
      if (Db > MaxDiff) MaxDiff = Db;
    }
  }

  return MaxDiff;
}

static int
VerifySingleCardCountdownSweep (
  IN UNIXNU_UI      *Ui,
  IN UNIXNU_CONFIG  *Config,
  IN UNIXNU_ENTRY   *Entries,
  IN UINTN          TargetIndex,
  IN const char     *Label
  )
{
  INTN                           RemainingMs;
  INTN                           TotalMs;
  INTN                           LastShownSecond;
  UINT32                         TopCheckX;
  UINT32                         TopCheckY;
  UINT32                         TopCheckW;
  UINT32                         TopCheckH;
  UINT32                         CardBarW;
  UINT32                         CardBarH;
  UINT32                         CardBarX;
  UINT32                         CardBarY;
  UINT32                         PrevCardW;
  UINT64                         PrevCardSum;
  UINT32                         DistinctCardW;
  UINT32                         DistinctCardSub;
  UINT32                         LastCardW;
  UINT64                         LastCardSum;
  UINT32                         SampleCardW[6];
  UINT32                         SampleCardL[6];
  UINT32                         SampleCardR[6];
  UINT32                         BndCardW[3];
  UINTN                          TickMaxBltPixels;
  UINTN                          TickMaxBltCalls;
  UINTN                          BoundaryMaxBltPixels;
  UINT32                         MaxTopBgDiff;
  UINT32                         MaxBackdropDiff;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *SnapMid;

  TopCheckW = ModernScale (420U);
  TopCheckX = (FB_W - TopCheckW) / 2U;
  TopCheckY = mModern.StatusY + ModernFontHeight (&mModernFontBody) + ModernScale (8U);
  TopCheckH = (mModern.Boxes[0].Y > TopCheckY + ModernScale (40U))
              ? (mModern.Boxes[0].Y - ModernScale (40U) - TopCheckY)
              : ModernScale (24U);

  CardBarW = mModern.Boxes[TargetIndex].W - ModernScale (64U) * 2U;
  CardBarH = ModernScale (6U);
  CardBarX = mModern.Boxes[TargetIndex].X + ModernScale (64U);
  CardBarY = mModern.Boxes[TargetIndex].Y + mModern.Boxes[TargetIndex].H - ModernScale (48U);

  TotalMs              = 8000;
  LastShownSecond      = -2;
  PrevCardW            = CardBarW + 1U;
  PrevCardSum          = UINT64_MAX;
  DistinctCardW        = 0U;
  DistinctCardSub      = 0U;
  LastCardW            = UINT32_MAX;
  LastCardSum          = UINT64_MAX;
  TickMaxBltPixels     = 0U;
  TickMaxBltCalls      = 0U;
  BoundaryMaxBltPixels = 0U;
  MaxTopBgDiff         = 0U;
  ZeroMem (SampleCardW, sizeof (SampleCardW));
  ZeroMem (SampleCardL, sizeof (SampleCardL));
  ZeroMem (SampleCardR, sizeof (SampleCardR));
  ZeroMem (BndCardW, sizeof (BndCardW));

  for (RemainingMs = TotalMs; RemainingMs >= 0; RemainingMs -= 20) {
    INTN     Second;
    UINT32   Cw;
    UINT32   Cl;
    UINT32   Cr;
    UINT64   Cs;
    UINT32   TopDiff;
    BOOLEAN  IsSecondFlip;

    Second       = (RemainingMs + 999) / 1000;
    IsSecondFlip = (Second != LastShownSecond);

    gBltCallCount   = 0;
    gBltMaxPixels   = 0;
    gBltTotalPixels = 0;

    UniXNUUiModernUpdateProgress (Ui, Config, TargetIndex, RemainingMs, TotalMs);
    if (IsSecondFlip) {
      CHAR16  Line[128];

      UnicodeSPrint (Line, sizeof (Line), L"Booting %s in %u s", Entries[TargetIndex].Title, (UINT32)Second);
      UniXNUUiModernDrawStatus (Ui, 0, Line);
      LastShownSecond = Second;
    }

    if ((RemainingMs < TotalMs) && !IsSecondFlip) {
      if (gBltMaxPixels > TickMaxBltPixels) {
        TickMaxBltPixels = gBltMaxPixels;
      }

      if (gBltCallCount > TickMaxBltCalls) {
        TickMaxBltCalls = gBltCallCount;
      }
    } else if ((RemainingMs < TotalMs) && IsSecondFlip) {
      if (gBltMaxPixels > BoundaryMaxBltPixels) {
        BoundaryMaxBltPixels = gBltMaxPixels;
      }
    }

    //
    // Assert zero top progress bar pixels below the status text on every single frame!
    //
    TopDiff = MaxRegionDiffVsBuf (mModern.BgBuf, TopCheckX, TopCheckY, TopCheckW, TopCheckH);
    if (TopDiff > MaxTopBgDiff) {
      MaxTopBgDiff = TopDiff;
    }

    if (TopDiff != 0U) {
      fprintf (stderr, "FAIL [%s]: unexpected pixels in removed top bar zone at %lldms (diff=%u)\n", Label, (long long)RemainingMs, TopDiff);
      return 1;
    }

    MeasureBarPixels (CardBarX, CardBarY, CardBarW, CardBarH, &Cw, &Cl, &Cr, &Cs);

    //
    // Verify exact left-right mirror symmetry around the card bar center on every tick!
    //
    if ((Cw > 0U) && (Cl != (CardBarW - 1U - Cr))) {
      fprintf (stderr, "FAIL [%s]: card bar asymmetric at %lldms: L=%u R=%u (barW=%u)\n", Label, (long long)RemainingMs, Cl, Cr, CardBarW);
      return 1;
    }

    if ((Cw > PrevCardW) || (Cs > PrevCardSum)) {
      fprintf (
        stderr,
        "FAIL [%s]: non-monotonic card progress at %lldms: card=%u(sum=%llu) prev=%u(%llu)\n",
        Label,
        (long long)RemainingMs,
        Cw,
        (unsigned long long)Cs,
        PrevCardW,
        (unsigned long long)PrevCardSum
        );
      return 1;
    }

    PrevCardW   = Cw;
    PrevCardSum = Cs;

    if (Cw != LastCardW) {
      DistinctCardW++;
      LastCardW = Cw;
    }

    if (Cs != LastCardSum) {
      DistinctCardSub++;
      LastCardSum = Cs;
    }

    if (RemainingMs == 8000) {
      SampleCardW[0] = Cw; SampleCardL[0] = Cl; SampleCardR[0] = Cr;
    } else if (RemainingMs == 6420) {
      SampleCardW[1] = Cw; SampleCardL[1] = Cl; SampleCardR[1] = Cr;
    } else if (RemainingMs == 4160) {
      SampleCardW[2] = Cw; SampleCardL[2] = Cl; SampleCardR[2] = Cr;
    } else if (RemainingMs == 1260) {
      SampleCardW[3] = Cw; SampleCardL[3] = Cl; SampleCardR[3] = Cr;
    } else if (RemainingMs == 200) {
      SampleCardW[4] = Cw; SampleCardL[4] = Cl; SampleCardR[4] = Cr;
    } else if (RemainingMs == 0) {
      SampleCardW[5] = Cw; SampleCardL[5] = Cl; SampleCardR[5] = Cr;
    }

    if (RemainingMs == 7020) {
      BndCardW[0] = Cw;
    } else if (RemainingMs == 7000) {
      BndCardW[1] = Cw;
    } else if (RemainingMs == 6980) {
      BndCardW[2] = Cw;
    }
  }

  //
  // Test arbitrary non-20ms timestamps (4150ms, 1250ms) and verify bit-for-bit
  // card interior backdrop consistency vs full RenderHeroCard.
  //
  UniXNUUiModernUpdateProgress (Ui, Config, TargetIndex, 4150, 8000);
  MeasureBarPixels (CardBarX, CardBarY, CardBarW, CardBarH, &SampleCardW[2], &SampleCardL[2], &SampleCardR[2], &LastCardSum);

  SnapMid = (EFI_GRAPHICS_OUTPUT_BLT_PIXEL *)malloc ((size_t)FB_W * FB_H * sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL));
  if (SnapMid == NULL) {
    return 1;
  }

  memcpy (SnapMid, gFb, (size_t)FB_W * FB_H * sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL));
  UniXNUUiModernDrawEntry (Ui, Config, TargetIndex, TRUE);
  MaxBackdropDiff = MaxRegionDiffVsBuf (SnapMid, CardBarX - 2U, CardBarY - 2U, CardBarW + 4U, CardBarH + 7U);
  free (SnapMid);

  UniXNUUiModernUpdateProgress (Ui, Config, TargetIndex, 1250, 8000);
  MeasureBarPixels (CardBarX, CardBarY, CardBarW, CardBarH, &SampleCardW[3], &SampleCardL[3], &SampleCardR[3], &LastCardSum);

  printf (
    "[TEST] Single card bottom 50 FPS sweep verified [%s, idx=%u]:\n"
    "       Top bar zone bg diff across 401 frames: %u (0 = completely removed)\n"
    "       Distinct card widths: %u px (%u subpixel)\n"
    "       Samples (8000/6420/4150/1250/200/0 ms):\n"
    "         card w=%u[%u..%u] / %u[%u..%u] / %u[%u..%u] / %u[%u..%u] / %u[%u..%u] / %u (barW=%u)\n"
    "       Boundary 7020->7000->6980 ms: card=%u->%u->%u px\n"
    "       Dirty-rect Blt: per-tick max=%u px (%u calls), on-second-flip max=%u px (full card=%u)\n"
    "       Card bar strip vs full RenderHeroCard max channel diff: %u\n",
    Label,
    (unsigned)TargetIndex,
    MaxTopBgDiff,
    DistinctCardW,
    DistinctCardSub,
    SampleCardW[0], SampleCardL[0], SampleCardR[0],
    SampleCardW[1], SampleCardL[1], SampleCardR[1],
    SampleCardW[2], SampleCardL[2], SampleCardR[2],
    SampleCardW[3], SampleCardL[3], SampleCardR[3],
    SampleCardW[4], SampleCardL[4], SampleCardR[4],
    SampleCardW[5], CardBarW,
    BndCardW[0],
    BndCardW[1],
    BndCardW[2],
    (unsigned)TickMaxBltPixels,
    (unsigned)TickMaxBltCalls,
    (unsigned)BoundaryMaxBltPixels,
    (unsigned)(mModern.Boxes[TargetIndex].W * mModern.Boxes[TargetIndex].H),
    MaxBackdropDiff
    );

  if (DistinctCardW <= 100U) {
    fprintf (stderr, "FAIL [%s]: expected >100 distinct card bar widths, got %u\n", Label, DistinctCardW);
    return 1;
  }

  if (!((SampleCardL[0] < SampleCardL[1]) && (SampleCardL[1] < SampleCardL[2]) &&
        (SampleCardL[2] < SampleCardL[3]) && (SampleCardL[3] < SampleCardL[4]) &&
        (SampleCardR[0] > SampleCardR[1]) && (SampleCardR[1] > SampleCardR[2]) &&
        (SampleCardR[2] > SampleCardR[3]) && (SampleCardR[3] > SampleCardR[4])))
  {
    fprintf (stderr, "FAIL [%s]: card bar did not shrink symmetrically inward toward center\n", Label);
    return 1;
  }

  if (!((SampleCardW[0] > SampleCardW[1]) && (SampleCardW[1] > SampleCardW[2]) &&
        (SampleCardW[2] > SampleCardW[3]) && (SampleCardW[3] > SampleCardW[4]) &&
        (SampleCardW[4] > SampleCardW[5]) && (SampleCardW[5] == 0U)))
  {
    fprintf (stderr, "FAIL [%s]: card bar samples not strictly decreasing\n", Label);
    return 1;
  }

  if ((BndCardW[0] < BndCardW[1]) || (BndCardW[1] < BndCardW[2]) || (BndCardW[0] == BndCardW[2])) {
    fprintf (stderr, "FAIL [%s]: second-boundary discontinuity across 7020->7000->6980 ms\n", Label);
    return 1;
  }

  if ((TickMaxBltPixels > 8192U) || (TickMaxBltCalls > 1U)) {
    fprintf (stderr, "FAIL [%s]: per-tick Blt too large/frequent (%u px, %u calls)\n", Label, (unsigned)TickMaxBltPixels, (unsigned)TickMaxBltCalls);
    return 1;
  }

  if (BoundaryMaxBltPixels >= mModern.Boxes[TargetIndex].W * mModern.Boxes[TargetIndex].H) {
    fprintf (stderr, "FAIL [%s]: second flip redrew full hero card (%u px)\n", Label, (unsigned)BoundaryMaxBltPixels);
    return 1;
  }

  if (MaxBackdropDiff != 0U) {
    fprintf (stderr, "FAIL [%s]: card bar dirty-rect backdrop differs from RenderHeroCard (diff=%u)\n", Label, MaxBackdropDiff);
    return 1;
  }

  return 0;
}

static UINT32
MaxCardBottomDiffVsPureGlass (
  IN UINTN    Index,
  IN BOOLEAN  Selected
  )
{
  CONST MODERN_ENTRY_BOX         *Box;
  INT32                          BarInset;
  INT32                          BarW;
  INT32                          BarH;
  INT32                          BarX;
  INT32                          BarY;
  UINT32                         Sx;
  UINT32                         Sy;
  UINT32                         Sw;
  UINT32                         Sh;
  UINT32                         SurfAlpha;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  SurfTop;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  SurfBot;
  UINT32                         Row;
  UINT32                         Col;
  UINT32                         MaxDiff;

  Box       = &mModern.Boxes[Index];
  BarInset  = (INT32)ModernScale (64U);
  BarH      = (INT32)ModernScale (6U);
  BarW      = (INT32)Box->W - BarInset * 2;
  BarX      = (INT32)Box->X + BarInset;
  BarY      = (INT32)Box->Y + (INT32)Box->H - (INT32)ModernScale (48U);
  Sx        = (UINT32)(BarX - 2);
  Sy        = (UINT32)(BarY - 2);
  Sw        = (UINT32)(BarW + 4);
  Sh        = (UINT32)(BarH + 4 + (INT32)ModernScale (3U));
  SurfAlpha = Selected ? 234U : 210U;
  SurfBot   = Selected ? mColCardOn : mColCardOff;
  SurfTop   = Selected ? mColCardOnTop : MODERN_PX (0x18, 0x20, 0x2E);
  MaxDiff   = 0U;

  for (Row = 0U; Row < Sh; Row++) {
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
    for (Col = 0U; Col < Sw; Col++) {
      EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Bg;
      EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Expect;
      EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Actual;
      UINT32                         Dr;
      UINT32                         Dg;
      UINT32                         Db;

      Bg     = mModern.BgBuf[(UINTN)(Sy + Row) * FB_W + (Sx + Col)];
      Expect = BlendPixel (Bg, RowSurf, SurfAlpha);
      Actual = gFb[(UINTN)(Sy + Row) * FB_W + (Sx + Col)];
      Dr     = (Actual.Red > Expect.Red) ? (Actual.Red - Expect.Red) : (Expect.Red - Actual.Red);
      Dg     = (Actual.Green > Expect.Green) ? (Actual.Green - Expect.Green) : (Expect.Green - Actual.Green);
      Db     = (Actual.Blue > Expect.Blue) ? (Actual.Blue - Expect.Blue) : (Expect.Blue - Actual.Blue);
      if (Dr > MaxDiff) MaxDiff = Dr;
      if (Dg > MaxDiff) MaxDiff = Dg;
      if (Db > MaxDiff) MaxDiff = Db;
    }
  }

  return MaxDiff;
}

static int
RunSmoothProgressUnitTest (
  void
  )
{
  EFI_GRAPHICS_OUTPUT_PROTOCOL   Gop;
  UNIXNU_UI                      Ui;
  UNIXNU_CONFIG                  Config;
  UNIXNU_ENTRY                   Entries[5];
  UINTN                          I;
  UINT32                         TopCheckX;
  UINT32                         TopCheckY;
  UINT32                         TopCheckW;
  UINT32                         TopCheckH;
  UINT32                         Card0BarX;
  UINT32                         Card0BarY;
  UINT32                         Card0BarW;
  UINT32                         Card0BarH;
  UINT32                         Card1BarX;
  UINT32                         Card1BarY;
  UINT32                         Card1BarW;
  UINT32                         Card1BarH;
  UINT32                         W0;
  UINT64                         S0;
  UINT32                         W1;
  UINT64                         S1;
  UINT32                         Diff;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Snap;

  static CHAR16  StatusHint[]    = L"Up/Down: select    Enter: boot    1-9: boot entry    Esc: stop timer";
  static CHAR16  StatusPaused[]  = L"Select an entry";
  static CHAR16  StatusHyper8[]  = L"Booting HyperOS 3 in 8 s";
  static CHAR16  StatusHyper5[]  = L"Booting HyperOS 3 in 5 s";

  SetupStandardConfig (&Gop, &Ui, &Config, Entries);
  gWallpaperPath = NULL;
  UniXNUUiModernInit (&Config, &Ui);
  UniXNUUiModernDrawFrame (&Ui, &Config);
  for (I = 0; I < Config.EntryCount; I++) {
    UniXNUUiModernDrawEntry (&Ui, &Config, I, I == 0U);
  }
  UniXNUUiModernDrawStatus (&Ui, 1, StatusHint);

  TopCheckW = ModernScale (420U);
  TopCheckX = (FB_W - TopCheckW) / 2U;
  TopCheckY = mModern.StatusY + ModernFontHeight (&mModernFontBody) + ModernScale (8U);
  TopCheckH = (mModern.Boxes[0].Y > TopCheckY + ModernScale (40U))
              ? (mModern.Boxes[0].Y - ModernScale (40U) - TopCheckY)
              : ModernScale (24U);

  Card0BarW = mModern.Boxes[0].W - ModernScale (64U) * 2U;
  Card0BarH = ModernScale (6U);
  Card0BarX = mModern.Boxes[0].X + ModernScale (64U);
  Card0BarY = mModern.Boxes[0].Y + mModern.Boxes[0].H - ModernScale (48U);

  Card1BarW = mModern.Boxes[1].W - ModernScale (64U) * 2U;
  Card1BarH = ModernScale (6U);
  Card1BarX = mModern.Boxes[1].X + ModernScale (64U);
  Card1BarY = mModern.Boxes[1].Y + mModern.Boxes[1].H - ModernScale (48U);

  //
  // 1. Default HyperOS 3 card 401-frame single-bar 50 FPS symmetric convergence sweep.
  //
  if (VerifySingleCardCountdownSweep (&Ui, &Config, Entries, 0U, "HyperOS 3") != 0) {
    return 1;
  }

  //
  // 2. Manual selection HyperOS 3 (0) -> macOS 27.3 (1) permanently stops countdown:
  //    BOTH HyperOS 3 (unselected) AND macOS 27.3 (selected) must have ZERO progress bar
  //    and ZERO short blue pill (0-diff vs pure glass card bottom surface).
  //
  UniXNUUiModernUpdateProgress (&Ui, &Config, 0U, 4150, 8000);
  UniXNUUiModernUpdateProgress (&Ui, &Config, 1U, -1, 0);
  UniXNUUiModernDrawEntry (&Ui, &Config, 0U, FALSE);
  UniXNUUiModernDrawEntry (&Ui, &Config, 1U, TRUE);
  UniXNUUiModernDrawStatus (&Ui, 0, StatusPaused);

  MeasureBarPixels (Card0BarX, Card0BarY, Card0BarW, Card0BarH, &W0, NULL, NULL, &S0);
  MeasureBarPixels (Card1BarX, Card1BarY, Card1BarW, Card1BarH, &W1, NULL, NULL, &S1);
  if ((W0 != 0U) || (W1 != 0U)) {
    fprintf (stderr, "FAIL: unexpected bar/pill pixels after manual switch to macOS (w0=%u w1=%u)\n", W0, W1);
    return 1;
  }

  Diff = MaxCardBottomDiffVsPureGlass (0U, FALSE);
  if (Diff != 0U) {
    fprintf (stderr, "FAIL: HyperOS 3 bottom not pure glass after switch to macOS (diff=%u)\n", Diff);
    return 1;
  }

  Diff = MaxCardBottomDiffVsPureGlass (1U, TRUE);
  if (Diff != 0U) {
    fprintf (stderr, "FAIL: macOS 27.3 selected bottom has bar/pill residue (diff=%u)\n", Diff);
    return 1;
  }

  //
  // 3. Subsequent manual switch macOS 27.3 (1) -> HyperOS 3 (0) while paused:
  //    countdown remains permanently stopped; HyperOS 3 selected bottom is pure glass (0-diff).
  //
  UniXNUUiModernUpdateProgress (&Ui, &Config, 0U, -1, 0);
  UniXNUUiModernDrawEntry (&Ui, &Config, 1U, FALSE);
  UniXNUUiModernDrawEntry (&Ui, &Config, 0U, TRUE);
  UniXNUUiModernDrawStatus (&Ui, 0, StatusPaused);

  Diff = MaxCardBottomDiffVsPureGlass (0U, TRUE);
  if (Diff != 0U) {
    fprintf (stderr, "FAIL: HyperOS 3 selected bottom has bar/pill after manual switch (diff=%u)\n", Diff);
    return 1;
  }

  Diff = MaxCardBottomDiffVsPureGlass (1U, FALSE);
  if (Diff != 0U) {
    fprintf (stderr, "FAIL: macOS 27.3 unselected bottom not pure glass (diff=%u)\n", Diff);
    return 1;
  }

  //
  // 4. Esc / blank-tap pause directly from active countdown on HyperOS 3 (without full card redraw):
  //    UniXNUUiModernUpdateProgress(..., -1, 0) must erase the active bar back to pure glass
  //    bit-for-bit (0-diff vs pure glass AND 0-diff vs fresh RenderHeroCard).
  //
  UniXNUUiModernUpdateProgress (&Ui, &Config, 0U, 8000, 8000);
  UniXNUUiModernDrawStatus (&Ui, 0, StatusHyper8);
  MeasureBarPixels (Card0BarX, Card0BarY, Card0BarW, Card0BarH, &W0, NULL, NULL, &S0);
  if (W0 < Card0BarW - 2U) {
    fprintf (stderr, "FAIL: HyperOS 3 bar did not render full width before Esc pause (w=%u/%u)\n", W0, Card0BarW);
    return 1;
  }

  UniXNUUiModernUpdateProgress (&Ui, &Config, 0U, -1, 0);
  UniXNUUiModernDrawStatus (&Ui, 0, StatusPaused);

  MeasureBarPixels (Card0BarX, Card0BarY, Card0BarW, Card0BarH, &W0, NULL, NULL, &S0);
  if (W0 != 0U) {
    fprintf (stderr, "FAIL: Esc pause left bar/pill pixels on HyperOS 3 (w=%u)\n", W0);
    return 1;
  }

  Diff = MaxCardBottomDiffVsPureGlass (0U, TRUE);
  if (Diff != 0U) {
    fprintf (stderr, "FAIL: Esc pause did not restore pure glass card bottom (diff=%u)\n", Diff);
    return 1;
  }

  Snap = (EFI_GRAPHICS_OUTPUT_BLT_PIXEL *)malloc ((size_t)FB_W * FB_H * sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL));
  if (Snap == NULL) {
    return 1;
  }

  memcpy (Snap, gFb, (size_t)FB_W * FB_H * sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL));
  UniXNUUiModernDrawEntry (&Ui, &Config, 0U, TRUE);
  Diff = MaxRegionDiffVsBuf (Snap, mModern.Boxes[0].X, mModern.Boxes[0].Y, mModern.Boxes[0].W, mModern.Boxes[0].H);
  free (Snap);
  if (Diff != 0U) {
    fprintf (stderr, "FAIL: Esc paused card strip differs from RenderHeroCard (maxDiff=%u)\n", Diff);
    return 1;
  }

  Diff = MaxRegionDiffVsBuf (mModern.BgBuf, TopCheckX, TopCheckY, TopCheckW, TopCheckH);
  if (Diff != 0U) {
    fprintf (stderr, "FAIL: top bar zone not clean after Esc pause (diff=%u)\n", Diff);
    return 1;
  }

  //
  // 5. Fallback non-precise DrawStatus countdown must NEVER draw a top progress bar,
  //    and clearing via DrawStatus(0, StatusPaused) restores pure glass card bottom.
  //
  UniXNUUiModernDrawStatus (&Ui, 0, StatusHyper5);
  Diff = MaxRegionDiffVsBuf (mModern.BgBuf, TopCheckX, TopCheckY, TopCheckW, TopCheckH);
  if (Diff != 0U) {
    fprintf (stderr, "FAIL: fallback DrawStatus drew pixels in removed top bar zone (diff=%u)\n", Diff);
    return 1;
  }

  UniXNUUiModernDrawStatus (&Ui, 0, StatusPaused);
  Diff = MaxCardBottomDiffVsPureGlass (0U, TRUE);
  if (Diff != 0U) {
    fprintf (stderr, "FAIL: fallback DrawStatus pause did not restore pure glass bottom (diff=%u)\n", Diff);
    return 1;
  }

  //
  // 6. Starting/Loading transition from active countdown:
  //    UniXNUUiModernUpdateProgress(..., -1, 0) + DrawStatus(0, L"Starting HyperOS 3...")
  //    must cleanly erase the countdown bar back to pure glass (0-diff), leave zero top-bar
  //    pixels, and render crisp non-muted transition text.
  //
  {
    static CHAR16  StatusStartingHyper[] = L"Starting HyperOS 3...";
    UINT32         StatusBrightPx;
    UINT32         Sy;
    UINT32         Sx;

    UniXNUUiModernUpdateProgress (&Ui, &Config, 0U, 5200, 8000);
    UniXNUUiModernDrawStatus (&Ui, 0, StatusHyper8);

    // Transition right before UniXNUBootEntry:
    UniXNUUiModernUpdateProgress (&Ui, &Config, 0U, -1, 0);
    UniXNUUiModernDrawStatus (&Ui, 0, StatusStartingHyper);

    Diff = MaxCardBottomDiffVsPureGlass (0U, TRUE);
    if (Diff != 0U) {
      fprintf (stderr, "FAIL: Starting transition left bar/pill pixels (diff=%u)\n", Diff);
      return 1;
    }

    Snap = (EFI_GRAPHICS_OUTPUT_BLT_PIXEL *)malloc ((size_t)FB_W * FB_H * sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL));
    if (Snap == NULL) {
      return 1;
    }

    memcpy (Snap, gFb, (size_t)FB_W * FB_H * sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL));
    UniXNUUiModernDrawEntry (&Ui, &Config, 0U, TRUE);
    Diff = MaxRegionDiffVsBuf (Snap, mModern.Boxes[0].X, mModern.Boxes[0].Y, mModern.Boxes[0].W, mModern.Boxes[0].H);
    free (Snap);
    if (Diff != 0U) {
      fprintf (stderr, "FAIL: Starting transition card strip differs from fresh RenderHeroCard (maxDiff=%u)\n", Diff);
      return 1;
    }

    // Verify status band has crisp bright pixels (>= 180 blue channel from mColTextSoft)
    // and zero stale pixels in the removed top-bar zone.
    StatusBrightPx = 0U;
    for (Sy = mModern.StatusY; Sy < mModern.StatusY + mModern.StatusH; Sy++) {
      for (Sx = 0U; Sx < FB_W; Sx++) {
        if (gFb[(UINTN)Sy * FB_W + Sx].Blue >= 180U) {
          StatusBrightPx++;
        }
      }
    }

    if (StatusBrightPx < 200U) {
      fprintf (stderr, "FAIL: Starting status text too dim or missing (brightPx=%u)\n", StatusBrightPx);
      return 1;
    }

    Diff = MaxRegionDiffVsBuf (mModern.BgBuf, TopCheckX, TopCheckY, TopCheckW, TopCheckH);
    if (Diff != 0U) {
      fprintf (stderr, "FAIL: top bar zone not clean during Starting transition (diff=%u)\n", Diff);
      return 1;
    }
  }

  printf (
    "[TEST] Manual-select permanent pause, zero-pill clean card bottom & transition verified:\n"
    "       HyperOS 3 & macOS 27.3 paused/selected bottoms: pureGlassDiff=0, barPx=0, topZoneDiff=0\n"
    "[PASS] All single progress bar, manual-pause clean-card & transition assertions succeeded!\n"
    );
  return 0;
}

static int
RunTouchHitTestAndStateMachineUnitTest (
  void
  )
{
  EFI_GRAPHICS_OUTPUT_PROTOCOL  Gop;
  UNIXNU_UI                     Ui;
  UNIXNU_CONFIG                 Config;
  UNIXNU_ENTRY                  Entries[5];
  UINTN                         I;
  INTN                          Hit;
  UNIXNU_TOUCH_TAP_STATE        Tap;
  UINTN                         Selected;
  UINTN                         Target;
  UNIXNU_TOUCH_ACTION           Act;
  INTN                          RemainingMs;
  UINTN                         Tick;

  SetupStandardConfig (&Gop, &Ui, &Config, Entries);
  gWallpaperPath = NULL;
  UniXNUUiModernInit (&Config, &Ui);
  UniXNUUiModernDrawFrame (&Ui, &Config);
  for (I = 0; I < Config.EntryCount; I++) {
    UniXNUUiModernDrawEntry (&Ui, &Config, I, I == 0U);
  }

  //
  // 1. Verify hit-test on all 5 landscape cards/pills (center + 4 inside corners)
  //    and just outside boundaries.
  //
  for (I = 0; I < Config.EntryCount; I++) {
    UINT32  X = mModern.Boxes[I].X;
    UINT32  Y = mModern.Boxes[I].Y;
    UINT32  W = mModern.Boxes[I].W;
    UINT32  H = mModern.Boxes[I].H;

    if ((UniXNUUiModernHitTest (&Ui, &Config, X + W / 2U, Y + H / 2U) != (INTN)I) ||
        (UniXNUUiModernHitTest (&Ui, &Config, X, Y) != (INTN)I) ||
        (UniXNUUiModernHitTest (&Ui, &Config, X + W - 1U, Y + H - 1U) != (INTN)I))
    {
      fprintf (stderr, "FAIL: hit-test missed entry %u rect (%u,%u %ux%u)\n", (unsigned)I, X, Y, W, H);
      return 1;
    }

    if (UniXNUUiModernHitTest (&Ui, &Config, X - 1U, Y + H / 2U) == (INTN)I) {
      fprintf (stderr, "FAIL: hit-test matched left outside entry %u\n", (unsigned)I);
      return 1;
    }
  }

  //
  // Blank background checks: top margin, gap between Hero cards, bottom margin.
  //
  if ((UniXNUUiModernHitTest (&Ui, &Config, 10U, 10U) != -1) ||
      (UniXNUUiModernHitTest (&Ui, &Config, FB_W / 2U, mModern.Boxes[0].Y + mModern.Boxes[0].H / 2U) != -1) ||
      (UniXNUUiModernHitTest (&Ui, &Config, FB_W / 2U, FB_H - 10U) != -1))
  {
    fprintf (stderr, "FAIL: blank background did not return -1\n");
    return 1;
  }

  //
  // 2. Verify vertical list fallback hit-test (portrait mode).
  //
  {
    UNIXNU_UI  PortUi = Ui;

    PortUi.Width    = 2032U;
    PortUi.Height   = 3048U;
    PortUi.Portrait = TRUE;
    UniXNUUiModernInit (&Config, &PortUi);
    // Re-layout boxes directly without drawing out of landscape FB bounds:
    // Use 1200x1600 within FB_W x FB_H to exercise vertical fallback safely.
    PortUi.Width    = 1200U;
    PortUi.Height   = 1600U;
    PortUi.Portrait = TRUE;
    UniXNUUiModernInit (&Config, &PortUi);
    UniXNUUiModernDrawFrame (&PortUi, &Config);
    for (I = 0; I < Config.EntryCount; I++) {
      UINT32  Cx = mModern.Boxes[I].X + mModern.Boxes[I].W / 2U;
      UINT32  Cy = mModern.Boxes[I].Y + mModern.Boxes[I].H / 2U;
      if (UniXNUUiModernHitTest (&PortUi, &Config, Cx, Cy) != (INTN)I) {
        fprintf (stderr, "FAIL: portrait fallback hit-test missed entry %u\n", (unsigned)I);
        return 1;
      }
    }
  }

  // Restore landscape layout for tap state-machine tests.
  UniXNUUiModernInit (&Config, &Ui);
  UniXNUUiModernDrawFrame (&Ui, &Config);

  //
  // 3. Tap state machine verification.
  //
  UniXNUTouchInit (&Tap);
  Selected    = 0U;     // HyperOS 3 initially selected
  RemainingMs = 4500;

  // 3a. Tap unselected macOS 27.3 (index 1) -> selects & resets 8000 ms countdown.
  Hit = UniXNUUiModernHitTest (&Ui, &Config, mModern.Boxes[1].X + 100U, mModern.Boxes[1].Y + 100U);
  if (Hit != 1) {
    fprintf (stderr, "FAIL: expected macOS hit=1, got %lld\n", (long long)Hit);
    return 1;
  }

  Act = UniXNUTouchStep (&Tap, TRUE, Hit, Selected, Config.EntryCount, &Target);
  if (Act != UniXNUTouchNone) {
    fprintf (stderr, "FAIL: press-down must not fire immediately\n");
    return 1;
  }

  Act = UniXNUTouchStep (&Tap, FALSE, Hit, Selected, Config.EntryCount, &Target);
  if ((Act != UniXNUTouchSelect) || (Target != 1U)) {
    fprintf (stderr, "FAIL: tap unselected macOS expected Select(1), got act=%d target=%u\n", (int)Act, (unsigned)Target);
    return 1;
  }

  Selected    = Target;
  RemainingMs = 8000;

  // 3b. Immediate bounce within 150 ms debounce MUST NOT double-fire (boot)!
  UniXNUTouchTick (&Tap, 40U);
  Act = UniXNUTouchStep (&Tap, TRUE, Hit, Selected, Config.EntryCount, &Target);
  if (Act != UniXNUTouchNone) {
    fprintf (stderr, "FAIL: bounce press during debounce fired\n");
    return 1;
  }

  Act = UniXNUTouchStep (&Tap, FALSE, Hit, Selected, Config.EntryCount, &Target);
  if (Act != UniXNUTouchNone) {
    fprintf (stderr, "FAIL: bounce release during debounce double-fired!\n");
    return 1;
  }

  // Wait out remaining debounce (120 ms -> total 160 ms >= 150 ms).
  UniXNUTouchTick (&Tap, 120U);

  // 3c. Long hold (50 ticks = 1000 ms) on selected macOS 27.3 must NOT fire while held,
  //     then fires Boot(1) once on release!
  for (Tick = 0U; Tick < 50U; Tick++) {
    Act = UniXNUTouchStep (&Tap, TRUE, Hit, Selected, Config.EntryCount, &Target);
    if (Act != UniXNUTouchNone) {
      fprintf (stderr, "FAIL: long hold fired early at tick %u\n", (unsigned)Tick);
      return 1;
    }

    UniXNUTouchTick (&Tap, 20U);
  }

  Act = UniXNUTouchStep (&Tap, FALSE, Hit, Selected, Config.EntryCount, &Target);
  if ((Act != UniXNUTouchBoot) || (Target != 1U)) {
    fprintf (stderr, "FAIL: tap selected macOS expected Boot(1), got act=%d target=%u\n", (int)Act, (unsigned)Target);
    return 1;
  }

  // Wait out debounce.
  UniXNUTouchTick (&Tap, 160U);

  // 3d. Press on Fastboot (index 2), slide off to blank background, release -> cancelled!
  Hit = UniXNUUiModernHitTest (&Ui, &Config, mModern.Boxes[2].X + 40U, mModern.Boxes[2].Y + 40U);
  if (Hit != 2) {
    fprintf (stderr, "FAIL: expected Fastboot hit=2, got %lld\n", (long long)Hit);
    return 1;
  }

  (VOID)UniXNUTouchStep (&Tap, TRUE, Hit, Selected, Config.EntryCount, &Target);
  (VOID)UniXNUTouchStep (&Tap, TRUE, -1, Selected, Config.EntryCount, &Target);
  Act = UniXNUTouchStep (&Tap, FALSE, -1, Selected, Config.EntryCount, &Target);
  if (Act != UniXNUTouchNone) {
    fprintf (stderr, "FAIL: slide-off release was not cancelled (act=%d)\n", (int)Act);
    return 1;
  }

  // 3e. Clean tap on Fastboot (index 2) -> Select(2), countdown pauses.
  (VOID)UniXNUTouchStep (&Tap, TRUE, Hit, Selected, Config.EntryCount, &Target);
  Act = UniXNUTouchStep (&Tap, FALSE, Hit, Selected, Config.EntryCount, &Target);
  if ((Act != UniXNUTouchSelect) || (Target != 2U)) {
    fprintf (stderr, "FAIL: tap Fastboot expected Select(2), got act=%d target=%u\n", (int)Act, (unsigned)Target);
    return 1;
  }

  Selected    = Target;
  RemainingMs = -1;
  UniXNUTouchTick (&Tap, 160U);

  // 3f. Tap blank background -> Pause.
  Hit = UniXNUUiModernHitTest (&Ui, &Config, 100U, 100U);
  (VOID)UniXNUTouchStep (&Tap, TRUE, Hit, Selected, Config.EntryCount, &Target);
  Act = UniXNUTouchStep (&Tap, FALSE, Hit, Selected, Config.EntryCount, &Target);
  if (Act != UniXNUTouchPause) {
    fprintf (stderr, "FAIL: tap blank background expected Pause, got act=%d\n", (int)Act);
    return 1;
  }

  (VOID)RemainingMs;
  printf (
    "[TEST] Touch hit-test (landscape Hero+Dock & portrait list) & tap state machine verified:\n"
    "       Boxes: HyperOS(%u,%u %ux%u) macOS(%u,%u %ux%u) Fastboot(%u,%u %ux%u)\n"
    "[PASS] All touch hit-test, debounce, long-hold, slide-cancel & pause assertions succeeded!\n",
    mModern.Boxes[0].X, mModern.Boxes[0].Y, mModern.Boxes[0].W, mModern.Boxes[0].H,
    mModern.Boxes[1].X, mModern.Boxes[1].Y, mModern.Boxes[1].W, mModern.Boxes[1].H,
    mModern.Boxes[2].X, mModern.Boxes[2].Y, mModern.Boxes[2].W, mModern.Boxes[2].H
    );
  return 0;
}

static int
RunBootSplashUnitTest (
  void
  )
{
  EFI_GRAPHICS_OUTPUT_PROTOCOL   Gop;
  UNIXNU_UI                      Ui;
  UNIXNU_CONFIG                  Config;
  UNIXNU_ENTRY                   Entries[5];
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *BeforeSnap;
  UINTN                          I;
  UINT32                         X;
  UINT32                         Y;
  UINT32                         BoxX;
  UINT32                         BoxY;
  UINT32                         BoxS;
  UINT32                         WhitePx;
  UINT32                         AaPx;
  UINT32                         MinX;
  UINT32                         MaxX;
  UINT32                         MinY;
  UINT32                         MaxY;
  UINT32                         Diff;

  static CHAR16  StatusMac8[] = L"Booting macOS 27.3 in 8 s";
  static CHAR16  StatusHint[] = L"Up/Down: select    Enter: boot    1-9: boot entry    Esc: stop timer";
  static CHAR16  StatusMenu[] = L"Select an entry";

  SetupStandardConfig (&Gop, &Ui, &Config, Entries);
  gWallpaperPath = NULL;
  UniXNUUiModernInit (&Config, &Ui);
  UniXNUUiModernDrawFrame (&Ui, &Config);
  for (I = 0; I < Config.EntryCount; I++) {
    UniXNUUiModernDrawEntry (&Ui, &Config, I, I == 1U);
  }
  UniXNUUiModernDrawStatus (&Ui, 1, StatusHint);
  UniXNUUiModernUpdateProgress (&Ui, &Config, 1U, 5200, 8000);
  UniXNUUiModernDrawStatus (&Ui, 0, StatusMac8);

  BeforeSnap = (EFI_GRAPHICS_OUTPUT_BLT_PIXEL *)malloc ((size_t)FB_W * FB_H * sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL));
  if (BeforeSnap == NULL) {
    return 1;
  }

  //
  // 1. Non-XNU entry (HyperOS 3 action) must be a safe no-op for DrawBootSplash.
  //
  memcpy (BeforeSnap, gFb, (size_t)FB_W * FB_H * sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL));
  UniXNUUiModernDrawBootSplash (&Ui, &Entries[0]);
  Diff = MaxRegionDiffVsBuf (BeforeSnap, 0U, 0U, FB_W, FB_H);
  if (Diff != 0U) {
    free (BeforeSnap);
    fprintf (stderr, "FAIL: DrawBootSplash modified framebuffer for non-XNU entry (diff=%u)\n", Diff);
    return 1;
  }

  //
  // 2. XNU entry (macOS 27.3) switches immediately to pure black #000000 +
  //    centered pure-white anti-aliased Retina Apple logo.
  //
  UniXNUUiModernDrawBootSplash (&Ui, &Entries[1]);

  BoxS = MODERN_BOOT_APPLE_SIZE;
  BoxX = (FB_W - BoxS) / 2U;
  BoxY = (FB_H - BoxS) / 2U;

  WhitePx = 0U;
  AaPx    = 0U;
  MinX    = FB_W;
  MaxX    = 0U;
  MinY    = FB_H;
  MaxY    = 0U;

  for (Y = 0U; Y < FB_H; Y++) {
    for (X = 0U; X < FB_W; X++) {
      EFI_GRAPHICS_OUTPUT_BLT_PIXEL  P = gFb[(UINTN)Y * FB_W + X];
      BOOLEAN                        InBox;

      InBox = (X >= BoxX) && (X < BoxX + BoxS) && (Y >= BoxY) && (Y < BoxY + BoxS);
      if (!InBox) {
        if ((P.Red != 0U) || (P.Green != 0U) || (P.Blue != 0U)) {
          free (BeforeSnap);
          fprintf (
            stderr,
            "FAIL: non-black pixel outside Apple logo box at (%u,%u): RGB=(%u,%u,%u)\n",
            X,
            Y,
            P.Red,
            P.Green,
            P.Blue
            );
          return 1;
        }
      } else {
        if ((P.Red != P.Green) || (P.Red != P.Blue)) {
          free (BeforeSnap);
          fprintf (
            stderr,
            "FAIL: non-monochrome pixel inside Apple logo at (%u,%u): RGB=(%u,%u,%u)\n",
            X,
            Y,
            P.Red,
            P.Green,
            P.Blue
            );
          return 1;
        }

        if (P.Red == 255U) {
          WhitePx++;
        } else if (P.Red > 0U) {
          AaPx++;
        }

        if (P.Red > 0U) {
          if (X < MinX) MinX = X;
          if (X > MaxX) MaxX = X;
          if (Y < MinY) MinY = Y;
          if (Y > MaxY) MaxY = Y;
        }
      }
    }
  }

  //
  // Verify crisp, unclipped, centered Retina Apple logo geometry and clean macOS progress bar zone.
  //
  if ((WhitePx < 18000U) || (AaPx < 400U)) {
    free (BeforeSnap);
    fprintf (stderr, "FAIL: Apple splash logo pixel coverage unexpected (white=%u aa=%u)\n", WhitePx, AaPx);
    return 1;
  }

  if ((MinX <= BoxX) || (MaxX >= BoxX + BoxS - 1U) || (MinY <= BoxY) || (MaxY >= BoxY + BoxS - 1U)) {
    free (BeforeSnap);
    fprintf (
      stderr,
      "FAIL: Apple splash logo touches or clips box border [%u..%u, %u..%u] vs box [%u..%u, %u..%u]\n",
      MinX, MaxX, MinY, MaxY, BoxX, BoxX + BoxS - 1U, BoxY, BoxY + BoxS - 1U
      );
    return 1;
  }

  {
    UINT32  LogoW  = MaxX - MinX + 1U;
    UINT32  LogoH  = MaxY - MinY + 1U;
    INT32   CxOff  = (INT32)((MinX + MaxX) / 2U) - (INT32)(FB_W / 2U);
    INT32   CyOff  = (INT32)((MinY + MaxY) / 2U) - (INT32)(FB_H / 2U);

    if ((LogoH < 210U) || (LogoH > 235U) || (LogoW < 170U) || (LogoW > 200U) ||
        (CxOff < -8) || (CxOff > 8) || (CyOff < -8) || (CyOff > 8))
    {
      free (BeforeSnap);
      fprintf (
        stderr,
        "FAIL: Apple splash geometry out of expected Retina bounds: %ux%u centerOff=(%d,%d)\n",
        LogoW, LogoH, CxOff, CyOff
        );
      return 1;
    }

    printf (
      "[TEST] Native Retina Apple boot splash verified:\n"
      "       Background outside logo box (incl. corners, Slot 0 & rectY~1836 progress zone): 100%% #000000\n"
      "       Apple logo: %ux%u px at [%u..%u, %u..%u], centerOff=(%d,%d) px, solidWhite=%u px, AA=%u px\n",
      LogoW, LogoH, MinX, MaxX, MinY, MaxY, CxOff, CyOff, WhitePx, AaPx
      );
  }

  //
  // 3. Verify complete, glitch-free recovery back to the aurora menu if UniXNUBootEntry returns.
  //
  UniXNUUiModernDrawFrame (&Ui, &Config);
  for (I = 0; I < Config.EntryCount; I++) {
    UniXNUUiModernDrawEntry (&Ui, &Config, I, I == 1U);
  }
  UniXNUUiModernDrawStatus (&Ui, 1, StatusHint);
  UniXNUUiModernDrawStatus (&Ui, 0, StatusMenu);
  memcpy (BeforeSnap, gFb, (size_t)FB_W * FB_H * sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL));

  UniXNUUiModernInit (&Config, &Ui);
  UniXNUUiModernDrawFrame (&Ui, &Config);
  for (I = 0; I < Config.EntryCount; I++) {
    UniXNUUiModernDrawEntry (&Ui, &Config, I, I == 1U);
  }
  UniXNUUiModernDrawStatus (&Ui, 1, StatusHint);
  UniXNUUiModernDrawStatus (&Ui, 0, StatusMenu);

  Diff = MaxRegionDiffVsBuf (BeforeSnap, 0U, 0U, FB_W, FB_H);
  free (BeforeSnap);
  if (Diff != 0U) {
    fprintf (stderr, "FAIL: aurora menu redraw after Apple boot splash differed from clean init (maxDiff=%u)\n", Diff);
    return 1;
  }

  printf ("[PASS] Native Apple boot splash & post-failure aurora menu recovery verified!\n");
  return 0;
}

static void
RenderBootSplashScenario (
  const char  *OutPpm
  )
{
  EFI_GRAPHICS_OUTPUT_PROTOCOL  Gop;
  UNIXNU_UI                     Ui;
  UNIXNU_CONFIG                 Config;
  UNIXNU_ENTRY                  Entries[5];

  SetupStandardConfig (&Gop, &Ui, &Config, Entries);
  gWallpaperPath = NULL;
  UniXNUUiModernInit (&Config, &Ui);
  UniXNUUiModernDrawFrame (&Ui, &Config);
  UniXNUUiModernDrawBootSplash (&Ui, &Entries[1]);

  if (WritePpm (OutPpm) == 0) {
    printf ("[OK] Rendered %s (%ux%u, native pure-black Retina Apple boot splash)\n", OutPpm, FB_W, FB_H);
  }
}

static void
RenderScenario (
  const char    *OutPpm,
  const char    *WallpaperPath,
  UINTN         SelectedIndex,
  INTN          RemainingMs,
  INTN          TotalMs,
  const CHAR16  *Status0
  )
{
  EFI_GRAPHICS_OUTPUT_PROTOCOL  Gop;
  UNIXNU_UI                     Ui;
  UNIXNU_CONFIG                 Config;
  UNIXNU_ENTRY                  Entries[5];
  UINTN                         I;

  static CHAR16  StatusHint[] = L"Up/Down: select    Enter: boot    1-9: boot entry    Esc: stop timer";

  SetupStandardConfig (&Gop, &Ui, &Config, Entries);

  gWallpaperPath = WallpaperPath;
  UniXNUUiModernInit (&Config, &Ui);
  UniXNUUiModernDrawFrame (&Ui, &Config);
  for (I = 0; I < Config.EntryCount; I++) {
    UniXNUUiModernDrawEntry (&Ui, &Config, I, I == SelectedIndex);
  }
  UniXNUUiModernDrawStatus (&Ui, 1, StatusHint);
  if ((RemainingMs >= 0) && (TotalMs > 0)) {
    UniXNUUiModernUpdateProgress (&Ui, &Config, SelectedIndex, RemainingMs, TotalMs);
  } else {
    UniXNUUiModernUpdateProgress (&Ui, &Config, SelectedIndex, -1, 0);
  }
  UniXNUUiModernDrawStatus (&Ui, 0, Status0);

  if (WritePpm (OutPpm) == 0) {
    printf ("[OK] Rendered %s (%ux%u, wallpaper=%s)\n", OutPpm, FB_W, FB_H, WallpaperPath ? WallpaperPath : "none");
  }
}

int
main (
  int   argc,
  char  **argv
  )
{
  const char  *OutDir;
  const char  *WallpaperBmp;
  char        PathBuf[512];

  static CHAR16  StatusCountdown[] = L"Booting HyperOS 3 in 8 s";
  static CHAR16  StatusPaused[]    = L"Select an entry";

  if (argc < 3) {
    fprintf (stderr, "Usage: %s <out_dir> <sample_wallpaper.bmp>\n", argv[0]);
    return 1;
  }

  OutDir       = argv[1];
  WallpaperBmp = argv[2];

  gFb = (EFI_GRAPHICS_OUTPUT_BLT_PIXEL *)calloc ((size_t)FB_W * FB_H, sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL));
  if (gFb == NULL) {
    fprintf (stderr, "ERROR: out of memory\n");
    return 1;
  }

  if (RunSmoothProgressUnitTest () != 0) {
    free (gFb);
    return 1;
  }

  if (RunTouchHitTestAndStateMachineUnitTest () != 0) {
    free (gFb);
    return 1;
  }

  if (RunBootSplashUnitTest () != 0) {
    free (gFb);
    return 1;
  }

  snprintf (PathBuf, sizeof (PathBuf), "%s/preview-modern-default.ppm", OutDir);
  RenderScenario (PathBuf, NULL, 0, 8000, 8000, StatusCountdown);

  snprintf (PathBuf, sizeof (PathBuf), "%s/preview-modern-macos-selected.ppm", OutDir);
  RenderScenario (PathBuf, NULL, 1, -1, 0, StatusPaused);

  snprintf (PathBuf, sizeof (PathBuf), "%s/preview-modern-wallpaper.ppm", OutDir);
  RenderScenario (PathBuf, WallpaperBmp, 0, 8000, 8000, StatusCountdown);

  {
    static CHAR16  StatusMid[] = L"Booting HyperOS 3 in 5 s";

    snprintf (PathBuf, sizeof (PathBuf), "%s/preview-modern-mid-countdown.ppm", OutDir);
    RenderScenario (PathBuf, NULL, 0, 4150, 8000, StatusMid);
  }

  {
    static CHAR16  StatusLoading[] = L"Loading macOS 27.3...";

    snprintf (PathBuf, sizeof (PathBuf), "%s/preview-modern-loading.ppm", OutDir);
    RenderScenario (PathBuf, WallpaperBmp, 1, -1, 0, StatusLoading);
  }

  snprintf (PathBuf, sizeof (PathBuf), "%s/preview-modern-apple-splash.ppm", OutDir);
  RenderBootSplashScenario (PathBuf);

  free (gFb);
  return 0;
}
