/* Included after extracted production poll/reconcile functions by the driver.
 * All created windows are off-screen and NOACTIVATE; no user HWND is changed.
 * Foreground decision input is simulated, native visibility/z-order is real. */
static int failures;
#define CHECK(x, label) do { if (!(x)) { fprintf(stderr, "FAIL %s\n", label); failures++; } } while (0)
static HWND make_private_window(void) {
  return CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"STATIC", L"",
      WS_POPUP, -32000, -32000, 32, 32, NULL, NULL, GetModuleHandleW(NULL), NULL);
}
static BOOL above(HWND popup, HWND other) {
  for (HWND cursor = GetWindow(popup, GW_HWNDPREV); cursor;
       cursor = GetWindow(cursor, GW_HWNDPREV)) if (cursor == other) return FALSE;
  return TRUE;
}
int main(void) {
  HDESK original_desktop = GetThreadDesktop(GetCurrentThreadId());
  wchar_t desktop_name[80];
  swprintf(desktop_name, 80, L"SumiRegistrationTest-%lu-%llu",
           GetCurrentProcessId(), GetTickCount64());
  HDESK desktop = CreateDesktopW(desktop_name, NULL, NULL, 0, GENERIC_ALL, NULL);
  if (!desktop || !SetThreadDesktop(desktop)) {
    fprintf(stderr, "UNKNOWN private test desktop unavailable error=%lu\n", GetLastError());
    if (desktop) CloseDesktop(desktop);
    return 2;
  }
  HWND foreground_before = real_foreground();
  HWND owner = make_private_window(), popup = make_private_window();
  HWND unrelated = make_private_window(), competitor = make_private_window();
  CHECK(owner && popup && unrelated && competitor, "private windows created");
  App app = {0}; app.candidate_window = popup; app.state_line = "same registration";
  simulated_foreground = owner;
  registration_focus_observe(&registration_focus, TRUE, FALSE,
      owner, GetCurrentProcessId(), owner);
  registration_focus_observe(&registration_focus, FALSE, TRUE, NULL, 0, owner);
  schedule_poll(&app);
  CHECK(IsWindowVisible(popup), "unchanged registration repairs hidden popup");
  unsigned first = positions;
  for (int i = 0; i < 1000; ++i) schedule_poll(&app);
  CHECK(positions == first, "1000 unchanged visible polls do not raise");
  simulated_foreground = unrelated;
  schedule_poll(&app);
  ShowWindow(popup, SW_HIDE);
  schedule_poll(&app);
  CHECK(!IsWindowVisible(popup) && positions == first, "unrelated app suppresses show");
  simulated_foreground = owner;
  schedule_poll(&app);
  CHECK(IsWindowVisible(popup), "owner return repairs visibility");
  real_position(competitor, HWND_TOPMOST, 0, 0, 0, 0,
      SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
  CHECK(!above(popup, competitor), "native z-order negative calibrated");
  simulated_foreground = unrelated; schedule_poll(&app);
  simulated_foreground = owner; schedule_poll(&app);
  CHECK(above(popup, competitor), "owner return repairs actual z-order");
  real_position(owner, HWND_TOPMOST, 0, 0, 0, 0,
      SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
  /* Force a visible-behind-owner control even if the window manager protects
   * the previous topmost order on an inactive desktop. */
  real_position(popup, HWND_BOTTOM, 0, 0, 0, 0,
      SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
  CHECK(!above(popup, owner), "same-foreground owner-above negative calibrated");
  schedule_poll(&app);
  CHECK(above(popup, owner), "same-foreground visible popup repaired above owner");
  first = positions;
  real_position(competitor, HWND_TOPMOST, 0, 0, 0, 0,
      SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
  schedule_poll(&app);
  CHECK(positions == first, "unrelated overlay alone does not trigger a raise");
  CHECK(real_foreground() == foreground_before, "foreground HWND unchanged");
  CHECK(bad_flags == 0, "every repair uses NOACTIVATE SHOWWINDOW NOMOVE NOSIZE");
  ShowWindow(popup, SW_HIDE);
  fail_position = TRUE;
  schedule_poll(&app);
  first = positions;
  for (int i = 0; i < 100; ++i) schedule_poll(&app);
  CHECK(positions == first, "native failure retries are throttled");
  fail_position = FALSE;
  registration_focus.retry_after = 0;
  schedule_poll(&app);
  CHECK(IsWindowVisible(popup), "retry can repair visibility");
  first = positions;
  registration_focus_observe(&registration_focus, FALSE, FALSE, NULL, 0, owner);
  ShowWindow(popup, SW_HIDE); schedule_poll(&app);
  CHECK(!IsWindowVisible(popup) && positions == first, "registration exit suppresses show");
  registration_focus_observe(&registration_focus, TRUE, FALSE, NULL, 0, owner);
  registration_focus_observe(&registration_focus, FALSE, TRUE, NULL, 0, owner);
  schedule_poll(&app);
  CHECK(!IsWindowVisible(popup) && positions == first, "unknown ownership fails closed");
  registration_focus_observe(&registration_focus, TRUE, FALSE,
      owner, GetCurrentProcessId() + 1, owner);
  registration_focus_observe(&registration_focus, FALSE, TRUE, NULL, 0, owner);
  schedule_poll(&app);
  CHECK(positions == first, "owner PID mismatch fails closed");
  registration_focus_observe(&registration_focus, TRUE, FALSE,
      owner, GetCurrentProcessId(), owner);
  registration_focus_observe(&registration_focus, FALSE, TRUE, NULL, 0, owner);
  DestroyWindow(owner); schedule_poll(&app);
  CHECK(positions == first, "destroyed owner fails closed");
  DestroyWindow(popup); DestroyWindow(unrelated); DestroyWindow(competitor);
  printf("registration-focus failures=%d positions=%u polls=%u foreground_unchanged=%d\n",
      failures, positions, polls, real_foreground() == foreground_before);
  SetThreadDesktop(original_desktop);
  CloseDesktop(desktop);
  return failures ? 1 : 0;
}
