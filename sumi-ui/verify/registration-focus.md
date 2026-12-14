# Registration popup reconciliation

The registration line uses the existing candidate HWND. Unchanged engine state
must not prevent repairing its visibility or stacking after the editor returns.
The poll's scheduling boundary performs native reconciliation independently of
state/layout deduplication. It does not rebuild GTK rows or measure text.

Ownership is latched only during preedit/candidate state when the stable TSF
caret snapshot's process ID matches the current foreground process. The exact
foreground HWND and PID are retained into registration. An unknown owner, a
destroyed/reused HWND with a different PID, an iconic owner, or an unrelated
foreground window suppresses reconciliation. Mouse/caret fallback positions do
not establish ownership. Registration exit clears the retained context.

A repair occurs only on return to the exact owner, a hidden popup while that
owner is foreground, or a bounded native z-order walk proving that owner is
above the popup. Other overlays alone do not trigger a raise. Native repairs
use NOACTIVATE, SHOWWINDOW, NOMOVE and NOSIZE. Failed native calls are throttled
for 250 ms; unchanged visible/ordered state causes no SetWindowPos calls.

## Verification

Set `MINGW_BIN` to a MinGW toolchain directory, then run from the repository:

```powershell
python sumi-ui/verify/verify-registration-focus.py --baseline PATH_TO_SEEDED_MAIN_C
```

The driver extracts the actual baseline/current enclosing production poll
functions. Only GTK handle conversion and foreground decision input are faked.
The same production registration helper uses real native HWNDs, visibility,
z-order and SetWindowPos. Every fixture runs on its own hidden desktop created
with CreateDesktop/SetThreadDesktop, never SwitchDesktop. No user window is
activated or modified. Both the intended hidden-popup and visible-behind-owner
checks must fail on the original production path. The candidate also checks
1000 unchanged polls, unrelated foreground/overlay suppression, registration
exit, unknown/mismatched/destroyed ownership, failure throttling and unchanged
foreground HWND.

This fixture does not prove the user's actual stacking cause or a real focus
return: foreground eligibility is injected because activating a client on the
active desktop is outside this test's scope. The z-order walk is bounded to 64
predecessors. An owner farther away is not assumed to be above the popup. An
episode that never supplied a verified active caret context remains unknown
and receives no additional reconciliation. Deployed end-to-end validation is
still required.
