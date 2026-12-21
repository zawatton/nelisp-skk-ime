/* GENERATED - do not edit.
 * Source of truth: sumi-ui/indicator/theme-logic.el (NeLisp).
 * Generator:       sumi-ui/verify/gen-native-palette.ps1 (from `sumi-skk-ui.exe --theme-dump`).
 * Drift check:     gen-native-palette.ps1 -Check, run by sumi-ui/verify/verify-themes.ps1.
 *
 * Values are COLORREF 0x00BBGGRR.  Index: [theme][dark][mode][component]
 * theme: 0 ddskk, 1 corvus; dark: 0 light, 1 dark; mode: hiragana, katakana,
 * jisx0201, latin, wide-latin, abbrev, closed; component: text, background, border. */
#ifndef NATIVEIME_MODE_THEME_PALETTE_H
#define NATIVEIME_MODE_THEME_PALETTE_H

#include <stdint.h>

static const uint32_t kSkkModeThemePalette[2][2][7][3] = {
  {
    { /* ddskk light */
      {0x002F3E8Bu, 0x00BEBEBEu, 0x00808080u}, /* hiragana */
      {0x00228B22u, 0x00BEBEBEu, 0x00808080u}, /* katakana */
      {0x00E22B8Au, 0x00BEBEBEu, 0x00808080u}, /* jisx0201 */
      {0x00838B8Bu, 0x00BEBEBEu, 0x00808080u}, /* latin */
      {0x0000D7FFu, 0x00BEBEBEu, 0x00808080u}, /* wide-latin */
      {0x00E16941u, 0x00BEBEBEu, 0x00808080u}, /* abbrev */
      {0x00838B8Bu, 0x00BEBEBEu, 0x00808080u}, /* closed */
    },
    { /* ddskk dark */
      {0x00CBC0FFu, 0x004F4F2Fu, 0x00BEBEBEu}, /* hiragana */
      {0x0000FF00u, 0x004F4F2Fu, 0x00BEBEBEu}, /* katakana */
      {0x00D8BFD8u, 0x004F4F2Fu, 0x00BEBEBEu}, /* jisx0201 */
      {0x00BEBEBEu, 0x004F4F2Fu, 0x00BEBEBEu}, /* latin */
      {0x0000D7FFu, 0x004F4F2Fu, 0x00BEBEBEu}, /* wide-latin */
      {0x00E16941u, 0x004F4F2Fu, 0x00BEBEBEu}, /* abbrev */
      {0x00BEBEBEu, 0x004F4F2Fu, 0x00BEBEBEu}, /* closed */
    },
  },
  {
    { /* corvus light */
      {0x00FFFFFFu, 0x000000C0u, 0x00000000u}, /* hiragana */
      {0x00FFFFFFu, 0x0000C000u, 0x00000000u}, /* katakana */
      {0x00FFFFFFu, 0x00C00080u, 0x00000000u}, /* jisx0201 */
      {0x00FFFFFFu, 0x00C08000u, 0x00000000u}, /* latin */
      {0x00FFFFFFu, 0x00C00000u, 0x00000000u}, /* wide-latin */
      {0x00FFFFFFu, 0x00E16941u, 0x00000000u}, /* abbrev */
      {0x00FFFFFFu, 0x00808080u, 0x00000000u}, /* closed */
    },
    { /* corvus dark */
      {0x00CBC0FFu, 0x002A204Au, 0x00606060u}, /* hiragana */
      {0x0000FF00u, 0x00103810u, 0x00606060u}, /* katakana */
      {0x00D8BFD8u, 0x00422034u, 0x00606060u}, /* jisx0201 */
      {0x00BEBEBEu, 0x00423016u, 0x00606060u}, /* latin */
      {0x0000D7FFu, 0x004A2819u, 0x00606060u}, /* wide-latin */
      {0x00FFAF8Fu, 0x00361A12u, 0x00606060u}, /* abbrev */
      {0x00BEBEBEu, 0x00262626u, 0x00606060u}, /* closed */
    },
  },
};

#endif /* NATIVEIME_MODE_THEME_PALETTE_H */
