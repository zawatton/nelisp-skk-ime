/* theme-settings.c -- popup color theme controls for the Display tab.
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
 * Working model: every (theme, light/dark, mode, component) slot keeps its
 * own color plus an "override" flag.  Editing a control sets the flag;
 * resetting the edited variant clears it.  Switching preset or variant only
 * changes which slots the controls display, so unsaved edits are retained.
 * Apply writes overrides and deletes cleared ones, per value name.  Cancel
 * just destroys the window and never reaches this file's write paths.
 * Registry names and default palettes come from mode_theme.h only.
 */

#define WIN32_LEAN_AND_MEAN
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif
#include <windows.h>

#include <gtk/gtk.h>
#include <pango/pangocairo.h>

#include <stdio.h>
#include <string.h>
#include <wchar.h>

#include "mode_theme.h"
#include "settings.h"
#include "theme-settings.h"

enum {
  TUI_THEMES = 2,
  TUI_VARIANTS = 2,
  TUI_COMPONENTS = 3,
  TUI_NAME_CAP = 128,
  TUI_LEGACY_MAX = 8
};

typedef struct ThemeUi ThemeUi;

typedef struct {
  COLORREF color;       /* working value shown by the control */
  gboolean override_set; /* TRUE: Apply stores this value */
  gboolean reg_present; /* a valid DWORD currently exists in the registry */
  COLORREF reg_value;
  gboolean reg_invalid; /* registry holds a bad value to clean up on Apply */
} ThemeSlot;

typedef struct {
  ThemeUi *ui;
  int mode;
  int component;
} ThemeCellRef;

struct ThemeUi {
  gboolean built;
  gboolean refreshing; /* suppress change handlers during programmatic updates */
  gboolean load_invalid;
  int theme;      /* SKK_THEME_* */
  int appearance; /* 0 auto, 1 light, 2 dark */
  int edit_dark;  /* variant shown by the controls */
  ThemeSlot slots[TUI_THEMES][TUI_VARIANTS][SKK_MODE_COUNT][TUI_COMPONENTS];
  GtkWidget *preset_dd;
  GtkWidget *appearance_dd;
  GtkWidget *variant_dd;
  GtkWidget *reset_button;
  GtkWidget *status;
  GtkWidget *buttons[SKK_MODE_COUNT][TUI_COMPONENTS];
  GtkWidget *previews[SKK_MODE_COUNT];
  ThemeCellRef cells[SKK_MODE_COUNT][TUI_COMPONENTS];
  GtkWidget *legacy[TUI_LEGACY_MAX];
  int legacy_count;
};

/* Row order matches SKK_MODE_*: hiragana, katakana, jisx0201, latin,
 * wide-latin, abbrev, closed. */
static const char *const kModeLabels[SKK_MODE_COUNT] = {
  "ひらがな", "カタカナ", "半角カナ", "英数（Latin）",
  "全角英数", "Abbrev", "IME オフ（閉）"
};
static const char *const kModeGlyphs[SKK_MODE_COUNT] = {
  "あ", "ア", "ｱ", "A", "Ａ", "Ab", "――"
};
static const char *const kComponentLabels[TUI_COMPONENTS] = {
  "文字", "背景", "枠"
};
static const char *const kComponentDialogTitles[TUI_COMPONENTS] = {
  "文字色", "背景色", "枠線色"
};
static const char *const kPresetLabels[] = {
  "DDSKK（既定）", "CorvusSKK", NULL
};
static const char *const kAppearanceLabels[] = {
  "自動（Windows の設定に従う）", "ライト", "ダーク", NULL
};
static const char *const kVariantLabels[] = { "ライト", "ダーク", NULL };

/* ------------------------------------------------------------------ */
/* Registry primitives (Win32 only; never touches OS preferences). */

static gboolean tui_absent(LSTATUS status) {
  return status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND;
}

static LSTATUS tui_read_sz(const wchar_t *key, const wchar_t *name,
                           wchar_t *out, size_t cap) {
  DWORD bytes = (DWORD)(cap * sizeof(wchar_t));
  out[0] = L'\0';
  LSTATUS status = RegGetValueW(HKEY_CURRENT_USER, key, name, RRF_RT_REG_SZ,
                                NULL, out, &bytes);
  if (status != ERROR_SUCCESS) out[0] = L'\0';
  return status;
}

static LSTATUS tui_read_dword(const wchar_t *key, const wchar_t *name, DWORD *out) {
  DWORD bytes = sizeof(DWORD);
  DWORD value = 0;
  LSTATUS status = RegGetValueW(HKEY_CURRENT_USER, key, name, RRF_RT_REG_DWORD,
                                NULL, &value, &bytes);
  if (status == ERROR_SUCCESS) *out = value;
  return status;
}

static gboolean tui_write_sz(const wchar_t *key, const wchar_t *name,
                             const wchar_t *value) {
  return RegSetKeyValueW(HKEY_CURRENT_USER, key, name, REG_SZ, value,
                         (DWORD)((wcslen(value) + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
}

static gboolean tui_write_dword(const wchar_t *key, const wchar_t *name, DWORD value) {
  return RegSetKeyValueW(HKEY_CURRENT_USER, key, name, REG_DWORD, &value,
                         sizeof(value)) == ERROR_SUCCESS;
}

/* Deletes exactly one value; a missing value counts as success. */
static gboolean tui_delete_value(const wchar_t *key, const wchar_t *name) {
  LSTATUS status = RegDeleteKeyValueW(HKEY_CURRENT_USER, key, name);
  return status == ERROR_SUCCESS || tui_absent(status);
}

/* Read-only: the Windows app light/dark preference, used only for "auto". */
static gboolean tui_system_prefers_dark(void) {
  DWORD value = 1;
  if (tui_read_dword(L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"AppsUseLightTheme", &value) != ERROR_SUCCESS)
    return FALSE;
  return value == 0;
}

/* ------------------------------------------------------------------ */
/* Palette and color helpers. */

static COLORREF tui_default_color(int theme, int dark, int mode, int component) {
  const SkkModeThemePalette palette = skk_mode_theme_default(theme, dark, mode);
  switch (component) {
    case SKK_COLOR_TEXT: return palette.text;
    case SKK_COLOR_BACKGROUND: return palette.background;
    default: return palette.border;
  }
}

static void tui_slot_name(wchar_t *out, int theme, int dark, int mode, int component) {
  skk_mode_theme_value_name(out, TUI_NAME_CAP, theme, dark, mode, component);
}

/* COLORREF is 0x00BBGGRR: red is the low byte. */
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

static void tui_set_source(cairo_t *cr, COLORREF color) {
  cairo_set_source_rgb(cr, (color & 0xff) / 255.0, ((color >> 8) & 0xff) / 255.0,
                       ((color >> 16) & 0xff) / 255.0);
}

static gboolean tui_effective_dark(const ThemeUi *ui) {
  if (ui->appearance == 2) return TRUE;
  if (ui->appearance == 1) return FALSE;
  return tui_system_prefers_dark();
}

/* ------------------------------------------------------------------ */
/* Loading.  Invalid stored values fall back to defaults for that one slot
 * (or to ddskk/auto for the two selectors) and are reported visibly. */

static void tui_load(ThemeUi *ui, const wchar_t *key) {
  wchar_t text[64];
  LSTATUS status;
  ui->theme = SKK_THEME_DDSKK;
  ui->appearance = 0;
  ui->load_invalid = FALSE;

  status = tui_read_sz(key, L"ModeTheme", text, G_N_ELEMENTS(text));
  if (status == ERROR_SUCCESS) {
    if (wcscmp(text, L"ddskk") == 0) ui->theme = SKK_THEME_DDSKK;
    else if (wcscmp(text, L"corvus") == 0) ui->theme = SKK_THEME_CORVUS;
    else ui->load_invalid = TRUE;
  } else if (!tui_absent(status)) {
    ui->load_invalid = TRUE;
  }

  status = tui_read_sz(key, L"ModeAppearance", text, G_N_ELEMENTS(text));
  if (status == ERROR_SUCCESS) {
    if (wcscmp(text, L"auto") == 0) ui->appearance = 0;
    else if (wcscmp(text, L"light") == 0) ui->appearance = 1;
    else if (wcscmp(text, L"dark") == 0) ui->appearance = 2;
    else ui->load_invalid = TRUE;
  } else if (!tui_absent(status)) {
    ui->load_invalid = TRUE;
  }

  for (int t = 0; t < TUI_THEMES; ++t)
    for (int v = 0; v < TUI_VARIANTS; ++v)
      for (int m = 0; m < SKK_MODE_COUNT; ++m)
        for (int c = 0; c < TUI_COMPONENTS; ++c) {
          ThemeSlot *slot = &ui->slots[t][v][m][c];
          wchar_t name[TUI_NAME_CAP];
          DWORD value = 0;
          memset(slot, 0, sizeof(*slot));
          slot->color = tui_default_color(t, v, m, c);
          tui_slot_name(name, t, v, m, c);
          status = tui_read_dword(key, name, &value);
          if (status == ERROR_SUCCESS && value <= 0x00FFFFFFu) {
            slot->color = value;
            slot->override_set = TRUE;
            slot->reg_present = TRUE;
            slot->reg_value = value;
          } else if (status != ERROR_SUCCESS && !tui_absent(status)) {
            slot->reg_invalid = TRUE; /* wrong type */
            ui->load_invalid = TRUE;
          } else if (status == ERROR_SUCCESS) {
            slot->reg_invalid = TRUE; /* out of COLORREF range */
            ui->load_invalid = TRUE;
          }
        }
}

/* ------------------------------------------------------------------ */
/* Widget synchronization and callbacks. */

static void tui_set_status(ThemeUi *ui, const char *text) {
  if (ui->status) gtk_label_set_text(GTK_LABEL(ui->status), text);
}

/* Shows the slots of the selected preset/variant in the controls. */
static void tui_refresh(ThemeUi *ui) {
  const gboolean was_refreshing = ui->refreshing;
  ui->refreshing = TRUE;
  for (int m = 0; m < SKK_MODE_COUNT; ++m) {
    for (int c = 0; c < TUI_COMPONENTS; ++c) {
      GdkRGBA rgba;
      tui_colorref_to_rgba(ui->slots[ui->theme][ui->edit_dark][m][c].color, &rgba);
      if (ui->buttons[m][c])
        gtk_color_dialog_button_set_rgba(GTK_COLOR_DIALOG_BUTTON(ui->buttons[m][c]), &rgba);
    }
    if (ui->previews[m]) gtk_widget_queue_draw(ui->previews[m]);
  }
  ui->refreshing = was_refreshing;
}

static void tui_on_color_changed(GObject *button, GParamSpec *pspec, gpointer data) {
  (void)pspec;
  ThemeCellRef *cell = data;
  ThemeUi *ui = cell->ui;
  if (ui->refreshing) return;
  const GdkRGBA *rgba = gtk_color_dialog_button_get_rgba(GTK_COLOR_DIALOG_BUTTON(button));
  ThemeSlot *slot = &ui->slots[ui->theme][ui->edit_dark][cell->mode][cell->component];
  slot->color = tui_rgba_to_colorref(rgba);
  slot->override_set = TRUE;
  if (ui->previews[cell->mode]) gtk_widget_queue_draw(ui->previews[cell->mode]);
}

static void tui_on_preset_changed(GObject *dropdown, GParamSpec *pspec, gpointer data) {
  (void)pspec;
  ThemeUi *ui = data;
  if (ui->refreshing) return;
  const guint selected = gtk_drop_down_get_selected(GTK_DROP_DOWN(dropdown));
  if (selected >= TUI_THEMES) return;
  ui->theme = (int)selected;
  tui_refresh(ui);
}

static void tui_on_appearance_changed(GObject *dropdown, GParamSpec *pspec, gpointer data) {
  (void)pspec;
  ThemeUi *ui = data;
  if (ui->refreshing) return;
  const guint selected = gtk_drop_down_get_selected(GTK_DROP_DOWN(dropdown));
  if (selected > 2) return;
  ui->appearance = (int)selected; /* editing variant is chosen independently */
}

static void tui_on_variant_changed(GObject *dropdown, GParamSpec *pspec, gpointer data) {
  (void)pspec;
  ThemeUi *ui = data;
  if (ui->refreshing) return;
  const guint selected = gtk_drop_down_get_selected(GTK_DROP_DOWN(dropdown));
  if (selected >= TUI_VARIANTS) return;
  ui->edit_dark = (int)selected;
  tui_refresh(ui);
}

/* Resets only the selected preset's selected variant; other variants,
 * presets and unrelated settings keep their working state. */
static void tui_on_reset_clicked(GtkButton *button, gpointer data) {
  (void)button;
  ThemeUi *ui = data;
  for (int m = 0; m < SKK_MODE_COUNT; ++m)
    for (int c = 0; c < TUI_COMPONENTS; ++c) {
      ThemeSlot *slot = &ui->slots[ui->theme][ui->edit_dark][m][c];
      slot->color = tui_default_color(ui->theme, ui->edit_dark, m, c);
      slot->override_set = FALSE;
    }
  tui_refresh(ui);
  tui_set_status(ui, "選択中の配色を既定値に戻しました。適用すると保存されます。");
}

static void tui_draw_preview(GtkDrawingArea *area, cairo_t *cr, int width,
                             int height, gpointer data) {
  (void)area;
  const ThemeCellRef *cell = data;
  const ThemeUi *ui = cell->ui;
  const ThemeSlot *slots = ui->slots[ui->theme][ui->edit_dark][cell->mode];
  tui_set_source(cr, slots[SKK_COLOR_BACKGROUND].color);
  cairo_paint(cr);
  tui_set_source(cr, slots[SKK_COLOR_BORDER].color);
  cairo_set_line_width(cr, 2.0);
  cairo_rectangle(cr, 1.0, 1.0, width - 2.0, height - 2.0);
  cairo_stroke(cr);

  PangoLayout *layout = pango_cairo_create_layout(cr);
  PangoFontDescription *font = pango_font_description_from_string("Sans Bold 12");
  pango_layout_set_font_description(layout, font);
  pango_layout_set_text(layout, kModeGlyphs[cell->mode], -1);
  int text_w = 0, text_h = 0;
  pango_layout_get_pixel_size(layout, &text_w, &text_h);
  tui_set_source(cr, slots[SKK_COLOR_TEXT].color);
  cairo_move_to(cr, (width - text_w) / 2.0, (height - text_h) / 2.0);
  pango_cairo_show_layout(cr, layout);
  pango_font_description_free(font);
  g_object_unref(layout);
}

static void tui_free(gpointer data) {
  ThemeUi *ui = data;
  for (int i = 0; i < ui->legacy_count; ++i) g_object_unref(ui->legacy[i]);
  g_free(ui);
}

static ThemeUi *tui_for_window(GtkWidget *window, gboolean create) {
  ThemeUi *ui = g_object_get_data(G_OBJECT(window), "theme-ui");
  if (!ui && create) {
    ui = g_new0(ThemeUi, 1);
    g_object_set_data_full(G_OBJECT(window), "theme-ui", ui, tui_free);
  }
  return ui;
}

static GtkWidget *tui_make_label(const char *text) {
  GtkWidget *label = gtk_label_new(text);
  gtk_label_set_xalign(GTK_LABEL(label), 0.0f);
  return label;
}

static void tui_add_row(GtkGrid *grid, int row, const char *label, GtkWidget *control) {
  gtk_widget_set_hexpand(control, TRUE);
  gtk_grid_attach(grid, tui_make_label(label), 0, row, 1, 1);
  gtk_grid_attach(grid, control, 1, row, 1, 1);
}

static GtkWidget *tui_make_color_button(ThemeUi *ui, int mode, int component) {
  GtkColorDialog *dialog = gtk_color_dialog_new();
  char *title = g_strdup_printf("%s の%s", kModeLabels[mode], kComponentDialogTitles[component]);
  gtk_color_dialog_set_title(dialog, title);
  gtk_color_dialog_set_with_alpha(dialog, FALSE);
  g_free(title);
  GtkWidget *button = gtk_color_dialog_button_new(dialog);
  ui->cells[mode][component].ui = ui;
  ui->cells[mode][component].mode = mode;
  ui->cells[mode][component].component = component;
  ui->buttons[mode][component] = button;
  return button;
}

int64_t theme_settings_adopt_legacy(GtkWidget *window, GtkWidget *widget) {
  ThemeUi *ui = tui_for_window(window, TRUE);
  if (!widget || ui->legacy_count >= TUI_LEGACY_MAX) return 0;
  g_object_ref_sink(widget);
  ui->legacy[ui->legacy_count++] = widget;
  return 1;
}

int64_t theme_settings_build(GtkWidget *window, GtkWidget *grid_widget, int64_t row_in) {
  ThemeUi *ui = tui_for_window(window, TRUE);
  GtkGrid *grid = GTK_GRID(grid_widget);
  int row = (int)row_in;
  if (ui->built) return row;

  wchar_t key[512];
  settings_registry_path(key, G_N_ELEMENTS(key));
  tui_load(ui, key);
  ui->edit_dark = tui_effective_dark(ui) ? 1 : 0;

  ui->preset_dd = gtk_drop_down_new_from_strings(kPresetLabels);
  gtk_drop_down_set_selected(GTK_DROP_DOWN(ui->preset_dd), (guint)ui->theme);
  tui_add_row(grid, row++, "ポップアップ配色", ui->preset_dd);

  ui->appearance_dd = gtk_drop_down_new_from_strings(kAppearanceLabels);
  gtk_drop_down_set_selected(GTK_DROP_DOWN(ui->appearance_dd), (guint)ui->appearance);
  tui_add_row(grid, row++, "外観", ui->appearance_dd);

  ui->variant_dd = gtk_drop_down_new_from_strings(kVariantLabels);
  gtk_drop_down_set_selected(GTK_DROP_DOWN(ui->variant_dd), (guint)ui->edit_dark);
  tui_add_row(grid, row++, "編集する配色", ui->variant_dd);

  /* Seven modes x (text, background, border) + preview. */
  GtkWidget *table = gtk_grid_new();
  gtk_grid_set_row_spacing(GTK_GRID(table), 4);
  gtk_grid_set_column_spacing(GTK_GRID(table), 8);
  gtk_grid_attach(GTK_GRID(table), tui_make_label("モード"), 0, 0, 1, 1);
  for (int c = 0; c < TUI_COMPONENTS; ++c)
    gtk_grid_attach(GTK_GRID(table), tui_make_label(kComponentLabels[c]), c + 1, 0, 1, 1);
  gtk_grid_attach(GTK_GRID(table), tui_make_label("見本"), TUI_COMPONENTS + 1, 0, 1, 1);
  for (int m = 0; m < SKK_MODE_COUNT; ++m) {
    gtk_grid_attach(GTK_GRID(table), tui_make_label(kModeLabels[m]), 0, m + 1, 1, 1);
    for (int c = 0; c < TUI_COMPONENTS; ++c) {
      GtkWidget *button = tui_make_color_button(ui, m, c);
      gtk_grid_attach(GTK_GRID(table), button, c + 1, m + 1, 1, 1);
    }
    GtkWidget *preview = gtk_drawing_area_new();
    gtk_drawing_area_set_content_width(GTK_DRAWING_AREA(preview), 52);
    gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(preview), 28);
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(preview), tui_draw_preview,
                                   &ui->cells[m][0], NULL);
    ui->previews[m] = preview;
    gtk_grid_attach(GTK_GRID(table), preview, TUI_COMPONENTS + 1, m + 1, 1, 1);
  }
  tui_refresh(ui);

  /* Connect only after the initial state is in place. */
  for (int m = 0; m < SKK_MODE_COUNT; ++m)
    for (int c = 0; c < TUI_COMPONENTS; ++c)
      g_signal_connect(ui->buttons[m][c], "notify::rgba",
                       G_CALLBACK(tui_on_color_changed), &ui->cells[m][c]);
  g_signal_connect(ui->preset_dd, "notify::selected", G_CALLBACK(tui_on_preset_changed), ui);
  g_signal_connect(ui->appearance_dd, "notify::selected", G_CALLBACK(tui_on_appearance_changed), ui);
  g_signal_connect(ui->variant_dd, "notify::selected", G_CALLBACK(tui_on_variant_changed), ui);

  GtkWidget *scroll = gtk_scrolled_window_new();
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_AUTOMATIC,
                                 GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(scroll), 240);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), table);
  gtk_widget_set_hexpand(scroll, TRUE);
  gtk_widget_set_vexpand(scroll, TRUE);
  gtk_grid_attach(grid, scroll, 0, row++, 2, 1);

  ui->reset_button = gtk_button_new_with_label("選択中の配色（プリセット・ライト/ダーク）を既定に戻す");
  g_signal_connect(ui->reset_button, "clicked", G_CALLBACK(tui_on_reset_clicked), ui);
  gtk_grid_attach(grid, ui->reset_button, 0, row++, 2, 1);

  GtkWidget *note = gtk_label_new(
      "プリセットとライト/ダークごとに、モード別の文字・背景・枠の色を個別に設定できます。"
      "CorvusSKK のライトは本家に合わせています。CorvusSKK のダークは DDSKK のダークを基にした"
      "本プロジェクト独自の配色で、CorvusSKK 本家の標準ではありません。"
      "変更は「適用」で保存され、「閉じる」では保存されません。");
  gtk_label_set_wrap(GTK_LABEL(note), TRUE);
  gtk_label_set_xalign(GTK_LABEL(note), 0.0f);
  gtk_grid_attach(grid, note, 0, row++, 2, 1);

  ui->status = gtk_label_new(ui->load_invalid
      ? "無効な保存値を既定値に置き換えて表示しています。適用すると修正されます。" : "");
  gtk_label_set_wrap(GTK_LABEL(ui->status), TRUE);
  gtk_label_set_xalign(GTK_LABEL(ui->status), 0.0f);
  gtk_grid_attach(grid, ui->status, 0, row++, 2, 1);

  ui->built = TRUE;
  return row;
}

/* ------------------------------------------------------------------ */
/* Apply. */

int64_t theme_settings_apply(GtkWidget *window) {
  ThemeUi *ui = tui_for_window(window, FALSE);
  if (!ui || !ui->built) return 1;
  wchar_t key[512];
  settings_registry_path(key, G_N_ELEMENTS(key));
  gboolean ok = TRUE;

  ok = tui_write_sz(key, L"ModeTheme",
                    ui->theme == SKK_THEME_CORVUS ? L"corvus" : L"ddskk") && ok;
  ok = tui_write_sz(key, L"ModeAppearance",
                    ui->appearance == 2 ? L"dark" : (ui->appearance == 1 ? L"light" : L"auto")) && ok;

  for (int t = 0; t < TUI_THEMES; ++t)
    for (int v = 0; v < TUI_VARIANTS; ++v)
      for (int m = 0; m < SKK_MODE_COUNT; ++m)
        for (int c = 0; c < TUI_COMPONENTS; ++c) {
          ThemeSlot *slot = &ui->slots[t][v][m][c];
          wchar_t name[TUI_NAME_CAP];
          tui_slot_name(name, t, v, m, c);
          if (slot->override_set) {
            if (!slot->reg_present || slot->reg_value != slot->color) {
              if (tui_write_dword(key, name, slot->color)) {
                slot->reg_present = TRUE;
                slot->reg_value = slot->color;
                slot->reg_invalid = FALSE;
              } else {
                ok = FALSE;
              }
            }
          } else if (slot->reg_present || slot->reg_invalid) {
            /* Remove only this slot's value (reset or bad stored data). */
            if (tui_delete_value(key, name)) {
              slot->reg_present = FALSE;
              slot->reg_invalid = FALSE;
            } else {
              ok = FALSE;
            }
          }
        }
  tui_set_status(ui, ok ? "配色を保存しました。" : "配色の保存に失敗しました。");
  return ok ? 1 : 0;
}

/* ------------------------------------------------------------------ */
/* Self-test support.  Output lines are "PASS <prefix><name>". */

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
            !ui->slots[SKK_THEME_DDSKK][0][SKK_MODE_LATIN][SKK_COLOR_BORDER].override_set &&
            ui->slots[SKK_THEME_CORVUS][1][SKK_MODE_HIRAGANA][SKK_COLOR_TEXT].override_set);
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
  skk_mode_theme_value_name(name, TUI_NAME_CAP, SKK_THEME_CORVUS, 1, SKK_MODE_WIDE_LATIN, SKK_COLOR_BORDER);
  tui_check(&t, "value-name-contract", wcscmp(name, L"ModeColor.corvus.dark.wide-latin.border") == 0);

  /* 1. Edit in a window, then close without Apply: nothing is written. */
  GtkWidget *cancelled = tui_test_window();
  ThemeUi *ui = tui_for_window(cancelled, FALSE);
  tui_check(&t, "invalid-slots-default-visibly", ui->load_invalid &&
            !ui->slots[SKK_THEME_DDSKK][1][SKK_MODE_CLOSED][SKK_COLOR_TEXT].override_set);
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
            ui->slots[SKK_THEME_CORVUS][1][SKK_MODE_CLOSED][SKK_COLOR_BORDER].override_set);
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
