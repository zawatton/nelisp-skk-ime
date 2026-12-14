"""Calibrate baseline/current enclosing production poll paths in private native fixtures."""
import argparse
import os
from pathlib import Path
import subprocess
import shutil

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--baseline", type=Path, required=True)
args = parser.parse_args()
root = Path(__file__).resolve().parents[2]
out = root / "target/registration-focus"
out.mkdir(parents=True, exist_ok=True)


def function(source, name):
    start = source.index("static void " + name + "(")
    opening = source.index("{", start)
    depth = 1
    end = opening + 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end]


prefix = r'''
#include <windows.h>
#include <stdio.h>
static unsigned positions, polls, bad_flags;
static BOOL fail_position;
static HWND simulated_foreground;
static HWND real_foreground(void) { return GetForegroundWindow(); }
static BOOL real_position(HWND w, HWND after, int x, int y, int cx, int cy, UINT flags) {
  return SetWindowPos(w, after, x, y, cx, cy, flags);
}
static BOOL tracked_position(HWND w, HWND after, int x, int y, int cx, int cy, UINT flags) {
  positions++;
  if (flags != (SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE|SWP_SHOWWINDOW)) bad_flags++;
  if (fail_position) return FALSE;
  return real_position(w, after, x, y, cx, cy, flags);
}
#define SetWindowPos tracked_position
#include "registration-focus.h"
#define GetForegroundWindow() simulated_foreground
typedef int gboolean;
typedef unsigned guint;
typedef void GdkSurface;
#define GTK_NATIVE(x) (x)
#define GDK_IS_WIN32_SURFACE(x) (1)
#define gtk_native_get_surface(x) (x)
#define gdk_win32_surface_get_handle(x) ((HWND)(x))
#define SKKUI_STATE_MIRROR_INTERVAL_MS 16
#define SKKUI_POLL_INTERVAL_MS 500
#define SKKUI_HIDDEN_POLL_INTERVAL_MS 2000
static RegistrationFocus registration_focus;
typedef struct { HWND candidate_window;
  const char *state_line; struct { int mode_indicator; } settings; } App;
static int on_poll_tick(void *x) { (void)x; return 0; }
static void g_timeout_add(unsigned interval, void *callback, App *app) {
  (void)interval; (void)callback; (void)app; polls++;
}
'''
current = (root / "sumi-ui/indicator/main.c").read_text(encoding="utf-8")
fixture = (root / "sumi-ui/verify/registration-focus-test.c").read_text(encoding="utf-8")
compiler = (str(Path(os.environ["MINGW_BIN"]) / "gcc.exe")
            if os.environ.get("MINGW_BIN") else shutil.which("gcc"))
if not compiler:
    raise SystemExit("Set MINGW_BIN or put GNU gcc on PATH")
results = {}
for label, source in (("baseline", args.baseline.read_text(encoding="utf-8")), ("candidate", current)):
    reconcile = function(source, "app_reconcile_registration_window") if "static void app_reconcile_registration_window(" in source else ""
    code = prefix + reconcile + function(source, "schedule_poll") + fixture
    path = out / (label + ".c")
    path.write_text(code, encoding="utf-8")
    binary = out / (label + ".exe")
    subprocess.run([str(compiler), "-Wall", "-Wextra", "-Werror", "-I", str(root / "sumi-ui/indicator"), str(path), "-luser32", "-o", str(binary)], check=True, timeout=180)
    result = subprocess.run([str(binary)], capture_output=True, timeout=180)
    (out / (label + ".log")).write_bytes(result.stdout + result.stderr)
    results[label] = result.returncode
    if label == "baseline":
        for marker in (b"FAIL unchanged registration repairs hidden popup",
                       b"FAIL same-foreground visible popup repaired above owner"):
            if marker not in result.stderr:
                raise SystemExit("Baseline did not expose the intended production-path defect")
    if b"foreground_unchanged=1" not in result.stdout:
        raise SystemExit("Private native fixture did not preserve foreground")
    print(label, result.returncode, result.stdout.decode().strip())
if results != {"baseline": 1, "candidate": 0}:
    raise SystemExit("Expected genuine baseline red and candidate green")
