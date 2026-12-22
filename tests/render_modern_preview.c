/** @file
  Host pixel-accurate preview harness for UniXNU theme = "modern".

  Compiles and executes the EXACT assets/modern-ui/UiModern.c code against an
  in-memory 3048x2032 GOP framebuffer, writing raw 24-bit PPM frames that are
  converted losslessly to PNG.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#define UNIXNU_HOST_PREVIEW
#include "../assets/modern-ui/UiModern.c"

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

static int
RunSmoothProgressUnitTest (
  void
  )
{
  EFI_GRAPHICS_OUTPUT_PROTOCOL  Gop;
  UNIXNU_UI                     Ui;
  UNIXNU_CONFIG                 Config;
  UNIXNU_ENTRY                  Entries[5];
  UINTN                         I;
  INTN                          RemainingMs;
  INTN                          TotalMs;
  INTN                          LastShownSecond;
  UINT32                        TopBarW;
  UINT32                        TopBarH;
  UINT32                        TopBarX;
  UINT32                        TopBarY;
  UINT32                        CardBarW;
  UINT32                        CardBarH;
  UINT32                        CardBarX;
  UINT32                        CardBarY;
  UINT32                        PrevTopW;
  UINT32                        PrevCardW;
  UINT64                        PrevTopSum;
  UINT64                        PrevCardSum;
  UINT32                        DistinctTopW;
  UINT32                        DistinctCardW;
  UINT32                        DistinctTopSub;
  UINT32                        DistinctCardSub;
  UINT32                        LastTopW;
  UINT32                        LastCardW;
  UINT64                        LastTopSum;
  UINT64                        LastCardSum;
  UINT32                        SampleTopW[6];
  UINT32                        SampleCardW[6];
  UINT32                        SampleTopL[6];
  UINT32                        SampleTopR[6];
  UINT32                        SampleCardL[6];
  UINT32                        SampleCardR[6];
  UINT32                        BndTopW[3];
  UINT32                        BndCardW[3];
  UINT32                        PausedTopW;
  UINT64                        PausedTopSum;
  UINT32                        PausedCardW;
  UINT32                        PausedCardL;
  UINT32                        PausedCardR;
  UINT64                        PausedCardSum;
  UINT32                        MaxPausedTopBgDiff;
  UINTN                         TickMaxBltPixels;
  UINTN                         BoundaryMaxBltPixels;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL *SnapMid;
  UINT32                        MaxBackdropDiff;

  static CHAR16  StatusHint[]   = L"Up/Down: select    Enter: boot    1-9: boot entry    Esc: stop timer";
  static CHAR16  StatusPaused[] = L"Select an entry";

  SetupStandardConfig (&Gop, &Ui, &Config, Entries);
  gWallpaperPath = NULL;
  UniXNUUiModernInit (&Config, &Ui);
  UniXNUUiModernDrawFrame (&Ui, &Config);
  for (I = 0; I < Config.EntryCount; I++) {
    UniXNUUiModernDrawEntry (&Ui, &Config, I, I == 0U);
  }
  UniXNUUiModernDrawStatus (&Ui, 1, StatusHint);

  TopBarW  = ModernScale (340U);
  TopBarH  = ModernScale (6U);
  TopBarX  = (FB_W - TopBarW) / 2U;
  TopBarY  = mModern.ProgressY;
  CardBarW = mModern.Boxes[0].W - ModernScale (64U) * 2U;
  CardBarH = ModernScale (6U);
  CardBarX = mModern.Boxes[0].X + ModernScale (64U);
  CardBarY = mModern.Boxes[0].Y + mModern.Boxes[0].H - ModernScale (48U);

  TotalMs              = 8000;
  LastShownSecond      = -2;
  PrevTopW             = TopBarW + 1U;
  PrevCardW            = CardBarW + 1U;
  PrevTopSum           = UINT64_MAX;
  PrevCardSum          = UINT64_MAX;
  DistinctTopW         = 0U;
  DistinctCardW        = 0U;
  DistinctTopSub       = 0U;
  DistinctCardSub      = 0U;
  LastTopW             = UINT32_MAX;
  LastCardW            = UINT32_MAX;
  LastTopSum           = UINT64_MAX;
  LastCardSum          = UINT64_MAX;
  TickMaxBltPixels     = 0U;
  BoundaryMaxBltPixels = 0U;
  SnapMid              = NULL;
  ZeroMem (SampleTopW, sizeof (SampleTopW));
  ZeroMem (SampleCardW, sizeof (SampleCardW));
  ZeroMem (SampleTopL, sizeof (SampleTopL));
  ZeroMem (SampleTopR, sizeof (SampleTopR));
  ZeroMem (SampleCardL, sizeof (SampleCardL));
  ZeroMem (SampleCardR, sizeof (SampleCardR));
  ZeroMem (BndTopW, sizeof (BndTopW));
  ZeroMem (BndCardW, sizeof (BndCardW));

  for (RemainingMs = TotalMs; RemainingMs >= 0; RemainingMs -= 20) {
    INTN    Second;
    UINT32  Tw;
    UINT32  Tl;
    UINT32  Tr;
    UINT32  Cw;
    UINT32  Cl;
    UINT32  Cr;
    UINT64  Ts;
    UINT64  Cs;
    BOOLEAN IsSecondFlip;

    Second       = (RemainingMs + 999) / 1000;
    IsSecondFlip = (Second != LastShownSecond);

    gBltCallCount   = 0;
    gBltMaxPixels   = 0;
    gBltTotalPixels = 0;

    UniXNUUiModernUpdateProgress (&Ui, &Config, RemainingMs, TotalMs);
    if (IsSecondFlip) {
      CHAR16  Line[128];

      UnicodeSPrint (Line, sizeof (Line), L"Booting %s in %u s", Entries[0].Title, (UINT32)Second);
      UniXNUUiModernDrawStatus (&Ui, 0, Line);
      LastShownSecond = Second;
    }

    if ((RemainingMs < TotalMs) && !IsSecondFlip) {
      if (gBltMaxPixels > TickMaxBltPixels) {
        TickMaxBltPixels = gBltMaxPixels;
      }
    } else if ((RemainingMs < TotalMs) && IsSecondFlip) {
      if (gBltMaxPixels > BoundaryMaxBltPixels) {
        BoundaryMaxBltPixels = gBltMaxPixels;
      }
    }

    MeasureBarPixels (TopBarX, TopBarY, TopBarW, TopBarH, &Tw, &Tl, &Tr, &Ts);
    MeasureBarPixels (CardBarX, CardBarY, CardBarW, CardBarH, &Cw, &Cl, &Cr, &Cs);

    //
    // Verify exact left-right mirror symmetry around the bar center on every tick!
    //
    if ((Tw > 0U) && (Tl != (TopBarW - 1U - Tr))) {
      fprintf (stderr, "FAIL: top bar asymmetric at %lldms: L=%u R=%u (barW=%u)\n", (long long)RemainingMs, Tl, Tr, TopBarW);
      return 1;
    }

    if ((Cw > 0U) && (Cl != (CardBarW - 1U - Cr))) {
      fprintf (stderr, "FAIL: card bar asymmetric at %lldms: L=%u R=%u (barW=%u)\n", (long long)RemainingMs, Cl, Cr, CardBarW);
      return 1;
    }

    if ((Tw > PrevTopW) || (Cw > PrevCardW) || (Ts > PrevTopSum) || (Cs > PrevCardSum)) {
      fprintf (
        stderr,
        "FAIL: non-monotonic progress at %lldms: top=%u(sum=%llu) prev=%u(%llu), card=%u(sum=%llu) prev=%u(%llu)\n",
        (long long)RemainingMs,
        Tw,
        (unsigned long long)Ts,
        PrevTopW,
        (unsigned long long)PrevTopSum,
        Cw,
        (unsigned long long)Cs,
        PrevCardW,
        (unsigned long long)PrevCardSum
        );
      return 1;
    }

    PrevTopW    = Tw;
    PrevCardW   = Cw;
    PrevTopSum  = Ts;
    PrevCardSum = Cs;

    if (Tw != LastTopW) {
      DistinctTopW++;
      LastTopW = Tw;
    }

    if (Cw != LastCardW) {
      DistinctCardW++;
      LastCardW = Cw;
    }

    if (Ts != LastTopSum) {
      DistinctTopSub++;
      LastTopSum = Ts;
    }

    if (Cs != LastCardSum) {
      DistinctCardSub++;
      LastCardSum = Cs;
    }

    if (RemainingMs == 8000) {
      SampleTopW[0]  = Tw; SampleTopL[0] = Tl; SampleTopR[0] = Tr;
      SampleCardW[0] = Cw; SampleCardL[0] = Cl; SampleCardR[0] = Cr;
    } else if (RemainingMs == 6420) {
      SampleTopW[1]  = Tw; SampleTopL[1] = Tl; SampleTopR[1] = Tr;
      SampleCardW[1] = Cw; SampleCardL[1] = Cl; SampleCardR[1] = Cr;
    } else if (RemainingMs == 4160) {
      SampleTopW[2]  = Tw; SampleTopL[2] = Tl; SampleTopR[2] = Tr;
      SampleCardW[2] = Cw; SampleCardL[2] = Cl; SampleCardR[2] = Cr;
    } else if (RemainingMs == 1260) {
      SampleTopW[3]  = Tw; SampleTopL[3] = Tl; SampleTopR[3] = Tr;
      SampleCardW[3] = Cw; SampleCardL[3] = Cl; SampleCardR[3] = Cr;
    } else if (RemainingMs == 200) {
      SampleTopW[4]  = Tw; SampleTopL[4] = Tl; SampleTopR[4] = Tr;
      SampleCardW[4] = Cw; SampleCardL[4] = Cl; SampleCardR[4] = Cr;
    } else if (RemainingMs == 0) {
      SampleTopW[5]  = Tw; SampleTopL[5] = Tl; SampleTopR[5] = Tr;
      SampleCardW[5] = Cw; SampleCardL[5] = Cl; SampleCardR[5] = Cr;
    }

    if (RemainingMs == 7020) {
      BndTopW[0]  = Tw;
      BndCardW[0] = Cw;
    } else if (RemainingMs == 7000) {
      BndTopW[1]  = Tw;
      BndCardW[1] = Cw;
    } else if (RemainingMs == 6980) {
      BndTopW[2]  = Tw;
      BndCardW[2] = Cw;
    }
  }

  //
  // Also explicitly test arbitrary non-20ms timestamps (4150ms, 1250ms) and
  // verify bit-for-bit card interior backdrop consistency vs full RenderHeroCard.
  //
  UniXNUUiModernUpdateProgress (&Ui, &Config, 4150, 8000);
  MeasureBarPixels (TopBarX, TopBarY, TopBarW, TopBarH, &SampleTopW[2], &SampleTopL[2], &SampleTopR[2], &LastTopSum);
  MeasureBarPixels (CardBarX, CardBarY, CardBarW, CardBarH, &SampleCardW[2], &SampleCardL[2], &SampleCardR[2], &LastCardSum);

  SnapMid = (EFI_GRAPHICS_OUTPUT_BLT_PIXEL *)malloc ((size_t)FB_W * FB_H * sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL));
  if (SnapMid == NULL) {
    return 1;
  }

  memcpy (SnapMid, gFb, (size_t)FB_W * FB_H * sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL));
  UniXNUUiModernDrawEntry (&Ui, &Config, 0U, TRUE);
  MaxBackdropDiff = 0U;
  {
    UINT32  Y;
    UINT32  X;

    for (Y = CardBarY - 2U; Y < CardBarY + CardBarH + 2U; Y++) {
      for (X = CardBarX - 2U; X < CardBarX + CardBarW + 2U; X++) {
        EFI_GRAPHICS_OUTPUT_BLT_PIXEL  A = SnapMid[(UINTN)Y * FB_W + X];
        EFI_GRAPHICS_OUTPUT_BLT_PIXEL  B = gFb[(UINTN)Y * FB_W + X];
        UINT32                         Dr = (A.Red > B.Red) ? (A.Red - B.Red) : (B.Red - A.Red);
        UINT32                         Dg = (A.Green > B.Green) ? (A.Green - B.Green) : (B.Green - A.Green);
        UINT32                         Db = (A.Blue > B.Blue) ? (A.Blue - B.Blue) : (B.Blue - A.Blue);

        if (Dr > MaxBackdropDiff) MaxBackdropDiff = Dr;
        if (Dg > MaxBackdropDiff) MaxBackdropDiff = Dg;
        if (Db > MaxBackdropDiff) MaxBackdropDiff = Db;
      }
    }
  }
  free (SnapMid);

  UniXNUUiModernUpdateProgress (&Ui, &Config, 1250, 8000);
  MeasureBarPixels (TopBarX, TopBarY, TopBarW, TopBarH, &SampleTopW[3], &SampleTopL[3], &SampleTopR[3], &LastTopSum);
  MeasureBarPixels (CardBarX, CardBarY, CardBarW, CardBarH, &SampleCardW[3], &SampleCardL[3], &SampleCardR[3], &LastCardSum);

  //
  // Verify user takeover pause cleanly clears top bar and swaps card bar for paused pill.
  //
  UniXNUUiModernUpdateProgress (&Ui, &Config, -1, 0);
  UniXNUUiModernDrawStatus (&Ui, 0, StatusPaused);
  MeasureBarPixels (TopBarX, TopBarY, TopBarW, TopBarH, &PausedTopW, NULL, NULL, &PausedTopSum);
  MeasureBarPixels (CardBarX, CardBarY, CardBarW, CardBarH, &PausedCardW, &PausedCardL, &PausedCardR, &PausedCardSum);

  MaxPausedTopBgDiff = 0U;
  {
    UINT32  Y;
    UINT32  X;

    for (Y = TopBarY - 2U; Y < TopBarY + TopBarH + 2U; Y++) {
      for (X = TopBarX - 2U; X < TopBarX + TopBarW + 2U; X++) {
        EFI_GRAPHICS_OUTPUT_BLT_PIXEL  A = gFb[(UINTN)Y * FB_W + X];
        EFI_GRAPHICS_OUTPUT_BLT_PIXEL  B = mModern.BgBuf[(UINTN)Y * FB_W + X];
        UINT32                         Dr = (A.Red > B.Red) ? (A.Red - B.Red) : (B.Red - A.Red);
        UINT32                         Dg = (A.Green > B.Green) ? (A.Green - B.Green) : (B.Green - A.Green);
        UINT32                         Db = (A.Blue > B.Blue) ? (A.Blue - B.Blue) : (B.Blue - A.Blue);

        if (Dr > MaxPausedTopBgDiff) MaxPausedTopBgDiff = Dr;
        if (Dg > MaxPausedTopBgDiff) MaxPausedTopBgDiff = Dg;
        if (Db > MaxPausedTopBgDiff) MaxPausedTopBgDiff = Db;
      }
    }
  }

  printf (
    "[TEST] Smooth 50 FPS center-converging countdown verified:\n"
    "       Distinct widths: top=%u px (%u subpixel), card=%u px (%u subpixel)\n"
    "       Samples (8000/6420/4150/1250/200/0 ms):\n"
    "         top  w=%u[%u..%u] / %u[%u..%u] / %u[%u..%u] / %u[%u..%u] / %u[%u..%u] / %u (barW=%u)\n"
    "         card w=%u[%u..%u] / %u[%u..%u] / %u[%u..%u] / %u[%u..%u] / %u[%u..%u] / %u (barW=%u)\n"
    "       Boundary 7020->7000->6980 ms: top=%u->%u->%u px, card=%u->%u->%u px\n"
    "       Dirty-rect Blt max pixels: per-tick=%u, on-second-flip=%u (full card=%u)\n"
    "       Card bar strip vs full RenderHeroCard max channel diff: %u\n"
    "       Paused state: topW=%u, topBarVsBgMaxDiff=%u, cardPausedPill=%u[%u..%u]\n",
    DistinctTopW,
    DistinctTopSub,
    DistinctCardW,
    DistinctCardSub,
    SampleTopW[0], SampleTopL[0], SampleTopR[0],
    SampleTopW[1], SampleTopL[1], SampleTopR[1],
    SampleTopW[2], SampleTopL[2], SampleTopR[2],
    SampleTopW[3], SampleTopL[3], SampleTopR[3],
    SampleTopW[4], SampleTopL[4], SampleTopR[4],
    SampleTopW[5], TopBarW,
    SampleCardW[0], SampleCardL[0], SampleCardR[0],
    SampleCardW[1], SampleCardL[1], SampleCardR[1],
    SampleCardW[2], SampleCardL[2], SampleCardR[2],
    SampleCardW[3], SampleCardL[3], SampleCardR[3],
    SampleCardW[4], SampleCardL[4], SampleCardR[4],
    SampleCardW[5], CardBarW,
    BndTopW[0],
    BndTopW[1],
    BndTopW[2],
    BndCardW[0],
    BndCardW[1],
    BndCardW[2],
    (unsigned)TickMaxBltPixels,
    (unsigned)BoundaryMaxBltPixels,
    (unsigned)(mModern.Boxes[0].W * mModern.Boxes[0].H),
    MaxBackdropDiff,
    PausedTopW,
    MaxPausedTopBgDiff,
    PausedCardW,
    PausedCardL,
    PausedCardR
    );

  if ((DistinctTopW <= 100U) || (DistinctCardW <= 100U)) {
    fprintf (stderr, "FAIL: expected >100 distinct bar widths, got top=%u card=%u\n", DistinctTopW, DistinctCardW);
    return 1;
  }

  if (!((SampleTopL[0] < SampleTopL[1]) && (SampleTopL[1] < SampleTopL[2]) &&
        (SampleTopL[2] < SampleTopL[3]) && (SampleTopL[3] < SampleTopL[4]) &&
        (SampleTopR[0] > SampleTopR[1]) && (SampleTopR[1] > SampleTopR[2]) &&
        (SampleTopR[2] > SampleTopR[3]) && (SampleTopR[3] > SampleTopR[4])))
  {
    fprintf (stderr, "FAIL: top bar did not shrink symmetrically inward toward center\n");
    return 1;
  }

  if (!((SampleCardL[0] < SampleCardL[1]) && (SampleCardL[1] < SampleCardL[2]) &&
        (SampleCardL[2] < SampleCardL[3]) && (SampleCardL[3] < SampleCardL[4]) &&
        (SampleCardR[0] > SampleCardR[1]) && (SampleCardR[1] > SampleCardR[2]) &&
        (SampleCardR[2] > SampleCardR[3]) && (SampleCardR[3] > SampleCardR[4])))
  {
    fprintf (stderr, "FAIL: card bar did not shrink symmetrically inward toward center\n");
    return 1;
  }

  if (!((SampleTopW[0] > SampleTopW[1]) && (SampleTopW[1] > SampleTopW[2]) &&
        (SampleTopW[2] > SampleTopW[3]) && (SampleTopW[3] > SampleTopW[4]) &&
        (SampleTopW[4] > SampleTopW[5]) && (SampleTopW[5] == 0U)))
  {
    fprintf (stderr, "FAIL: top bar samples not strictly decreasing\n");
    return 1;
  }

  if (!((SampleCardW[0] > SampleCardW[1]) && (SampleCardW[1] > SampleCardW[2]) &&
        (SampleCardW[2] > SampleCardW[3]) && (SampleCardW[3] > SampleCardW[4]) &&
        (SampleCardW[4] > SampleCardW[5]) && (SampleCardW[5] == 0U)))
  {
    fprintf (stderr, "FAIL: card bar samples not strictly decreasing\n");
    return 1;
  }

  if ((BndTopW[0] < BndTopW[1]) || (BndTopW[1] < BndTopW[2]) ||
      (BndCardW[0] < BndCardW[1]) || (BndCardW[1] < BndCardW[2]) ||
      (BndCardW[0] == BndCardW[2]))
  {
    fprintf (stderr, "FAIL: second-boundary discontinuity across 7020->7000->6980 ms\n");
    return 1;
  }

  if (TickMaxBltPixels > 8192U) {
    fprintf (stderr, "FAIL: per-tick Blt too large (%u px; expected small bar strip)\n", (unsigned)TickMaxBltPixels);
    return 1;
  }

  if (BoundaryMaxBltPixels >= mModern.Boxes[0].W * mModern.Boxes[0].H) {
    fprintf (stderr, "FAIL: second flip redrew full hero card (%u px)\n", (unsigned)BoundaryMaxBltPixels);
    return 1;
  }

  if (MaxBackdropDiff != 0U) {
    fprintf (stderr, "FAIL: card bar dirty-rect backdrop differs from RenderHeroCard (diff=%u)\n", MaxBackdropDiff);
    return 1;
  }

  if ((PausedTopW != 0U) || (MaxPausedTopBgDiff != 0U)) {
    fprintf (stderr, "FAIL: paused state left top progress bar pixels (w=%u bgDiff=%u)\n", PausedTopW, MaxPausedTopBgDiff);
    return 1;
  }

  if ((PausedCardW == 0U) || (PausedCardW >= 120U) || (PausedCardL != (CardBarW - 1U - PausedCardR))) {
    fprintf (stderr, "FAIL: paused state card indicator unexpected (w=%u [%u..%u])\n", PausedCardW, PausedCardL, PausedCardR);
    return 1;
  }

  printf ("[PASS] All smooth progress bar assertions succeeded!\n");
  return 0;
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
    UniXNUUiModernUpdateProgress (&Ui, &Config, RemainingMs, TotalMs);
  } else {
    UniXNUUiModernUpdateProgress (&Ui, &Config, -1, 0);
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

  free (gFb);
  return 0;
}
