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

/* Pure mode-theme palette/key helpers shared by the native popup/taskbar
 * resolver and the Sumi settings UI.  Valid in C11 and C++17: only static
 * inline functions, plain enums and the Windows COLORREF type.  No registry,
 * no GDI, no allocation.
 *
 * Registry contract (HKCU, selected NativeIME settings key):
 *   ModeTheme       REG_SZ    "ddskk" (default) | "corvus"
 *   ModeAppearance  REG_SZ    "auto" (default)  | "light" | "dark"
 *   ModeColor.<ddskk|corvus>.<light|dark>.<hiragana|katakana|jisx0201|latin|
 *              wide-latin|abbrev|closed>.<text|background|border>
 *                   REG_DWORD 0x00BBGGRR COLORREF (high byte must be zero)
 *
 * DDSKK values are the exact X11 RGB values of the DDSKK mode-line faces.
 * Corvus LIGHT follows CorvusSKK (white text, black border, saturated
 * backgrounds); the Abbrev background #4169E1 is a documented extension
 * because upstream has no independent Abbrev colour.  Corvus DARK reuses the
 * DDSKK DARK foregrounds with dark mode-specific backgrounds; its Abbrev
 * foreground is the intentional derivation #8FAFFF because royal blue
 * (#4169E1) has too little contrast on the near-black #121A36 background.
 * DDSKK keeps the exact requested #4169E1 on #2F4F4F.
 */
#ifndef NATIVEIME_MODE_THEME_H
#define NATIVEIME_MODE_THEME_H

#include <stddef.h>
#include <windows.h>

enum { SKK_THEME_DDSKK = 0, SKK_THEME_CORVUS = 1 };
enum {
  SKK_MODE_HIRAGANA = 0, SKK_MODE_KATAKANA = 1, SKK_MODE_JISX0201 = 2,
  SKK_MODE_LATIN = 3, SKK_MODE_WIDE_LATIN = 4, SKK_MODE_ABBREV = 5,
  SKK_MODE_CLOSED = 6, SKK_MODE_COUNT = 7
};
enum { SKK_COLOR_TEXT = 0, SKK_COLOR_BACKGROUND = 1, SKK_COLOR_BORDER = 2 };

typedef struct SkkModeThemePalette {
  COLORREF background;
  COLORREF border;
  COLORREF text;
} SkkModeThemePalette;

/* Mode foregrounds, indexed by SKK_MODE_*.  Hex literals are 0xRRGGBB and are
 * converted with RGB() so the stored COLORREF is 0x00BBGGRR. */
#define SKK_RGB_HEX(hex) \
  RGB((((hex) >> 16) & 0xFF), (((hex) >> 8) & 0xFF), ((hex) & 0xFF))

static inline COLORREF skk_mode_theme_ddskk_text(int dark, int mode) {
  static const unsigned long light[SKK_MODE_COUNT] = {
      0x8B3E2FUL, 0x228B22UL, 0x8A2BE2UL, 0x8B8B83UL, 0xFFD700UL, 0x4169E1UL,
      0x8B8B83UL};
  static const unsigned long darkv[SKK_MODE_COUNT] = {
      0xFFC0CBUL, 0x00FF00UL, 0xD8BFD8UL, 0xBEBEBEUL, 0xFFD700UL, 0x4169E1UL,
      0xBEBEBEUL};
  return SKK_RGB_HEX(dark ? darkv[mode] : light[mode]);
}

/* Out-of-range arguments fall back safely: unknown theme -> DDSKK, any
 * non-zero `dark` -> dark, unknown mode -> LATIN. */
static inline SkkModeThemePalette skk_mode_theme_default(int theme, int dark,
                                                         int mode) {
  static const unsigned long corvus_light_bg[SKK_MODE_COUNT] = {
      0xC00000UL, 0x00C000UL, 0x8000C0UL, 0x0080C0UL, 0x0000C0UL, 0x4169E1UL,
      0x808080UL};
  static const unsigned long corvus_dark_bg[SKK_MODE_COUNT] = {
      0x4A202AUL, 0x103810UL, 0x342042UL, 0x163042UL, 0x19284AUL, 0x121A36UL,
      0x262626UL};
  SkkModeThemePalette palette;
  dark = dark != 0;
  if (mode < 0 || mode >= SKK_MODE_COUNT) mode = SKK_MODE_LATIN;
  if (theme == SKK_THEME_CORVUS) {
    if (!dark) {
      palette.background = SKK_RGB_HEX(corvus_light_bg[mode]);
      palette.border = SKK_RGB_HEX(0x000000UL);
      palette.text = SKK_RGB_HEX(0xFFFFFFUL);
    } else {
      palette.background = SKK_RGB_HEX(corvus_dark_bg[mode]);
      palette.border = SKK_RGB_HEX(0x606060UL);
      palette.text = mode == SKK_MODE_ABBREV ? SKK_RGB_HEX(0x8FAFFFUL)
                                             : skk_mode_theme_ddskk_text(1, mode);
    }
  } else {
    palette.background = SKK_RGB_HEX(dark ? 0x2F4F4FUL : 0xBEBEBEUL);
    palette.border = SKK_RGB_HEX(dark ? 0xBEBEBEUL : 0x808080UL);
    palette.text = skk_mode_theme_ddskk_text(dark, mode);
  }
  return palette;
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
