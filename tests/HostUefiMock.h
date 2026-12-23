/** @file
  Minimal EDK II / UniXNU mock header so tests/render_modern_preview.c can
  compile and execute the EXACT assets/modern-ui/UiModern.c renderer on the host.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef HOST_UEFI_MOCK_H_
#define HOST_UEFI_MOCK_H_

#include <ctype.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

typedef uint8_t    UINT8;
typedef int8_t     INT8;
typedef uint16_t   UINT16;
typedef int16_t    INT16;
typedef uint32_t   UINT32;
typedef int32_t    INT32;
typedef uint64_t   UINT64;
typedef int64_t    INT64;
typedef size_t     UINTN;
typedef ptrdiff_t  INTN;
typedef uint8_t    BOOLEAN;
typedef char       CHAR8;
typedef wchar_t    CHAR16;
typedef void       VOID;
typedef void       *EFI_HANDLE;
typedef UINTN      EFI_STATUS;

#define EFI_SUCCESS  0
#define STATIC       static
#define CONST        const
#define IN
#define OUT
#define OPTIONAL
#define TRUE         1
#define FALSE        0

#ifndef MIN
#define MIN(a, b)  (((a) < (b)) ? (a) : (b))
#endif
#ifndef MAX
#define MAX(a, b)  (((a) > (b)) ? (a) : (b))
#endif

typedef struct {
  UINT8  Blue;
  UINT8  Green;
  UINT8  Red;
  UINT8  Reserved;
} EFI_GRAPHICS_OUTPUT_BLT_PIXEL;

typedef enum {
  EfiBltVideoFill,
  EfiBltVideoToBltBuffer,
  EfiBltBufferToVideo,
  EfiBltVideoToVideo
} EFI_GRAPHICS_OUTPUT_BLT_OPERATION;

typedef struct EFI_GRAPHICS_OUTPUT_PROTOCOL_ EFI_GRAPHICS_OUTPUT_PROTOCOL;

typedef EFI_STATUS (*EFI_GRAPHICS_OUTPUT_PROTOCOL_BLT)(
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
  );

struct EFI_GRAPHICS_OUTPUT_PROTOCOL_ {
  EFI_GRAPHICS_OUTPUT_PROTOCOL_BLT  Blt;
};

typedef enum {
  UniXNUEntryEfi,
  UniXNUEntryLinux,
  UniXNUEntryAction,
  UniXNUEntryXnu
} UNIXNU_ENTRY_TYPE;

typedef enum {
  UniXNUActionNone,
  UniXNUActionReset,
  UniXNUActionShutdown,
  UniXNUActionExit,
  UniXNUActionTools,
  UniXNUActionAndroid,
  UniXNUActionFastboot
} UNIXNU_ACTION;

typedef struct {
  CHAR8              *Id;
  CHAR16             *Title;
  UNIXNU_ENTRY_TYPE  Type;
  UNIXNU_ACTION      Action;
} UNIXNU_ENTRY;

typedef enum {
  UniXNUThemeDefault,
  UniXNUThemeOcLike,
  UniXNUThemeModern
} UNIXNU_THEME;

typedef enum {
  UniXNUUiGraphics,
  UniXNUUiText,
  UniXNUUiHeadless
} UNIXNU_UI_MODE;

typedef struct {
  INTN          Timeout;
  UINTN         DefaultIndex;
  UINTN         RotateSeconds;
  UINTN         FallbackTimeout;
  CHAR16        *Title;
  UNIXNU_THEME  Theme;
  UNIXNU_ENTRY  *Entries;
  UINTN         EntryCount;
  EFI_HANDLE    Volume;
  CHAR8         Error[160];
  CHAR8         Notice[96];
} UNIXNU_CONFIG;

typedef struct {
  UNIXNU_UI_MODE                Mode;
  EFI_GRAPHICS_OUTPUT_PROTOCOL  *Gop;
  UINT32                        Width;
  UINT32                        Height;
  UINTN                         Scale;
  BOOLEAN                       Portrait;
  UNIXNU_THEME                  Theme;
  UINTN                         VisibleRows;
  UINTN                         FooterTop;
  UINTN                         ContentTop;
  UINTN                         ContentBottom;
  CHAR16                        Notice[96];
} UNIXNU_UI;

STATIC VOID *AllocatePool (UINTN Size) { return malloc (Size); }
STATIC VOID FreePool (VOID *Ptr) { free (Ptr); }
STATIC VOID CopyMem (VOID *Dst, CONST VOID *Src, UINTN Len) { memcpy (Dst, Src, Len); }
STATIC VOID ZeroMem (VOID *Dst, UINTN Len) { memset (Dst, 0, Len); }

STATIC UINTN StrLen (CONST CHAR16 *S) {
  UINTN  N = 0;
  while (S[N] != 0) {
    N++;
  }
  return N;
}

STATIC INTN AsciiStriCmp (CONST CHAR8 *A, CONST CHAR8 *B) {
  while (*A && *B) {
    int  Ca = tolower ((unsigned char)*A);
    int  Cb = tolower ((unsigned char)*B);
    if (Ca != Cb) {
      return Ca - Cb;
    }
    A++;
    B++;
  }
  return tolower ((unsigned char)*A) - tolower ((unsigned char)*B);
}

//
// Minimal EDK II UnicodeSPrint supporting %u, %a, %s.
//
STATIC UINTN UnicodeSPrint (CHAR16 *Buf, UINTN BufBytes, CONST CHAR16 *Fmt, ...) {
  va_list  Ap;
  UINTN    MaxChars = BufBytes / sizeof (CHAR16);
  UINTN    Out = 0;
  UINTN    I = 0;

  if (MaxChars == 0) {
    return 0;
  }

  va_start (Ap, Fmt);
  while ((Fmt[I] != 0) && (Out + 1 < MaxChars)) {
    if ((Fmt[I] == L'%') && (Fmt[I + 1] != 0)) {
      I++;
      if (Fmt[I] == L'u') {
        char  Tmp[32];
        int   K;
        snprintf (Tmp, sizeof (Tmp), "%u", va_arg (Ap, unsigned int));
        for (K = 0; Tmp[K] && (Out + 1 < MaxChars); K++) {
          Buf[Out++] = (CHAR16)(unsigned char)Tmp[K];
        }
      } else if (Fmt[I] == L'a') {
        CONST char  *S = va_arg (Ap, CONST char *);
        if (S != NULL) {
          while (*S && (Out + 1 < MaxChars)) {
            Buf[Out++] = (CHAR16)(unsigned char)*S++;
          }
        }
      } else if (Fmt[I] == L's') {
        CONST CHAR16  *S = va_arg (Ap, CONST CHAR16 *);
        if (S != NULL) {
          while (*S && (Out + 1 < MaxChars)) {
            Buf[Out++] = *S++;
          }
        }
      } else {
        Buf[Out++] = Fmt[I];
      }
      I++;
    } else {
      Buf[Out++] = Fmt[I++];
    }
  }
  va_end (Ap);
  Buf[Out] = 0;
  return Out;
}

STATIC VOID UniXNULog (CONST CHAR8 *Fmt, ...) {
  (VOID)Fmt;
}

extern BOOLEAN HostLoadWallpaper (OUT UINT8 **BufOut, OUT UINTN *SizeOut);

VOID UniXNUUiModernInit (IN UNIXNU_CONFIG *Config, OUT UNIXNU_UI *Ui);
VOID UniXNUUiModernDrawFrame (IN UNIXNU_UI *Ui, IN UNIXNU_CONFIG *Config);
VOID UniXNUUiModernDrawEntry (IN UNIXNU_UI *Ui, IN UNIXNU_CONFIG *Config, IN UINTN Index, IN BOOLEAN Selected);
VOID UniXNUUiModernDrawStatus (IN UNIXNU_UI *Ui, IN UINTN Line, IN CONST CHAR16 *Text);
VOID UniXNUUiModernUpdateProgress (IN UNIXNU_UI *Ui, IN CONST UNIXNU_CONFIG *Config, IN UINTN TargetIndex, IN INTN RemainingMs, IN INTN TotalMs);
INTN UniXNUUiModernHitTest (IN UNIXNU_UI *Ui, IN CONST UNIXNU_CONFIG *Config, IN UINTN X, IN UINTN Y);
VOID UniXNUUiModernDrawBootSplash (IN UNIXNU_UI *Ui, IN CONST UNIXNU_ENTRY *Entry);

#endif
