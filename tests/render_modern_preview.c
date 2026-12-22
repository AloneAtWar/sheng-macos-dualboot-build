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
RenderScenario (
  const char    *OutPpm,
  const char    *WallpaperPath,
  UINTN         SelectedIndex,
  const CHAR16  *Status0
  )
{
  EFI_GRAPHICS_OUTPUT_PROTOCOL  Gop;
  UNIXNU_UI                     Ui;
  UNIXNU_CONFIG                 Config;
  UNIXNU_ENTRY                  Entries[5];
  UINTN                         I;

  static CHAR16  TitleBrand[]    = L"Xiaomi Pad 6S Pro";
  static CHAR16  TitleHyper[]    = L"HyperOS 3";
  static CHAR16  TitleMac[]      = L"macOS 27.3";
  static CHAR16  TitleFastboot[] = L"Fastboot";
  static CHAR16  TitleRestart[]  = L"Restart";
  static CHAR16  TitlePowerOff[] = L"Power off";
  static CHAR16  StatusHint[]    = L"Up/Down: select    Enter: boot    1-9: boot entry    Esc: stop timer";

  Gop.Blt = MockGopBlt;
  ZeroMem (&Ui, sizeof (Ui));
  Ui.Mode     = UniXNUUiGraphics;
  Ui.Gop      = &Gop;
  Ui.Width    = FB_W;
  Ui.Height   = FB_H;
  Ui.Portrait = FALSE;
  Ui.Theme    = UniXNUThemeModern;

  ZeroMem (Entries, sizeof (Entries));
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

  ZeroMem (&Config, sizeof (Config));
  Config.Timeout         = 8;
  Config.FallbackTimeout = 8;
  Config.DefaultIndex    = 0;
  Config.Title           = TitleBrand;
  Config.Theme           = UniXNUThemeModern;
  Config.Entries         = Entries;
  Config.EntryCount      = 5;

  gWallpaperPath = WallpaperPath;
  UniXNUUiModernInit (&Config, &Ui);
  UniXNUUiModernDrawFrame (&Ui, &Config);
  for (I = 0; I < Config.EntryCount; I++) {
    UniXNUUiModernDrawEntry (&Ui, &Config, I, I == SelectedIndex);
  }
  UniXNUUiModernDrawStatus (&Ui, 1, StatusHint);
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

  snprintf (PathBuf, sizeof (PathBuf), "%s/preview-modern-default.ppm", OutDir);
  RenderScenario (PathBuf, NULL, 0, StatusCountdown);

  snprintf (PathBuf, sizeof (PathBuf), "%s/preview-modern-macos-selected.ppm", OutDir);
  RenderScenario (PathBuf, NULL, 1, StatusPaused);

  snprintf (PathBuf, sizeof (PathBuf), "%s/preview-modern-wallpaper.ppm", OutDir);
  RenderScenario (PathBuf, WallpaperBmp, 0, StatusCountdown);

  free (gFb);
  return 0;
}
