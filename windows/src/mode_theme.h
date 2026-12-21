/* Copyright (C) 2026 nelisp-skk-ime contributors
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
 */

/* Portable helpers for the selectable mode-popup themes.  This header holds NO
 * color literals: every preset color comes from the generated
 * mode_theme_palette.h, whose single source is sumi-ui/indicator/theme-logic.el.
 * Valid in C11 and C++17; static inline functions and plain enums only, no
 * <windows.h>, no registry, no GDI, no allocation.
 *
 * Registry contract (HKCU, selected NativeIME settings key):
 *   ModeTheme       REG_SZ    "ddskk" (default) | "corvus"
 *   ModeAppearance  REG_SZ    "auto" (default)  | "light" | "dark"
 *   ModeColor.<ddskk|corvus>.<light|dark>.<hiragana|katakana|jisx0201|latin|
 *              wide-latin|abbrev|closed>.<text|background|border>
 *                   REG_DWORD 0x00BBGGRR COLORREF (high byte must be zero)
 */
#ifndef NATIVEIME_MODE_THEME_H
#define NATIVEIME_MODE_THEME_H

#include <stddef.h>
#include <stdint.h>

#include "mode_theme_palette.h"

enum { SKK_THEME_DDSKK = 0, SKK_THEME_CORVUS = 1 };
enum {
  SKK_MODE_HIRAGANA = 0, SKK_MODE_KATAKANA = 1, SKK_MODE_JISX0201 = 2,
  SKK_MODE_LATIN = 3, SKK_MODE_WIDE_LATIN = 4, SKK_MODE_ABBREV = 5,
  SKK_MODE_CLOSED = 6, SKK_MODE_COUNT = 7
};
enum { SKK_COLOR_TEXT = 0, SKK_COLOR_BACKGROUND = 1, SKK_COLOR_BORDER = 2 };
enum { SKK_APPEARANCE_AUTO = 0, SKK_APPEARANCE_LIGHT = 1, SKK_APPEARANCE_DARK = 2 };

/* Exact string compare for the wide registry tokens (no <wchar.h> needed). */
static inline int skk_mode_theme_token_equals(const wchar_t *text, const char *token) {
  if (text == NULL) return 0;
  while (*token) {
    if (*text != (wchar_t)(unsigned char)*token) return 0;
    ++text;
    ++token;
  }
  return *text == 0;
}

/* Parses a ModeTheme string; returns 1 and sets *out, else 0 and leaves *out. */
static inline int skk_mode_theme_parse_theme(const wchar_t *text, int *out) {
  if (out == NULL) return 0;
  if (skk_mode_theme_token_equals(text, "ddskk")) { *out = SKK_THEME_DDSKK; return 1; }
  if (skk_mode_theme_token_equals(text, "corvus")) { *out = SKK_THEME_CORVUS; return 1; }
  return 0;
}

/* Parses a ModeAppearance string into SKK_APPEARANCE_*. */
static inline int skk_mode_theme_parse_appearance(const wchar_t *text, int *out) {
  if (out == NULL) return 0;
  if (skk_mode_theme_token_equals(text, "auto")) { *out = SKK_APPEARANCE_AUTO; return 1; }
  if (skk_mode_theme_token_equals(text, "light")) { *out = SKK_APPEARANCE_LIGHT; return 1; }
  if (skk_mode_theme_token_equals(text, "dark")) { *out = SKK_APPEARANCE_DARK; return 1; }
  return 0;
}

/* 1 when the dark variant applies: light/dark force it, auto follows the OS. */
static inline int skk_mode_theme_resolve_dark(int appearance, int os_dark) {
  if (appearance == SKK_APPEARANCE_DARK) return 1;
  if (appearance == SKK_APPEARANCE_LIGHT) return 0;
  return os_dark != 0;
}

/* Preset color for one component.  Out-of-range arguments fall back safely:
 * unknown theme -> DDSKK, any non-zero `dark` -> dark, unknown mode -> LATIN,
 * unknown component -> text. */
static inline uint32_t skk_mode_theme_preset(int theme, int dark, int mode,
                                             int component) {
  if (theme != SKK_THEME_CORVUS) theme = SKK_THEME_DDSKK;
  dark = dark != 0;
  if (mode < 0 || mode >= SKK_MODE_COUNT) mode = SKK_MODE_LATIN;
  if (component < 0 || component > SKK_COLOR_BORDER) component = SKK_COLOR_TEXT;
  return kSkkModeThemePalette[theme][dark][mode][component];
}

static inline const char *skk_mode_theme_mode_name(int mode) {
  switch (mode) {
    case SKK_MODE_HIRAGANA: return "hiragana";
    case SKK_MODE_KATAKANA: return "katakana";
    case SKK_MODE_JISX0201: return "jisx0201";
    case SKK_MODE_LATIN: return "latin";
    case SKK_MODE_WIDE_LATIN: return "wide-latin";
    case SKK_MODE_ABBREV: return "abbrev";
    case SKK_MODE_CLOSED: return "closed";
    default: return "";
  }
}

static inline size_t skk_mode_theme_put(wchar_t *out, size_t capacity,
                                        size_t length, const char *text) {
  while (*text && length + 1 < capacity) out[length++] = (wchar_t)(unsigned char)*text++;
  out[length] = 0;
  return length;
}

/* Writes "ModeColor.<theme>.<light|dark>.<mode>.<component>" (always
 * NUL-terminated, truncated to `capacity`).  An out-of-range mode or
 * component yields the empty string so callers can never address a
 * neighbouring value by accident.  `capacity` >= 48 is always sufficient. */
static inline void skk_mode_theme_value_name(wchar_t *out, size_t capacity,
                                             int theme, int dark, int mode,
                                             int component) {
  size_t length = 0;
  const char *component_name = component == SKK_COLOR_TEXT ? "text"
      : component == SKK_COLOR_BACKGROUND ? "background"
      : component == SKK_COLOR_BORDER ? "border" : "";
  if (out == NULL || capacity == 0) return;
  out[0] = 0;
  if (mode < 0 || mode >= SKK_MODE_COUNT || !*component_name) return;
  length = skk_mode_theme_put(out, capacity, length, "ModeColor.");
  length = skk_mode_theme_put(out, capacity, length,
                              theme == SKK_THEME_CORVUS ? "corvus" : "ddskk");
  length = skk_mode_theme_put(out, capacity, length, dark ? ".dark." : ".light.");
  length = skk_mode_theme_put(out, capacity, length, skk_mode_theme_mode_name(mode));
  length = skk_mode_theme_put(out, capacity, length, ".");
  skk_mode_theme_put(out, capacity, length, component_name);
}

/* A stored override is valid only when it is a 0x00BBGGRR value. */
static inline int skk_mode_theme_color_valid(unsigned long value) {
  return (value & 0xFF000000UL) == 0;
}

#endif /* NATIVEIME_MODE_THEME_H */
