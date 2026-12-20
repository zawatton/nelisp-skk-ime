/* main.c -- sumi-skk-ui: CorvusSKK-style mode indicator + settings window
 * for nelisp-skk-ime.
 *
 * Copyright (C) 2026 nelisp-skk-ime contributors
 *
 * This program is free software: you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation, either version 3 of
 * the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be
 * useful, but WITHOUT ANY WARRANTY; without even the implied
 * warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 * PURPOSE.  See the GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 *
 * GTK/Cairo/Win32 primitives and resident indicator surfaces.
 * Settings pages, callbacks, engine selection, Apply and load/save policy
 * are NeLisp AOT modules: settings-window.el, settings-logic.el,
 * text-logic.el. Native layout contracts are checked in settings-abi.inc.
 */

#define WIN32_LEAN_AND_MEAN
#include <stdarg.h>
#include <stddef.h>

#include <windows.h>

#include <gtk/gtk.h>
#include <gdk/win32/gdkwin32.h>
#include <pango/pangocairo.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "pipe-client.h"
#include "settings.h"
#include "text-settings.h"
#include "rules-settings.h"
#include "editor-settings.h"
#include "theme-settings.h"
#include "registration-focus.h"
#include "candidate-viewport.h"

/* ------------------------------------------------------------------ */
/* Decision logic, compiled from indicator/mode-logic.el by build.el's
 * `nelisp-aot-compile-to-object' call and linked in as mode-logic.o.
 * Every symbol below is a plain Win64-ABI-shaped (see nelisp-aot-
 * compiler.el: COFF/x86_64 output binds --abi to 'win64) C function
 * taking/returning int64_t, exactly like any other extern C function;
 * there is nothing NeLisp-specific about the call site here. See mode-
 * logic.el's own header comment for the full MODE/PREVIOUS_BASE/
 * COLORS_PTR contract these implement. */
extern int64_t skkui_color_for_configured(int64_t mode, int64_t previous_base,
                                          int64_t colors_ptr);
extern int64_t skkui_base_label(int64_t mode);
extern int64_t skkui_label_for(int64_t mode, int64_t previous_base);
extern int64_t skkui_composing_marker(int64_t mode);
extern int64_t skkui_menu_visible(int64_t mode);
extern int64_t skkui_menu_item_keycode(int64_t item);

/* ------------------------------------------------------------------ */
/* Mode encoding shared with mode-logic.el's header comment. */
enum {
  MODE_HIRAGANA = 0,
  MODE_KATAKANA = 1,
  MODE_WIDE_LATIN = 2,
  MODE_LATIN = 3,
  MODE_PREEDIT = 4,
  MODE_CANDIDATE = 5,
  MODE_ABBREV = 6,
  MODE_UNREACHABLE = 7,
};

static int64_t mode_from_token(const char *tok) {
  if (strcmp(tok, "hiragana") == 0) return MODE_HIRAGANA;
  if (strcmp(tok, "katakana") == 0) return MODE_KATAKANA;
  if (strcmp(tok, "wide-latin") == 0) return MODE_WIDE_LATIN;
  if (strcmp(tok, "latin") == 0) return MODE_LATIN;
  if (strcmp(tok, "preedit") == 0) return MODE_PREEDIT;
  if (strcmp(tok, "candidate") == 0) return MODE_CANDIDATE;
  if (strcmp(tok, "abbrev") == 0) return MODE_ABBREV;
  return MODE_UNREACHABLE;
}

static int is_base_mode(int64_t m) {
  return m != MODE_PREEDIT && m != MODE_CANDIDATE && m != MODE_UNREACHABLE;
}

/* Names used only for the stdout transition log (verify/verify.ps1
 * reads these). Independent of the glyphs drawn on screen
 * (draw_indicator() below), which come from skkui_*_label()/UTF-8 glyph
 * tables so the NeLisp module stays the single source of truth for what
 * the user sees. */
static const char *mode_log_name(int64_t m) {
  switch (m) {
    case MODE_HIRAGANA: return "hiragana";
    case MODE_KATAKANA: return "katakana";
    case MODE_WIDE_LATIN: return "wide-latin";
    case MODE_LATIN: return "latin";
    case MODE_PREEDIT: return "preedit";
    case MODE_CANDIDATE: return "candidate";
    case MODE_ABBREV: return "abbrev";
    default: return "unreachable";
  }
}

/* UTF-8 glyphs for the label codes skkui_base_label()/skkui_label_for()
 * return (0..5; see mode-logic.el's header comment). Kept here, not in
 * NeLisp, because these are literal string constants and object-mode
 * AOT compilation rejects any defun body that references one (see
 * nelisp-aot-compiler.el's `:object-mode-no-strings' gate) -- NeLisp
 * decides *which* label (an integer), main.c owns the literal glyph (a
 * rendering primitive). Labels are not registry-configurable (no such
 * column in the design doc's schema tables). */
static const char *label_glyph(int64_t label_code) {
  switch (label_code) {
    case 0: return "\xe3\x81\x82";             /* U+3042 あ */
    case 1: return "\xe3\x82\xa2";             /* U+30A2 ア */
    case 2: return "\xef\xbc\xa1";             /* U+FF21 Ａ (fullwidth A) */
    case 3: return "SKK";
    case 5: return "Ab";
    default: return "\xe2\x80\x95\xe2\x80\x95"; /* U+2015 U+2015 ―― */
  }
}

static const char *marker_glyph(int64_t marker_code) {
  switch (marker_code) {
    case 1: return "\xe2\x96\xbd"; /* U+25BD ▽ preedit */
    case 2: return "\xe2\x96\xbc"; /* U+25BC ▼ candidate */
    default: return "";
  }
}

/* ------------------------------------------------------------------ */
/* UTF-8 <-> UTF-16 helpers for the settings window's text entries
 * (Settings' string fields are wchar_t[] for direct registry I/O;
 * GtkEditable's text is always UTF-8). Cast wchar_t* <-> gunichar2* is
 * safe on Windows: both are 16-bit UTF-16 code units there. */

void utf8_to_wide(const char *utf8, wchar_t *out, size_t out_cap) {
  glong written = 0;
  gunichar2 *wide = g_utf8_to_utf16(utf8, -1, NULL, &written, NULL);
  if (wide) {
    size_t n = (size_t)written < out_cap - 1 ? (size_t)written : out_cap - 1;
    memcpy(out, wide, n * sizeof(wchar_t));
    out[n] = L'\0';
    g_free(wide);
  } else {
    out[0] = L'\0';
  }
}

char *wide_to_utf8_alloc(const wchar_t *wide) {
  char *utf8 = g_utf16_to_utf8((const gunichar2 *)wide, -1, NULL, NULL, NULL);
  return utf8 ? utf8 : g_strdup("");
}

/* ------------------------------------------------------------------ */
/* App state. */

typedef struct CandidateProfile CandidateProfile;
typedef struct {
  guint rows_created, text_updates, style_updates, measures, positions;
  guint notifications, idle_reads, apply_calls;
  gint64 measure_us;
} CandidateCounters;

static CandidateProfile *candidate_profile;
static CandidateCounters candidate_counters;
/* One resident App per process. Keep the view sidecar outside App because
 * the settings AOT modules consume its existing, checked native ABI. */
static GtkWidget *candidate_rows[11]; /* registration, nine choices, overflow */
/* The resident popup is a singleton, like candidate_rows. Keep this outside
 * App so the settings AOT struct ABI remains byte-for-byte unchanged. */
static RegistrationFocus registration_focus;
/* Candidate viewport sidecars (also kept outside App for the same ABI reason).
 * hint: tallest measured candidate row in logical px, 0 until first measured.
 * last: the viewport the renderer most recently applied (profile oracle and
 * paging self-test read it).  override: test-only seam that replaces the
 * caret anchor and monitor work area; inactive in every product run. */
static guint candidate_row_height_hint;
static CandidateViewport candidate_view_last;
static struct {
  gboolean active;
  CandidateViewportRect work;
  POINT anchor;
} candidate_view_override;

typedef struct {
  GtkApplication *gtk_app;
  GtkWidget *window;          /* the indicator pill; NULL in --settings-only mode */
  GtkWidget *drawing_area;
  GtkWidget *candidate_window; /* Sumi-owned candidate list, below the pill */
  GtkWidget *candidate_box;
  GtkWidget *popover;
  GtkWidget *settings_window; /* NULL when no settings window is open */
  PipeClient pipe;
  Settings settings;
  int64_t mode;           /* last mode this process observed, incl. 7 */
  int64_t previous_base;  /* last *base* mode (never 4/5/7) */
  gboolean have_state;     /* FALSE until the first poll completes */
  gboolean settings_smoke;
  gboolean settings_smoke_failed;
  gboolean settings_only;  /* TRUE when launched with --settings: no pill, no poll */
  PangoFontDescription *label_font;
  GPtrArray *candidates;   /* UTF-8 strings decoded from STATE field 8 */
  int candidate_index;     /* zero-based selection; -1 when no list is open */
  gboolean registration_active;
  char *registration_reading;
  char *registration_text;
  char *registration_pending;
  int registration_cursor;
  char *last_state_reply;  /* suppress repeated STATUS redraw/reposition */
  HANDLE state_map;
  const volatile LONG *state_sequence;
  const char *state_line;
  LONG seen_state_sequence;
} App;

static void candidate_profile_received(App *app);
static void candidate_profile_applied(App *app);

static void app_log_transition(App *app, int64_t new_mode) {
  if (app->have_state && new_mode == app->mode) return;
  printf("MODE %s\n", mode_log_name(new_mode));
  fflush(stdout);
}

/* Applies a freshly observed MODE (from a STATUS poll or a menu-driven
 * CONTROL/KEY reply), updating previous_base per mode-logic.el's
 * contract (only base modes 0/1/2/3/6 become the new previous_base;
 * see mode-logic.el's header comment) and logging a transition line iff
 * the mode actually changed since the last observation. */
static void app_apply_mode(App *app, int64_t new_mode) {
  app_log_transition(app, new_mode);
  if (is_base_mode(new_mode)) app->previous_base = new_mode;
  app->mode = new_mode;
  app->have_state = TRUE;
  if (app->drawing_area) gtk_widget_queue_draw(app->drawing_area);
}

/* Parses a "STATE <mode> ..." reply (windows/src/engine_protocol.cpp's
 * ParseStateResponse documents the full 8-field grammar; the indicator
 * only needs field 1). Any other reply (an "ERR ..." token, or garbage)
 * maps to MODE_UNREACHABLE -- the "pipe unreachable or ERR" bucket makes
 * no distinction between the two from the display's point of view. */
static int64_t mode_from_state_reply(const char *reply) {
  if (strncmp(reply, "STATE ", 6) != 0) return MODE_UNREACHABLE;
  const char *field = reply + 6;
  const char *end = strchr(field, ' ');
  char token[64];
  size_t len = end ? (size_t)(end - field) : strlen(field);
  if (len >= sizeof(token)) len = sizeof(token) - 1;
  memcpy(token, field, len);
  token[len] = '\0';
  return mode_from_token(token);
}

/* STATE transports every Unicode scalar as six lowercase hexadecimal digits.
 * Keep this decoder beside the STATUS parser, independent of the TSF DLL. */
static char *utf8_from_state_hex(const char *hex) {
  if (hex == NULL || strcmp(hex, "-") == 0 || (strlen(hex) % 6) != 0)
    return g_strdup("");
  const size_t count = strlen(hex) / 6;
  char *out = g_malloc(count * 4 + 1);
  char *write = out;
  for (size_t i = 0; i < count; i++) {
    char scalar[7];
    memcpy(scalar, hex + i * 6, 6);
    scalar[6] = '\0';
    const gunichar codepoint = (gunichar)strtoul(scalar, NULL, 16);
    if (!g_unichar_validate(codepoint)) continue;
    write += g_unichar_to_utf8(codepoint, write);
  }
  *write = '\0';
  return out;
}

static void app_apply_state_reply(App *app, const char *reply);

/* Resolve the focused application's native text caret in screen
 * coordinates. This is read-only Win32 state and never enters the IME
 * engine mutex. Custom-rendered applications do not always publish a
 * system caret, so retain the mouse position strictly as a fallback. */
typedef struct {
  volatile LONG sequence;
  RECT rect;
  DWORD process_id;
} SharedImeCaret;

static gboolean get_tsf_input_context(POINT *anchor, HWND *owner, DWORD *owner_pid) {
  static HANDLE caret_map = NULL;
  static const SharedImeCaret *caret_view = NULL;
  if (caret_view == NULL) {
    caret_map = OpenFileMappingW(FILE_MAP_READ, FALSE,
                                 L"Local\\ddskk-ime-caret-v1");
    if (caret_map == NULL) return FALSE;
    caret_view = (const SharedImeCaret *)MapViewOfFile(
        caret_map, FILE_MAP_READ, 0, 0, sizeof(SharedImeCaret));
    if (caret_view == NULL) {
      CloseHandle(caret_map);
      caret_map = NULL;
      return FALSE;
    }
  }
  const LONG before = caret_view->sequence;
  if (before == 0 || (before & 1)) return FALSE;
  const RECT rect = caret_view->rect;
  const DWORD process_id = caret_view->process_id;
  MemoryBarrier();
  const LONG after = caret_view->sequence;
  if (before != after || (after & 1)) return FALSE;

  const HWND foreground = GetForegroundWindow();
  DWORD foreground_process_id = 0;
  if (foreground == NULL) return FALSE;
  GetWindowThreadProcessId(foreground, &foreground_process_id);
  if (process_id == 0 || process_id != foreground_process_id) return FALSE;
  anchor->x = rect.left;
  anchor->y = rect.bottom;
  if (owner != NULL) *owner = foreground;
  if (owner_pid != NULL) *owner_pid = foreground_process_id;
  return TRUE;
}

static gboolean get_tsf_input_anchor(POINT *anchor) {
  return get_tsf_input_context(anchor, NULL, NULL);
}

static gboolean get_input_anchor(POINT *anchor) {
  if (get_tsf_input_anchor(anchor)) return TRUE;
  const HWND foreground = GetForegroundWindow();
  const DWORD thread_id = foreground != NULL
      ? GetWindowThreadProcessId(foreground, NULL) : 0;
  GUITHREADINFO info;
  memset(&info, 0, sizeof(info));
  info.cbSize = sizeof(info);
  if (thread_id != 0 && GetGUIThreadInfo(thread_id, &info) &&
      info.hwndCaret != NULL) {
    POINT caret_bottom = {info.rcCaret.left, info.rcCaret.bottom};
    if (ClientToScreen(info.hwndCaret, &caret_bottom)) {
      *anchor = caret_bottom;
      return TRUE;
    }
  }
  return GetCursorPos(anchor);
}

/* The emoji font also has U+25B6, as a blue button.  Draw the selection
 * marker with the Japanese UI font instead, so it stays a plain black
 * triangle.  Unselected rows start with three spaces, also three bytes,
 * so one fixed range serves both and survives every text update. */
static void candidate_row_marker_font(GtkWidget *row) {
  PangoAttrList *attributes = pango_attr_list_new();
  PangoAttribute *family = pango_attr_family_new("Yu Gothic UI");
  family->start_index = 0;
  family->end_index = strlen("▶");
  pango_attr_list_insert(attributes, family);
  gtk_label_set_attributes(GTK_LABEL(row), attributes);
  pango_attr_list_unref(attributes);
}

static void candidate_rows_init(App *app) {
  for (guint i = 0; i < G_N_ELEMENTS(candidate_rows); ++i) {
    GtkWidget *row = gtk_label_new(i == 10 ? "…" : "");
    candidate_rows[i] = row;
    candidate_counters.rows_created++;
    gtk_label_set_xalign(GTK_LABEL(row), 0.0f);
    gtk_widget_set_margin_start(row, i == 0 ? 6 : 10);
    if (i != 10) {
      gtk_widget_set_margin_end(row, i == 0 ? 6 : 14);
      gtk_widget_set_margin_top(row, 3);
      gtk_widget_set_margin_bottom(row, 3);
    }
    if (i >= 1 && i <= 9) candidate_row_marker_font(row);
    gtk_widget_set_visible(row, FALSE);
    gtk_box_append(GTK_BOX(app->candidate_box), row);
  }
}

static void candidate_row_text(GtkWidget *row, const char *text) {
  if (!strcmp(gtk_label_get_text(GTK_LABEL(row)), text)) return;
  gtk_label_set_text(GTK_LABEL(row), text);
  candidate_counters.text_updates++;
}

static void candidate_row_selected(GtkWidget *row, gboolean selected) {
  if (gtk_widget_has_css_class(row, "heading") == selected) return;
  if (selected) gtk_widget_add_css_class(row, "heading");
  else gtk_widget_remove_css_class(row, "heading");
  candidate_counters.style_updates++;
}

/* One candidate row's height before anything was measured: font metrics plus
 * the 3px margins, with slack for taller CJK fallback glyphs.  Only reached
 * until the first real measurement (candidate_row_height_learn). */
static int candidate_row_height_estimate(void) {
  if (candidate_row_height_hint > 0) return (int)candidate_row_height_hint;
  PangoContext *context = gtk_widget_get_pango_context(candidate_rows[1]);
  PangoFontMetrics *metrics = pango_context_get_metrics(context, NULL, NULL);
  const int units = pango_font_metrics_get_ascent(metrics) +
                    pango_font_metrics_get_descent(metrics);
  pango_font_metrics_unref(metrics);
  return (units + PANGO_SCALE - 1) / PANGO_SCALE + 6 + 4;
}

/* Remember the tallest visible candidate row (margins included) so the next
 * capacity decision uses real font/DPI numbers.  Pure measurement, no
 * allocation. */
static void candidate_row_height_learn(guint shown) {
  int tallest = 0;
  for (guint i = 0; i < shown; ++i) {
    int min_h = 0, nat_h = 0;
    gtk_widget_measure(candidate_rows[i + 1], GTK_ORIENTATION_VERTICAL, -1,
                       &min_h, &nat_h, NULL, NULL);
    tallest = MAX(tallest, MAX(min_h, nat_h));
  }
  if (tallest > 0) candidate_row_height_hint = (guint)tallest;
}

/* Show the VIEW page in the cached rows.  Row text/selection setters skip
 * unchanged values, so a repeat page costs no GTK work. */
static void candidate_rows_apply(App *app, const CandidateViewport *view) {
  for (guint i = 0; i < CANDIDATE_VIEWPORT_MAX_ROWS; i++) {
    GtkWidget *row = candidate_rows[i + 1];
    if (i >= view->shown) {
      gtk_widget_set_visible(row, FALSE);
      candidate_row_selected(row, FALSE);
      continue;
    }
    const char *candidate = g_ptr_array_index(app->candidates, view->first + i);
    const gboolean selected = (int)i == view->selected_row;
    /* STATE replies are bounded to 8192 bytes at every transport boundary;
     * six-digit scalar decoding shrinks that payload. Avoid one temporary
     * allocation per unchanged label on every selection move. */
    char text[8192];
    g_snprintf(text, sizeof(text), selected ? "▶ %u. %s" : "   %u. %s",
               i + 1, candidate);
    candidate_row_text(row, text);
    candidate_row_selected(row, selected);
    gtk_widget_set_visible(row, TRUE);
  }
  if (view->pages > 1) {
    char indicator[96];
    candidate_viewport_indicator(view, indicator, sizeof(indicator));
    candidate_row_text(candidate_rows[10], indicator);
    gtk_widget_set_visible(candidate_rows[10], TRUE);
  } else {
    gtk_widget_set_visible(candidate_rows[10], FALSE);
  }
  candidate_view_last = *view;
}

/* Observer chrome: never activated, never in Alt-Tab.  GDK recomputes the
 * extended style whenever it presents/maps the toplevel and dropped
 * WS_EX_TOOLWINDOW after the first show.  Veto that at the source: the window
 * procedure of this one HWND forces both bits into every WM_STYLECHANGING of
 * the extended style (same thread, no message pumping, no focus change).
 * candidate_chrome_apply() additionally restores them if they are missing. */
#define CANDIDATE_CHROME_EXSTYLE (WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW)
static const wchar_t candidate_chrome_property[] = L"SumiCandidateOriginalProc";

static LRESULT CALLBACK candidate_chrome_proc(HWND hwnd, UINT message, WPARAM wparam,
                                              LPARAM lparam) {
  const WNDPROC original = (WNDPROC)GetPropW(hwnd, candidate_chrome_property);
  if (message == WM_STYLECHANGING && (int)wparam == GWL_EXSTYLE && lparam != 0)
    ((LPSTYLESTRUCT)lparam)->styleNew |= CANDIDATE_CHROME_EXSTYLE;
  const LRESULT result = original ? CallWindowProcW(original, hwnd, message, wparam, lparam)
                                 : DefWindowProcW(hwnd, message, wparam, lparam);
  if (message == WM_NCDESTROY) RemovePropW(hwnd, candidate_chrome_property);
  return result;
}

static void candidate_chrome_apply(HWND hwnd) {
  if (hwnd == NULL) return;
  if (GetPropW(hwnd, candidate_chrome_property) == NULL) {
    const WNDPROC original = (WNDPROC)GetWindowLongPtrW(hwnd, GWLP_WNDPROC);
    if (original != NULL && original != candidate_chrome_proc) {
      if (SetPropW(hwnd, candidate_chrome_property, (HANDLE)original)) {
        SetLastError(0);
        if (SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)candidate_chrome_proc) == 0 &&
            GetLastError() != 0) {
          RemovePropW(hwnd, candidate_chrome_property);
          fprintf(stderr, "candidate chrome subclass failed: %lu\n", (unsigned long)GetLastError());
        }
      } else {
        fprintf(stderr, "candidate chrome property failed: %lu\n", (unsigned long)GetLastError());
      }
    }
  }
  const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
  if ((style & CANDIDATE_CHROME_EXSTYLE) != CANDIDATE_CHROME_EXSTYLE)
    SetWindowLongPtrW(hwnd, GWL_EXSTYLE, style | CANDIDATE_CHROME_EXSTYLE);
}

/* GTK measures and allocates in logical units; Win32 (SetWindowPos, work
 * areas, GetWindowRect) is in device pixels.  device = logical * scale. */
static double candidate_surface_scale(GdkSurface *surface) {
  if (surface == NULL) return 1.0;
#if GTK_CHECK_VERSION(4, 12, 0)
  return MAX(1.0, gdk_surface_get_scale(surface));
#else
  return MAX(1, gdk_surface_get_scale_factor(surface));
#endif
}

static int candidate_device_size(int logical, double scale) {
  return MAX(1, (int)(logical * scale + 0.5));
}

static int candidate_logical_size(GdkSurface *surface, int device) {
  const double scale = candidate_surface_scale(surface);
  return MAX(1, (int)((device + scale - 1.0) / scale));
}

/* Test-only diagnostics (candidate_view_override.active; never in product
 * runs): what GTK, GDK and Win32 each believe the popup size is, including the
 * native min/max track hints GDK publishes for the non-resizable window. */
static void candidate_sizing_trace(const char *phase, GtkWidget *window,
                                   int want_w, int want_h, int dev_w, int dev_h,
                                   int x, int y) {
  if (!candidate_view_override.active || window == NULL) return;
  GdkSurface *surface = gtk_native_get_surface(GTK_NATIVE(window));
  HWND hwnd = surface != NULL && GDK_IS_WIN32_SURFACE(surface)
      ? gdk_win32_surface_get_handle(surface) : NULL;
  int def_w = 0, def_h = 0, min_w = 0, nat_w = 0, min_h = 0, nat_h = 0;
  gtk_window_get_default_size(GTK_WINDOW(window), &def_w, &def_h);
  gtk_widget_measure(window, GTK_ORIENTATION_HORIZONTAL, -1, &min_w, &nat_w, NULL, NULL);
  gtk_widget_measure(window, GTK_ORIENTATION_VERTICAL,
                     MAX(gtk_widget_get_width(window), min_w), &min_h, &nat_h, NULL, NULL);
  RECT rect = {0}, client = {0};
  MINMAXINFO limits;
  memset(&limits, 0, sizeof(limits));
  if (hwnd != NULL) {
    GetWindowRect(hwnd, &rect);
    GetClientRect(hwnd, &client);
    SendMessageW(hwnd, WM_GETMINMAXINFO, 0, (LPARAM)&limits);
  }
  fprintf(stderr,
      "sizing-trace %s want=%dx%d(logical) dev=%dx%d at=%d,%d scale=%.2f "
      "default=%dx%d toplevel-min=%dx%d nat=%dx%d gtk-window=%dx%d gdk-surface=%dx%d "
      "hwnd=%ld,%ld-%ld,%ld client=%ldx%ld minmax{minTrack=%ldx%ld maxTrack=%ldx%ld maxSize=%ldx%ld}\n",
      phase, want_w, want_h, dev_w, dev_h, x, y, candidate_surface_scale(surface),
      def_w, def_h, min_w, min_h, nat_w, nat_h,
      gtk_widget_get_width(window), gtk_widget_get_height(window),
      surface ? gdk_surface_get_width(surface) : -1, surface ? gdk_surface_get_height(surface) : -1,
      (long)rect.left, (long)rect.top, (long)rect.right, (long)rect.bottom,
      (long)client.right, (long)client.bottom,
      (long)limits.ptMinTrackSize.x, (long)limits.ptMinTrackSize.y,
      (long)limits.ptMaxTrackSize.x, (long)limits.ptMaxTrackSize.y,
      (long)limits.ptMaxSize.x, (long)limits.ptMaxSize.y);
}

/* Deferred native placement.  Win32 GDK samples the CURRENT HWND rectangle
 * into the next layout whenever the window is moved/resized natively, and
 * passes it to GTK as the desired size; while the previous (fixed) min/max
 * hints are still published that feeds the old height back over the new GTK
 * default.  So the position/raise is NOT applied with the state: it is queued
 * on the window and applied once, from the next GTK after-paint, after the
 * queued GTK resize has negotiated the new size and hints.  One owned state
 * per GtkWindow (freed with it); the after-paint handler exists only while a
 * placement is pending and is bound to the window's lifetime. */
typedef struct {
  GdkFrameClock *clock;  /* weak; handler is connected only while pending */
  gulong handler;
  gboolean pending;
  gboolean updating;
  guint waits;
  int x, y, want_w, want_h, device_w, device_h;
  CandidateViewportRect work;
  POINT anchor;
} CandidatePlacement;
static const char candidate_placement_key[] = "sumi-candidate-placement";

static CandidatePlacement *candidate_placement_get(GtkWidget *window) {
  return g_object_get_data(G_OBJECT(window), candidate_placement_key);
}

static void candidate_placement_detach(CandidatePlacement *state) {
  if (state->clock != NULL) {
    if (state->updating) gdk_frame_clock_end_updating(state->clock);
    if (state->handler != 0 && g_signal_handler_is_connected(state->clock, state->handler))
      g_signal_handler_disconnect(state->clock, state->handler);
    g_object_remove_weak_pointer(G_OBJECT(state->clock), (gpointer *)&state->clock);
    state->clock = NULL;
  }
  state->handler = 0;
  state->updating = FALSE;
}

static void candidate_placement_free(gpointer data) {
  CandidatePlacement *state = data;
  candidate_placement_detach(state);
  g_free(state);
}

/* Forget a queued placement (the popup was hidden by a newer state). */
static void candidate_placement_cancel(GtkWidget *window) {
  CandidatePlacement *state = candidate_placement_get(window);
  if (state == NULL) return;
  state->pending = FALSE;
  candidate_placement_detach(state);
}

/* For the real-widget test: a position is still queued. */
static gboolean candidate_placement_pending(GtkWidget *window) {
  CandidatePlacement *state = candidate_placement_get(window);
  return state != NULL && state->pending;
}

/* Position + raise only; never size, never activation. */
static void candidate_placement_apply(CandidatePlacement *state, GtkWidget *window) {
  state->pending = FALSE;
  if (!gtk_widget_get_visible(window)) return; /* hidden meanwhile: stay hidden */
  GdkSurface *surface = gtk_native_get_surface(GTK_NATIVE(window));
  HWND hwnd = surface != NULL && GDK_IS_WIN32_SURFACE(surface)
      ? gdk_win32_surface_get_handle(surface) : NULL;
  if (hwnd == NULL || !IsWindow(hwnd)) return;
  candidate_chrome_apply(hwnd);
  /* Selected-row CSS can settle a few pixels larger after measurement.
   * Clamp the final native dimensions, rather than the earlier estimate. */
  RECT actual = {0};
  if (GetWindowRect(hwnd, &actual)) {
    int width = actual.right - actual.left, height = actual.bottom - actual.top;
    candidate_viewport_place(&state->work, state->anchor.x, state->anchor.y,
                             &width, &height, &state->x, &state->y);
  }
  SetWindowPos(hwnd, HWND_TOPMOST, state->x, state->y, 0, 0,
               SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_NOSIZE);
  candidate_counters.positions++;
  candidate_sizing_trace("placed", window, state->want_w, state->want_h,
                         state->device_w, state->device_h, state->x, state->y);
}

static void candidate_placement_run(GdkFrameClock *clock, GtkWidget *window) {
  CandidatePlacement *state = candidate_placement_get(window);
  if (state == NULL) return;
  if (!state->pending) { candidate_placement_detach(state); return; }
  /* GTK may need another layout frame after styles or a page shrink. Keep
   * the clock updating while pending; requesting the current after-paint
   * phase again alone does not guarantee another frame. */
  GdkSurface *surface = gtk_native_get_surface(GTK_NATIVE(window));
  HWND hwnd = surface && GDK_IS_WIN32_SURFACE(surface) ? gdk_win32_surface_get_handle(surface) : NULL;
  int dw = 0, dh = 0, min_w = 0, min_h = 0;
  gtk_window_get_default_size(GTK_WINDOW(window), &dw, &dh);
  gtk_widget_measure(window, GTK_ORIENTATION_HORIZONTAL, -1, &min_w, NULL, NULL, NULL);
  const int width = MAX(dw, min_w);
  gtk_widget_measure(window, GTK_ORIENTATION_VERTICAL, width, &min_h, NULL, NULL, NULL);
  const double scale = candidate_surface_scale(surface);
  RECT client = {0};
  if (state->waits++ < 8 && gtk_widget_get_visible(window) && hwnd && GetClientRect(hwnd, &client) &&
      (abs((int)client.right - candidate_device_size(width, scale)) > 1 ||
       abs((int)client.bottom - candidate_device_size(MAX(dh, min_h), scale)) > 1)) {
    gdk_frame_clock_request_phase(clock, GDK_FRAME_CLOCK_PHASE_LAYOUT | GDK_FRAME_CLOCK_PHASE_PAINT);
    return;
  }
  candidate_placement_detach(state);
  candidate_placement_apply(state, window);
}

/* Queue (or update, coalescing within a frame) the latest position. */
static void candidate_placement_queue(GtkWidget *window, int x, int y,
                                      int want_w, int want_h, int device_w, int device_h,
                                      const CandidateViewportRect *work, POINT anchor) {
  CandidatePlacement *state = candidate_placement_get(window);
  if (state == NULL) {
    state = g_new0(CandidatePlacement, 1);
    g_object_set_data_full(G_OBJECT(window), candidate_placement_key, state,
                           candidate_placement_free);
  }
  state->x = x; state->y = y;
  state->work = *work; state->anchor = anchor;
  state->want_w = want_w; state->want_h = want_h;
  state->device_w = device_w; state->device_h = device_h;
  state->pending = TRUE;
  state->waits = 0;
  GdkFrameClock *clock = gtk_widget_get_frame_clock(window);
  if (clock == NULL) { /* not realized: no frame to wait for */
    candidate_placement_apply(state, window);
    return;
  }
  if (state->clock != clock) candidate_placement_detach(state);
  if (state->clock == NULL) {
    state->clock = clock;
    g_object_add_weak_pointer(G_OBJECT(clock), (gpointer *)&state->clock);
    state->handler = g_signal_connect_object(clock, "after-paint",
        G_CALLBACK(candidate_placement_run), window, 0);
    gdk_frame_clock_begin_updating(clock);
    state->updating = TRUE;
  }
  gdk_frame_clock_request_phase(clock, GDK_FRAME_CLOCK_PHASE_LAYOUT |
      GDK_FRAME_CLOCK_PHASE_PAINT | GDK_FRAME_CLOCK_PHASE_AFTER_PAINT);
}

static void app_refresh_candidate_window(App *app) {
  if (app->candidate_window == NULL || app->candidate_box == NULL) return;
  const gboolean registering = app->registration_active;
  const gboolean visible = registering ||
                           (app->mode == MODE_CANDIDATE &&
                            app->candidates->len > 0);
  if (!visible) {
    candidate_placement_cancel(app->candidate_window);
    gtk_widget_set_visible(app->candidate_window, FALSE);
    for (guint i = 0; i < G_N_ELEMENTS(candidate_rows); ++i)
      gtk_widget_set_visible(candidate_rows[i], FALSE);
    return;
  }
  /* Registration presents a focusable entry. Capture the editor caret
   * first, before GetForegroundWindow() would resolve Sumi itself. */
  POINT input_anchor = {0};
  const gboolean have_input_anchor = candidate_view_override.active
      ? (input_anchor = candidate_view_override.anchor, TRUE)
      : candidate_profile
      ? (input_anchor.x = 120, input_anchor.y = 120, TRUE)
      : get_input_anchor(&input_anchor);
  /* The monitor is resolved BEFORE any row is shown, so the page size can be
   * chosen for the available work height instead of clipping afterwards. */
  MONITORINFO monitor = {0};
  monitor.cbSize = sizeof(monitor);
  gboolean have_monitor = FALSE;
  if (have_input_anchor) {
    if (candidate_view_override.active) {
      monitor.rcWork.left = candidate_view_override.work.left;
      monitor.rcWork.top = candidate_view_override.work.top;
      monitor.rcWork.right = candidate_view_override.work.right;
      monitor.rcWork.bottom = candidate_view_override.work.bottom;
      have_monitor = TRUE;
    } else {
      have_monitor = GetMonitorInfoW(
          MonitorFromPoint(input_anchor, MONITOR_DEFAULTTONEAREST), &monitor);
    }
  }
  GdkSurface *candidate_surface = gtk_native_get_surface(GTK_NATIVE(app->candidate_window));
  const double scale = candidate_surface_scale(candidate_surface);
  /* Work area is device pixels; rows, measurement and paging are logical. */
  const int work_height = have_monitor ? (int)((monitor.rcWork.bottom - monitor.rcWork.top) / scale) : 0;
  if (registering) {
    const char *text = app->registration_text ? app->registration_text : "";
    const char *pending = app->registration_pending ? app->registration_pending : "";
    const glong chars = g_utf8_strlen(text, -1);
    const glong cursor = CLAMP(app->registration_cursor, 0, chars);
    const char *split = g_utf8_offset_to_pointer(text, cursor);
    char *before = g_strndup(text, split - text);
    /* Match CorvusSKK's single-line registration shape.  Its native
     * CandidateWindow measures this whole line on every update and sizes
     * the popup to text-height + margins; it is not a dialog. */
    char *display = g_strdup_printf("［登録］ %s：%s%s│%s",
        app->registration_reading ? app->registration_reading : "",
        before, pending, split);
    candidate_row_text(candidate_rows[0], display);
    g_free(display);
    g_free(before);
  }
  gtk_widget_set_visible(candidate_rows[0], registering);
  /* Page for the monitor: registration line, padding and (for a list that
   * needs paging) the range row come out of the work height first.  The
   * viewport then follows the global selection, so the highlighted row is
   * always on the page that is shown. */
  const int row_height = have_monitor && app->candidates->len > 0
      ? candidate_row_height_estimate() : 0;
  CandidateViewport view;
  candidate_viewport_compute(&view, app->candidates->len, app->candidate_index,
      candidate_viewport_capacity(app->candidates->len, work_height, row_height,
                                  (registering ? row_height : 0) + 2,
                                  row_height > 6 ? row_height - 6 : row_height));
  candidate_rows_apply(app, &view);
  /* A candidate list is an observer, never an input target.  In
   * particular, gtk_window_present() activates a GtkWindow on Windows;
   * that stole focus from the editor after every 500 ms STATUS poll and
   * made its arrow keys appear dead.  Show the already-realized tool
   * window without activation instead. */
  gtk_widget_set_visible(app->candidate_window, TRUE);
  if (candidate_surface != NULL && GDK_IS_WIN32_SURFACE(candidate_surface)) {
    HWND candidate_hwnd = gdk_win32_surface_get_handle(candidate_surface);
    if (have_monitor) {
      /* CorvusSKK's _CalcWindowRect measures the current registration line
       * or current candidate page and calls SetWindowPos with that exact
       * size every time.  GTK's default size is only an initial hint and
       * kept our old 250px window visually unchanged.  Measure the rebuilt
       * box now, so one candidate is one row and N candidates are N rows;
       * registration stays exactly one compact line unless nested
       * conversion candidates are present. */
      const int work_width = (int)((monitor.rcWork.right - monitor.rcWork.left) / scale);
      int width = 0, height = 0; /* logical, of the TOPLEVEL (CSS included) */
      for (guint pass = 0;; ++pass) {
        int min_width = 0, natural_width = 0;
        int min_height = 0, natural_height = 0;
        const gint64 measure_start = candidate_profile ? g_get_monotonic_time() : 0;
        candidate_counters.measures++;
        /* Measure the toplevel itself, not just candidate_box: the window's
         * own CSS border/padding is part of the size GTK will allocate. */
        gtk_widget_measure(app->candidate_window, GTK_ORIENTATION_HORIZONTAL, -1,
                           &min_width, &natural_width, NULL, NULL);
        width = MAX(min_width, natural_width);
        width = CLAMP(width, registering ? 72 : 96, MAX(96, work_width * 2 / 3));
        /* The 2/3 cap must never go below what the content can actually
         * lay out in; a narrower window invalidates the height below. */
        width = MAX(width, min_width);
        gtk_widget_measure(app->candidate_window, GTK_ORIENTATION_VERTICAL, width,
                           &min_height, &natural_height, NULL, NULL);
        height = MAX(min_height, natural_height);
        if (candidate_profile)
          candidate_counters.measure_us += g_get_monotonic_time() - measure_start;
        /* Learn the real row height; a wrong estimate (taller fallback
         * glyphs, scaling) is corrected here by paging again with measured
         * numbers instead of clipping the selected row.  Bounded: each pass
         * shrinks the page by at least one row. */
        candidate_row_height_learn(view.shown);
        if (height <= work_height || view.shown == 0 || view.capacity <= 1 ||
            pass >= CANDIDATE_VIEWPORT_MAX_ROWS)
          break;
        const int measured_row = (int)candidate_row_height_hint;
        unsigned smaller = candidate_viewport_capacity(app->candidates->len,
            work_height, measured_row, (registering ? measured_row : 0) + 2,
            measured_row > 6 ? measured_row - 6 : measured_row);
        if (smaller >= view.capacity) smaller = view.capacity - 1;
        candidate_viewport_compute(&view, app->candidates->len,
                                   app->candidate_index, smaller);
        candidate_rows_apply(app, &view);
      }
      int x = 0, y = 0;
      /* Place in device pixels (Win32 work area), keep the list on the same
       * monitor and off the taskbar. */
      int device_width = candidate_device_size(width, scale);
      int device_height = candidate_device_size(height, scale);
      const int want_width = width, want_height = height;
      const CandidateViewportRect work = {monitor.rcWork.left, monitor.rcWork.top,
                                          monitor.rcWork.right, monitor.rcWork.bottom};
      candidate_viewport_place(&work, input_anchor.x, input_anchor.y,
                               &device_width, &device_height, &x, &y);
      candidate_sizing_trace("pre-default", app->candidate_window, want_width, want_height,
                             device_width, device_height, x, y);
      /* GTK's requested toplevel size (logical) is the measured toplevel
       * size of the current page, so GTK's next configure agrees with the
       * native rectangle instead of restoring an older, taller one. */
      gtk_window_set_default_size(GTK_WINDOW(app->candidate_window),
                                 candidate_logical_size(candidate_surface, device_width),
                                 candidate_logical_size(candidate_surface, device_height));
      /* GDK may have rewritten the extended style since the last show. */
      candidate_chrome_apply(candidate_hwnd);
      /* Preserve the original raise within the topmost group on every
       * changed state, but not yet: GTK must negotiate the size first (see
       * the deferred native placement comment).  The queued GTK resize is
       * requested above; the native position follows from after-paint. */
      candidate_placement_queue(app->candidate_window, x, y, want_width, want_height,
                                device_width, device_height, &work, input_anchor);
      candidate_sizing_trace("queued", app->candidate_window, want_width,
                             want_height, device_width, device_height, x, y);
    }
  }
}

static void app_apply_state_reply(App *app, const char *reply) {
  if (candidate_profile) candidate_profile_received(app);
  /* STATUS is deliberately polled as a fallback, but a repeated reply is
   * not a new conversion event.  Rebuilding the list in that case moved an
   * open candidate window to the current mouse position, making it look as
   * though the window followed the cursor. */
  if (app->last_state_reply != NULL && strcmp(app->last_state_reply, reply) == 0) {
    if (candidate_profile) candidate_profile_applied(app);
    return;
  }
  g_free(app->last_state_reply);
  app->last_state_reply = g_strdup(reply);
  const gboolean registration_reply = g_str_has_prefix(reply, "STATE registration ");
  if (!registration_reply) app_apply_mode(app, mode_from_state_reply(reply));
  g_ptr_array_set_size(app->candidates, 0);
  app->candidate_index = -1;
  app->registration_active = registration_reply;
  /* Latch only a caret-verified active editor before registration. A mouse
   * fallback or same-PID window guess is not an ownership boundary. */
  POINT owner_anchor;
  HWND owner = NULL;
  DWORD owner_pid = 0;
  const gboolean active = !registration_reply &&
      (app->mode == MODE_PREEDIT || app->mode == MODE_CANDIDATE);
  if (active) get_tsf_input_context(&owner_anchor, &owner, &owner_pid);
  registration_focus_observe(&registration_focus, active, registration_reply,
                            owner, owner_pid, GetForegroundWindow());
  if (strncmp(reply, "STATE ", 6) == 0) {
    gchar **fields = g_strsplit(reply, " ", 9);
    if (registration_reply && fields[2] != NULL && fields[4] != NULL &&
        fields[5] != NULL && fields[8] != NULL) {
      app->registration_cursor = (int)g_ascii_strtoll(fields[2], NULL, 10);
      g_free(app->registration_text);
      g_free(app->registration_pending);
      g_free(app->registration_reading);
      app->registration_text = utf8_from_state_hex(fields[4]);
      app->registration_pending = utf8_from_state_hex(fields[5]);
      app->registration_reading = utf8_from_state_hex(fields[8]);
    }
    if (fields[6] != NULL && fields[7] != NULL && strcmp(fields[7], "-") != 0) {
      app->candidate_index = (int)g_ascii_strtoll(fields[6], NULL, 10);
      gchar **encoded = g_strsplit(fields[7], ",", -1);
      for (guint i = 0; encoded[i] != NULL; i++)
        g_ptr_array_add(app->candidates, utf8_from_state_hex(encoded[i]));
      g_strfreev(encoded);
    }
    g_strfreev(fields);
  }
  app_refresh_candidate_window(app);
  if (candidate_profile) candidate_profile_applied(app);
}

/* The host publishes each already-completed key transaction to this shared
 * snapshot.  Reading it never sends a request, so Sumi can react quickly
 * without entering the engine mutex or delaying the next keystroke. */
typedef struct {
  volatile LONG sequence;
  char line[8192];
} SharedImeState;

static void state_mirror_name(wchar_t *out, size_t capacity) {
  wchar_t pipe_name[256] = {0};
  const DWORD size = GetEnvironmentVariableW(L"DDSKK_PIPE_NAME", pipe_name,
                                               G_N_ELEMENTS(pipe_name));
  if (size == 0 || size >= G_N_ELEMENTS(pipe_name)) {
    wcsncpy(out, L"Local\\ddskk-ime-state-v1", capacity - 1);
    out[capacity - 1] = L'\0';
    return;
  }
  wchar_t suffix[256];
  wcsncpy(suffix, pipe_name, G_N_ELEMENTS(suffix) - 1);
  suffix[G_N_ELEMENTS(suffix) - 1] = L'\0';
  for (wchar_t *cursor = suffix; *cursor != L'\0'; ++cursor) {
    if (*cursor == L'\\' || *cursor == L'/') *cursor = L'_';
  }
  _snwprintf(out, capacity, L"Local\\ddskk-ime-state-v1-%ls", suffix);
  out[capacity - 1] = L'\0';
}

static gboolean app_read_state_mirror(App *app) {
  if (app->state_line == NULL) {
    wchar_t map_name[512];
    state_mirror_name(map_name, G_N_ELEMENTS(map_name));
    app->state_map = OpenFileMappingW(FILE_MAP_READ, FALSE, map_name);
    if (app->state_map == NULL) return FALSE;
    const SharedImeState *view = MapViewOfFile(app->state_map, FILE_MAP_READ,
                                                0, 0, sizeof(SharedImeState));
    if (view == NULL) {
      CloseHandle(app->state_map);
      app->state_map = NULL;
      return FALSE;
    }
    app->state_sequence = &view->sequence;
    app->state_line = view->line;
  }
  /* The view is FILE_MAP_READ. InterlockedCompareExchange is not a pure
   * load: when sequence is zero it attempts to write zero back, causing an
   * access violation on this read-only mapping. An aligned LONG load is
   * atomic on supported Windows targets; the barriers preserve the seqlock
   * ordering around the line copy. */
  const LONG before = *app->state_sequence;
  if (before == 0 || (before & 1) || before == app->seen_state_sequence) return FALSE;
  char reply[8192];
  memcpy(reply, app->state_line, sizeof(reply) - 1);
  reply[sizeof(reply) - 1] = '\0';
  MemoryBarrier();
  const LONG after = *app->state_sequence;
  if (before != after || (after & 1)) return FALSE;
  app->seen_state_sequence = after;
  app_apply_state_reply(app, reply);
  return TRUE;
}

/* ------------------------------------------------------------------ */
/* Rendering. */

/* Mode colours are persisted as Win32 COLORREF (0x00BBGGRR), shared with
 * the DLL and the settings dialog.  Cairo wants RGB channels, so do not
 * treat this as a conventional 0xRRGGBB integer: that swaps kana's red
 * and blue every time the pill redraws. */
static void set_source_from_colorref(cairo_t *cr, int64_t colorref) {
  const double r = (colorref & 0xff) / 255.0;
  const double g = ((colorref >> 8) & 0xff) / 255.0;
  const double b = ((colorref >> 16) & 0xff) / 255.0;
  cairo_set_source_rgb(cr, r, g, b);
}

static void draw_centered_pango(cairo_t *cr, PangoFontDescription *desc,
                                const char *utf8, int width, int height,
                                double r, double g, double b) {
  if (!utf8 || utf8[0] == '\0') return;
  PangoLayout *layout = pango_cairo_create_layout(cr);
  pango_layout_set_font_description(layout, desc);
  pango_layout_set_text(layout, utf8, -1);
  int text_w = 0, text_h = 0;
  pango_layout_get_pixel_size(layout, &text_w, &text_h);
  cairo_set_source_rgb(cr, r, g, b);
  cairo_move_to(cr, (width - text_w) / 2.0, (height - text_h) / 2.0);
  pango_cairo_show_layout(cr, layout);
  g_object_unref(layout);
}

/* Fills OUT (7 slots, see mode-logic.el's COLORS_PTR contract) from the
 * currently loaded Settings.  Implemented in indicator/colors.el.
 *
 * That module reads the struct by byte offset, because object-mode AOT
 * has no notion of a C struct.  The asserts below are what make those
 * literal offsets safe to write: get one wrong and the build stops here,
 * naming the field.  They are not decoration -- nothing else would catch
 * it, since settings.c's round-trip selftest compares a struct against
 * itself and a consistently wrong pair of offsets still passes it.
 *
 * Keep in step with colors.el's own offset table. */
_Static_assert(sizeof(wchar_t) == 2, "colors.el assumes 2-byte wchar_t");
_Static_assert(offsetof(Settings, color_kana) == 568,
               "colors.el: color_kana offset moved");
_Static_assert(offsetof(Settings, color_katakana) == 576,
               "colors.el: color_katakana offset moved");
_Static_assert(offsetof(Settings, color_wide_latin) == 584,
               "colors.el: color_wide_latin offset moved");
_Static_assert(offsetof(Settings, color_latin) == 592,
               "colors.el: color_latin offset moved");
_Static_assert(offsetof(Settings, color_abbrev) == 600,
               "colors.el: color_abbrev offset moved");
_Static_assert(sizeof(int64_t) == 8, "colors.el writes 8-byte slots");

void fill_configured_colors(const Settings *s, int64_t out[7]);

static void draw_indicator(GtkDrawingArea *area, cairo_t *cr, int width,
                           int height, gpointer user_data) {
  (void)area;
  App *app = (App *)user_data;
  const int64_t mode = app->have_state ? app->mode : MODE_UNREACHABLE;
  const int64_t prev = app->previous_base;

  int64_t colors[7];
  fill_configured_colors(&app->settings, colors);
  const int64_t rgb = skkui_color_for_configured(mode, prev, (int64_t)(intptr_t)colors);
  const int64_t label_code = skkui_label_for(mode, prev);
  const int64_t marker_code = skkui_composing_marker(mode);

  set_source_from_colorref(cr, rgb);
  cairo_paint(cr);

  /* Text color: near-white on every one of this app's default backgrounds
   * (red/green/purple/blue/gray are all dark/mid-saturation), matching
   * mode_indicator.cpp's own default for the same palette family. A
   * user-chosen pale override color from Phase 3's color pickers could
   * make white text hard to read -- unlike mode_indicator.cpp, this MVP
   * does not yet flip to dark text for pale overrides; noted in
   * README.md as a follow-up alongside ModeIndicatorScale (also not
   * wired to the drawn size yet). */
  const char *glyph = label_glyph(label_code);
  const char *marker = marker_glyph(marker_code);

  char combined[16];
  snprintf(combined, sizeof(combined), "%s%s", glyph, marker);
  draw_centered_pango(cr, app->label_font, combined, width, height, 1.0, 1.0, 1.0);
}

/* ------------------------------------------------------------------ */
/* Mode-switch menu. */

static void send_control_cancel_and_key(App *app, int64_t item) {
  char response[8192];
  if (!pipe_client_transact(&app->pipe, "CONTROL CANCEL\n", response, sizeof(response)))
    return;
  app_apply_state_reply(app, response);

  const int64_t keycode = skkui_menu_item_keycode(item);
  if (keycode <= 0) return; /* 0 = CONTROL CANCEL alone was enough; -1 = invalid */

  char request[32];
  snprintf(request, sizeof(request), "KEY %lld\n", (long long)keycode);
  if (!pipe_client_transact(&app->pipe, request, response, sizeof(response))) return;
  app_apply_state_reply(app, response);
}

static void on_menu_item_clicked(GtkButton *button, gpointer user_data) {
  App *app = (App *)user_data;
  const int64_t item = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "skkui-item"));
  gtk_popover_popdown(GTK_POPOVER(app->popover));
  send_control_cancel_and_key(app, item);
}

static GtkWidget *make_menu_button(App *app, int64_t item, const char *label) {
  GtkWidget *button = gtk_button_new_with_label(label);
  gtk_widget_set_halign(button, GTK_ALIGN_FILL);
  g_object_set_data(G_OBJECT(button), "skkui-item", GINT_TO_POINTER((int)item));
  g_signal_connect(button, "clicked", G_CALLBACK(on_menu_item_clicked), app);
  return button;
}

static void ensure_popover(App *app) {
  if (app->popover) return;
  app->popover = gtk_popover_new();
  gtk_widget_set_parent(app->popover, app->drawing_area);
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
  /* Order matches design doc's "Mode switching from the indicator"
   * table and mode-logic.el's skkui_menu_item_keycode item indices. */
  gtk_box_append(GTK_BOX(box), make_menu_button(app, 0, "\xe3\x81\x8b\xe3\x81\xaa"));         /* かな */
  gtk_box_append(GTK_BOX(box), make_menu_button(app, 1, "\xe3\x82\xab\xe3\x82\xbf\xe3\x82\xab\xe3\x83\x8a")); /* カタカナ */
  gtk_box_append(GTK_BOX(box), make_menu_button(app, 2, "\xe5\x85\xa8\xe8\x8b\xb1"));           /* 全英 */
  gtk_box_append(GTK_BOX(box), make_menu_button(app, 3, "SKK"));
  gtk_popover_set_child(GTK_POPOVER(app->popover), box);
}

/* ------------------------------------------------------------------ */
/* Click-to-open-menu / suppressed-while-composing. */

static void on_click_released(GtkGestureClick *gesture, int n_press, double x,
                              double y, gpointer user_data) {
  (void)x; (void)y;
  if (n_press != 1) return;
  App *app = (App *)user_data;
  gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_CLAIMED);
  const int64_t mode = app->have_state ? app->mode : MODE_UNREACHABLE;
  if (!skkui_menu_visible(mode)) return; /* composing: menu is a no-op */
  ensure_popover(app);
  if (gtk_widget_get_visible(app->popover))
    gtk_popover_popdown(GTK_POPOVER(app->popover));
  else
    gtk_popover_popup(GTK_POPOVER(app->popover));
}

/* ------------------------------------------------------------------ */
/* Settings window (Phase 3). */

typedef struct {
  App *app;
  GtkWidget *window;

  /* Tab 動作 */
  GtkWidget *engine_dropdown;
  /* One page of engine-specific controls per engine, shown by the stack
   * as the dropdown changes, so an engine's options never appear under
   * another engine. */
  GtkWidget *engine_stack;
  GtkWidget *dictionary_stack;
  /* kEngineChoices indices actually offered in the dropdown, in dropdown
   * order; experimental engines are absent unless enabled.  The dropdown's
   * own selection index means nothing without this mapping. */
  guint *engine_visible;
  unsigned char engine_visible_reserved[24]; /* Preserve the AOT ABI offsets. */
  guint engine_visible_count;
  GtkWidget *check_okuri_auto;      /* ddskk */
  GtkWidget *spin_candidate_limit;  /* lattice */
  GtkWidget *check_lattice_learning;/* lattice */
  GtkWidget *radio_hiragana;
  GtkWidget *radio_latin;
  GtkWidget *check_okuri_strictly;
  GtkWidget *check_delete_okuri_on_cancel;
  GtkWidget *check_add_katakana_cand;
  GtkWidget *check_learn_disabled;

  /* Tab 表示 */
  GtkWidget *check_mode_indicator;
  GtkWidget *spin_indicator_ms;
  GtkWidget *spin_indicator_scale;
  GtkWidget *color_kana;
  GtkWidget *color_katakana;
  GtkWidget *color_wide_latin;
  GtkWidget *color_latin;
  GtkWidget *color_abbrev;

  /* Tab 辞書 */
  GtkWidget *check_skkserv_enable;
  GtkWidget *entry_skkserv_host;
  GtkWidget *spin_skkserv_port;
  GtkWidget *entry_jisyo_path;
  GtkWidget *spin_jisyo_batch;

  /* Tab 調整 */
  GtkWidget *spin_idle_gc_ms;
  GtkWidget *check_dll_debug;

  TextSettings text_baseline;
  GtkWidget *radio_half, *check_pair, *check_remap, *drop_layout, *remap_status;
  GtkWidget *status_label;
} SettingsWindow;
/* Settings orchestration is compiled from settings-window.el. */
guint engine_choice_index(const wchar_t *id);
void engine_visible_init(SettingsWindow *sw);
guint engine_visible_position(const SettingsWindow *sw, guint choice);
void on_engine_changed(GObject *dropdown, GParamSpec *pspec, gpointer user_data);
GtkWidget *build_engine_pages(SettingsWindow *sw);
GtkWidget *build_tab_behavior(SettingsWindow *sw);
GtkWidget *build_tab_display(SettingsWindow *sw);
void on_jisyo_chosen(GObject *source, GAsyncResult *result, gpointer user_data);
void on_jisyo_browse_clicked(GtkButton *button, gpointer user_data);
GtkWidget *build_ddskk_dictionary_page(SettingsWindow *sw);
GtkWidget *build_tab_dictionary(SettingsWindow *sw);
GtkWidget *build_tab_maintenance(SettingsWindow *sw);
void on_text_open(GtkButton *button, gpointer user_data);
void on_text_status(GtkButton *button, gpointer user_data);
GtkWidget *text_button(SettingsWindow *sw, const char *label, int action);
GtkWidget *build_tab_text(SettingsWindow *sw, gboolean rules);
void settings_read_from_widgets(SettingsWindow *sw, Settings *out);
gboolean skkui_restart_poll(gpointer user_data);
void skkui_restart_engine_and_wait(SettingsWindow *sw);
void on_apply_clicked(GtkButton *button, gpointer user_data);
void on_restart_engine_clicked(GtkButton *button, gpointer user_data);
void close_settings_window(App *app);
void on_close_clicked(GtkButton *button, gpointer user_data);
gboolean on_settings_close_request(GtkWindow *window, gpointer user_data);
void open_settings_window(App *app);

/* The stored form is a Win32 COLORREF -- 0x00BBGGRR, blue in the high
 * byte -- because TextService::LoadSettings() hands the value straight to
 * GDI.  Packing it red-first instead swapped red and blue on screen. */
static void packed_to_rgba(int64_t packed, GdkRGBA *out) {
  out->blue = ((packed >> 16) & 0xff) / 255.0;
  out->green = ((packed >> 8) & 0xff) / 255.0;
  out->red = (packed & 0xff) / 255.0;
  out->alpha = 1.0;
}

int64_t rgba_to_packed(GtkColorDialogButton *btn) {
  const GdkRGBA *rgba = gtk_color_dialog_button_get_rgba(btn);
  const int r = (int)(rgba->red * 255.0 + 0.5);
  const int g = (int)(rgba->green * 255.0 + 0.5);
  const int b = (int)(rgba->blue * 255.0 + 0.5);
  return ((int64_t)b << 16) | ((int64_t)g << 8) | (int64_t)r;
}

GtkWidget *make_color_button(int64_t packed) {
  GdkRGBA rgba;
  packed_to_rgba(packed, &rgba);
  GtkWidget *btn = gtk_color_dialog_button_new(gtk_color_dialog_new());
  gtk_color_dialog_button_set_rgba(GTK_COLOR_DIALOG_BUTTON(btn), &rgba);
  return btn;
}

void grid_add_row(GtkGrid *grid, int row, const char *label_text, GtkWidget *control);

/* The engines the settings window offers.  The id is the wire name the
 * engine process answers to `ENGINE LIST' and the text service sends
 * back with `ENGINE SET'; it is also the registry subkey holding that
 * engine's own settings.  Adding an engine means adding a row here and a
 * page in build_engine_pages(). */
typedef struct {
  const wchar_t *id;
  const char *label;   /* UTF-8, shown in the dropdown */
  const char *note;    /* UTF-8, one line under the dropdown */
  /* TRUE while the engine cannot actually be typed with, whatever the
   * wire protocol says.  Hidden unless settings_experimental_engines().
   *
   * The bar for clearing this flag is a run through windows/test-host,
   * which drives the registered text service with key events and reads
   * the document back: typing, conversion, candidate stepping, commit,
   * backspace and cancel all landing the right text in a real document.
   * Answering the wire correctly is not that bar and never was --
   * `lattice' passed every wire probe while reporting each kana as a
   * fresh composition at offset 0, so the caret never advanced and each
   * keystroke overwrote the last, which is what reached the user. */
  gboolean experimental;
} EngineChoice;

static const EngineChoice kEngineChoices[] = {
    {L"ddskk", "DDSKK (SKK)",
     "SKK の変換規則をそのまま使います。", FALSE},
    {L"lattice", "かな漢字変換 (lattice)",
     "辞書ラティスで文全体を変換します。変換精度はまだ素朴です。", FALSE},
    {L"dictionary", "完全一致変換 (dictionary)",
     "読みが完全一致する候補だけを出します。", TRUE},
    {L"passthrough", "パススルー (実験用)",
     "変換せずアプリへ渡します。", FALSE},
    {L"quail", "Quail (GNU Emacs)",
     "GNU Emacs の Quail 入力方式を使います。日本語のローマ字入力とかな漢字変換に対応します。", FALSE},
};

_Static_assert(offsetof(SettingsWindow, engine_visible_count) == 72,
               "AOT settings visibility ABI");

static EngineChoice *method_choices;
static size_t method_choice_count;
static gboolean method_catalog_selftest;
static gboolean method_apply_selftest;
static gboolean theme_window_selftest; /* --settings-theme-window-selftest */
static int theme_window_phase;
static int theme_window_failures;

void skkui_reload_input_methods(void) {
  for (size_t i = 0; i < method_choice_count; ++i) {
    g_free((void *)method_choices[i].id);
    g_free((void *)method_choices[i].label);
    g_free((void *)method_choices[i].note);
  }
  g_free(method_choices); method_choices = NULL; method_choice_count = 0;
  if (!settings_generic_transport()) {
    if (method_catalog_selftest) fprintf(stderr, "CATALOG generic transport is not enabled\n");
    return;
  }
  wchar_t key[512], path[32768];
  settings_registry_path(key, 512);
  reg_get_sz(key, L"InputMethodCatalog", L"", path, 32768);
  char *utf8 = wide_to_utf8_alloc(path);
  GKeyFile *catalog = g_key_file_new();
  GError *catalog_error = NULL;
  if (g_key_file_load_from_file(catalog, utf8, G_KEY_FILE_NONE, &catalog_error)) {
    gsize count = 0;
    char **ids = g_key_file_get_groups(catalog, &count);
    method_choices = g_new0(EngineChoice, count);
    for (gsize i = 0; i < count; ++i) {
      char *label = g_key_file_get_string(catalog, ids[i], "label", NULL);
      char *description = g_key_file_get_string(catalog, ids[i], "description", NULL);
      gunichar2 *id = g_utf8_to_utf16(ids[i], -1, NULL, NULL, NULL);
      if (id && label && description) {
        method_choices[method_choice_count++] =
            (EngineChoice){(wchar_t *)id, label, description, FALSE};
      } else { g_free(id); g_free(label); g_free(description); }
    }
    g_strfreev(ids);
  }
  if (catalog_error) {
    if (method_catalog_selftest) fprintf(stderr, "CATALOG path=%s error=%s\n", utf8, catalog_error->message);
    g_error_free(catalog_error);
  }
  g_key_file_free(catalog); g_free(utf8);
}

static void skkui_free_settings_window(SettingsWindow *sw) {
  g_free(sw->engine_visible);
  g_free(sw);
}

void skkui_allocate_engine_visible(SettingsWindow *sw) {
  g_free(sw->engine_visible);
  sw->engine_visible = g_new0(guint, method_choice_count ? method_choice_count : G_N_ELEMENTS(kEngineChoices));
}

typedef struct {
  GWeakRef window;
  char target[256];
  char previous[128];
  gint64 started;
} MethodReload;

static gboolean skkui_method_reload_poll(gpointer data) {
  MethodReload *pending = data;
  GtkWidget *window = g_weak_ref_get(&pending->window);
  SettingsWindow *sw = window ? g_object_get_data(G_OBJECT(window), "sw") : NULL;
  gboolean again = FALSE;
  if (sw) {
    char method[256] = {0}, child[128] = {0};
    gboolean ready = pipe_client_transact(&sw->app->pipe, "METHOD CURRENT", method, sizeof(method)) &&
        pipe_client_transact(&sw->app->pipe, "DIAG CHILD-PID", child, sizeof(child)) &&
        strcmp(method, pending->target) == 0 && strcmp(child, pending->previous) != 0;
    if (ready) gtk_label_set_text(GTK_LABEL(sw->status_label), "入力処理系を再読込しました。");
    else if (g_get_monotonic_time() - pending->started < 60000000) again = TRUE;
    else gtk_label_set_text(GTK_LABEL(sw->status_label), "再読込を確認できません。従来の入力処理系を維持しています。");
    if (method_apply_selftest && !again) {
      printf("%s method-apply-worker-only\n", ready ? "PASS" : "FAIL");
      fflush(stdout);
      sw->app->settings_smoke_failed = !ready;
      close_settings_window(sw->app);
    }
  }
  if (window) g_object_unref(window);
  if (!again) { g_weak_ref_clear(&pending->window); g_free(pending); }
  return again;
}

int64_t skkui_reload_input_method(SettingsWindow *sw) {
  MethodReload *pending = g_new0(MethodReload, 1);
  char *method = wide_to_utf8_alloc(sw->app->settings.engine);
  snprintf(pending->target, sizeof(pending->target), "METHOD %s", method);
  g_free(method);
  pipe_client_transact(&sw->app->pipe, "DIAG CHILD-PID", pending->previous, sizeof(pending->previous));
  char response[128] = {0};
  gboolean ok = pipe_client_transact(&sw->app->pipe, "ENGINE RELOAD", response, sizeof(response));
  gtk_label_set_text(GTK_LABEL(sw->status_label), ok && strcmp(response, "OK RELOADING") == 0
      ? "入力処理系を再読込しています。入力先アプリはそのまま使えます。"
      : "入力処理系の再読込を要求できませんでした。");
  if (ok && strcmp(response, "OK RELOADING") == 0) {
    g_weak_ref_init(&pending->window, G_OBJECT(sw->window));
    pending->started = g_get_monotonic_time();
    g_timeout_add(400, skkui_method_reload_poll, pending);
  } else g_free(pending);
  return ok;
}

/* A hidden native oracle must not map a window when exercising its buttons. */
void skkui_present_rules(GtkWidget *window) {
  SettingsWindow *sw = g_object_get_data(G_OBJECT(window), "sw");
  if (!sw || !sw->app->settings_smoke) gtk_window_present(GTK_WINDOW(window));
}
/* Addresses/data exposed to the AOT settings module; no policy here. */
const EngineChoice *skkui_engine_choices(void) { return method_choice_count ? method_choices : kEngineChoices; }
int64_t skkui_engine_choice_count(void) { return method_choice_count ? method_choice_count : G_N_ELEMENTS(kEngineChoices); }
FILE *skkui_stdout(void) { return stdout; }
void skkui_clear_error(GError **error) { g_clear_error(error); }
void skkui_set_settings_title(GtkWidget *window) {
  gtk_window_set_title(GTK_WINDOW(window), "NeLisp IME \xe8\xa8\xad\xe5\xae\x9a");
}
void *skkui_callback_address(int64_t index) {
  switch (index) {
    case 0: return (void *)on_engine_changed;
    case 1: return (void *)on_jisyo_chosen;
    case 2: return (void *)on_jisyo_browse_clicked;
    case 3: return (void *)on_text_open;
    case 4: return (void *)on_text_status;
    case 5: return (void *)skkui_restart_poll;
    case 6: return (void *)skkui_free_settings_window;
    case 7: return (void *)on_settings_close_request;
    case 8: return (void *)on_restart_engine_clicked;
    case 9: return (void *)on_apply_clicked;
    case 10: return (void *)on_close_clicked;
    default: return NULL;
  }
}

#define ENGINE_CHOICE_COUNT (sizeof(kEngineChoices) / sizeof(kEngineChoices[0]))

/* The native TSF mode notification owns the short-lived cursor-adjacent
 * "かな / カナ / SKK / 全英" display.  Sumi remains resident only for
 * candidate/registration surfaces; its old persistent coloured glyph
 * pill duplicated that notification and must stay hidden.  Do not change
 * ModeIndicator here: the DLL uses that same registry value to control
 * the native short-lived notification that we still want. */
void app_sync_pill_visibility(App *app) {
  if (!app->window) return;
  gtk_widget_set_visible(app->window, FALSE);
}

/* Status-label strings, as UTF-8 escapes like the rest of this file. */
#define SKKUI_MSG_ENGINE_STARTING "ã¨ã³ã¸ã³ãèµ·åä¸­ã§ãâ¦ï¼æ°ç§ãããã¾ãï¼"  /* エンジンを起動中です…（数秒かかります） */
#define SKKUI_MSG_ENGINE_READY "ã¨ã³ã¸ã³ãåæ¿ãã¾ãããå¥åã§ãã¾ã"  /* エンジンを切替えました。入力できます */
#define SKKUI_MSG_ENGINE_STUCK "ã¨ã³ã¸ã³ãå¿ç­ãã¾ãããããä¸åº¦é©ç¨ãã¦ãã ãã"  /* エンジンが応答しません。もう一度適用してください */

/* ------------------------------------------------------------------ */
/* Engine restart: spawn the host ourselves and wait for it to answer.
 *
 * Changing the engine used to write the registry, send SHUTDOWN, and
 * report "next input will use it" -- while the host that would serve the
 * new engine did not exist yet.  Nothing respawns it until the DLL sees a
 * keystroke, and the NeLisp runner's cold load then takes 6-8 seconds
 * (measured repeatedly: deploy-live.ps1's own prewarm reports 5.4-6.2s
 * and the live STATUS after it 6.3-8.1s).  So the label claimed success
 * and the keyboard then did nothing for several seconds.
 *
 * Apply now starts the host itself, the same way
 * TextService::EnsureEngineHost does, and polls until STATUS answers.
 * The wait does not disappear; it moves to where the user is already
 * looking, labelled, instead of landing on their typing.
 *
 * Polled on a GTK timeout rather than a blocking loop, so the window
 * keeps painting while it waits. */

static gboolean host_restart_selftest = FALSE;
static void skkui_restart_test_trace(const char *phase) {
  if (host_restart_selftest) {
    const char *path = getenv("SUMI_RESTART_TRACE_FILE");
    FILE *file = path ? fopen(path, "a") : NULL;
    if (file) { fprintf(file, "%s\n", phase); fclose(file); }
    fprintf(stderr, "restart-test: %s\n", phase); fflush(stderr);
  }
}

HANDLE skkui_host_process(PipeClient *pc) {
  skkui_restart_test_trace("identify-peer");
  if (!pipe_client_connect(pc)) {
    DWORD error = GetLastError();
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND
        ? NULL : INVALID_HANDLE_VALUE;
  }
  ULONG pid = 0;
  if (!GetNamedPipeServerProcessId(pc->handle, &pid)) return INVALID_HANDLE_VALUE;
  HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, pid);
  return process ? process : INVALID_HANDLE_VALUE;
}

HANDLE skkui_host_launch_lease(PipeClient *pc) {
  skkui_restart_test_trace("acquire-lease");
  wchar_t suffix[512], name[640];
  wcsncpy(suffix, pc->name, 511); suffix[511] = L'\0';
  for (wchar_t *p = suffix; *p; ++p) if (*p == L'\\') *p = L'_';
  _snwprintf(name, 640, L"Local\\ddskk-engine-host-%ls-starting", suffix);
  name[639] = L'\0';
  SECURITY_ATTRIBUTES security = {sizeof(security), NULL, TRUE};
  return CreateMutexW(&security, FALSE, name);
}

int64_t skkui_finish_host_shutdown(HANDLE process, int64_t timeout_ms) {
  skkui_restart_test_trace("wait-exit");
  DWORD waited = !process ? WAIT_OBJECT_0 : WaitForSingleObject(process, (DWORD)timeout_ms);
  if (host_restart_selftest) {
    char phase[160]; snprintf(phase, sizeof(phase), "wait-result=%lu timeout=%lld", (unsigned long)waited, (long long)timeout_ms);
    skkui_restart_test_trace(phase);
  }
  return waited == WAIT_OBJECT_0;
}

void skkui_close_host_handles(HANDLE previous, HANDLE lease) {
  if (previous && previous != INVALID_HANDLE_VALUE) CloseHandle(previous);
  if (lease) CloseHandle(lease);
}

void skkui_restart_test_launch_values(const wchar_t *key, const wchar_t *host,
                                     const wchar_t *runner, const wchar_t *repo) {
  if (host_restart_selftest) {
    wchar_t native_runner[32768]; DWORD bytes = sizeof(native_runner);
    LSTATUS status = RegGetValueW(HKEY_CURRENT_USER, key, L"EngineExecutable", RRF_RT_REG_SZ,
                                 NULL, native_runner, &bytes);
    char phase[256];
    snprintf(phase, sizeof(phase), "launch-values key=%zu host=%zu runner=%zu repo=%zu native-status=%ld native-runner=%zu",
             wcslen(key), wcslen(host), wcslen(runner), wcslen(repo), (long)status,
             status == ERROR_SUCCESS ? wcslen(native_runner) : 0);
    skkui_restart_test_trace(phase);
  }
}

int64_t skkui_create_host(const wchar_t *host, const wchar_t *exe, const wchar_t *repo, HANDLE lease) {
  skkui_restart_test_trace("create-host");
  wchar_t command[32768];
  if (repo[0] != L'\0')
    _snwprintf(command, 32768, L"\"%ls\" \"%ls\" \"%ls\"", host, exe, repo);
  else
    _snwprintf(command, 32768, L"\"%ls\" \"%ls\"", host, exe);
  command[32767] = L'\0';

  STARTUPINFOEXW startup;
  PROCESS_INFORMATION process;
  memset(&startup, 0, sizeof(startup));
  memset(&process, 0, sizeof(process));
  startup.StartupInfo.cb = sizeof(startup);
  startup.StartupInfo.dwFlags = STARTF_USESHOWWINDOW;
  startup.StartupInfo.wShowWindow = SW_HIDE;
  SIZE_T bytes = 0;
  InitializeProcThreadAttributeList(NULL, 1, 0, &bytes);
  startup.lpAttributeList = g_malloc0(bytes);
  if (!InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &bytes)) {
    g_free(startup.lpAttributeList); return 0;
  }
  if (!UpdateProcThreadAttribute(startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                 &lease, sizeof(lease), NULL, NULL)) {
    DeleteProcThreadAttributeList(startup.lpAttributeList);
    g_free(startup.lpAttributeList); return 0;
  }
  gboolean started = CreateProcessW(NULL, command, NULL, NULL, TRUE, EXTENDED_STARTUPINFO_PRESENT, NULL,
                     repo[0] != L'\0' ? repo : NULL, &startup.StartupInfo, &process);
  DeleteProcThreadAttributeList(startup.lpAttributeList);
  g_free(startup.lpAttributeList);
  if (started) {
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
  }
  return started;
}

/* Combined provider packages can exceed the previous 20 s cold-load
 * budget. Keep readiness polling bounded without declaring success early. */
#define SKKUI_RESTART_POLL_MS 400
#define SKKUI_RESTART_BUDGET_MS 60000

typedef struct {
  SettingsWindow *sw;
  int waited_ms;
  GtkWidget *window; /* ref held by an outstanding restart poll */
} RestartPoll;
#include "settings-abi.inc"

/* Restart waits for the connected host to exit before launching its
 * published replacement. The inherited launch lease blocks competing
 * client spawns across the shutdown/start boundary. */
static gint64 host_restart_selftest_started = 0;

static gboolean skkui_host_restart_selftest_poll(gpointer user_data) {
  SettingsWindow *sw = user_data;
  char current[256], engines[1024];
  gboolean ready = pipe_client_transact(&sw->app->pipe, "ENGINE CURRENT\n", current, sizeof(current)) &&
      strstr(current, "ENGINE quail") &&
      pipe_client_transact(&sw->app->pipe, "ENGINE LIST\n", engines, sizeof(engines)) &&
      strstr(engines, "quail");
  if (ready) {
    ULONG pid = 0;
    wchar_t key[512], expected[32768], actual[32768];
    settings_registry_path(key, G_N_ELEMENTS(key));
    DWORD bytes = sizeof(expected), chars = G_N_ELEMENTS(actual);
    HANDLE process = NULL;
    ready = RegGetValueW(HKEY_CURRENT_USER, key, L"EngineHost", RRF_RT_REG_SZ, NULL, expected, &bytes) == ERROR_SUCCESS &&
        GetNamedPipeServerProcessId(sw->app->pipe.handle, &pid) &&
        (process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) &&
        QueryFullProcessImageNameW(process, 0, actual, &chars) && _wcsicmp(expected, actual) == 0;
    if (process) CloseHandle(process);
  }
  if (ready || g_get_monotonic_time() - host_restart_selftest_started > 80000000) {
    printf("%s settings-apply-replaces-host-and-selects-quail\n", ready ? "PASS" : "FAIL");
    fflush(stdout);
    sw->app->settings_smoke_failed |= !ready;
    close_settings_window(sw->app);
    return G_SOURCE_REMOVE;
  }
  return G_SOURCE_CONTINUE;
}

/* Presses the real Apply handler for the theme window self-test. */
static void theme_window_apply(gpointer user_data) {
  theme_settings_stage("real-apply-begin");
  on_apply_clicked(NULL, (SettingsWindow *)user_data);
  theme_settings_stage("real-apply-end");
}

/* Reopens the settings window for phase 2 from the main loop. */
static gboolean theme_window_reopen_idle(gpointer user_data) {
  theme_settings_stage("reopen-idle-begin");
  open_settings_window((App *)user_data);
  theme_settings_stage("reopen-idle-end");
  return G_SOURCE_REMOVE;
}

/* Test-only bound: if the real-window flow stalls, report the last stage and
 * fail (exit 3) before the external verifier timeout.  Uses raw handles so a
 * stalled stdio lock in the main thread cannot block the report. */
static DWORD WINAPI theme_window_watchdog(LPVOID unused) {
  (void)unused;
  Sleep(40000);
  char line[256];
  const int length = snprintf(line, sizeof(line),
      "FAIL hidden-settings-theme-window-flow watchdog last-stage=%s\n",
      theme_settings_last_stage());
  const HANDLE handles[2] = {GetStdHandle(STD_OUTPUT_HANDLE), GetStdHandle(STD_ERROR_HANDLE)};
  for (int i = 0; i < 2; ++i) {
    DWORD written = 0;
    if (handles[i] && handles[i] != INVALID_HANDLE_VALUE && length > 0)
      WriteFile(handles[i], line, (DWORD)length, &written, NULL);
  }
  ExitProcess(3);
  return 0;
}

void skkui_window_selftest(App *app, SettingsWindow *sw, GtkWidget *notebook) {
    if (theme_window_selftest) {
      /* Phase 1 edits and applies through the real Display tab, then closes
       * the window without applying a further edit (cancel).  Phase 2 runs in
       * a reopened window, started from a main-loop idle so it is not nested
       * inside this window's construction.  The GApplication is held across
       * the gap: destroying the only window would otherwise drop its use
       * count to zero.  No engine restart occurs (engine is unchanged). */
      theme_window_phase++;
      theme_settings_stage(theme_window_phase == 1 ? "selftest-phase1-entered"
                                                   : "selftest-phase2-entered");
      if (theme_window_phase == 1) {
        theme_window_failures += theme_settings_window_phase_edit(
            sw->window, theme_window_apply, sw);
        theme_settings_stage("phase1-edit-done");
        g_application_hold(G_APPLICATION(app->gtk_app));
        gtk_window_destroy(GTK_WINDOW(sw->window));
        app->settings_window = NULL;
        theme_settings_stage("phase1-window-destroyed");
        g_idle_add(theme_window_reopen_idle, app);
        return;
      }
      /* The reopened window now holds the application; drop our hold. */
      g_application_release(G_APPLICATION(app->gtk_app));
      theme_window_failures += theme_settings_window_phase_verify(
          sw->window, theme_window_apply, sw);
      theme_settings_stage("phase2-verify-done");
      printf("%s hidden-settings-theme-window-flow failures=%d\n",
             theme_window_failures == 0 ? "PASS" : "FAIL", theme_window_failures);
      fflush(stdout);
      app->settings_smoke_failed |= theme_window_failures != 0;
      close_settings_window(app);
      theme_settings_stage("phase2-closed");
      return;
    }
    if (method_apply_selftest) {
      gtk_drop_down_set_selected(GTK_DROP_DOWN(sw->engine_dropdown),
          engine_visible_position(sw, engine_choice_index(L"quail")));
      on_apply_clicked(NULL, sw);
      return;
    }
    if (method_catalog_selftest) {
      gboolean ok = settings_generic_transport() && sw->engine_visible_count == 12;
      wchar_t key[512], transport[64], selected[260];
      settings_registry_path(key, 512);
      for (size_t i = 0; i < method_choice_count; ++i) {
        Settings read;
        gtk_drop_down_set_selected(GTK_DROP_DOWN(sw->engine_dropdown),
            engine_visible_position(sw, (guint)i));
        settings_read_from_widgets(sw, &read);
        ok &= wcscmp(read.engine, method_choices[i].id) == 0 && settings_save(&read);
        reg_get_sz(key, L"Engine", L"", transport, 64);
        reg_get_sz(key, L"InputMethod", L"", selected, 260);
        ok &= wcscmp(transport, L"quail") == 0 && wcscmp(selected, read.engine) == 0;
      }
      printf("%s method-catalog-widget-save count=%zu\n", ok ? "PASS" : "FAIL", method_choice_count);
      fflush(stdout);
      app->settings_smoke_failed = !ok;
      close_settings_window(app);
      return;
    }
    if (host_restart_selftest) {
      skkui_restart_test_trace("select-quail");
      host_restart_selftest_started = g_get_monotonic_time();
      gtk_drop_down_set_selected(GTK_DROP_DOWN(sw->engine_dropdown),
          engine_visible_position(sw, engine_choice_index(L"quail")));
      skkui_restart_test_trace("apply");
      on_apply_clicked(NULL, sw);
      skkui_restart_test_trace("poll-start");
      g_timeout_add(400, skkui_host_restart_selftest_poll, sw);
      return;
    }
    const gboolean ok = gtk_notebook_get_n_pages(GTK_NOTEBOOK(notebook)) == 6 &&
        gtk_check_button_get_active(GTK_CHECK_BUTTON(sw->radio_half)) == !sw->text_baseline.width &&
        gtk_check_button_get_active(GTK_CHECK_BUTTON(sw->check_pair)) == sw->text_baseline.auto_pair &&
        gtk_check_button_get_active(GTK_CHECK_BUTTON(sw->check_remap)) == sw->text_baseline.enabled &&
        gtk_drop_down_get_selected(GTK_DROP_DOWN(sw->drop_layout)) == (guint)sw->text_baseline.layout;
    printf("%s hidden-settings-six-tabs-and-file-controls\n", ok ? "PASS" : "FAIL");
    printf("%s\n", gtk_label_get_text(GTK_LABEL(sw->remap_status)));
    fflush(stdout);
    app->settings_smoke_failed = !ok;
    Settings read;
    settings_read_from_widgets(sw, &read);
    gboolean initial_ok = settings_equal(&read, &app->settings);
    printf("%s hidden-settings-initial-widget-values\n", initial_ok ? "PASS" : "FAIL");
    app->settings_smoke_failed |= !initial_ok;
    GtkWidget *rules_button = gtk_button_new(); g_object_ref_sink(rules_button);
    g_object_set_data(G_OBJECT(rules_button), "text-action", GINT_TO_POINTER(3));
    on_text_open(GTK_BUTTON(rules_button), sw); g_object_unref(rules_button);
    RulesEditor *rules = g_object_get_data(G_OBJECT(sw->window), "rules-editor");
    gboolean rules_ok = rules && gtk_widget_get_visible(rules->page) &&
        gtk_notebook_get_current_page(GTK_NOTEBOOK(notebook)) == 4 &&
        !gtk_widget_get_visible(sw->window);
    printf("%s hidden-settings-rules-page-button\n", rules_ok ? "PASS" : "FAIL");
    app->settings_smoke_failed |= !rules_ok;
    GtkWidget *editor_button = gtk_button_new(); g_object_ref_sink(editor_button);
    g_object_set_data(G_OBJECT(editor_button), "text-action", GINT_TO_POINTER(2));
    on_text_open(GTK_BUTTON(editor_button), sw); g_object_unref(editor_button);
    KeymapEditor *editor = g_object_get_data(G_OBJECT(sw->window), "keymap-editor");
    gboolean editor_ok = editor && gtk_widget_get_visible(editor->prefix.page) &&
        gtk_notebook_get_current_page(GTK_NOTEBOOK(notebook)) == 5 &&
        !gtk_widget_get_visible(sw->window);
    printf("%s hidden-settings-keymap-page-button\n", editor_ok ? "PASS" : "FAIL");
    app->settings_smoke_failed |= !editor_ok;



    gtk_drop_down_set_selected(GTK_DROP_DOWN(sw->engine_dropdown),
        engine_visible_position(sw, engine_choice_index(L"lattice")));
    gboolean pages_ok = strcmp(gtk_stack_get_visible_child_name(GTK_STACK(sw->engine_stack)), "1") == 0 &&
        strcmp(gtk_stack_get_visible_child_name(GTK_STACK(sw->dictionary_stack)), "1") == 0;
    gtk_drop_down_set_selected(GTK_DROP_DOWN(sw->engine_dropdown),
        engine_visible_position(sw, engine_choice_index(L"ddskk")));
    pages_ok &= strcmp(gtk_stack_get_visible_child_name(GTK_STACK(sw->engine_stack)), "0") == 0;
    printf("%s hidden-settings-engine-page-switch\n", pages_ok ? "PASS" : "FAIL");
    app->settings_smoke_failed |= !pages_ok;

    /* Exercise the real dropdown, page callbacks and Apply persistence.
     * The selftest uses a private registry and never switches a live IME. */
    int quail_index = -1;
    for (size_t i = 0; i < G_N_ELEMENTS(kEngineChoices); ++i)
      if (wcscmp(kEngineChoices[i].id, L"quail") == 0) quail_index = (int)i;
    gboolean quail_ok = quail_index >= 0;
    if (quail_ok) {
      guint position = engine_visible_position(sw, (guint)quail_index);
      quail_ok = position < sw->engine_visible_count &&
          sw->engine_visible[position] == (guint)quail_index;
      gtk_drop_down_set_selected(GTK_DROP_DOWN(sw->engine_dropdown), position);
      settings_read_from_widgets(sw, &read);
      char page[32]; snprintf(page, sizeof(page), "%d", quail_index);
      quail_ok &= wcscmp(read.engine, L"quail") == 0 &&
          strcmp(gtk_stack_get_visible_child_name(GTK_STACK(sw->engine_stack)), page) == 0;
      on_apply_clicked(NULL, sw);
      settings_load(&read);
      quail_ok &= wcscmp(read.engine, L"quail") == 0;
      gtk_drop_down_set_selected(GTK_DROP_DOWN(sw->engine_dropdown),
          engine_visible_position(sw, engine_choice_index(L"ddskk")));
      on_apply_clicked(NULL, sw);
      settings_load(&read);
      quail_ok &= wcscmp(read.engine, L"ddskk") == 0;
    }
    printf("%s hidden-settings-quail-select-apply-return\n", quail_ok ? "PASS" : "FAIL");
    app->settings_smoke_failed |= !quail_ok;

    Settings expected = app->settings;
    expected.initial_kana_mode = 0;
    expected.behavior_okuri_strictly = expected.behavior_delete_okuri_on_cancel = 1;
    expected.behavior_add_katakana_cand = expected.behavior_learn_disabled = 1;
    expected.mode_indicator = 0; expected.mode_indicator_ms = 60000;
    expected.mode_indicator_scale = 125; expected.skkserv_enable = 0;
    wcscpy(expected.skkserv_host, L"127.0.0.2"); expected.skkserv_port = 999;
    wcscpy(expected.user_jisyo_path, L"private-test-jisyo"); expected.user_jisyo_batch = 25;
    expected.idle_gc_ms = 1234; expected.dll_debug = 1;
    expected.color_kana = 0x123456;
    gtk_check_button_set_active(GTK_CHECK_BUTTON(sw->radio_latin), TRUE);
    GtkWidget *checks[] = {sw->check_okuri_strictly, sw->check_delete_okuri_on_cancel,
        sw->check_add_katakana_cand, sw->check_learn_disabled, sw->check_dll_debug};
    for (size_t i = 0; i < G_N_ELEMENTS(checks); ++i)
      gtk_check_button_set_active(GTK_CHECK_BUTTON(checks[i]), TRUE);
    gtk_check_button_set_active(GTK_CHECK_BUTTON(sw->check_mode_indicator), FALSE);
    gtk_check_button_set_active(GTK_CHECK_BUTTON(sw->check_skkserv_enable), FALSE);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(sw->spin_indicator_ms), 1000000);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(sw->spin_indicator_scale), 125);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(sw->spin_skkserv_port), 999);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(sw->spin_jisyo_batch), 25);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(sw->spin_idle_gc_ms), 1234);
    gtk_editable_set_text(GTK_EDITABLE(sw->entry_skkserv_host), "127.0.0.2");
    gtk_editable_set_text(GTK_EDITABLE(sw->entry_jisyo_path), "private-test-jisyo");
    GdkRGBA color; packed_to_rgba(expected.color_kana, &color);
    gtk_color_dialog_button_set_rgba(GTK_COLOR_DIALOG_BUTTON(sw->color_kana), &color);
    gtk_check_button_set_active(GTK_CHECK_BUTTON(sw->radio_half), TRUE);
    gtk_check_button_set_active(GTK_CHECK_BUTTON(sw->check_pair), TRUE);
    gtk_check_button_set_active(GTK_CHECK_BUTTON(sw->check_remap), FALSE);
    gtk_drop_down_set_selected(GTK_DROP_DOWN(sw->drop_layout), 2);
    on_apply_clicked(NULL, sw);
    settings_load(&read);
    TextSettings text; text_settings_load(&text);
    gboolean apply_ok = settings_equal(&read, &expected) && text.width == 0 &&
        text.auto_pair == 1 && text.enabled == 0 && text.layout == 2;
    printf("%s hidden-settings-apply-all-tabs-and-range-validation\n", apply_ok ? "PASS" : "FAIL");
    app->settings_smoke_failed |= !apply_ok;

    wchar_t private_rules[32768];
    GetEnvironmentVariableW(L"NELISP_IME_INPUT_RULES", private_rules, 32768);
    HANDLE locked = CreateFileW(private_rules, GENERIC_READ, FILE_SHARE_READ,
        NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    gtk_check_button_set_active(GTK_CHECK_BUTTON(sw->radio_half), FALSE);
    on_apply_clicked(NULL, sw);
    gboolean failure_ok = locked != INVALID_HANDLE_VALUE &&
        strstr(gtk_label_get_text(GTK_LABEL(sw->status_label)), "\xe4\xbf\x9d\xe5\xad\x98") != NULL;
    if (locked != INVALID_HANDLE_VALUE) CloseHandle(locked);
    printf("%s hidden-settings-apply-failure-status\n", failure_ok ? "PASS" : "FAIL");
    app->settings_smoke_failed |= !failure_ok;

    /* Closing during an asynchronous restart must release its window ref
     * before the next poll, without dereferencing a destroyed child widget. */
    gpointer alive = sw->window;
    g_object_add_weak_pointer(G_OBJECT(sw->window), &alive);
    RestartPoll *pending = g_new0(RestartPoll, 1);
    pending->sw = sw;
    pending->window = g_object_ref(sw->window);
    g_timeout_add(SKKUI_RESTART_POLL_MS, (GSourceFunc)skkui_callback_address(5), pending);
    close_settings_window(app);
    g_usleep(450000);
    while (g_main_context_iteration(NULL, FALSE)) {}
    gboolean close_ok = alive == NULL;
    if (alive) g_object_remove_weak_pointer(G_OBJECT(alive), &alive);
    printf("%s hidden-settings-close-during-restart\n", close_ok ? "PASS" : "FAIL");
    app->settings_smoke_failed |= !close_ok;
    fflush(stdout);
}

static void on_right_click_released(GtkGestureClick *gesture, int n_press, double x,
                                    double y, gpointer user_data) {
  (void)x; (void)y;
  if (n_press != 1) return;
  App *app = (App *)user_data;
  gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_CLAIMED);
  open_settings_window(app);
}

/* Win32 transport primitive. Queue GTK work on its main context rather
 * than reentering widget construction inside a synchronous SendMessage. */
int rules_selftest(void);
int rules_apply_selftest(void);
int rules_parse_selftest(void);
static gboolean initial_editor;
static gboolean queued_editor;
static UINT editor_request;
static gboolean initial_rules;
static gboolean queued_rules;
static UINT rules_request;
static HWND settings_endpoint;
static UINT settings_request;
static UINT state_request;
static guint state_idle_id;

static gboolean resident_state_idle(gpointer data) {
  state_idle_id = 0;
  if (candidate_profile) candidate_counters.idle_reads++;
  app_read_state_mirror(data);
  return G_SOURCE_REMOVE;
}
static gboolean resident_open_queued;
static gboolean resident_open_idle(gpointer data) {
  resident_open_queued = FALSE;
  open_settings_window(data);
  if (queued_rules) rules_show(((App *)data)->settings_window);
  queued_rules = FALSE;
  if (queued_editor) editor_show(((App *)data)->settings_window);
  queued_editor = FALSE;
  return G_SOURCE_REMOVE;
}
static LRESULT CALLBACK settings_endpoint_proc(HWND hwnd, UINT message,
                                               WPARAM wp, LPARAM lp) {
  if (message == state_request && state_request != 0) {
    if (candidate_profile) candidate_counters.notifications++;
    App *app = (App *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (!app || (app->settings_only && !candidate_profile)) return 0;
    if (!state_idle_id) state_idle_id = g_idle_add(resident_state_idle, app);
    return 1;
  }
  if ((message == settings_request && settings_request != 0) ||
      (message == rules_request && rules_request != 0) ||
      (message == editor_request && editor_request != 0)) {
    App *app = (App *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (!app) return 0;
    if (message == rules_request) queued_rules = TRUE;
    if (message == editor_request) queued_editor = TRUE;
    if (!resident_open_queued) {
      resident_open_queued = TRUE;
      g_idle_add(resident_open_idle, app);
    }
    return 1;
  }
  return DefWindowProcW(hwnd, message, wp, lp);
}
static void resident_settings_start(App *app) {
  if (settings_endpoint) return;
  const wchar_t *cls = L"NeLispSumiSettingsV1";
  WNDCLASSW wc = {0};
  wc.lpfnWndProc = settings_endpoint_proc;
  wc.hInstance = GetModuleHandleW(NULL);
  wc.lpszClassName = cls;
  if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return;
  wchar_t identity[512];
  settings_registry_path(identity, 512);
  settings_request = RegisterWindowMessageW(L"NativeIME.Sumi.ShowSettings.v1");
  rules_request = RegisterWindowMessageW(L"NativeIME.Sumi.ShowRules.v1");
  editor_request = RegisterWindowMessageW(L"NativeIME.Sumi.ShowEditor.v1");
  state_request = RegisterWindowMessageW(L"NativeIME.Sumi.StateChanged.v1");
  if (!settings_request || !rules_request || !editor_request) return;
  settings_endpoint = CreateWindowExW(0, cls, identity, 0, 0, 0, 0, 0,
                                      HWND_MESSAGE, NULL, wc.hInstance, NULL);
  if (settings_endpoint)
    SetWindowLongPtrW(settings_endpoint, GWLP_USERDATA, (LONG_PTR)app);
}

/* ------------------------------------------------------------------ */
/* The pipe fallback runs at 500 ms while the pill is shown.  Once the host
 * exposes its read-only state mirror, Sumi checks that memory every 16 ms;
 * this never competes with a keystroke's pipe transaction.  Without the
 * mirror it drops to 2 s while hidden.  Self-rescheduling (on_poll_tick
 * always returns
 * G_SOURCE_REMOVE and arms the next tick itself) rather than a fixed
 * g_timeout_add() so the interval can change between ticks whenever
 * app->settings.mode_indicator changes (Apply, or the initial load). */

#define SKKUI_POLL_INTERVAL_MS 500
#define SKKUI_HIDDEN_POLL_INTERVAL_MS 2000
#define SKKUI_STATE_MIRROR_INTERVAL_MS 16
static gboolean on_poll_tick(gpointer user_data);

static void app_reconcile_registration_window(App *app) {
  if (!registration_focus.registration || app->candidate_window == NULL) return;
  GdkSurface *surface = gtk_native_get_surface(GTK_NATIVE(app->candidate_window));
  if (surface == NULL || !GDK_IS_WIN32_SURFACE(surface)) return;
  registration_focus_reconcile(&registration_focus,
      gdk_win32_surface_get_handle(surface), GetForegroundWindow(), GetTickCount64());
}

static void schedule_poll(App *app) {
  /* Also runs when mirror/reply dedup skips layout. No GTK rebuild or native
   * raise occurs unless the verified editor returns or its popup is hidden. */
  app_reconcile_registration_window(app);
  const guint interval = app->state_line != NULL
      ? SKKUI_STATE_MIRROR_INTERVAL_MS
      : (app->settings.mode_indicator ? SKKUI_POLL_INTERVAL_MS
                                      : SKKUI_HIDDEN_POLL_INTERVAL_MS);
  g_timeout_add(interval, on_poll_tick, app);
}

static gboolean on_poll_tick(gpointer user_data) {
  App *app = (App *)user_data;
  const gboolean mirror_updated = app_read_state_mirror(app);
  /* Once the host's state mirror is mapped, never issue a synchronous
   * STATUS request from the resident UI.  STATUS and keystrokes share the
   * engine mutex; even a health probe can therefore get ahead of a fast
   * typist's next key and make input feel sticky.  REGISTER remains an
   * explicit, user-triggered pipe transaction. */
  if (app->state_line != NULL && (mirror_updated || app->have_state)) {
    schedule_poll(app);
    return G_SOURCE_REMOVE;
  }
  /* A newly-created mirror has sequence zero until the first engine
   * transaction.  Bootstrap it with one STATUS request; otherwise Sumi
   * maps the mirror, refuses all pipe polling, and never shows the initial
   * hiragana state before the first user key. */
  if (pipe_client_in_backoff(&app->pipe)) {
    if (!app->have_state || app->mode != MODE_UNREACHABLE)
      app_apply_mode(app, MODE_UNREACHABLE);
    schedule_poll(app);
    return G_SOURCE_REMOVE;
  }
  char response[8192];
  if (!pipe_client_transact(&app->pipe, "STATUS\n", response, sizeof(response))) {
    app_apply_mode(app, MODE_UNREACHABLE);
    schedule_poll(app);
    return G_SOURCE_REMOVE;
  }
  app_apply_state_reply(app, response);
  schedule_poll(app);
  return G_SOURCE_REMOVE;
}

/* ------------------------------------------------------------------ */
/* Window chrome: always-on-top (GTK4 dropped the portable
 * gtk_window_set_keep_above() API; SetWindowPos(HWND_TOPMOST) on the
 * GDK win32 surface's native HWND is the Windows-specific replacement,
 * the same kind of "host-side glue" already used for the named-pipe
 * I/O) and draggable-by-drag-anywhere (GtkWindowHandle, GTK4's own
 * widget for exactly this: consumes a press-drag as an interactive
 * move, passes an undragged click through to descendants -- here, the
 * GtkGestureClick handlers on drawing_area that open the mode menu /
 * settings window). */

static void apply_always_on_top(GtkWidget *window) {
  GdkSurface *surface = gtk_native_get_surface(GTK_NATIVE(window));
  if (surface == NULL || !GDK_IS_WIN32_SURFACE(surface)) return;
  HWND hwnd = gdk_win32_surface_get_handle(surface);
  if (hwnd == NULL) return;
  SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

static void on_realize(GtkWidget *window, gpointer user_data) {
  (void)user_data;
  apply_always_on_top(window);
}

static void on_candidate_realize(GtkWidget *window, gpointer user_data) {
  (void)user_data;
  GdkSurface *surface = gtk_native_get_surface(GTK_NATIVE(window));
  if (surface == NULL || !GDK_IS_WIN32_SURFACE(surface)) return;
  HWND hwnd = gdk_win32_surface_get_handle(surface);
  if (hwnd == NULL) return;
  /* Set before the first show, so Windows never transfers keyboard focus
   * to this purely visual popup.  TOOLWINDOW also keeps it out of Alt-Tab. */
  candidate_chrome_apply(hwnd);
  apply_always_on_top(window);
}

/* ------------------------------------------------------------------ */

static void build_pill(App *app) {
  app->window = gtk_application_window_new(app->gtk_app);
  gtk_window_set_title(GTK_WINDOW(app->window), "SKK");
  gtk_window_set_default_size(GTK_WINDOW(app->window), 120, 40);
  gtk_window_set_resizable(GTK_WINDOW(app->window), FALSE);
  gtk_window_set_decorated(GTK_WINDOW(app->window), FALSE);

  app->drawing_area = gtk_drawing_area_new();
  gtk_drawing_area_set_content_width(GTK_DRAWING_AREA(app->drawing_area), 120);
  gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(app->drawing_area), 40);
  gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(app->drawing_area), draw_indicator,
                                 app, NULL);

  GtkGesture *click = gtk_gesture_click_new();
  gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click), GDK_BUTTON_PRIMARY);
  g_signal_connect(click, "released", G_CALLBACK(on_click_released), app);
  gtk_widget_add_controller(app->drawing_area, GTK_EVENT_CONTROLLER(click));

  GtkGesture *right_click = gtk_gesture_click_new();
  gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(right_click), GDK_BUTTON_SECONDARY);
  g_signal_connect(right_click, "released", G_CALLBACK(on_right_click_released), app);
  gtk_widget_add_controller(app->drawing_area, GTK_EVENT_CONTROLLER(right_click));

  GtkWidget *handle = gtk_window_handle_new();
  gtk_window_handle_set_child(GTK_WINDOW_HANDLE(handle), app->drawing_area);
  gtk_window_set_child(GTK_WINDOW(app->window), handle);

  g_signal_connect(app->window, "realize", G_CALLBACK(on_realize), NULL);

  /* This is a Sumi surface, not a second TSF candidate element.  It only
   * mirrors STATUS; the text service remains the sole owner of selection
   * and commit. */
  app->candidate_window = gtk_application_window_new(app->gtk_app);
  gtk_window_set_title(GTK_WINDOW(app->candidate_window), "SKK 候補");
  /* The actual size is content-measured in app_refresh_candidate_window,
   * like CorvusSKK's _CalcWindowRect.  Keep no sticky minimum here. */
  gtk_window_set_default_size(GTK_WINDOW(app->candidate_window), 1, 1);
  gtk_window_set_resizable(GTK_WINDOW(app->candidate_window), FALSE);
  gtk_window_set_decorated(GTK_WINDOW(app->candidate_window), FALSE);
  gtk_window_set_transient_for(GTK_WINDOW(app->candidate_window),
                               GTK_WINDOW(app->window));
  app->candidate_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_add_css_class(app->candidate_box, "card");
#ifdef G_OS_WIN32
  /* Pango's per-character font fallback does not reach Segoe UI Emoji on
   * Windows, so emoji candidates such as U+1F3F7 were drawn as hex boxes.
   * Name the emoji font first: it covers emoji (in colour) plus digits,
   * and every other character falls through to the Japanese UI font. */
  {
    GtkCssProvider *provider = gtk_css_provider_new();
    gtk_css_provider_load_from_string(
        provider,
        ".sumi-candidates label { font-family: \"Segoe UI Emoji\", "
        "\"Yu Gothic UI\", \"Segoe UI\", sans-serif; }");
    gtk_style_context_add_provider_for_display(
        gtk_widget_get_display(app->candidate_window),
        GTK_STYLE_PROVIDER(provider), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(provider);
    gtk_widget_add_css_class(app->candidate_box, "sumi-candidates");
  }
#endif
  gtk_window_set_child(GTK_WINDOW(app->candidate_window), app->candidate_box);
  g_signal_connect(app->candidate_window, "realize", G_CALLBACK(on_candidate_realize), NULL);
  /* Pay GTK/Win32 surface and bounded row creation at resident startup.
   * First conversion then updates the already-realized visual popup. */
  gtk_widget_realize(app->candidate_window);
  gtk_widget_set_visible(app->candidate_window, FALSE);
  candidate_rows_init(app);
}

#include "candidate-profile.inc"

/* ------------------------------------------------------------------ */
/* --candidate-paging-selftest: real-widget regression for candidate paging.
 *
 * Feeds synthetic STATE replies through the real app_apply_state_reply() ->
 * app_refresh_candidate_window() path of this process and inspects the real
 * cached rows, the owned GTK window, its Win32 HWND and the selected row's
 * allocation after GTK layout.  Only the caret anchor and monitor work area
 * are substituted (candidate_view_override), always with rectangles inside
 * the real primary work area, so no display configuration changes and no
 * other window is touched.  No engine, pipe, input injection or live host.
 * Refuses to run unless the registry identity is Software\NativeIME-Tests\*
 * and the thread desktop is an automation-owned nelisp-private-* desktop. */

static gboolean candidate_paging_selftest;

#define PAGING_TOTAL 23u

typedef struct {
  guint first, shown, page, pages;
  int row; /* highlighted row within the page; -1 none */
} PagingExpect;

static guint paging_cases, paging_failed_cases, paging_case_failures;
static gboolean paging_layout_stuck;
static HWND paging_foreground_before;

/* Optional real-state replay (NATIVEIME_TEST_CANDIDATE_REPLAY): a fixture of
 * exact v1 STATE candidate lines copied unchanged from the genuine host
 * per-private-pipe mirror.  Lines are never normalised or generated here. */
#define REPLAY_ENV L"NATIVEIME_TEST_CANDIDATE_REPLAY"
#define REPLAY_STATES 24u
#define REPLAY_MAX_FILE (1024 * 1024)
#define REPLAY_MAX_LINE 8192u
#define REPLAY_MAX_LINES 128u

typedef struct {
  char *line;        /* exact fixture bytes, line terminator excluded */
  GPtrArray *names;  /* candidates decoded from STATE field 8 (oracle) */
  int index;         /* selected index carried by the line */
} ReplayState;

static ReplayState paging_replay[REPLAY_STATES];
static const ReplayState *paging_replay_current; /* row-text oracle while replaying */
static gboolean paging_replay_ran;

/* Supplied (even empty) means the replay is mandatory; absent means the
 * original cases only. */
static gboolean paging_replay_requested(void) {
  SetLastError(0);
  const DWORD size = GetEnvironmentVariableW(REPLAY_ENV, NULL, 0);
  return !(size == 0 && GetLastError() == ERROR_ENVVAR_NOT_FOUND);
}

static gboolean paging_private_environment(void) {
  wchar_t key[512];
  settings_registry_path(key, G_N_ELEMENTS(key));
  if (wcsncmp(key, L"Software\\NativeIME-Tests\\", 25) != 0 || key[25] == L'\0') {
    fprintf(stderr, "candidate-paging-selftest requires a Software\\NativeIME-Tests\\* identity\n");
    return FALSE;
  }
  char desktop[256] = {0};
  DWORD needed = 0;
  HDESK current = GetThreadDesktop(GetCurrentThreadId());
  if (current == NULL ||
      !GetUserObjectInformationA(current, UOI_NAME, desktop, sizeof(desktop), &needed) ||
      strncmp(desktop, "nelisp-private-", 15) != 0) {
    fprintf(stderr, "candidate-paging-selftest requires an automation-owned "
                    "nelisp-private-* desktop (current: '%s')\n", desktop);
    return FALSE;
  }
  return TRUE;
}

/* Raw handles, so a stalled stdio lock cannot hide the report. */
static DWORD WINAPI paging_watchdog(LPVOID unused) {
  (void)unused;
  Sleep(paging_replay_requested() ? 170000 : 100000); /* replay adds 2x24 real layouts */
  static const char line[] = "FAIL candidate-paging-selftest watchdog timeout\n";
  const HANDLE handles[2] = {GetStdHandle(STD_OUTPUT_HANDLE), GetStdHandle(STD_ERROR_HANDLE)};
  for (int i = 0; i < 2; ++i) {
    DWORD written = 0;
    if (handles[i] && handles[i] != INVALID_HANDLE_VALUE)
      WriteFile(handles[i], line, (DWORD)(sizeof(line) - 1), &written, NULL);
  }
  ExitProcess(3);
  return 0;
}

static void paging_expect(gboolean ok, const char *format, ...) {
  if (ok) return;
  paging_case_failures++;
  va_list args;
  va_start(args, format);
  fputs("  detail: ", stdout);
  vprintf(format, args);
  fputc('\n', stdout);
  va_end(args);
  fflush(stdout);
}
#define PAGING_EQ(actual, wanted) \
  paging_expect((long long)(actual) == (long long)(wanted), \
                "%s = %lld, expected %lld", #actual, (long long)(actual), (long long)(wanted))

static void paging_finish(const char *name) {
  paging_cases++;
  if (paging_case_failures) paging_failed_cases++;
  printf("%s candidate-paging-%s\n", paging_case_failures ? "FAIL" : "PASS", name);
  fflush(stdout);
  paging_case_failures = 0;
}

static void paging_name(guint i, char *out, size_t size) {
  g_snprintf(out, size, i % 4 == 3 ? "候補%02u" : "cand%02u", i);
}

/* Row-text oracle: the replay line's own decoded candidates while replaying,
 * the generated names otherwise. */
static const char *paging_expected_name(guint i, char *buf, size_t size) {
  if (paging_replay_current != NULL)
    return i < paging_replay_current->names->len
        ? g_ptr_array_index(paging_replay_current->names, i) : "<missing>";
  paging_name(i, buf, size);
  return buf;
}

/* kind 0: candidate list; 1: registration with nested candidates;
 * 2: registration line only (TOTAL ignored). */
static void paging_reply(char *out, size_t size, guint kind, guint total, int index) {
  GString *list = g_string_new(NULL);
  for (guint i = 0; kind != 2 && i < total; i++) {
    char name[32];
    paging_name(i, name, sizeof(name));
    if (i) g_string_append_c(list, ',');
    for (const char *p = name; *p; p = g_utf8_next_char(p))
      g_string_append_printf(list, "%06x", (unsigned)g_utf8_get_char(p));
  }
  if (list->len == 0) g_string_append_c(list, '-');
  if (kind == 0)
    g_snprintf(out, size, "STATE candidate 0 - - - %d %s -", index, list->str);
  else
    g_snprintf(out, size, "STATE registration 1 - 000061000062 000063 %d %s 000072",
               kind == 2 ? -1 : index, list->str);
  g_string_free(list, TRUE);
}

static HWND paging_hwnd(App *app) {
  GdkSurface *surface = gtk_native_get_surface(GTK_NATIVE(app->candidate_window));
  return surface != NULL && GDK_IS_WIN32_SURFACE(surface)
      ? gdk_win32_surface_get_handle(surface) : NULL;
}

static double paging_scale(App *app) {
  GdkSurface *surface = gtk_native_get_surface(GTK_NATIVE(app->candidate_window));
  if (surface == NULL) return 1.0;
#if GTK_CHECK_VERSION(4, 12, 0)
  return MAX(1.0, gdk_surface_get_scale(surface));
#else
  return MAX(1, gdk_surface_get_scale_factor(surface));
#endif
}

/* Let GTK finish the layout/size round trip for the last SetWindowPos. */
static void paging_wait_layout(App *app) {
  HWND hwnd = paging_hwnd(app);
  GdkFrameClock *clock = gtk_widget_get_frame_clock(app->candidate_window);
  const gint64 before = clock ? gdk_frame_clock_get_frame_counter(clock) : -1;
  if (clock) gdk_frame_clock_request_phase(clock, GDK_FRAME_CLOCK_PHASE_LAYOUT |
      GDK_FRAME_CLOCK_PHASE_PAINT | GDK_FRAME_CLOCK_PHASE_AFTER_PAINT);
  const guint limit = paging_layout_stuck ? 3 : 60;
  for (guint i = 0; i < limit; ++i) {
    while (g_main_context_iteration(NULL, FALSE)) {}
    RECT client = {0};
    if (hwnd == NULL || !gtk_widget_get_visible(app->candidate_window)) return;
    const double scale = paging_scale(app);
    int default_width = 0, default_height = 0, min_height = 0, natural_height = 0;
    gtk_window_get_default_size(GTK_WINDOW(app->candidate_window), &default_width, &default_height);
    gtk_widget_measure(app->candidate_box, GTK_ORIENTATION_VERTICAL,
        gtk_widget_get_width(app->candidate_window), &min_height, &natural_height, NULL, NULL);
    const int wanted_height = (int)(MAX(default_height, min_height) * scale + 0.5);
    if (i >= 2 && (!clock || gdk_frame_clock_get_frame_counter(clock) > before) &&
        !candidate_placement_pending(app->candidate_window) &&
        GetClientRect(hwnd, &client) && abs((int)client.bottom - wanted_height) <= 1 &&
        abs((int)(gtk_widget_get_width(app->candidate_window) * scale + 0.5) - (int)client.right) <= 1 &&
        abs((int)(gtk_widget_get_height(app->candidate_window) * scale + 0.5) - (int)client.bottom) <= 1) {
      while (g_main_context_iteration(NULL, FALSE)) {}
      candidate_sizing_trace("settled", app->candidate_window, -1, -1, -1, -1, -1, -1);
      return;
    }
    g_usleep(10000);
  }
  candidate_sizing_trace("NOT-settled", app->candidate_window, -1, -1, -1, -1, -1, -1);
  paging_layout_stuck = TRUE;
}

static guint paging_visible_rows(void) {
  guint rows = 0;
  for (guint i = 1; i <= CANDIDATE_VIEWPORT_MAX_ROWS; i++)
    if (gtk_widget_get_visible(candidate_rows[i])) rows++;
  return rows;
}

/* Owned HWND bounds and the selected row's allocation, after GTK layout. */
static void paging_check_window(App *app, const CandidateViewportRect *work, int selected_row) {
  HWND hwnd = paging_hwnd(app);
  paging_expect(hwnd != NULL, "no native candidate HWND");
  if (hwnd == NULL) return;
  RECT window = {0}, client = {0};
  GetWindowRect(hwnd, &window);
  GetClientRect(hwnd, &client);
  if (window.bottom > work->bottom || window.top < work->top) {
    int dw = 0, dh = 0, min_h = 0, nat_h = 0;
    gtk_window_get_default_size(GTK_WINDOW(app->candidate_window), &dw, &dh);
    gtk_widget_measure(app->candidate_box, GTK_ORIENTATION_VERTICAL,
                       gtk_widget_get_width(app->candidate_window), &min_h, &nat_h, NULL, NULL);
    fprintf(stderr, "paging geometry scale=%.3f gtk=%dx%d default=%dx%d measure=%d/%d capacity=%u shown=%u work-height=%d hwnd=%ldx%ld\n",
        paging_scale(app), gtk_widget_get_width(app->candidate_window),
        gtk_widget_get_height(app->candidate_window), dw, dh, min_h, nat_h,
        candidate_view_last.capacity, candidate_view_last.shown, work->bottom - work->top,
        (long)client.right, (long)client.bottom);
    fflush(stderr);
  }
  paging_expect(IsWindowVisible(hwnd) && gtk_widget_get_visible(app->candidate_window),
                "candidate window is not visible");
  paging_expect(window.right > window.left && window.bottom > window.top &&
                window.left >= work->left && window.top >= work->top &&
                window.right <= work->right && window.bottom <= work->bottom,
                "window %ld,%ld-%ld,%ld is outside work area %d,%d-%d,%d",
                (long)window.left, (long)window.top, (long)window.right, (long)window.bottom,
                work->left, work->top, work->right, work->bottom);
  const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
  paging_expect((style & WS_EX_NOACTIVATE) && (style & WS_EX_TOOLWINDOW) && (style & WS_EX_TOPMOST),
                "candidate window lost noactivate/toolwindow/topmost (ex-style 0x%llx)",
                (unsigned long long)style);
  const HWND foreground = GetForegroundWindow();
  paging_expect(foreground != hwnd && foreground == paging_foreground_before,
                "foreground window changed (%p -> %p)", (void *)paging_foreground_before, (void *)foreground);
  const double scale = paging_scale(app);
  const int gtk_width = (int)(gtk_widget_get_width(app->candidate_window) * scale + 0.5);
  const int gtk_height = (int)(gtk_widget_get_height(app->candidate_window) * scale + 0.5);
  paging_expect(abs(gtk_width - (int)client.right) <= 1 && abs(gtk_height - (int)client.bottom) <= 1,
                "GTK layout %dx%d differs from HWND client %ldx%ld",
                gtk_width, gtk_height, (long)client.right, (long)client.bottom);
  if (selected_row >= 0) {
    GtkWidget *row = candidate_rows[selected_row + 1];
    graphene_rect_t bounds;
    const gboolean have_bounds = gtk_widget_compute_bounds(row, app->candidate_window, &bounds);
    paging_expect(have_bounds && gtk_widget_get_mapped(row) && bounds.size.height > 0.0f,
                  "selected row %d has no mapped allocation", selected_row + 1);
    if (have_bounds) {
      paging_expect(bounds.origin.x >= -0.5f && bounds.origin.y >= -0.5f &&
                    bounds.origin.x + bounds.size.width <= gtk_widget_get_width(app->candidate_window) + 0.5f &&
                    bounds.origin.y + bounds.size.height <= gtk_widget_get_height(app->candidate_window) + 0.5f,
                    "selected row %d allocation %.1f,%.1f %.1fx%.1f is outside the %dx%d window",
                    selected_row + 1, bounds.origin.x, bounds.origin.y, bounds.size.width,
                    bounds.size.height, gtk_widget_get_width(app->candidate_window),
                    gtk_widget_get_height(app->candidate_window));
      paging_expect((bounds.origin.y + bounds.size.height) * scale <= (double)client.bottom + 1.0,
                    "selected row %d bottom %.1f is clipped by the %ld px client",
                    selected_row + 1, (bounds.origin.y + bounds.size.height) * scale, (long)client.bottom);
    }
  }
}

static PagingExpect paging_expected(guint total, int selected, guint capacity) {
  PagingExpect e;
  const guint clamped = selected < 0 ? 0 : MIN((guint)selected, total - 1);
  e.page = clamped / capacity;
  e.first = e.page * capacity;
  e.shown = MIN(capacity, total - e.first);
  e.pages = (total + capacity - 1) / capacity;
  e.row = selected < 0 ? -1 : (int)(clamped - e.first);
  return e;
}

static void paging_check_page(App *app, guint total, const PagingExpect *e,
                              gboolean registration, const CandidateViewportRect *work) {
  paging_wait_layout(app);
  paging_expect(gtk_widget_get_visible(candidate_rows[0]) == registration,
                "registration row visibility is %d", gtk_widget_get_visible(candidate_rows[0]));
  for (guint i = 0; i < CANDIDATE_VIEWPORT_MAX_ROWS; i++) {
    GtkWidget *row = candidate_rows[i + 1];
    const gboolean should_show = i < e->shown;
    paging_expect(gtk_widget_get_visible(row) == should_show,
                  "row %u visibility is %d, expected %d", i + 1, gtk_widget_get_visible(row), should_show);
    const gboolean heading = gtk_widget_has_css_class(row, "heading");
    paging_expect(heading == (should_show && (int)i == e->row),
                  "row %u selected styling is %d (expected highlighted row %d)", i + 1, heading, e->row + 1);
    if (!should_show) continue;
    char name[32], expected[8300];
    const char *shown_name = paging_expected_name(e->first + i, name, sizeof(name));
    g_snprintf(expected, sizeof(expected), "%s%u. %s", (int)i == e->row ? "▶ " : "   ", i + 1, shown_name);
    paging_expect(strcmp(gtk_label_get_text(GTK_LABEL(row)), expected) == 0,
                  "row %u text '%s', expected '%s'", i + 1, gtk_label_get_text(GTK_LABEL(row)), expected);
  }
  const gboolean indicator = e->pages > 1;
  paging_expect(gtk_widget_get_visible(candidate_rows[10]) == indicator,
                "range indicator visibility is %d, expected %d",
                gtk_widget_get_visible(candidate_rows[10]), indicator);
  if (indicator) {
    char expected[96];
    g_snprintf(expected, sizeof(expected), "… %u-%u / %u  (%u/%u)",
               e->first + 1, e->first + e->shown, total, e->page + 1, e->pages);
    paging_expect(strcmp(gtk_label_get_text(GTK_LABEL(candidate_rows[10])), expected) == 0,
                  "indicator '%s', expected '%s'",
                  gtk_label_get_text(GTK_LABEL(candidate_rows[10])), expected);
  }
  paging_check_window(app, work, e->row);
}

/* Apply FORCE=TRUE to bypass the unchanged-reply suppression (needed when
 * only the anchor/work area changed). */
static void paging_apply(App *app, const char *reply, gboolean force) {
  if (force) g_clear_pointer(&app->last_state_reply, g_free);
  app_apply_state_reply(app, reply);
}

static void paging_step(App *app, guint kind, guint total, int selected,
                        const PagingExpect *e, const CandidateViewportRect *work, gboolean force) {
  char reply[4096];
  paging_reply(reply, sizeof(reply), kind, total, selected);
  paging_apply(app, reply, force);
  paging_check_page(app, total, e, kind != 0, work);
  /* The identical reply again is suppressed: no text/style/measure/move. */
  const CandidateCounters before = candidate_counters;
  app_apply_state_reply(app, reply);
  paging_expect(before.text_updates == candidate_counters.text_updates &&
                before.style_updates == candidate_counters.style_updates &&
                before.measures == candidate_counters.measures &&
                before.positions == candidate_counters.positions &&
                before.rows_created == candidate_counters.rows_created,
                "repeated identical state was not suppressed (index %d)", selected);
}

/* ---- Real-engine replay ------------------------------------------------ */

static void paging_replay_free(void) {
  for (guint i = 0; i < REPLAY_STATES; i++) {
    g_free(paging_replay[i].line);
    if (paging_replay[i].names != NULL) g_ptr_array_unref(paging_replay[i].names);
  }
  memset(paging_replay, 0, sizeof(paging_replay));
  paging_replay_current = NULL;
}

/* Validates one fixture line without altering it.  The genuine sequence is
 * line 0: personal candidate only (count 1, index 0); line i >= 1: personal
 * + 23 base candidates (count 24, index i).  Returns NULL or the reason. */
static const char *paging_replay_parse(ReplayState *state, guint i) {
  if (!g_str_has_prefix(state->line, "STATE candidate ")) return "not a STATE candidate line";
  gchar **fields = g_strsplit(state->line, " ", 9);
  const char *error = NULL;
  if (g_strv_length(fields) < 8 || strcmp(fields[7], "-") == 0) {
    error = "missing candidate index/list fields";
  } else {
    char *end = NULL;
    const gint64 index = g_ascii_strtoll(fields[6], &end, 10);
    if (end == fields[6] || *end != '\0' || index < 0 || index > 1000000) {
      error = "candidate index is not a small non-negative integer";
    } else {
      state->index = (int)index;
      state->names = g_ptr_array_new_with_free_func(g_free);
      gchar **encoded = g_strsplit(fields[7], ",", -1);
      for (guint k = 0; encoded[k] != NULL && error == NULL; k++) {
        const size_t length = strlen(encoded[k]);
        if (length == 0 || length % 6 != 0) error = "malformed candidate hex segment";
        for (size_t c = 0; error == NULL && c < length; c++)
          if (!g_ascii_isxdigit(encoded[k][c]) || g_ascii_isupper(encoded[k][c]))
            error = "candidate segment is not lowercase hexadecimal";
        if (error == NULL) {
          char *name = utf8_from_state_hex(encoded[k]);
          if (name[0] == '\0') { g_free(name); error = "candidate decodes to empty text"; }
          else g_ptr_array_add(state->names, name);
        }
      }
      g_strfreev(encoded);
      if (error == NULL) {
        const guint want_count = i == 0 ? 1u : 24u;
        const int want_index = i == 0 ? 0 : (int)i;
        if (state->names->len != want_count) error = "candidate count is not the expected 1/24";
        else if (state->index != want_index) error = "selected index is not the line index";
      }
    }
  }
  g_strfreev(fields);
  return error;
}

#define REPLAY_FAIL(bad, ...) \
  do { *bad_index = (bad); g_snprintf(why, why_size, __VA_ARGS__); goto fail; } while (0)

/* Bounded read: <= 1 MiB, every line < 8192 bytes, <= 128 lines, exactly 24
 * nonempty lines.  Only the line terminator (LF or CRLF) is removed; every
 * other byte must be printable ASCII (the v1 STATE grammar is ASCII/hex). */
static gboolean paging_replay_load(char *why, size_t why_size, int *bad_index) {
  wchar_t path[32768];
  char *data = NULL;
  HANDLE file = INVALID_HANDLE_VALUE;
  LARGE_INTEGER size = {0};
  DWORD want = 0, done_bytes = 0, got = 0;
  guint physical = 0, states = 0;
  *bad_index = -1;
  const DWORD path_len = GetEnvironmentVariableW(REPLAY_ENV, path, G_N_ELEMENTS(path));
  if (path_len == 0 || path_len >= G_N_ELEMENTS(path)) REPLAY_FAIL(-1, "fixture path is empty or too long");
  file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                     FILE_ATTRIBUTE_NORMAL, NULL);
  if (file == INVALID_HANDLE_VALUE)
    REPLAY_FAIL(-1, "cannot open fixture (error %lu)", (unsigned long)GetLastError());
  if (GetFileType(file) != FILE_TYPE_DISK || !GetFileSizeEx(file, &size))
    REPLAY_FAIL(-1, "fixture is not a readable disk file");
  if (size.QuadPart <= 0 || size.QuadPart > REPLAY_MAX_FILE)
    REPLAY_FAIL(-1, "fixture size %lld is outside 1..%d bytes", (long long)size.QuadPart, REPLAY_MAX_FILE);
  want = (DWORD)size.QuadPart;
  data = g_malloc((gsize)want + 1);
  while (done_bytes < want) {
    if (!ReadFile(file, data + done_bytes, want - done_bytes, &got, NULL) || got == 0)
      REPLAY_FAIL(-1, "short or failed fixture read at byte %lu", (unsigned long)done_bytes);
    done_bytes += got;
  }
  data[want] = '\0';
  CloseHandle(file);
  file = INVALID_HANDLE_VALUE;

  const char *cursor = data;
  const char *const limit = data + want;
  while (cursor < limit) {
    const char *newline = memchr(cursor, '\n', (size_t)(limit - cursor));
    const char *stop = newline != NULL ? newline : limit;
    size_t length = (size_t)(stop - cursor);
    if (length > 0 && cursor[length - 1] == '\r') length--;
    if (++physical > REPLAY_MAX_LINES) REPLAY_FAIL(-1, "more than %u physical lines", REPLAY_MAX_LINES);
    if (length >= REPLAY_MAX_LINE) REPLAY_FAIL((int)states, "line %u is %zu bytes (limit < %u)", physical, length, REPLAY_MAX_LINE);
    if (length > 0) {
      for (size_t c = 0; c < length; c++)
        if ((unsigned char)cursor[c] < 0x20 || (unsigned char)cursor[c] > 0x7e)
          REPLAY_FAIL((int)states, "line %u has a non-printable or non-ASCII byte", physical);
      if (states >= REPLAY_STATES) REPLAY_FAIL(-1, "more than %u nonempty lines", REPLAY_STATES);
      paging_replay[states].line = g_strndup(cursor, length);
      states++;
    }
    cursor = newline != NULL ? newline + 1 : limit;
  }
  if (states != REPLAY_STATES) REPLAY_FAIL(-1, "%u nonempty lines, expected exactly %u", states, REPLAY_STATES);
  for (guint i = 0; i < REPLAY_STATES; i++) {
    const char *error = paging_replay_parse(&paging_replay[i], i);
    if (error != NULL) REPLAY_FAIL((int)i, "%s", error);
  }
  g_free(data);
  return TRUE;
fail:
  if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
  g_free(data);
  paging_replay_free();
  return FALSE;
}

typedef struct { gboolean right, bottom; } ReplayCorner;

/* Feeds fixture line I, unchanged, through the real app_apply_state_reply()
 * path and asserts the actual app mode/count/index BEFORE any rendering
 * assertion.  TOTAL is the real list length (1 or 24). */
static void paging_replay_step(App *app, guint i, guint cap, const CandidateViewportRect *work,
                               const ReplayCorner *corner, gboolean check_placement,
                               int *last_page, guint *actual_transitions,
                               guint *expected_transitions, int *last_expected_page) {
  const ReplayState *state = &paging_replay[i];
  const guint total = state->names->len;
  const int ax = corner->right ? work->right - 1 : work->left;
  const int ay = corner->bottom ? work->bottom - 1 : work->top;
  candidate_view_override.work = *work;
  candidate_view_override.anchor.x = ax;
  candidate_view_override.anchor.y = ay;
  paging_replay_current = state;
  paging_apply(app, state->line, TRUE);

  /* 1. Actual parsed state first. */
  PAGING_EQ(app->mode, MODE_CANDIDATE);
  PAGING_EQ(app->registration_active, FALSE);
  PAGING_EQ(app->candidates->len, total);
  PAGING_EQ(app->candidate_index, state->index);
  for (guint k = 0; k < total && k < app->candidates->len; k++)
    paging_expect(strcmp(g_ptr_array_index(app->candidates, k),
                         g_ptr_array_index(state->names, k)) == 0,
                  "decoded candidate %u differs from the fixture list", k);

  /* 2. Rows / highlight / allocation / native containment / no-activate. */
  const PagingExpect e = paging_expected(total, state->index, cap);
  paging_check_page(app, total, &e, FALSE, work);
  PAGING_EQ(candidate_view_last.total, total);
  PAGING_EQ(candidate_view_last.page, e.page);
  PAGING_EQ(candidate_view_last.first, e.first);
  PAGING_EQ(candidate_view_last.shown, e.shown);
  PAGING_EQ(candidate_view_last.pages, e.pages);
  PAGING_EQ(candidate_view_last.selected_row, e.row);
  if (total > cap) PAGING_EQ(candidate_view_last.capacity, cap);
  if (check_placement) {
    RECT window = {0};
    GetWindowRect(paging_hwnd(app), &window);
    if (corner->right) paging_expect(window.right == work->right, "right edge %ld, expected %d", (long)window.right, work->right);
    else paging_expect(window.left == ax, "left edge %ld, expected %d", (long)window.left, ax);
    if (corner->bottom) paging_expect(window.bottom <= ay, "popup bottom %ld is not above the caret %d", (long)window.bottom, ay);
    else paging_expect(window.top == ay + 4, "popup top %ld, expected below the caret at %d", (long)window.top, ay + 4);
  }
  if (*last_page >= 0 && (int)candidate_view_last.page != *last_page) (*actual_transitions)++;
  *last_page = (int)candidate_view_last.page;
  if (*last_expected_page >= 0 && (int)e.page != *last_expected_page) (*expected_transitions)++;
  *last_expected_page = (int)e.page;

  /* 3. The identical real line again is suppressed. */
  const CandidateCounters before = candidate_counters;
  app_apply_state_reply(app, state->line);
  paging_expect(before.text_updates == candidate_counters.text_updates &&
                before.style_updates == candidate_counters.style_updates &&
                before.measures == candidate_counters.measures &&
                before.positions == candidate_counters.positions &&
                before.rows_created == candidate_counters.rows_created,
                "repeated identical real state was not suppressed");
}

static void paging_replay_pass(App *app, const char *label, const CandidateViewportRect *work,
                               guint cap, guint corner_shift, gboolean check_placement,
                               guint *processed, guint *transitions, int *first_bad,
                               const char **bad_pass) {
  static const ReplayCorner corners[] = {{TRUE, TRUE}, {TRUE, FALSE}, {FALSE, FALSE}};
  int last_page = -1, last_expected = -1;
  guint actual = 0, expected = 0;
  for (guint i = 0; i < REPLAY_STATES; i++) {
    const guint failures_before = paging_case_failures;
    paging_replay_step(app, i, cap, work, &corners[(i + corner_shift) % G_N_ELEMENTS(corners)],
                       check_placement, &last_page, &actual, &expected, &last_expected);
    (*processed)++;
    if (paging_case_failures != failures_before) {
      printf("  detail: replay pass=%s state-index=%u failed\n", label, i);
      if (*first_bad < 0) { *first_bad = (int)i; *bad_pass = label; }
    }
  }
  paging_expect(actual == expected && actual > 0,
                "replay pass=%s selected-page transitions actual=%u expected=%u (need equal, nonzero)",
                label, actual, expected);
  *transitions += actual;
}

static void paging_replay_run(App *app, const CandidateViewportRect *big, int real_width,
                              GtkWidget *window_before, GtkWidget *const *rows_before) {
  paging_replay_ran = TRUE;
  paging_case_failures = 0;
  char why[256] = "";
  int bad_index = -1;
  if (!paging_replay_load(why, sizeof(why), &bad_index)) {
    paging_cases++;
    paging_failed_cases++;
    printf("FAIL candidate-paging-real-engine-replay invalid fixture index=%d: %s\n", bad_index, why);
    fflush(stdout);
    return;
  }
  guint processed = 0, transitions = 0;
  int first_bad = -1;
  const char *bad_pass = "";

  /* Pass 1: the full work area, anchors rotating bottom/right/top corners. */
  paging_replay_pass(app, "full-work", big, CANDIDATE_VIEWPORT_MAX_ROWS, 0, TRUE,
                     &processed, &transitions, &first_bad, &bad_pass);

  /* Pass 2: constrained 200 px work height.  The real capacity is read from
   * the first real 24-candidate line, exactly as the generated 200 px case. */
  const CandidateViewportRect tall = {big->left, big->top,
      big->left + MIN(real_width, 700), big->top + 200};
  candidate_view_override.work = tall;
  candidate_view_override.anchor.x = tall.left + 40;
  candidate_view_override.anchor.y = tall.top + 10;
  paging_replay_current = &paging_replay[1];
  paging_apply(app, paging_replay[1].line, TRUE);
  paging_wait_layout(app);
  guint cap = paging_visible_rows();
  paging_expect(cap >= 1 && cap <= CANDIDATE_VIEWPORT_MAX_ROWS,
                "200px replay work height shows %u rows, expected 1..%u", cap, CANDIDATE_VIEWPORT_MAX_ROWS);
  if (cap < 1 || cap > CANDIDATE_VIEWPORT_MAX_ROWS) cap = 3;
  paging_replay_pass(app, "constrained-200", &tall, cap, 1, FALSE,
                     &processed, &transitions, &first_bad, &bad_pass);
  paging_replay_current = NULL;

  /* Real cancel hides the popup; widgets are the resident ones. */
  paging_apply(app, "STATE hiragana 0 - - - -1 - -", TRUE);
  paging_wait_layout(app);
  gboolean rows_hidden = TRUE, same = window_before == app->candidate_window;
  for (guint i = 0; i < G_N_ELEMENTS(candidate_rows); i++) {
    rows_hidden &= !gtk_widget_get_visible(candidate_rows[i]);
    same &= rows_before[i] == candidate_rows[i];
  }
  paging_expect(!gtk_widget_get_visible(app->candidate_window) &&
                !IsWindowVisible(paging_hwnd(app)) && rows_hidden,
                "replay cancel left the candidate window or rows visible");
  paging_expect(same && candidate_counters.rows_created == G_N_ELEMENTS(candidate_rows),
                "replay recreated the candidate window or rows");
  paging_expect(GetForegroundWindow() == paging_foreground_before,
                "foreground window changed during the replay");
  paging_expect(processed == 2 * REPLAY_STATES && processed / 2 == REPLAY_STATES && transitions > 0,
                "replay processed %u states (need %u per pass), %u page transitions",
                processed, REPLAY_STATES, transitions);

  paging_cases++;
  if (paging_case_failures) {
    paging_failed_cases++;
    printf("FAIL candidate-paging-real-engine-replay index=%d pass=%s processed=%u\n",
           first_bad, bad_pass, processed);
  } else {
    printf("PASS candidate-paging-real-engine-replay states=%u\n", REPLAY_STATES);
  }
  fflush(stdout);
  paging_case_failures = 0;
}

static const struct { int index; PagingExpect e; } paging_table[] = {
  {0,  {0, 9, 0, 3, 0}},
  {8,  {0, 9, 0, 3, 8}},
  {9,  {9, 9, 1, 3, 0}},
  {17, {9, 9, 1, 3, 8}},
  {18, {18, 5, 2, 3, 0}},
  {22, {18, 5, 2, 3, 4}},
};

static void paging_place_case(const CandidateViewportRect *work, int ax, int ay, int w, int h,
                              int want_x, int want_y, int want_w, int want_h) {
  int x = 0, y = 0;
  candidate_viewport_place(work, ax, ay, &w, &h, &x, &y);
  paging_expect(x == want_x && y == want_y && w == want_w && h == want_h,
                "place anchor %d,%d -> %d,%d %dx%d, expected %d,%d %dx%d",
                ax, ay, x, y, w, h, want_x, want_y, want_w, want_h);
}

static void paging_helper_cases(void) {
  PAGING_EQ(candidate_viewport_capacity(23, 1000, 24, 2, 18), 9);
  PAGING_EQ(candidate_viewport_capacity(23, 200, 24, 2, 18), 7);
  PAGING_EQ(candidate_viewport_capacity(23, 200, 24, 26, 18), 6);   /* registration line */
  PAGING_EQ(candidate_viewport_capacity(23, 110, 24, 2, 18), 3);
  PAGING_EQ(candidate_viewport_capacity(23, 30, 24, 2, 18), 1);     /* never zero */
  PAGING_EQ(candidate_viewport_capacity(5, 130, 24, 2, 18), 5);     /* fits whole: no indicator */
  PAGING_EQ(candidate_viewport_capacity(5, 100, 24, 2, 18), 3);     /* needs indicator row */
  PAGING_EQ(candidate_viewport_capacity(12, 1000, 24, 2, 18), 9);
  PAGING_EQ(candidate_viewport_capacity(0, 1000, 24, 2, 18), 0);
  PAGING_EQ(candidate_viewport_capacity(23, 0, 24, 2, 18), 9);      /* unknown geometry */
  CandidateViewport v;
  candidate_viewport_compute(&v, 23, 17, 9);
  PAGING_EQ(v.first, 9); PAGING_EQ(v.shown, 9); PAGING_EQ(v.selected_row, 8);
  PAGING_EQ(v.pages, 3); PAGING_EQ(v.page, 1);
  candidate_viewport_compute(&v, 23, 22, 9);
  PAGING_EQ(v.first, 18); PAGING_EQ(v.shown, 5); PAGING_EQ(v.selected_row, 4);
  candidate_viewport_compute(&v, 23, -1, 9);
  PAGING_EQ(v.first, 0); PAGING_EQ(v.selected_row, -1);
  candidate_viewport_compute(&v, 23, 99, 9);
  PAGING_EQ(v.first, 18); PAGING_EQ(v.selected_row, 4);
  candidate_viewport_compute(&v, 23, 17, 4);
  PAGING_EQ(v.first, 16); PAGING_EQ(v.shown, 4); PAGING_EQ(v.selected_row, 1);
  PAGING_EQ(v.pages, 6); PAGING_EQ(v.page, 4);
  candidate_viewport_compute(&v, 0, 3, 9);
  PAGING_EQ(v.shown, 0); PAGING_EQ(v.pages, 0); PAGING_EQ(v.selected_row, -1);
  candidate_viewport_compute(&v, 5, 2, 9);
  PAGING_EQ(v.shown, 5); PAGING_EQ(v.pages, 1);
  char text[96];
  candidate_viewport_compute(&v, 23, 9, 9);
  candidate_viewport_indicator(&v, text, sizeof(text));
  paging_expect(strcmp(text, "… 10-18 / 23  (2/3)") == 0, "indicator text '%s'", text);
  const CandidateViewportRect work = {0, 0, 800, 600};
  paging_place_case(&work, 790, 590, 200, 100, 600, 486, 200, 100);  /* above, left of edge */
  paging_place_case(&work, 10, 10, 200, 100, 10, 14, 200, 100);      /* below caret */
  paging_place_case(&work, -50, -50, 200, 100, 0, 0, 200, 100);      /* beyond top-left */
  paging_place_case(&work, 400, 900, 200, 100, 400, 500, 200, 100);  /* anchor below screen */
  paging_place_case(&work, 400, 300, 1000, 700, 0, 0, 800, 600);     /* larger than work */
  paging_place_case(&work, 400, 300, 0, 0, 400, 304, 1, 1);          /* degenerate size */
}

static gboolean paging_run(gpointer data) {
  App *app = data;
  GtkWidget *const window_before = app->candidate_window;
  GtkWidget *rows_before[G_N_ELEMENTS(candidate_rows)];
  memcpy(rows_before, candidate_rows, sizeof(rows_before));
  paging_foreground_before = GetForegroundWindow();

  paging_helper_cases();
  paging_finish("viewport-helper-geometry");

  MONITORINFO info = {0};
  info.cbSize = sizeof(info);
  const POINT origin = {0, 0};
  const gboolean have_work = GetMonitorInfoW(
      MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY), &info);
  const int real_width = info.rcWork.right - info.rcWork.left;
  const int real_height = info.rcWork.bottom - info.rcWork.top;
  paging_expect(have_work && real_width >= 480 && real_height >= 420,
                "private desktop work area %dx%d is too small (need at least 480x420)",
                real_width, real_height);
  paging_finish("work-area");
  if (!have_work || real_width < 480 || real_height < 420) goto done;

  /* Every test rectangle lies inside the real primary work area. */
  const CandidateViewportRect big = {info.rcWork.left, info.rcWork.top,
      info.rcWork.left + MIN(real_width, 900), info.rcWork.top + MIN(real_height, 640)};
  candidate_view_override.active = TRUE;
  candidate_view_override.work = big;
  candidate_view_override.anchor.x = big.left + 60;
  candidate_view_override.anchor.y = big.top + 60;
  char reply[4096];

  paging_apply(app, "STATE hiragana 0 - - - -1 - -", TRUE);
  paging_wait_layout(app);
  paging_expect(!gtk_widget_get_visible(app->candidate_window) &&
                !IsWindowVisible(paging_hwnd(app)), "candidate window visible without a list");
  paging_finish("initially-hidden");

  const guint table_count = G_N_ELEMENTS(paging_table);
  for (guint i = 0; i < table_count; i++) {
    paging_step(app, 0, PAGING_TOTAL, paging_table[i].index, &paging_table[i].e, &big, i == 0);
  }
  paging_finish("forward-pages");
  for (guint i = table_count; i-- > 0;) {
    paging_step(app, 0, PAGING_TOTAL, paging_table[i].index, &paging_table[i].e, &big, FALSE);
  }
  paging_finish("reverse-pages");

  {
    const PagingExpect none = {0, 9, 0, 3, -1};
    const PagingExpect last = {18, 5, 2, 3, 4};
    paging_step(app, 0, PAGING_TOTAL, -1, &none, &big, FALSE);
    paging_step(app, 0, PAGING_TOTAL, 99, &last, &big, FALSE);
    paging_step(app, 0, PAGING_TOTAL, -7, &none, &big, FALSE);
    paging_finish("selection-clamp-display-only");
  }

  /* Work-area edge anchors, real owned window, selection index 17. */
  {
    static const struct { const char *name; int right, bottom; } anchors[] = {
      {"anchor-top-left", 0, 0}, {"anchor-top-right", 1, 0},
      {"anchor-bottom-left", 0, 1}, {"anchor-bottom-right", 1, 1},
    };
    for (guint i = 0; i < G_N_ELEMENTS(anchors); i++) {
      const int ax = anchors[i].right ? big.right - 1 : big.left;
      const int ay = anchors[i].bottom ? big.bottom - 1 : big.top;
      candidate_view_override.anchor.x = ax;
      candidate_view_override.anchor.y = ay;
      paging_step(app, 0, PAGING_TOTAL, 17, &paging_table[3].e, &big, TRUE);
      RECT window = {0};
      GetWindowRect(paging_hwnd(app), &window);
      if (anchors[i].right) paging_expect(window.right == big.right, "right edge %ld, expected %d", (long)window.right, big.right);
      else paging_expect(window.left == ax, "left edge %ld, expected %d", (long)window.left, ax);
      if (anchors[i].bottom) paging_expect(window.bottom <= ay, "popup bottom %ld is not above the caret %d", (long)window.bottom, ay);
      else paging_expect(window.top == ay + 4, "popup top %ld, expected below the caret at %d", (long)window.top, ay + 4);
      paging_finish(anchors[i].name);
    }
    candidate_view_override.anchor.x = big.right + 300;
    candidate_view_override.anchor.y = big.bottom + 300;
    paging_step(app, 0, PAGING_TOTAL, 22, &paging_table[5].e, &big, TRUE);
    candidate_view_override.anchor.x = big.left - 300;
    candidate_view_override.anchor.y = big.top - 300;
    paging_step(app, 0, PAGING_TOTAL, 0, &paging_table[0].e, &big, TRUE);
    paging_finish("anchor-outside-work-area");
  }

  /* Constrained work heights: capacity is chosen before layout; the selected
   * row must stay inside the owned window and the work rectangle. */
  guint capacity_110 = 0;
  for (int direction = 0; direction < 2; direction++) {
    const CandidateViewportRect tight = {big.left, big.top,
        big.left + MIN(real_width, 700), big.top + 110};
    candidate_view_override.work = tight;
    candidate_view_override.anchor.x = tight.left + 40;
    candidate_view_override.anchor.y = tight.top + 55;
    paging_reply(reply, sizeof(reply), 0, PAGING_TOTAL, 0);
    paging_apply(app, reply, TRUE);
    paging_wait_layout(app);
    capacity_110 = paging_visible_rows();
    paging_expect(capacity_110 >= 1 && capacity_110 < CANDIDATE_VIEWPORT_MAX_ROWS,
                  "110px work height shows %u rows, expected 1..8", capacity_110);
    if (capacity_110 < 1 || capacity_110 >= CANDIDATE_VIEWPORT_MAX_ROWS) capacity_110 = 3;
    for (guint n = 0; n < PAGING_TOTAL; n++) {
      const int index = direction == 0 ? (int)n : (int)(PAGING_TOTAL - 1 - n);
      const PagingExpect e = paging_expected(PAGING_TOTAL, index, capacity_110);
      paging_step(app, 0, PAGING_TOTAL, index, &e, &tight, FALSE);
    }
    paging_finish(direction == 0 ? "constrained-110-forward" : "constrained-110-reverse");
  }
  {
    const CandidateViewportRect tall = {big.left, big.top,
        big.left + MIN(real_width, 700), big.top + 200};
    candidate_view_override.work = tall;
    candidate_view_override.anchor.x = tall.left + 40;
    candidate_view_override.anchor.y = tall.top + 10;
    paging_reply(reply, sizeof(reply), 0, PAGING_TOTAL, 0);
    paging_apply(app, reply, TRUE);
    paging_wait_layout(app);
    const guint capacity_200 = paging_visible_rows();
    paging_expect(capacity_200 >= capacity_110 && capacity_200 <= CANDIDATE_VIEWPORT_MAX_ROWS,
                  "200px work height shows %u rows, fewer than the %u at 110px",
                  capacity_200, capacity_110);
    const guint cap = capacity_200 >= 1 && capacity_200 <= CANDIDATE_VIEWPORT_MAX_ROWS ? capacity_200 : 3;
    for (int edge = 0; edge < 2; edge++) {
      candidate_view_override.anchor.y = edge ? tall.bottom - 1 : tall.top + 10;
      static const int picks[] = {0, 17, 22};
      for (guint n = 0; n < G_N_ELEMENTS(picks); n++) {
        const PagingExpect e = paging_expected(PAGING_TOTAL, picks[n], cap);
        paging_step(app, 0, PAGING_TOTAL, picks[n], &e, &tall, n == 0);
      }
    }
    paging_finish("constrained-200-top-and-bottom");
  }

  /* Registration keeps its single compact line; nested candidates page. */
  candidate_view_override.work = big;
  candidate_view_override.anchor.x = big.left + 100;
  candidate_view_override.anchor.y = big.top + 100;
  {
    const PagingExpect line = {0, 0, 0, 0, -1};
    paging_step(app, 2, 0, -1, &line, &big, TRUE);
    paging_expect(strncmp(gtk_label_get_text(GTK_LABEL(candidate_rows[0])), "［登録］", strlen("［登録］")) == 0,
                  "registration line text '%s'", gtk_label_get_text(GTK_LABEL(candidate_rows[0])));
    RECT client = {0};
    int min_h = 0, nat_h = 0;
    GetClientRect(paging_hwnd(app), &client);
    gtk_widget_measure(candidate_rows[0], GTK_ORIENTATION_VERTICAL, -1, &min_h, &nat_h, NULL, NULL);
    paging_expect(abs((int)client.bottom - (int)(nat_h * paging_scale(app) + 0.5)) <= 2,
                  "registration popup height %ld is not one line (%d)", (long)client.bottom, nat_h);
    paging_finish("registration-single-line");
    const PagingExpect nested = {9, 9, 1, 3, 1};
    paging_step(app, 1, PAGING_TOTAL, 10, &nested, &big, TRUE);
    paging_finish("registration-nested-page");
  }

  paging_apply(app, "STATE hiragana 0 - - - -1 - -", FALSE);
  paging_wait_layout(app);
  {
    gboolean rows_hidden = TRUE;
    for (guint i = 0; i < G_N_ELEMENTS(candidate_rows); i++)
      rows_hidden &= !gtk_widget_get_visible(candidate_rows[i]);
    paging_expect(!gtk_widget_get_visible(app->candidate_window) &&
                  !IsWindowVisible(paging_hwnd(app)) && rows_hidden,
                  "cancel left the candidate window or rows visible");
    paging_finish("hidden-after-cancel");
  }

  /* Observer-only: still native no-activate, nothing took the foreground. */
  {
    const LONG_PTR style = GetWindowLongPtrW(paging_hwnd(app), GWL_EXSTYLE);
    paging_expect((style & WS_EX_NOACTIVATE) && (style & WS_EX_TOOLWINDOW),
                  "ex-style 0x%llx lost noactivate/toolwindow", (unsigned long long)style);
    paging_expect(GetForegroundWindow() == paging_foreground_before,
                  "foreground window changed during the run");
    paging_finish("noactivate-observer");
  }

  /* Rows are the resident cached widgets: no per-state allocation. */
  {
    gboolean same = window_before == app->candidate_window;
    for (guint i = 0; i < G_N_ELEMENTS(candidate_rows); i++) same &= rows_before[i] == candidate_rows[i];
    paging_expect(same, "candidate window or rows were recreated");
    paging_expect(candidate_counters.rows_created == G_N_ELEMENTS(candidate_rows),
                  "rows_created = %u, expected %u", candidate_counters.rows_created,
                  (guint)G_N_ELEMENTS(candidate_rows));
    paging_finish("row-reuse-and-counters");
  }

  /* Optional: the original cases above are untouched; a supplied replay
   * fixture adds exactly one more case. */
  if (paging_replay_requested())
    paging_replay_run(app, &big, real_width, window_before, rows_before);

done:
  candidate_view_override.active = FALSE;
  paging_replay_current = NULL;
  if (paging_replay_requested() && !paging_replay_ran) {
    /* A supplied fixture must never be silently skipped (e.g. early exit). */
    paging_cases++;
    paging_failed_cases++;
    printf("FAIL candidate-paging-real-engine-replay not run (earlier setup failure)\n");
  }
  paging_replay_free();
  printf("%s candidate-paging-selftest cases=%u failures=%u\n",
         paging_failed_cases ? "FAIL" : "PASS", paging_cases, paging_failed_cases);
  fflush(stdout);
  app->settings_smoke_failed |= paging_failed_cases != 0;
  gtk_window_destroy(GTK_WINDOW(app->candidate_window));
  gtk_window_destroy(GTK_WINDOW(app->window));
  g_application_quit(G_APPLICATION(app->gtk_app));
  return G_SOURCE_REMOVE;
}

static void on_activate(GtkApplication *gtk_app, gpointer user_data) {
  skkui_restart_test_trace("activate");
  if (theme_window_selftest) theme_settings_stage("activate");
  App *app = (App *)user_data;
  app->gtk_app = gtk_app;

  if (candidate_profile) {
    if (app->window) return;
    resident_settings_start(app);
    build_pill(app);
    candidate_profile_start(app);
    return;
  }

  if (candidate_paging_selftest) {
    /* Self-contained: no settings, endpoint, pipe or poll. */
    if (app->window) return;
    build_pill(app);
    HANDLE watchdog = CreateThread(NULL, 0, paging_watchdog, NULL, 0, NULL);
    if (watchdog) CloseHandle(watchdog);
    g_idle_add(paging_run, app);
    return;
  }

  skkui_restart_test_trace("load-settings");
  settings_load(&app->settings);
  skkui_restart_test_trace("settings-loaded");
  resident_settings_start(app);
  skkui_restart_test_trace("endpoint-started");

  if (app->settings_only) {
    /* --settings: a short-lived launcher for a future Start-menu
     * shortcut (task brief). No pill, no STATUS polling -- just the
     * settings window, and the process exits when it is closed (see
     * close_settings_window()). */
    skkui_restart_test_trace("open-settings");
    if (theme_window_selftest) theme_settings_stage("activate-open-settings");
    open_settings_window(app);
    if (theme_window_selftest) theme_settings_stage("activate-settings-opened");
    skkui_restart_test_trace("settings-opened");
    if (initial_rules) rules_show(app->settings_window);
    if (initial_editor) editor_show(app->settings_window);
    return;
  }

  if (app->window) {
    app_sync_pill_visibility(app);
    return;
  }
  build_pill(app);
  app_sync_pill_visibility(app);
  app_read_state_mirror(app);
  schedule_poll(app);
}

int main(int argc, char **argv) {
  /* --settings-selftest runs entirely headless, before any GTK/pipe
   * initialization, and exits immediately -- see settings.h's
   * settings_selftest() docstring for the DDSKK_SETTINGS_KEY safety
   * guard this requires the caller to set. */
  for (int i = 1; i < argc; i++) {
    if (strcmp(argv[i], "--editor-selftest") == 0) return editor_selftest();
    if (strcmp(argv[i], "--editor-apply-selftest") == 0) return editor_apply_selftest();
    if (strcmp(argv[i], "--rules-selftest") == 0) return rules_selftest();
    if (strcmp(argv[i], "--rules-apply-selftest") == 0) return rules_apply_selftest();
    if (strcmp(argv[i], "--rules-parse-selftest") == 0) return rules_parse_selftest();
    if (strcmp(argv[i], "--text-settings-selftest") == 0) return text_settings_selftest();
    if (strcmp(argv[i], "--settings-selftest") == 0) return settings_selftest();
    if (strcmp(argv[i], "--theme-self-test") == 0 ||
        strcmp(argv[i], "--theme-selftest") == 0) return theme_settings_selftest();
  }

  gboolean settings_only = FALSE;
  gboolean settings_smoke = FALSE;
  gboolean profile_requested = FALSE;
  for (int i = 1; i < argc; i++) {
    if (strcmp(argv[i], "--editor") == 0) initial_editor = settings_only = TRUE;
    if (strcmp(argv[i], "--rules") == 0) initial_rules = settings_only = TRUE;
    if (strcmp(argv[i], "--settings") == 0) settings_only = TRUE;
    if (strcmp(argv[i], "--settings-window-selftest") == 0) settings_only = settings_smoke = TRUE;
    if (strcmp(argv[i], "--settings-methods-selftest") == 0)
      method_catalog_selftest = settings_only = settings_smoke = TRUE;
    if (strcmp(argv[i], "--settings-method-apply-selftest") == 0)
      method_apply_selftest = settings_only = settings_smoke = TRUE;
    if (strcmp(argv[i], "--settings-theme-window-selftest") == 0)
      theme_window_selftest = settings_only = settings_smoke = TRUE;
    if (strcmp(argv[i], "--settings-host-restart-selftest") == 0) {
      wchar_t identity[512];
      const char *pipe = getenv("DDSKK_PIPE_NAME");
      settings_registry_path(identity, G_N_ELEMENTS(identity));
      if (wcsstr(identity, L"Software\\NativeIME-Tests\\") != identity ||
          !pipe || strcmp(pipe, "\\\\.\\pipe\\ddskk-ime-v1") == 0) return 2;
      host_restart_selftest = settings_only = settings_smoke = TRUE;
      skkui_restart_test_trace("parsed");
    }
    if (strcmp(argv[i], "--candidate-profile") == 0) profile_requested = TRUE;
    if (strcmp(argv[i], "--candidate-paging-selftest") == 0) candidate_paging_selftest = TRUE;
  }
  /* Before any window or GTK state exists: private identity + private desktop. */
  if (candidate_paging_selftest && !paging_private_environment()) return 2;

  if (initial_rules || initial_editor) {
    wchar_t identity[512]; settings_registry_path(identity,512);
    HWND endpoint = FindWindowExW(HWND_MESSAGE,NULL,L"NeLispSumiSettingsV1",identity);
    DWORD_PTR ack=0;
    UINT request=RegisterWindowMessageW(initial_editor ? L"NativeIME.Sumi.ShowEditor.v1" : L"NativeIME.Sumi.ShowRules.v1");
    if (endpoint && request && SendMessageTimeoutW(endpoint,request,0,0,
        SMTO_ABORTIFHUNG,500,&ack) && ack==1) return 0;
  }
  App app;
  memset(&app, 0, sizeof(app));
  pipe_client_init(&app.pipe);
  app.mode = MODE_UNREACHABLE;
  app.previous_base = MODE_HIRAGANA;
  app.have_state = FALSE;
  if (settings_smoke || profile_requested) {
    wchar_t key[512]; settings_registry_path(key, 512);
    if (wcsncmp(key, L"Software\\NativeIME-Tests\\", 25) != 0 ||
        !getenv("NELISP_IME_INPUT_RULES") || !*getenv("NELISP_IME_INPUT_RULES") ||
        !getenv("NELISP_IME_KEYMAP_FILE") || !*getenv("NELISP_IME_KEYMAP_FILE")) {
      fprintf(stderr, "Hidden window selftest requires a private NativeIME-Tests key and both file overrides\n");
      return 1;
    }
  }
  /* The private key was validated above; seed sentinels and invalid values
   * before the window loads them. */
  if (theme_window_selftest) {
    theme_settings_stage("main-before-seed");
    if (!theme_settings_selftest_seed()) return 1;
    theme_settings_stage("main-seeded");
    HANDLE watchdog = CreateThread(NULL, 0, theme_window_watchdog, NULL, 0, NULL);
    if (watchdog) CloseHandle(watchdog);
  }
  app.settings_smoke = settings_smoke;
  CandidateProfile profile = {0};
  if (profile_requested) {
    if (!candidate_profile_private_identity()) return 2;
    candidate_profile = &profile;
  }
  app.settings_only = settings_only;
  if (theme_window_selftest) theme_settings_stage("before-settings-defaults");
  settings_defaults(&app.settings); /* overwritten by settings_load() in on_activate() */
  if (theme_window_selftest) theme_settings_stage("after-settings-defaults");
  app.label_font = pango_font_description_from_string("Sans 14");
  if (theme_window_selftest) theme_settings_stage("after-font-description");
  app.candidates = g_ptr_array_new_with_free_func(g_free);
  app.candidate_index = -1;
  app.registration_reading = g_strdup("");
  app.registration_text = g_strdup("");
  app.registration_pending = g_strdup("");

  /* NON_UNIQUE when opening settings: with the default GApplication
   * uniqueness, a second `sumi-skk-ui --settings` launch would merely
   * re-activate the already-running indicator instance (whose
   * settings_only is FALSE) and exit, so no settings window ever
   * appeared. The settings window is a short-lived secondary surface;
   * letting it be its own process alongside the pill is the simple,
   * correct behavior.
   *
   * DDSKK_ALLOW_MULTIPLE_INSTANCES additionally forces NON_UNIQUE for a
   * plain (non-`--settings') launch too -- default off, so ordinary use
   * keeps the single-pill behavior. Exists because GApplication
   * uniqueness is scoped to the app ID for the whole user session: a
   * second plain launch while any instance (pill OR a `--settings'
   * window, since GTK's uniqueness applies per app ID regardless of
   * which flags registered it first) is already running otherwise gets
   * silently absorbed into that pre-existing instance -- it exits
   * almost immediately with status 0 and never runs its own
   * on_activate()/STATUS-poll/logging code at all, which looks
   * indistinguishable from a hang or a crash from the outside (an empty
   * stdout log, confirmed directly: a plain launch next to an
   * already-running pill exits in under a second with no output).
   * verify/verify.ps1 sets this so it can test a freshly built exe
   * without disturbing whatever pill/settings instances a developer
   * already has open. */
  wchar_t identity[512];
  settings_registry_path(identity, 512);
  if (theme_window_selftest) theme_settings_stage("after-settings-identity");
  const gboolean allow_multiple = getenv("DDSKK_ALLOW_MULTIPLE_INSTANCES") != NULL ||
      wcscmp(identity, L"Software\\NativeIME") != 0;
  GtkApplication *gtk_app = gtk_application_new(
      "dev.nelisp-skk-ime.sumi-ui",
      (settings_only || allow_multiple) ? G_APPLICATION_NON_UNIQUE : G_APPLICATION_DEFAULT_FLAGS);
  if (theme_window_selftest) theme_settings_stage("after-application-new");
  g_signal_connect(gtk_app, "activate", G_CALLBACK(on_activate), &app);
  /* Do NOT hand our own flags to GTK: GApplication parses the command
   * line itself and aborts on options it does not know ("--settings は
   * 不明なオプションです"). Everything we accept was consumed above. */
  if (theme_window_selftest) theme_settings_stage("before-application-run");
  const int status = g_application_run(G_APPLICATION(gtk_app), 1, argv);
  if (state_idle_id) { g_source_remove(state_idle_id); state_idle_id = 0; }
  if (settings_endpoint) DestroyWindow(settings_endpoint);
  if (app.state_sequence) UnmapViewOfFile((const void *)app.state_sequence);
  if (app.state_map) CloseHandle(app.state_map);
  memset(candidate_rows, 0, sizeof(candidate_rows));
  g_object_unref(gtk_app);
  pango_font_description_free(app.label_font);
  pipe_client_disconnect(&app.pipe);
  g_free(app.registration_reading);
  g_free(app.registration_text);
  g_free(app.registration_pending);
  g_free(app.last_state_reply);
  g_ptr_array_free(app.candidates, TRUE);
  return app.settings_smoke_failed || profile.failed ? 1 : status;
}
