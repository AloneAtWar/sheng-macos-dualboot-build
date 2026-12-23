/** @file
  Mistake-proof single-finger tap state machine for UniXNU tablet boot menu.

  Trigger rules:
    - Actions fire strictly on finger-up release (never on press-down or hold).
    - Release must stay on the same hit target as press-down; sliding off cancels.
    - 150 ms post-release debounce prevents accidental double-fire from bounce
      or prolonged finger hold.
    - Tap unselected entry -> UniXNUTouchSelect
    - Tap already-selected entry -> UniXNUTouchBoot
    - Tap blank background (hit < 0) -> UniXNUTouchPause

  Shared verbatim between UniXNULib/Menu.c and host unit tests.

  Copyright (c) 2026, AloneAtWar / sheng-macos-dualboot contributors.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef UNIXNU_UI_TOUCH_STATE_H_
#define UNIXNU_UI_TOUCH_STATE_H_

#define UNIXNU_TOUCH_DEBOUNCE_MS  150U

typedef enum {
  UniXNUTouchNone = 0,
  UniXNUTouchSelect,
  UniXNUTouchBoot,
  UniXNUTouchPause
} UNIXNU_TOUCH_ACTION;

typedef struct {
  BOOLEAN  Down;
  BOOLEAN  IgnoredDown;
  INTN     PressHit;
  INTN     LastHit;
  UINTN    DebounceMs;
} UNIXNU_TOUCH_TAP_STATE;

STATIC
VOID
UniXNUTouchInit (
  OUT UNIXNU_TOUCH_TAP_STATE  *State
  )
{
  if (State == NULL) {
    return;
  }

  State->Down        = FALSE;
  State->IgnoredDown = FALSE;
  State->PressHit    = -1;
  State->LastHit     = -1;
  State->DebounceMs  = 0U;
}

STATIC
VOID
UniXNUTouchTick (
  IN OUT UNIXNU_TOUCH_TAP_STATE  *State,
  IN     UINTN                   ElapsedMs
  )
{
  if ((State == NULL) || (State->DebounceMs == 0U)) {
    return;
  }

  if (ElapsedMs >= State->DebounceMs) {
    State->DebounceMs = 0U;
  } else {
    State->DebounceMs -= ElapsedMs;
  }
}

STATIC
UNIXNU_TOUCH_ACTION
UniXNUTouchStep (
  IN OUT UNIXNU_TOUCH_TAP_STATE  *State,
  IN     BOOLEAN                 IsDown,
  IN     INTN                    Hit,
  IN     UINTN                   CurrentSelected,
  IN     UINTN                   EntryCount,
  OUT    UINTN                   *TargetOut OPTIONAL
  )
{
  if (TargetOut != NULL) {
    *TargetOut = CurrentSelected;
  }

  if (State == NULL) {
    return UniXNUTouchNone;
  }

  if (IsDown) {
    if (!State->Down && !State->IgnoredDown) {
      if (State->DebounceMs > 0U) {
        State->IgnoredDown = TRUE;
        return UniXNUTouchNone;
      }

      State->Down     = TRUE;
      State->PressHit = Hit;
      State->LastHit  = Hit;
    } else if (State->Down) {
      State->LastHit = Hit;
    }

    return UniXNUTouchNone;
  }

  //
  // Finger up / release.
  //
  if (State->IgnoredDown) {
    State->IgnoredDown = FALSE;
    return UniXNUTouchNone;
  }

  if (!State->Down) {
    return UniXNUTouchNone;
  }

  State->Down = FALSE;
  if ((Hit != State->PressHit) || (State->LastHit != State->PressHit)) {
    return UniXNUTouchNone;
  }

  State->DebounceMs = UNIXNU_TOUCH_DEBOUNCE_MS;
  if (State->PressHit < 0) {
    return UniXNUTouchPause;
  }

  if ((UINTN)State->PressHit < EntryCount) {
    if (TargetOut != NULL) {
      *TargetOut = (UINTN)State->PressHit;
    }

    if ((UINTN)State->PressHit == CurrentSelected) {
      return UniXNUTouchBoot;
    }

    return UniXNUTouchSelect;
  }

  return UniXNUTouchNone;
}

#endif
