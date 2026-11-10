/* Registration popup reconciliation; native window glue, no input activation. */
#pragma once
#include <windows.h>

typedef struct {
  HWND owner;
  DWORD owner_pid;
  HWND previous_foreground;
  BOOL registration;
  ULONGLONG retry_after;
} RegistrationFocus;

static inline void registration_focus_observe(RegistrationFocus *state, BOOL active,
    BOOL registration, HWND verified_foreground, DWORD verified_pid, HWND foreground) {
  if (!registration) {
    if (active && verified_foreground && verified_pid) {
      state->owner = verified_foreground;
      state->owner_pid = verified_pid;
    } else {
      state->owner = NULL;
      state->owner_pid = 0;
    }
  }
  if (!state->registration || !registration) state->previous_foreground = foreground;
  state->registration = registration;
  if (!registration) state->retry_after = 0;
}

static inline BOOL registration_focus_owner_above(HWND popup, HWND owner) {
  HWND cursor = GetWindow(popup, GW_HWNDPREV);
  /* Only the verified owner is relevant; unrelated topmost overlays alone
   * never trigger a raise. Cap native queries even for pathological desktops. */
  for (unsigned count = 0; cursor && count < 64; ++count) {
    if (cursor == owner) return TRUE;
    cursor = GetWindow(cursor, GW_HWNDPREV);
  }
  return FALSE;
}

/* The caller supplies the actual foreground snapshot. Tests can supply only
 * their own private owner without activating any real user window. */
static inline int registration_focus_reconcile(RegistrationFocus *state, HWND popup,
    HWND foreground, ULONGLONG now) {
  const HWND previous = state->previous_foreground;
  state->previous_foreground = foreground;
  if (!state->registration || !state->owner || foreground != state->owner ||
      !IsWindow(state->owner) || IsIconic(state->owner) || !IsWindow(popup)) return 0;
  DWORD owner_pid = 0;
  GetWindowThreadProcessId(state->owner, &owner_pid);
  if (owner_pid != state->owner_pid || now < state->retry_after) return 0;
  if (previous == foreground && IsWindowVisible(popup) &&
      !registration_focus_owner_above(popup, state->owner)) return 0;
  if (!SetWindowPos(popup, HWND_TOPMOST, 0, 0, 0, 0,
                    SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW)) {
    state->retry_after = now + 250;
    return -1;
  }
  state->retry_after = 0;
  return 1;
}
