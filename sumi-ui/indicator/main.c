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
#include "registration-focus.h"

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

static void app_refresh_candidate_window(App *app) {
  if (app->candidate_window == NULL || app->candidate_box == NULL) return;
  const gboolean registering = app->registration_active;
  const gboolean visible = registering ||
                           (app->mode == MODE_CANDIDATE &&
                            app->candidates->len > 0);
  if (!visible) {
    gtk_widget_set_visible(app->candidate_window, FALSE);
    for (guint i = 0; i < G_N_ELEMENTS(candidate_rows); ++i)
      gtk_widget_set_visible(candidate_rows[i], FALSE);
    return;
  }
  /* Registration presents a focusable entry. Capture the editor caret
   * first, before GetForegroundWindow() would resolve Sumi itself. */
  POINT input_anchor = {0};
  const gboolean have_input_anchor = candidate_profile
      ? (input_anchor.x = 120, input_anchor.y = 120, TRUE)
      : get_input_anchor(&input_anchor);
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
  const guint limit = MIN(app->candidates->len, 9);
  for (guint i = 0; i < 9; i++) {
    GtkWidget *row = candidate_rows[i + 1];
    if (i >= limit) {
      gtk_widget_set_visible(row, FALSE);
      candidate_row_selected(row, FALSE);
      continue;
    }
    const char *candidate = g_ptr_array_index(app->candidates, i);
    /* STATE replies are bounded to 8192 bytes at every transport boundary;
     * six-digit scalar decoding shrinks that payload. Avoid one temporary
     * allocation per unchanged label on every selection move. */
    char text[8192];
    g_snprintf(text, sizeof(text), i == (guint)app->candidate_index
                  ? "▶ %u. %s" : "   %u. %s", i + 1, candidate);
    candidate_row_text(row, text);
    candidate_row_selected(row, i == (guint)app->candidate_index);
    gtk_widget_set_visible(row, TRUE);
  }
  gtk_widget_set_visible(candidate_rows[10], app->candidates->len > limit);
  /* A candidate list is an observer, never an input target.  In
   * particular, gtk_window_present() activates a GtkWindow on Windows;
   * that stole focus from the editor after every 500 ms STATUS poll and
   * made its arrow keys appear dead.  Show the already-realized tool
   * window without activation instead. */
  gtk_widget_set_visible(app->candidate_window, TRUE);
  GdkSurface *candidate_surface = gtk_native_get_surface(GTK_NATIVE(app->candidate_window));
  if (candidate_surface != NULL && GDK_IS_WIN32_SURFACE(candidate_surface)) {
    HWND candidate_hwnd = gdk_win32_surface_get_handle(candidate_surface);
    MONITORINFO monitor = {0};
    monitor.cbSize = sizeof(monitor);
    if (have_input_anchor &&
        GetMonitorInfoW(MonitorFromPoint(input_anchor, MONITOR_DEFAULTTONEAREST), &monitor)) {
      /* CorvusSKK's _CalcWindowRect measures the current registration line
       * or current candidate page and calls SetWindowPos with that exact
       * size every time.  GTK's default size is only an initial hint and
       * kept our old 250px window visually unchanged.  Measure the rebuilt
       * box now, so one candidate is one row and N candidates are N rows;
       * registration stays exactly one compact line unless nested
       * conversion candidates are present. */
      int min_width = 0, natural_width = 0;
      int min_height = 0, natural_height = 0;
      const gint64 measure_start = candidate_profile ? g_get_monotonic_time() : 0;
      candidate_counters.measures++;
      gtk_widget_measure(app->candidate_box, GTK_ORIENTATION_HORIZONTAL, -1,
                         &min_width, &natural_width, NULL, NULL);
      int width = MAX(min_width, natural_width);
      const int work_width = monitor.rcWork.right - monitor.rcWork.left;
      width = CLAMP(width, registering ? 72 : 96, MAX(96, work_width * 2 / 3));
      gtk_widget_measure(app->candidate_box, GTK_ORIENTATION_VERTICAL, width,
                         &min_height, &natural_height, NULL, NULL);
      int height = MAX(min_height, natural_height);
      if (candidate_profile)
        candidate_counters.measure_us += g_get_monotonic_time() - measure_start;
      const int work_height = monitor.rcWork.bottom - monitor.rcWork.top;
      height = CLAMP(height, 1, MAX(1, work_height));
      int x = input_anchor.x;
      int y = input_anchor.y + 4;
      /* Keep the list on the same monitor and off the taskbar. */
      if (x + width > monitor.rcWork.right) x = monitor.rcWork.right - width;
      if (y + height > monitor.rcWork.bottom) y = input_anchor.y - height - 4;
      if (x < monitor.rcWork.left) x = monitor.rcWork.left;
      if (y < monitor.rcWork.top) y = monitor.rcWork.top;
      /* Preserve the original raise within the topmost group on every
       * changed state, even when the measured rectangle is unchanged. */
      SetWindowPos(candidate_hwnd, HWND_TOPMOST, x, y, width, height,
                   SWP_NOACTIVATE | SWP_SHOWWINDOW);
      candidate_counters.positions++;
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

void skkui_window_selftest(App *app, SettingsWindow *sw, GtkWidget *notebook) {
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
  const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
  SetWindowLongPtrW(hwnd, GWL_EXSTYLE, style | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW);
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

static void on_activate(GtkApplication *gtk_app, gpointer user_data) {
  skkui_restart_test_trace("activate");
  App *app = (App *)user_data;
  app->gtk_app = gtk_app;

  if (candidate_profile) {
    if (app->window) return;
    resident_settings_start(app);
    build_pill(app);
    candidate_profile_start(app);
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
    open_settings_window(app);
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
  }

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
  app.settings_smoke = settings_smoke;
  CandidateProfile profile = {0};
  if (profile_requested) {
    if (!candidate_profile_private_identity()) return 2;
    candidate_profile = &profile;
  }
  app.settings_only = settings_only;
  settings_defaults(&app.settings); /* overwritten by settings_load() in on_activate() */
  app.label_font = pango_font_description_from_string("Sans 14");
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
  const gboolean allow_multiple = getenv("DDSKK_ALLOW_MULTIPLE_INSTANCES") != NULL ||
      wcscmp(identity, L"Software\\NativeIME") != 0;
  GtkApplication *gtk_app = gtk_application_new(
      "dev.nelisp-skk-ime.sumi-ui",
      (settings_only || allow_multiple) ? G_APPLICATION_NON_UNIQUE : G_APPLICATION_DEFAULT_FLAGS);
  g_signal_connect(gtk_app, "activate", G_CALLBACK(on_activate), &app);
  /* Do NOT hand our own flags to GTK: GApplication parses the command
   * line itself and aborts on options it does not know ("--settings は
   * 不明なオプションです"). Everything we accept was consumed above. */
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
