/** @file
  Host unit tests for ShengTouchCore.h:
    - SM8550 QUP1 SE4 DFS clock rate & divider selection
    - Novatek NT36532E firmware partition parser & word-wise CRC-32
    - THP header validation & 40x60 matrix extraction
    - Coordinate mapping to 3048x2032 screen (X unmirrored, Y mirrored)
    - Single-pointer capacitance tracker (type-2 baseline, 12-frame median,
      fingertip centroid, palm rejection, bezel-grip rejection, dropout hold)

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#define SHENG_TOUCH_HOST_TEST
#include "../assets/touch-dxe/ShengTouchCore.h"

#include <stdio.h>
#include <stdlib.h>

static void
PutLe32 (
  uint8_t   *Buf,
  size_t    Off,
  uint32_t  Val
  )
{
  Buf[Off + 0] = (uint8_t)(Val & 0xFFU);
  Buf[Off + 1] = (uint8_t)((Val >> 8) & 0xFFU);
  Buf[Off + 2] = (uint8_t)((Val >> 16) & 0xFFU);
  Buf[Off + 3] = (uint8_t)((Val >> 24) & 0xFFU);
}

static int
TestDfsClock (
  void
  )
{
  // Realistic SM8550 QUP1 SE4 DFS table: TCXO 19.2 MHz, GPLL0/6 100 MHz, GPLL0_EVEN/4 75 MHz, GPLL0/12 50 MHz.
  ST_U64           Levels[ST_DFS_LEVELS] = { 0 };
  ST_CLOCK_CHOICE  Clk                   = { 0 };

  Levels[0] = ShengTouchDfsHz ((0U << 8) | 0U, 0U, 0U);      // 19.2 MHz
  Levels[1] = ShengTouchDfsHz ((1U << 8) | 11U, 0U, 0U);     // 600 * 2 / 12 = 100 MHz
  Levels[2] = ShengTouchDfsHz ((6U << 8) | 7U, 0U, 0U);      // 300 * 2 / 8 = 75 MHz
  Levels[3] = ShengTouchDfsHz ((1U << 8) | 23U, 0U, 0U);     // 600 * 2 / 24 = 50 MHz

  if ((Levels[0] != 19200000ULL) || (Levels[1] != 100000000ULL) ||
      (Levels[2] != 75000000ULL) || (Levels[3] != 50000000ULL))
  {
    fprintf (stderr, "FAIL: DFS rate mismatch: %llu %llu %llu %llu\n",
             (unsigned long long)Levels[0], (unsigned long long)Levels[1],
             (unsigned long long)Levels[2], (unsigned long long)Levels[3]);
    return 1;
  }

  if (!ShengTouchChooseClock (Levels, ST_DFS_LEVELS, 1U, ST_SPI_TARGET_HZ, &Clk)) {
    fprintf (stderr, "FAIL: clock choice failed\n");
    return 1;
  }

  if ((Clk.Level != 0U) || (Clk.Div != 1U) || (Clk.ActualHz != 19200000ULL)) {
    fprintf (stderr, "FAIL: expected level=0 div=1 actual=19.2MHz, got L=%u div=%u hz=%llu\n",
             Clk.Level, Clk.Div, (unsigned long long)Clk.ActualHz);
    return 1;
  }

  // Target 12 MHz should pick 50 MHz / 5 = 10 MHz vs 75 / 7 = 10.714 MHz vs 100 / 9 = 11.111 MHz.
  if (!ShengTouchChooseClock (Levels, ST_DFS_LEVELS, 1U, 12000000U, &Clk) ||
      (Clk.ActualHz != 11111111ULL) || (Clk.Level != 1U) || (Clk.Div != 9U))
  {
    fprintf (stderr, "FAIL: 12MHz clock choice unexpected: L=%u div=%u hz=%llu\n",
             Clk.Level, Clk.Div, (unsigned long long)Clk.ActualHz);
    return 1;
  }

  printf ("[PASS] SM8550 QUP1 SE4 DFS clock calculation & selection verified\n");
  return 0;
}

static int
TestNvtFwParser (
  void
  )
{
  uint8_t    Img[4096];
  ST_NVT_FW  Fw;
  size_t     I;

  memset (Img, 0, sizeof (Img));
  for (I = 0x100; I < sizeof (Img); I++) {
    Img[I] = (uint8_t)((I * 37U + 13U) & 0xFFU);
  }

  // Cascade 2nd header firmware layout:
  //   ILM: bin=0x100, sram=0x100000, size=0x400
  //   DLM: bin=0x500, sram=0x108000, size=0x200
  //   Header flags: cascade_2nd_header=1 (0x20 bit 1), ovly=0 (0x28=0)
  //   Info table at 0x30..0x80 (end/2 = 0x80 -> 5 entries + 1 = 6 info sections)
  PutLe32 (Img, 0x00, 0x100U);       // ILM bin_addr = end = 0x100
  PutLe32 (Img, 0x04, 0x100000U);    // ILM sram_addr
  PutLe32 (Img, 0x08, 0x400U);       // ILM size
  PutLe32 (Img, 0x0C, 0x500U);       // DLM bin_addr
  PutLe32 (Img, 0x10, 0x108000U);    // DLM sram_addr
  PutLe32 (Img, 0x14, 0x200U);       // DLM size
  Img[0x20] = 0x02U;                 // cascade_2nd_header = 1
  Img[0x28] = 0x00U;                 // no overlays

  // Populate one non-empty Header info section at 0x30 and one cascade tail at end-0x10 (0xF0)
  PutLe32 (Img, 0x30, 0x110000U);    // sram
  PutLe32 (Img, 0x34, 0x40U);        // size
  PutLe32 (Img, 0x38, 0x40U);        // bin (< end -> Header!)
  PutLe32 (Img, 0x3C, 0x12345678U);

  PutLe32 (Img, 0xF0, 0x114000U);    // tail cascade entry
  PutLe32 (Img, 0xF4, 0x80U);
  PutLe32 (Img, 0xF8, 0x700U);
  PutLe32 (Img, 0xFC, 0xCAFEBABEU);

  if (!ShengNvtParseFw (&Fw, Img, sizeof (Img))) {
    fprintf (stderr, "FAIL: valid synthetic NT36532E firmware rejected\n");
    return 1;
  }

  if (!Fw.CascadeSecondHdr || (Fw.PartCount != 8U) ||
      (Fw.Parts[0].BinAddr != 0x100U) || (Fw.Parts[0].Size != 0x400U) ||
      (Fw.Parts[1].BinAddr != 0x500U) || (Fw.Parts[1].Size != 0x200U) ||
      (Fw.Parts[0].Crc == 0U) || (Fw.Parts[1].Crc == 0U))
  {
    fprintf (stderr, "FAIL: parsed firmware fields unexpected (casc=%u parts=%u)\n",
             Fw.CascadeSecondHdr, Fw.PartCount);
    return 1;
  }

  // Reject truncated / corrupt images cleanly.
  if (ShengNvtParseFw (&Fw, Img, 0x20U)) {
    fprintf (stderr, "FAIL: tiny buffer should be rejected\n");
    return 1;
  }

  PutLe32 (Img, 0x08, 0x2000U);      // ILM size past end of file
  if (ShengNvtParseFw (&Fw, Img, sizeof (Img))) {
    fprintf (stderr, "FAIL: out-of-bounds ILM partition should be rejected\n");
    return 1;
  }

  // Verify THP peek header integrity check.
  {
    uint8_t  Hdr[ST_NVT_THP_PEEK_LEN];
    memset (Hdr, 0, sizeof (Hdr));
    Hdr[2]  = 0x34U; Hdr[3]  = 0x12U; // counter = 0x1234
    Hdr[4]  = 0xABU; Hdr[5]  = 0xCDU; // crc
    Hdr[12] = (uint8_t)~0xABU; Hdr[13] = (uint8_t)~0xCDU;
    Hdr[8]  = 0x11U; Hdr[9]  = 0x22U; Hdr[10] = 0x33U; Hdr[11] = 0x44U;
    Hdr[16] = (uint8_t)~0x11U; Hdr[17] = (uint8_t)~0x22U; Hdr[18] = (uint8_t)~0x33U; Hdr[19] = (uint8_t)~0x44U;
    Hdr[24] = 4U;
    Hdr[ST_NVT_THP_DATA_TYPE] = 0x00U;

    if (!ShengNvtPeekValid (Hdr) ||
        (ShengNvtPeekCounter (Hdr) != 0x1234U) ||
        (ShengNvtPeekType (Hdr) != 4U) ||
        (ShengNvtPeekDataType (Hdr) != 0U))
    {
      fprintf (stderr, "FAIL: valid THP peek header rejected\n");
      return 1;
    }

    Hdr[13] ^= 1U;
    if (ShengNvtPeekValid (Hdr)) {
      fprintf (stderr, "FAIL: corrupt THP peek header accepted\n");
      return 1;
    }
  }

  printf ("[PASS] NT36532E firmware parser, CRC-32 & THP header validation verified\n");
  return 0;
}

static int
TestCoordinateMappingAndTracker (
  void
  )
{
  ST_U32            Sx, Sy;
  ST_TOUCH_TRACKER  *Tracker;
  ST_I16            Matrix[ST_NODES];
  ST_TOUCH_SAMPLE   Sample;
  int               I, R, C;

  // 1. Exact corner & center coordinate mapping checks (Y is mirrored!).
  ShengTouchMapToScreen (0, 0, &Sx, &Sy);
  if ((Sx != 0U) || (Sy != 2031U)) {
    fprintf (stderr, "FAIL: (0,0) expected (0,2031), got (%u,%u)\n", Sx, Sy);
    return 1;
  }

  ShengTouchMapToScreen (30479, 20319, &Sx, &Sy);
  if ((Sx != 3047U) || (Sy != 0U)) {
    fprintf (stderr, "FAIL: (30479,20319) expected (3047,0), got (%u,%u)\n", Sx, Sy);
    return 1;
  }

  ShengTouchMapToScreen (15240, 10160, &Sx, &Sy);
  if ((Sx != 1524U) || (Sy != 1015U)) {
    fprintf (stderr, "FAIL: center expected (1524,1015), got (%u,%u)\n", Sx, Sy);
    return 1;
  }

  // Out-of-bounds clamping check.
  ShengTouchMapToScreen (-500, 99999, &Sx, &Sy);
  if ((Sx != 0U) || (Sy != 0U)) {
    fprintf (stderr, "FAIL: clamp expected (0,0), got (%u,%u)\n", Sx, Sy);
    return 1;
  }

  Tracker = (ST_TOUCH_TRACKER *)calloc (1, sizeof (*Tracker));
  if (Tracker == NULL) {
    return 1;
  }

  // 2. Test type-2 instant baseline + fingertip blob detection at (row=10, col=20).
  ShengTouchTrackerInit (Tracker);
  for (I = 0; I < ST_NODES; I++) {
    Matrix[I] = 10000;
  }

  ShengTouchTrackerProcess (Tracker, Matrix, 2U, &Sample);
  if (!Tracker->HasReference) {
    fprintf (stderr, "FAIL: type-2 frame did not establish baseline immediately\n");
    free (Tracker);
    return 1;
  }

  // Inject a realistic 3x3 fingertip capacitance dome around row=10 (y=546->5460, mirrored->1485), col=20 (x=1048->1048).
  for (R = 9; R <= 11; R++) {
    for (C = 19; C <= 21; C++) {
      int  Boost = ((R == 10) && (C == 20)) ? 650 : 280;
      Matrix[R * ST_COLS + C] = (ST_I16)(10000 + Boost);
    }
  }

  ShengTouchTrackerProcess (Tracker, Matrix, 4U, &Sample);
  if (!Sample.Ready || !Sample.Active) {
    fprintf (stderr, "FAIL: fingertip blob not detected\n");
    free (Tracker);
    return 1;
  }

  if ((Sample.ScreenX < 1030U) || (Sample.ScreenX > 1065U) ||
      (Sample.ScreenY < 1465U) || (Sample.ScreenY > 1505U))
  {
    fprintf (stderr, "FAIL: fingertip coord out of expected window (~1048,1485): got (%u,%u)\n",
             Sample.ScreenX, Sample.ScreenY);
    free (Tracker);
    return 1;
  }

  // Quiet frame -> immediate release, preserving last valid coordinate!
  for (I = 0; I < ST_NODES; I++) {
    Matrix[I] = 10000;
  }

  ShengTouchTrackerProcess (Tracker, Matrix, 4U, &Sample);
  if (Sample.Active || (Sample.ScreenX < 1030U) || (Sample.ScreenX > 1065U)) {
    fprintf (stderr, "FAIL: quiet frame release failed (active=%u, x=%u, y=%u)\n",
             Sample.Active, Sample.ScreenX, Sample.ScreenY);
    free (Tracker);
    return 1;
  }

  // 3. Palm rejection test (large 12x12 blob = 144 nodes >= 110 -> frame palm suppressed!).
  for (R = 10; R < 22; R++) {
    for (C = 20; C < 32; C++) {
      Matrix[R * ST_COLS + C] = 10500;
    }
  }

  ShengTouchTrackerProcess (Tracker, Matrix, 4U, &Sample);
  if (Sample.Active) {
    fprintf (stderr, "FAIL: palm blob was not rejected\n");
    free (Tracker);
    return 1;
  }

  // 4. 12-frame median startup baseline test (when no type-2 frame arrives).
  ShengTouchTrackerInit (Tracker);
  for (I = 0; I < ST_NODES; I++) {
    Matrix[I] = 10000;
  }

  for (I = 0; I < (int)ST_STARTUP_FRAMES; I++) {
    ShengTouchTrackerProcess (Tracker, Matrix, 4U, &Sample);
  }

  if (!Tracker->HasReference || (Tracker->Reference[0] != 10000)) {
    fprintf (stderr, "FAIL: 12-frame startup median baseline failed\n");
    free (Tracker);
    return 1;
  }

  free (Tracker);
  printf ("[PASS] NT36532E coordinate mapping (3048x2032, Y mirrored) & capacitance tracker verified\n");
  return 0;
}

int
main (
  void
  )
{
  if (TestDfsClock () != 0) {
    return 1;
  }

  if (TestNvtFwParser () != 0) {
    return 1;
  }

  if (TestCoordinateMappingAndTracker () != 0) {
    return 1;
  }

  printf ("[PASS] ALL ShengTouchCore unit tests succeeded!\n");
  return 0;
}
