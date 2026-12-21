/* theme-selftest.c -- TEST-ONLY drivers for the NeLisp color theme code.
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
 * Nothing here is product logic.  The registry helpers below are an
 * INDEPENDENT oracle (they deliberately bypass theme-store.el so a backend
 * bug cannot hide itself); palette and key names are always asked from the
 * NeLisp functions.  Output lines are "PASS <prefix><name>".
 */

#define WIN32_LEAN_AND_MEAN
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif
#include <windows.h>

#include <gtk/gtk.h>

#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

#include "settings.h"
#include "theme-settings.h"
#include "theme-abi.inc"

enum { SKK_THEME_DDSKK = 0, SKK_THEME_CORVUS = 1 };
enum { SKK_MODE_HIRAGANA = 0, SKK_MODE_KATAKANA = 1, SKK_MODE_LATIN = 3, SKK_MODE_WIDE_LATIN = 4, SKK_MODE_CLOSED = 6, SKK_MODE_COUNT = 7 };
enum { SKK_COLOR_TEXT = 0, SKK_COLOR_BACKGROUND = 1, SKK_COLOR_BORDER = 2 };
enum { TUI_NAME_CAP = 128 };

/* NeLisp functions (theme-logic.el / theme-resolve.el). */
extern int64_t th_default_color(int64_t theme, int64_t dark, int64_t mode, int64_t comp);
/* SLOT is mode * 3 + component. */
extern int64_t th_value_name(wchar_t *out, int64_t theme, int64_t dark, int64_t slot);
extern const char *th_theme_name(int64_t theme);
extern const char *th_variant_name(int64_t dark);
extern const char *th_mode_name(int64_t mode);
extern const char *th_component_name(int64_t comp);
extern int64_t skkui_theme_color_for(int64_t mode, int64_t previous_base, int64_t comp);

static COLORREF tui_default_color(int theme, int dark, int mode, int component) {
  return (COLORREF)th_default_color(theme, dark, mode, component);
}

static void tui_slot_name(wchar_t *out, int theme, int dark, int mode, int component) {
  th_value_name(out, theme, dark, mode * 3 + component);
}

static ThemeUi *tui_for_window(GtkWidget *window, gboolean create) {
  (void)create;
  return theme_settings_ui(window);
}

static void tui_colorref_to_rgba(COLORREF color, GdkRGBA *out) {
  out->red = (color & 0xff) / 255.0f;
  out->green = ((color >> 8) & 0xff) / 255.0f;
  out->blue = ((color >> 16) & 0xff) / 255.0f;
  out->alpha = 1.0f;
}

static COLORREF tui_rgba_to_colorref(const GdkRGBA *rgba) {
  int r = (int)(rgba->red * 255.0f + 0.5f);
  int g = (int)(rgba->green * 255.0f + 0.5f);
  int b = (int)(rgba->blue * 255.0f + 0.5f);
  r = CLAMP(r, 0, 255);
  g = CLAMP(g, 0, 255);
  b = CLAMP(b, 0, 255);
  return (COLORREF)(((DWORD)b << 16) | ((DWORD)g << 8) | (DWORD)r);
}

static gboolean tui_absent(LSTATUS status) {
  return status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND;
}

static LSTATUS tui_read_sz(const wchar_t *key, const wchar_t *name, wchar_t *out, size_t cap) {
  DWORD bytes = (DWORD)(cap * sizeof(wchar_t));
  out[0] = L'\0';
  LSTATUS status = RegGetValueW(HKEY_CURRENT_USER, key, name, RRF_RT_REG_SZ, NULL, out, &bytes);
  if (status != ERROR_SUCCESS) out[0] = L'\0';
  return status;
}

static LSTATUS tui_read_dword(const wchar_t *key, const wchar_t *name, DWORD *out) {
  DWORD bytes = sizeof(DWORD);
  DWORD value = 0;
  LSTATUS status = RegGetValueW(HKEY_CURRENT_USER, key, name, RRF_RT_REG_DWORD, NULL, &value, &bytes);
  if (status == ERROR_SUCCESS) *out = value;
  return status;
}

static gboolean tui_write_sz(const wchar_t *key, const wchar_t *name, const wchar_t *value) {
  return RegSetKeyValueW(HKEY_CURRENT_USER, key, name, REG_SZ, value,
                         (DWORD)((wcslen(value) + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
}

static gboolean tui_write_dword(const wchar_t *key, const wchar_t *name, DWORD value) {
  return RegSetKeyValueW(HKEY_CURRENT_USER, key, name, REG_DWORD, &value, sizeof(value)) == ERROR_SUCCESS;
}



typedef struct {
  const char *prefix;
  int fails;
} TuiT;

static const char *volatile tui_last_stage = "none";

void theme_settings_stage(const char *stage) {
  tui_last_stage = stage;
  fprintf(stderr, "theme-stage: %s\n", stage);
  fflush(stderr);
}

const char *theme_settings_last_stage(void) {
  return tui_last_stage;
}

static void tui_check(TuiT *t, const char *name, gboolean ok) {
  theme_settings_stage(name); /* name is always a string literal */
  printf("%s %s%s\n", ok ? "PASS" : "FAIL", t->prefix, name);
  fflush(stdout);
  if (!ok) t->fails++;
}

static gboolean tui_private_key(wchar_t *key, size_t cap) {
  settings_registry_path(key, cap);
  return _wcsnicmp(key, L"Software\\NativeIME-Tests\\", 25) == 0;
}

static gboolean tui_reg_dword_is(const wchar_t *key, const wchar_t *name, DWORD expected) {
  DWORD value = 0;
  return tui_read_dword(key, name, &value) == ERROR_SUCCESS && value == expected;
}

static gboolean tui_reg_sz_is(const wchar_t *key, const wchar_t *name, const wchar_t *expected) {
  wchar_t text[260];
  return tui_read_sz(key, name, text, G_N_ELEMENTS(text)) == ERROR_SUCCESS &&
         wcscmp(text, expected) == 0;
}

static gboolean tui_reg_absent(const wchar_t *key, const wchar_t *name) {
  return tui_absent(RegGetValueW(HKEY_CURRENT_USER, key, name, RRF_RT_ANY, NULL, NULL, NULL));
}

static gboolean tui_reg_slot_is(const wchar_t *key, int t, int v, int m, int c, DWORD expected) {
  wchar_t name[TUI_NAME_CAP];
  tui_slot_name(name, t, v, m, c);
  return tui_reg_dword_is(key, name, expected);
}

static gboolean tui_reg_slot_absent(const wchar_t *key, int t, int v, int m, int c) {
  wchar_t name[TUI_NAME_CAP];
  tui_slot_name(name, t, v, m, c);
  return tui_reg_absent(key, name);
}

static gboolean tui_sentinels_intact(const wchar_t *key) {
  return tui_reg_dword_is(key, L"ThemeSentinel", 0xA5A5A5) &&
         tui_reg_dword_is(key, L"ModeIndicatorMs", 4321) &&
         tui_reg_sz_is(key, L"SkkServHost", L"sentinel.example") &&
         tui_reg_dword_is(key, L"ModeColorKana", 0x123456);
}

/* Sentinels (unrelated + legacy), one valid override in an unedited slot,
 * and two invalid slot values (wrong type, out of range). */
static void tui_seed(const wchar_t *key) {
  tui_write_dword(key, L"ThemeSentinel", 0xA5A5A5);
  tui_write_dword(key, L"ModeIndicatorMs", 4321);
  tui_write_sz(key, L"SkkServHost", L"sentinel.example");
  tui_write_dword(key, L"ModeColorKana", 0x123456);
  wchar_t name[TUI_NAME_CAP];
  tui_slot_name(name, SKK_THEME_CORVUS, 1, SKK_MODE_HIRAGANA, SKK_COLOR_TEXT);
  tui_write_dword(key, name, 0x0A0B0C);
  tui_slot_name(name, SKK_THEME_DDSKK, 0, SKK_MODE_LATIN, SKK_COLOR_BORDER);
  tui_write_sz(key, name, L"bad");
  tui_slot_name(name, SKK_THEME_DDSKK, 1, SKK_MODE_CLOSED, SKK_COLOR_TEXT);
  tui_write_dword(key, name, 0x01000000u);
}

gboolean theme_settings_selftest_seed(void) {
  wchar_t key[512];
  if (!tui_private_key(key, G_N_ELEMENTS(key))) return FALSE;
  tui_seed(key);
  return TRUE;
}

static COLORREF tui_get_cell(ThemeUi *ui, int mode, int component) {
  return tui_rgba_to_colorref(gtk_color_dialog_button_get_rgba(
      GTK_COLOR_DIALOG_BUTTON(ui->buttons[mode][component])));
}

static void tui_set_cell(ThemeUi *ui, int mode, int component, COLORREF color) {
  GdkRGBA rgba;
  tui_colorref_to_rgba(color, &rgba);
  gtk_color_dialog_button_set_rgba(GTK_COLOR_DIALOG_BUTTON(ui->buttons[mode][component]), &rgba);
}

/* Drives the real dropdowns/color buttons and checks that unsaved edits
 * survive preset and variant switches. */
static void tui_drive_edit(ThemeUi *ui, TuiT *t) {
  gtk_drop_down_set_selected(GTK_DROP_DOWN(ui->preset_dd), SKK_THEME_CORVUS);
  gtk_drop_down_set_selected(GTK_DROP_DOWN(ui->appearance_dd), 2);
  gtk_drop_down_set_selected(GTK_DROP_DOWN(ui->variant_dd), 0);
  tui_check(t, "preset-shows-corvus-light-default",
            tui_get_cell(ui, SKK_MODE_HIRAGANA, SKK_COLOR_BACKGROUND) ==
            tui_default_color(SKK_THEME_CORVUS, 0, SKK_MODE_HIRAGANA, SKK_COLOR_BACKGROUND));
  tui_set_cell(ui, SKK_MODE_HIRAGANA, SKK_COLOR_BACKGROUND, 0x112233);
  gtk_drop_down_set_selected(GTK_DROP_DOWN(ui->variant_dd), 1);
  tui_check(t, "dark-variant-shows-default-and-seeded-override",
            tui_get_cell(ui, SKK_MODE_HIRAGANA, SKK_COLOR_BACKGROUND) ==
            tui_default_color(SKK_THEME_CORVUS, 1, SKK_MODE_HIRAGANA, SKK_COLOR_BACKGROUND) &&
            tui_get_cell(ui, SKK_MODE_HIRAGANA, SKK_COLOR_TEXT) == 0x0A0B0C);
  tui_set_cell(ui, SKK_MODE_CLOSED, SKK_COLOR_BORDER, 0x445566);
  gtk_drop_down_set_selected(GTK_DROP_DOWN(ui->preset_dd), SKK_THEME_DDSKK);
  tui_check(t, "other-preset-unaffected-and-invalid-slot-defaults",
            tui_get_cell(ui, SKK_MODE_CLOSED, SKK_COLOR_BORDER) ==
            tui_default_color(SKK_THEME_DDSKK, 1, SKK_MODE_CLOSED, SKK_COLOR_BORDER) &&
            tui_get_cell(ui, SKK_MODE_CLOSED, SKK_COLOR_TEXT) ==
            tui_default_color(SKK_THEME_DDSKK, 1, SKK_MODE_CLOSED, SKK_COLOR_TEXT));
  gtk_drop_down_set_selected(GTK_DROP_DOWN(ui->preset_dd), SKK_THEME_CORVUS);
  tui_check(t, "dark-edit-retained-after-switch",
            tui_get_cell(ui, SKK_MODE_CLOSED, SKK_COLOR_BORDER) == 0x445566);
  gtk_drop_down_set_selected(GTK_DROP_DOWN(ui->variant_dd), 0);
  tui_check(t, "light-edit-retained-after-switch",
            tui_get_cell(ui, SKK_MODE_HIRAGANA, SKK_COLOR_BACKGROUND) == 0x112233);
}

int theme_settings_window_phase_edit(GtkWidget *window, void (*apply)(gpointer), gpointer ctx) {
  TuiT t = {"hidden-settings-theme-", 0};
  theme_settings_stage("phase-edit-begin");
  ThemeUi *ui = tui_for_window(window, FALSE);
  wchar_t key[512];
  tui_check(&t, "section-built", ui && ui->built);
  if (!ui || !ui->built || !tui_private_key(key, G_N_ELEMENTS(key))) return t.fails + 1;
  tui_check(&t, "invalid-stored-slots-fall-back-visibly",
            ui->load_invalid &&
            ui->slots[SKK_THEME_DDSKK][0][SKK_MODE_LATIN][SKK_COLOR_BORDER].color ==
              tui_default_color(SKK_THEME_DDSKK, 0, SKK_MODE_LATIN, SKK_COLOR_BORDER) &&
            !(ui->slots[SKK_THEME_DDSKK][0][SKK_MODE_LATIN][SKK_COLOR_BORDER].flags & 1) &&
            (ui->slots[SKK_THEME_CORVUS][1][SKK_MODE_HIRAGANA][SKK_COLOR_TEXT].flags & 1));
  tui_drive_edit(ui, &t);
  tui_check(&t, "nothing-written-before-apply",
            tui_reg_absent(key, L"ModeTheme") && tui_reg_absent(key, L"ModeAppearance") &&
            tui_reg_slot_absent(key, SKK_THEME_CORVUS, 0, SKK_MODE_HIRAGANA, SKK_COLOR_BACKGROUND));
  apply(ctx);
  tui_check(&t, "apply-writes-selection",
            tui_reg_sz_is(key, L"ModeTheme", L"corvus") &&
            tui_reg_sz_is(key, L"ModeAppearance", L"dark"));
  tui_check(&t, "apply-writes-only-edited-slots",
            tui_reg_slot_is(key, SKK_THEME_CORVUS, 0, SKK_MODE_HIRAGANA, SKK_COLOR_BACKGROUND, 0x112233) &&
            tui_reg_slot_is(key, SKK_THEME_CORVUS, 1, SKK_MODE_CLOSED, SKK_COLOR_BORDER, 0x445566) &&
            tui_reg_slot_is(key, SKK_THEME_CORVUS, 1, SKK_MODE_HIRAGANA, SKK_COLOR_TEXT, 0x0A0B0C) &&
            tui_reg_slot_absent(key, SKK_THEME_CORVUS, 0, SKK_MODE_HIRAGANA, SKK_COLOR_TEXT) &&
            tui_reg_slot_absent(key, SKK_THEME_DDSKK, 1, SKK_MODE_HIRAGANA, SKK_COLOR_TEXT));
  tui_check(&t, "apply-cleans-invalid-slots-only",
            tui_reg_slot_absent(key, SKK_THEME_DDSKK, 0, SKK_MODE_LATIN, SKK_COLOR_BORDER) &&
            tui_reg_slot_absent(key, SKK_THEME_DDSKK, 1, SKK_MODE_CLOSED, SKK_COLOR_TEXT));
  tui_check(&t, "apply-preserves-unrelated-and-legacy-values", tui_sentinels_intact(key));
  /* Unsaved edit; the caller closes the window without applying (cancel). */
  tui_set_cell(ui, SKK_MODE_HIRAGANA, SKK_COLOR_BACKGROUND, 0x778899);
  return t.fails;
}

int theme_settings_window_phase_verify(GtkWidget *window, void (*apply)(gpointer), gpointer ctx) {
  TuiT t = {"hidden-settings-theme-", 0};
  theme_settings_stage("phase-verify-begin");
  ThemeUi *ui = tui_for_window(window, FALSE);
  wchar_t key[512];
  tui_check(&t, "reopen-section-built", ui && ui->built);
  if (!ui || !ui->built || !tui_private_key(key, G_N_ELEMENTS(key))) return t.fails + 1;
  tui_check(&t, "cancel-did-not-write",
            tui_reg_slot_is(key, SKK_THEME_CORVUS, 0, SKK_MODE_HIRAGANA, SKK_COLOR_BACKGROUND, 0x112233));
  tui_check(&t, "reopen-restores-selection",
            gtk_drop_down_get_selected(GTK_DROP_DOWN(ui->preset_dd)) == SKK_THEME_CORVUS &&
            gtk_drop_down_get_selected(GTK_DROP_DOWN(ui->appearance_dd)) == 2 &&
            gtk_drop_down_get_selected(GTK_DROP_DOWN(ui->variant_dd)) == 1);
  tui_check(&t, "reopen-restores-dark-colors",
            tui_get_cell(ui, SKK_MODE_CLOSED, SKK_COLOR_BORDER) == 0x445566 &&
            tui_get_cell(ui, SKK_MODE_HIRAGANA, SKK_COLOR_TEXT) == 0x0A0B0C);
  gtk_drop_down_set_selected(GTK_DROP_DOWN(ui->variant_dd), 0);
  tui_check(&t, "reopen-restores-light-colors",
            tui_get_cell(ui, SKK_MODE_HIRAGANA, SKK_COLOR_BACKGROUND) == 0x112233);
  theme_settings_stage("phase-verify-reset-click");
  g_signal_emit_by_name(ui->reset_button, "clicked");
  tui_check(&t, "reset-shows-light-defaults",
            tui_get_cell(ui, SKK_MODE_HIRAGANA, SKK_COLOR_BACKGROUND) ==
            tui_default_color(SKK_THEME_CORVUS, 0, SKK_MODE_HIRAGANA, SKK_COLOR_BACKGROUND));
  gtk_drop_down_set_selected(GTK_DROP_DOWN(ui->variant_dd), 1);
  tui_check(&t, "reset-keeps-other-variant",
            tui_get_cell(ui, SKK_MODE_CLOSED, SKK_COLOR_BORDER) == 0x445566);
  tui_check(&t, "reset-writes-nothing-until-apply",
            tui_reg_slot_is(key, SKK_THEME_CORVUS, 0, SKK_MODE_HIRAGANA, SKK_COLOR_BACKGROUND, 0x112233));
  apply(ctx);
  tui_check(&t, "apply-after-reset-removes-only-that-variant",
            tui_reg_slot_absent(key, SKK_THEME_CORVUS, 0, SKK_MODE_HIRAGANA, SKK_COLOR_BACKGROUND) &&
            tui_reg_slot_is(key, SKK_THEME_CORVUS, 1, SKK_MODE_CLOSED, SKK_COLOR_BORDER, 0x445566) &&
            tui_reg_slot_is(key, SKK_THEME_CORVUS, 1, SKK_MODE_HIRAGANA, SKK_COLOR_TEXT, 0x0A0B0C));
  tui_check(&t, "reset-keeps-selection-and-unrelated-values",
            tui_reg_sz_is(key, L"ModeTheme", L"corvus") &&
            tui_reg_sz_is(key, L"ModeAppearance", L"dark") && tui_sentinels_intact(key));
  return t.fails;
}


/* ------------------------------------------------------------------ */
/* `--theme-dump`: resolved preset table for verify-themes.ps1, which
 * compares it with the golden table (sumi-ui/verify/theme-golden.csv). */

int theme_dump(void) {
  for (int t = 0; t < 2; ++t)
    for (int d = 0; d < 2; ++d)
      for (int m = 0; m < SKK_MODE_COUNT; ++m)
        for (int c = 0; c < 3; ++c) {
          wchar_t name[TUI_NAME_CAP];
          tui_slot_name(name, t, d, m, c);
          printf("%s,%s,%s,%s,0x%06lX,%ls\n", th_theme_name(t), th_variant_name(d),
                 th_mode_name(m), th_component_name(c),
                 (unsigned long)tui_default_color(t, d, m, c), name);
        }
  fflush(stdout);
  return 0;
}

/* ------------------------------------------------------------------ */
/* `--theme-pill-selftest`: the Sumi pill resolves its colors through the
 * NeLisp theme (skkui_theme_color_for, the function draw_indicator calls).
 * Expected values are literal COLORREFs, independent of the palette code. */

enum { PILL_HIRAGANA = 0, PILL_KATAKANA = 1, PILL_PREEDIT = 4, PILL_CANDIDATE = 5, PILL_ERR = 7 };

static COLORREF pill(int mode, int prev, int comp) {
  return (COLORREF)skkui_theme_color_for(mode, prev, comp);
}

int theme_pill_selftest(void) {
  wchar_t key[512];
  if (!tui_private_key(key, G_N_ELEMENTS(key))) {
    fprintf(stderr, "theme_pill_selftest: refusing to run -- set NATIVEIME_REGISTRY_KEY "
                    "(or DDSKK_SETTINGS_KEY) to Software\\NativeIME-Tests\\<private>\n");
    return 1;
  }
  TuiT t = {"theme-", 0};
  gboolean all = TRUE;
  gboolean ok;
  RegDeleteTreeW(HKEY_CURRENT_USER, key);
  tui_write_sz(key, L"ModeAppearance", L"light");
  tui_write_sz(key, L"ModeTheme", L"ddskk");
  ok = pill(PILL_HIRAGANA, 0, 1) == 0xBEBEBE && pill(PILL_KATAKANA, 0, 1) == 0xBEBEBE &&
       pill(PILL_HIRAGANA, 0, 0) == 0x2F3E8B && pill(PILL_KATAKANA, 0, 0) == 0x228B22;
  tui_check(&t, "pill-ddskk-light", ok); all &= ok;
  tui_write_sz(key, L"ModeTheme", L"corvus");
  ok = pill(PILL_HIRAGANA, 0, 1) == 0x0000C0 && pill(PILL_KATAKANA, 0, 1) == 0x00C000 &&
       pill(PILL_HIRAGANA, 0, 0) == 0xFFFFFF && pill(PILL_HIRAGANA, 0, 2) == 0x000000;
  tui_check(&t, "pill-follows-theme-switch", ok); all &= ok;
  tui_write_sz(key, L"ModeAppearance", L"dark");
  ok = pill(PILL_HIRAGANA, 0, 1) == 0x2A204A && pill(PILL_KATAKANA, 0, 1) == 0x103810 &&
       pill(PILL_HIRAGANA, 0, 2) == 0x606060;
  tui_check(&t, "pill-follows-appearance-switch", ok); all &= ok;
  tui_write_dword(key, L"ModeColor.corvus.dark.hiragana.background", 0x123456);
  ok = pill(PILL_HIRAGANA, 0, 1) == 0x123456 && pill(PILL_KATAKANA, 0, 1) == 0x103810;
  tui_check(&t, "pill-follows-override", ok); all &= ok;
  tui_write_sz(key, L"ModeColor.corvus.dark.katakana.background", L"bad");
  tui_write_dword(key, L"ModeColor.corvus.dark.hiragana.border", 0x01000000u);
  ok = pill(PILL_KATAKANA, 0, 1) == 0x103810 && pill(PILL_HIRAGANA, 0, 2) == 0x606060;
  tui_check(&t, "pill-ignores-invalid-overrides", ok); all &= ok;
  ok = pill(PILL_PREEDIT, PILL_KATAKANA, 1) == 0x103810 &&
       pill(PILL_CANDIDATE, PILL_HIRAGANA, 1) == 0x123456 &&
       pill(PILL_ERR, PILL_HIRAGANA, 1) == 0x262626;
  tui_check(&t, "pill-composition-and-closed-mapping", ok); all &= ok;
  tui_write_dword(key, L"ModeColorKana", 0x00FF00);
  tui_write_dword(key, L"ModeColorLatin", 0x00FF00);
  ok = pill(PILL_HIRAGANA, 0, 1) == 0x123456 && tui_reg_dword_is(key, L"ModeColorKana", 0x00FF00);
  tui_check(&t, "pill-ignores-legacy-slots-but-keeps-them", ok); all &= ok;
  tui_write_sz(key, L"ModeAppearance", L"auto");
  DWORD light_pref = 1;
  tui_read_dword(L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                 L"AppsUseLightTheme", &light_pref);
  tui_write_sz(key, L"ModeTheme", L"ddskk");
  RegDeleteKeyValueW(HKEY_CURRENT_USER, key, L"ModeAppearance");
  ok = pill(PILL_HIRAGANA, 0, 1) == (light_pref == 0 ? 0x4F4F2F : 0xBEBEBE);
  tui_check(&t, "pill-auto-follows-system-preference", ok); all &= ok;
  tui_check(&t, "pill-follows-theme-appearance-override", all);
  RegDeleteTreeW(HKEY_CURRENT_USER, key);
  printf("THEME-PILL-SELFTEST-%s (%d failures)\n", t.fails == 0 ? "PASS" : "FAIL", t.fails);
  fflush(stdout);
  return t.fails == 0 ? 0 : 1;
}

/* ------------------------------------------------------------------ */
/* `--theme-self-test`: never-shown windows, private key only. */

static void tui_apply_cb(gpointer window) {
  theme_settings_apply(GTK_WIDGET(window));
}

static GtkWidget *tui_test_window(void) {
  GtkWidget *window = gtk_window_new();
  GtkWidget *grid = gtk_grid_new();
  gtk_window_set_child(GTK_WINDOW(window), grid);
  theme_settings_build(window, grid, 0);
  /* The obsolete controls must stay adoptable without being displayed. */
  theme_settings_adopt_legacy(window, gtk_color_dialog_button_new(gtk_color_dialog_new()));
  return window;
}

int theme_settings_selftest(void) {
  wchar_t key[512];
  if (!tui_private_key(key, G_N_ELEMENTS(key))) {
    fprintf(stderr, "theme_settings_selftest: refusing to run -- set NATIVEIME_REGISTRY_KEY "
                    "(or DDSKK_SETTINGS_KEY) to Software\\NativeIME-Tests\\<private>\n");
    return 1;
  }
  if (!gtk_init_check()) {
    fprintf(stderr, "theme_settings_selftest: GTK initialization failed\n");
    return 1;
  }
  TuiT t = {"theme-", 0};
  RegDeleteTreeW(HKEY_CURRENT_USER, key); /* private key, fresh start */
  tui_seed(key);

  wchar_t name[TUI_NAME_CAP];
  th_value_name(name, SKK_THEME_CORVUS, 1, SKK_MODE_WIDE_LATIN * 3 + SKK_COLOR_BORDER);
  tui_check(&t, "value-name-contract", wcscmp(name, L"ModeColor.corvus.dark.wide-latin.border") == 0);

  {
    wchar_t oob[TUI_NAME_CAP] = L"x";
    th_value_name(oob, SKK_THEME_DDSKK, 0, 7 * 3);
    tui_check(&t, "value-name-out-of-range-is-empty", oob[0] == 0);
    tui_check(&t, "default-out-of-range-falls-back",
              tui_default_color(5, 7, 99, 1) == tui_default_color(SKK_THEME_DDSKK, 1, SKK_MODE_LATIN, 1));
  }

  /* 1. Edit in a window, then close without Apply: nothing is written. */
  GtkWidget *cancelled = tui_test_window();
  ThemeUi *ui = tui_for_window(cancelled, FALSE);
  tui_check(&t, "invalid-slots-default-visibly", ui->load_invalid &&
            !(ui->slots[SKK_THEME_DDSKK][1][SKK_MODE_CLOSED][SKK_COLOR_TEXT].flags & 1));
  tui_drive_edit(ui, &t);
  gtk_window_destroy(GTK_WINDOW(cancelled));
  tui_check(&t, "cancel-writes-nothing",
            tui_reg_absent(key, L"ModeTheme") && tui_reg_absent(key, L"ModeAppearance") &&
            tui_reg_slot_absent(key, SKK_THEME_CORVUS, 0, SKK_MODE_HIRAGANA, SKK_COLOR_BACKGROUND) &&
            tui_reg_slot_is(key, SKK_THEME_CORVUS, 1, SKK_MODE_HIRAGANA, SKK_COLOR_TEXT, 0x0A0B0C) &&
            tui_sentinels_intact(key));

  /* 2. Edit, Apply, close. */
  GtkWidget *first = tui_test_window();
  t.fails += theme_settings_window_phase_edit(first, tui_apply_cb, first);
  gtk_window_destroy(GTK_WINDOW(first));

  /* 3. Reopen, verify restore + reset + Apply. */
  GtkWidget *second = tui_test_window();
  t.fails += theme_settings_window_phase_verify(second, tui_apply_cb, second);
  gtk_window_destroy(GTK_WINDOW(second));

  /* 4. Invalid selectors fall back safely without touching other slots. */
  tui_write_sz(key, L"ModeTheme", L"bogus");
  tui_write_sz(key, L"ModeAppearance", L"sideways");
  GtkWidget *third = tui_test_window();
  ui = tui_for_window(third, FALSE);
  tui_check(&t, "invalid-selectors-fall-back",
            ui->load_invalid && ui->theme == SKK_THEME_DDSKK && ui->appearance == 0 &&
            (ui->slots[SKK_THEME_CORVUS][1][SKK_MODE_CLOSED][SKK_COLOR_BORDER].flags & 1));
  theme_settings_apply(third);
  tui_check(&t, "apply-repairs-selectors-only",
            tui_reg_sz_is(key, L"ModeTheme", L"ddskk") &&
            tui_reg_sz_is(key, L"ModeAppearance", L"auto") &&
            tui_reg_slot_is(key, SKK_THEME_CORVUS, 1, SKK_MODE_CLOSED, SKK_COLOR_BORDER, 0x445566) &&
            tui_sentinels_intact(key));
  gtk_window_destroy(GTK_WINDOW(third));

  RegDeleteTreeW(HKEY_CURRENT_USER, key);
  printf("THEME-SELFTEST-%s (%d failures)\n", t.fails == 0 ? "PASS" : "FAIL", t.fails);
  fflush(stdout);
  return t.fails == 0 ? 0 : 1;
}
