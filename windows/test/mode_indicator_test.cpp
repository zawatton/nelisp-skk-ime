// Copyright (C) 2026 nelisp-skk-ime contributors
//
// This program is free software: you can redistribute it and/or
// modify it under the terms of the GNU General Public License as
// published by the Free Software Foundation, either version 3 of
// the License, or (at your option) any later version.
//
// This program is distributed in the hope that it will be
// useful, but WITHOUT ANY WARRANTY; without even the implied
// warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
// PURPOSE.  See the GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see <http://www.gnu.org/licenses/>.

#include "mode_indicator.h"

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <string>

#ifdef NDEBUG
#undef assert
#define assert(condition) ((condition) ? static_cast<void>(0) : std::abort())
#endif

// mode_indicator.cpp references this (normally defined in dllmain.cpp) for
// the window class/window hInstance. This test never creates an actual
// window during its mapping checks, but later checks the popup styles;
// the symbol must still resolve at link time since mode_indicator.cpp is
// linked in as a directly-specified object file, not a library member.
HMODULE g_module = nullptr;

namespace {
// ---- Mode-theme checks (no live registry: injected OS reader + private key) --
int g_theme_failures = 0;
void Check(bool ok, const char* what) {
  if (!ok) {
    ++g_theme_failures;
    std::fprintf(stderr, "mode_indicator_test: THEME FAILED: %s\n", what);
  }
}
bool g_fake_os_dark = false;
bool FakeOsDark() { return g_fake_os_dark; }
void CountCallback(void* context) { ++*static_cast<int*>(context); }
COLORREF Hex(unsigned long rgb) { return RGB((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF); }
bool Is(const ModeIndicatorPalette& p, unsigned long bg, unsigned long border, unsigned long text) {
  return p.background == Hex(bg) && p.border == Hex(border) && p.text == Hex(text);
}
void SetDword(HKEY key, const wchar_t* name, DWORD value) {
  RegSetValueExW(key, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value));
}
void SetQword(HKEY key, const wchar_t* name, ULONGLONG value) {
  RegSetValueExW(key, name, 0, REG_QWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value));
}
void SetString(HKEY key, const wchar_t* name, const wchar_t* value) {
  RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value),
                 static_cast<DWORD>((std::wcslen(value) + 1) * sizeof(wchar_t)));
}
struct PresetColors { COLORREF background, border, text; };
PresetColors PresetPalette(int theme, int dark, int mode) {
  return PresetColors{static_cast<COLORREF>(skk_mode_theme_preset(theme, dark, mode, SKK_COLOR_BACKGROUND)),
                      static_cast<COLORREF>(skk_mode_theme_preset(theme, dark, mode, SKK_COLOR_BORDER)),
                      static_cast<COLORREF>(skk_mode_theme_preset(theme, dark, mode, SKK_COLOR_TEXT))};
}
ModeIndicatorPalette Resolve(const ModeIndicatorThemeConfig& c, bool os_dark, int mode) {
  return ModeIndicatorResolvePalette(c, os_dark, mode);
}

int RunThemeChecks(HWND window, ModeIndicator& indicator) {
  // 1. Exact X11 RGB defaults for every theme/variant/mode (independent table).
  const unsigned long ddskk_text[2][SKK_MODE_COUNT] = {
      {0x8B3E2F, 0x228B22, 0x8A2BE2, 0x8B8B83, 0xFFD700, 0x4169E1, 0x8B8B83},
      {0xFFC0CB, 0x00FF00, 0xD8BFD8, 0xBEBEBE, 0xFFD700, 0x4169E1, 0xBEBEBE}};
  const unsigned long corvus_bg[2][SKK_MODE_COUNT] = {
      {0xC00000, 0x00C000, 0x8000C0, 0x0080C0, 0x0000C0, 0x4169E1, 0x808080},
      {0x4A202A, 0x103810, 0x342042, 0x163042, 0x19284A, 0x121A36, 0x262626}};
  for (int dark = 0; dark < 2; ++dark)
    for (int mode = 0; mode < SKK_MODE_COUNT; ++mode) {
      const auto d = PresetPalette(SKK_THEME_DDSKK, dark, mode);
      Check(Is({d.background, d.border, d.text}, dark ? 0x2F4F4F : 0xBEBEBE,
               dark ? 0xBEBEBE : 0x808080, ddskk_text[dark][mode]),
            "DDSKK exact X11 RGB palette");
      const auto c = PresetPalette(SKK_THEME_CORVUS, dark, mode);
      const unsigned long corvus_text = dark ? (mode == SKK_MODE_ABBREV ? 0x8FAFFF : ddskk_text[1][mode])
                                             : 0xFFFFFF;
      Check(Is({c.background, c.border, c.text}, corvus_bg[dark][mode],
               dark ? 0x606060 : 0x000000, corvus_text),
            "Corvus exact palette (incl. derived dark abbrev #8FAFFF)");
    }
  // COLORREF byte order: #8B3E2F is stored 0x00BBGGRR, not 0x00RRGGBB.
  Check(PresetPalette(SKK_THEME_DDSKK, 0, SKK_MODE_HIRAGANA).text == 0x002F3E8BUL,
        "COLORREF is 0x00BBGGRR");
  Check(PresetPalette(SKK_THEME_DDSKK, 0, SKK_MODE_JISX0201).text == 0x00E22B8AUL,
        "DDSKK half-width foreground #8A2BE2");
  // Safe fallbacks for out-of-range arguments.
  Check(PresetPalette(99, 7, 99).background ==
            PresetPalette(SKK_THEME_DDSKK, 1, SKK_MODE_LATIN).background,
        "out-of-range theme/dark/mode fall back to DDSKK dark Latin");
  // 2. Value names.
  wchar_t name[64]{};
  skk_mode_theme_value_name(name, 64, SKK_THEME_DDSKK, 0, SKK_MODE_HIRAGANA, SKK_COLOR_TEXT);
  Check(std::wcscmp(name, L"ModeColor.ddskk.light.hiragana.text") == 0, "value name ddskk/light/hiragana/text");
  skk_mode_theme_value_name(name, 64, SKK_THEME_CORVUS, 1, SKK_MODE_WIDE_LATIN, SKK_COLOR_BORDER);
  Check(std::wcscmp(name, L"ModeColor.corvus.dark.wide-latin.border") == 0, "value name corvus/dark/wide-latin/border");
  skk_mode_theme_value_name(name, 64, SKK_THEME_DDSKK, 1, SKK_MODE_JISX0201, SKK_COLOR_BACKGROUND);
  Check(std::wcscmp(name, L"ModeColor.ddskk.dark.jisx0201.background") == 0, "value name jisx0201/background");
  wchar_t small[8]{L'x'};
  skk_mode_theme_value_name(small, 8, SKK_THEME_CORVUS, 1, SKK_MODE_CLOSED, SKK_COLOR_TEXT);
  Check(std::wcslen(small) == 7, "truncated name is bounded and NUL-terminated");
  skk_mode_theme_value_name(name, 64, SKK_THEME_DDSKK, 0, 42, SKK_COLOR_TEXT);
  Check(name[0] == 0, "bad mode yields the empty name");
  skk_mode_theme_value_name(name, 64, SKK_THEME_DDSKK, 0, SKK_MODE_LATIN, 9);
  Check(name[0] == 0, "bad component yields the empty name");
  skk_mode_theme_value_name(nullptr, 0, 0, 0, 0, 0);  // must not crash
  Check(skk_mode_theme_color_valid(0x00FFFFFF) && !skk_mode_theme_color_valid(0x01000000), "high byte rejected");

  // 3. Half-width kana is distinct from every other mode in every theme/variant,
  //    and the label mapping reaches it.
  Check(ModeIndicatorModeIndex(L"半カナ") == SKK_MODE_JISX0201 && ModeIndicatorModeIndex(L"--") == SKK_MODE_CLOSED &&
            ModeIndicatorModeIndex(L"???") == SKK_MODE_LATIN && ModeIndicatorModeIndex(L"SKK") == SKK_MODE_LATIN,
        "label -> mode index");
  ModeIndicatorThemeConfig defaults;
  for (int theme = 0; theme < 2; ++theme)
    for (int dark = 0; dark < 2; ++dark) {
      ModeIndicatorThemeConfig c;
      c.theme = theme;
      c.appearance = dark ? ModeIndicatorAppearance::kDark : ModeIndicatorAppearance::kLight;
      const auto half = Resolve(c, false, SKK_MODE_JISX0201);
      for (int other = 0; other < SKK_MODE_COUNT; ++other) {
        if (other == SKK_MODE_JISX0201) continue;
        const auto p = Resolve(c, false, other);
        Check(!(p.background == half.background && p.text == half.text && p.border == half.border),
              "half-width palette distinct from every other mode");
      }
      Check(half.text != Resolve(c, false, SKK_MODE_KATAKANA).text ||
                half.background != Resolve(c, false, SKK_MODE_KATAKANA).background,
            "half-width differs from katakana");
    }
  // Negative control: the resolver is NOT the legacy table.
  Check(Resolve(defaults, false, SKK_MODE_HIRAGANA).background != ModeIndicatorColors(L"かな").background,
        "default palette is DDSKK, not the legacy red/green table");

  // 4. Appearance resolution: auto follows the OS, light/dark override it.
  Check(Is(Resolve(defaults, false, SKK_MODE_LATIN), 0xBEBEBE, 0x808080, 0x8B8B83), "auto + light OS");
  Check(Is(Resolve(defaults, true, SKK_MODE_LATIN), 0x2F4F4F, 0xBEBEBE, 0xBEBEBE), "auto + dark OS");
  ModeIndicatorThemeConfig forced = defaults;
  forced.appearance = ModeIndicatorAppearance::kLight;
  Check(Is(Resolve(forced, true, SKK_MODE_ABBREV), 0xBEBEBE, 0x808080, 0x4169E1), "forced light ignores dark OS");
  forced.appearance = ModeIndicatorAppearance::kDark;
  Check(Is(Resolve(forced, false, SKK_MODE_ABBREV), 0x2F4F4F, 0xBEBEBE, 0x4169E1), "forced dark ignores light OS");

  // 5. Registry loading from a PRIVATE key only (never the live settings key).
  const std::wstring path = L"Software\\NativeIME-test-ModeTheme-" + std::to_wstring(GetCurrentProcessId());
  HKEY key = nullptr;
  Check(RegCreateKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, &key,
                        nullptr) == ERROR_SUCCESS, "private theme key");
  if (key != nullptr) {
    SetString(key, L"ModeTheme", L"corvus");
    SetString(key, L"ModeAppearance", L"dark");
    SetDword(key, L"ModeColor.corvus.dark.katakana.text", 0x00112233);
    SetDword(key, L"ModeColor.corvus.dark.jisx0201.text", 0x00445566);
    SetString(key, L"ModeColor.corvus.dark.hiragana.background", L"red");      // wrong type
    SetDword(key, L"ModeColor.corvus.dark.latin.border", 0x01FFFFFF);           // high byte set
    SetQword(key, L"ModeColor.corvus.dark.abbrev.border", 0x00FFFFFFULL);       // wrong size/type
    SetDword(key, L"ModeColor.corvus.light.katakana.text", 0x00778899);
    SetDword(key, L"ModeColor.ddskk.dark.hiragana.text", 0x00ABCDEF);           // other theme
    SetDword(key, L"ModeColor.corvus.dark.wide-latin.background", 0x00FFFFFF);
    ModeIndicatorThemeConfig c;
    ModeIndicatorLoadThemeConfig(key, &c);
    Check(c.theme == SKK_THEME_CORVUS && c.appearance == ModeIndicatorAppearance::kDark, "theme/appearance strings");
    const auto kata = Resolve(c, false, SKK_MODE_KATAKANA), half = Resolve(c, false, SKK_MODE_JISX0201);
    Check(kata.text == 0x00112233 && half.text == 0x00445566, "katakana and half-width overrides are independent");
    Check(kata.background == Hex(0x103810) && half.background == Hex(0x342042), "override of one component keeps the others");
    Check(Is(Resolve(c, false, SKK_MODE_HIRAGANA), 0x4A202A, 0x606060, 0xFFC0CB),
          "wrong-type background falls back to the theme default");
    Check(Resolve(c, false, SKK_MODE_LATIN).border == Hex(0x606060), "high-byte value falls back");
    Check(Resolve(c, false, SKK_MODE_ABBREV).border == Hex(0x606060), "REG_QWORD value falls back");
    Check(Resolve(c, false, SKK_MODE_WIDE_LATIN).background == Hex(0xFFFFFF) &&
              Resolve(c, false, SKK_MODE_ABBREV).background == Hex(0x121A36),
          "valid override is applied to exactly one mode");
    ModeIndicatorThemeConfig light = c;
    light.appearance = ModeIndicatorAppearance::kLight;
    Check(Resolve(light, false, SKK_MODE_KATAKANA).text == 0x00778899 &&
              Resolve(light, false, SKK_MODE_JISX0201).text == Hex(0xFFFFFF),
          "overrides are per appearance variant");
    // Theme switch: other theme's key is not applied, then comes back intact.
    SetString(key, L"ModeTheme", L"ddskk");
    SetString(key, L"ModeAppearance", L"bogus");
    ModeIndicatorLoadThemeConfig(key, &c);
    Check(c.theme == SKK_THEME_DDSKK && c.appearance == ModeIndicatorAppearance::kAuto, "invalid appearance -> auto");
    Check(Resolve(c, true, SKK_MODE_HIRAGANA).text == 0x00ABCDEF &&
              Resolve(c, true, SKK_MODE_KATAKANA).text == Hex(0x00FF00),
          "per-theme keys: ddskk override applied, corvus override not leaked");
    SetString(key, L"ModeTheme", L"Corvus");  // wrong case
    ModeIndicatorLoadThemeConfig(key, &c);
    Check(c.theme == SKK_THEME_DDSKK, "invalid theme string -> ddskk");
    SetDword(key, L"ModeTheme", 1);  // wrong type
    ModeIndicatorLoadThemeConfig(key, &c);
    Check(c.theme == SKK_THEME_DDSKK, "wrong-typed theme -> ddskk");
    SetString(key, L"ModeTheme", L"corvus");
    ModeIndicatorLoadThemeConfig(key, &c);
    Check(Resolve(c, true, SKK_MODE_KATAKANA).text == 0x00112233, "custom values survive theme switches");
    RegCloseKey(key);
    RegDeleteTreeW(HKEY_CURRENT_USER, path.c_str());
  }
  ModeIndicatorThemeConfig missing;
  ModeIndicatorLoadThemeConfig(nullptr, &missing);
  Check(missing == defaults, "null key -> pure defaults");

  // 6. Selected themes use the new ModeColor.<theme>.* keys and exact theme
  //    defaults ONLY. The five old ModeColor<Mode> DWORDs stay stored but never
  //    tint a DDSKK or Corvus preset, in any variant or mode.
  {
    const std::wstring legacy_path =
        L"Software\\NativeIME-test-ModeThemeLegacy-" + std::to_wstring(GetCurrentProcessId());
    HKEY lk = nullptr;
    Check(RegCreateKeyExW(HKEY_CURRENT_USER, legacy_path.c_str(), 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, &lk,
                          nullptr) == ERROR_SUCCESS, "private legacy key");
    if (lk != nullptr) {
      const wchar_t* const legacy_names[] = {L"ModeColorKana", L"ModeColorKatakana", L"ModeColorLatin",
                                             L"ModeColorWideLatin", L"ModeColorAbbrev"};
      for (const wchar_t* legacy_name : legacy_names) SetDword(lk, legacy_name, 0x00102030);
      for (int theme = 0; theme < 2; ++theme)
        for (int variant = 0; variant < 2; ++variant) {
          SetString(lk, L"ModeTheme", theme ? L"corvus" : L"ddskk");
          SetString(lk, L"ModeAppearance", variant ? L"dark" : L"light");
          ModeIndicatorThemeConfig loaded;
          ModeIndicatorLoadThemeConfig(lk, &loaded);
          for (int mode = 0; mode < SKK_MODE_COUNT; ++mode) {
            const auto want = PresetPalette(theme, variant, mode);
            const auto got = Resolve(loaded, !variant, mode);
            Check(got.background == want.background && got.border == want.border && got.text == want.text,
                  "stored legacy ModeColor<Mode> DWORDs never mask an exact theme default");
          }
        }
      // An explicit new key still applies, and only to its own mode.
      SetString(lk, L"ModeTheme", L"ddskk");
      SetString(lk, L"ModeAppearance", L"light");
      SetDword(lk, L"ModeColor.ddskk.light.katakana.background", 0x00334455);
      ModeIndicatorThemeConfig loaded;
      ModeIndicatorLoadThemeConfig(lk, &loaded);
      Check(Resolve(loaded, false, SKK_MODE_KATAKANA).background == 0x00334455 &&
                Resolve(loaded, false, SKK_MODE_JISX0201).background == Hex(0xBEBEBE) &&
                Resolve(loaded, false, SKK_MODE_HIRAGANA).background == Hex(0xBEBEBE),
            "explicit theme key wins; neighbours stay at the DDSKK default, not the legacy value");
      DWORD stored = 0, stored_bytes = sizeof(stored);
      Check(RegQueryValueExW(lk, L"ModeColorKatakana", nullptr, nullptr, reinterpret_cast<BYTE*>(&stored),
                             &stored_bytes) == ERROR_SUCCESS && stored == 0x00102030,
            "legacy values are left stored intact");
      RegCloseKey(lk);
      RegDeleteTreeW(HKEY_CURRENT_USER, legacy_path.c_str());
    }
    // The retained SetPaletteOverride() API is inert for a selected theme.
    ModeIndicator probe;
    for (const wchar_t* label : {L"かな", L"カナ", L"半カナ", L"SKK", L"全英", L"Abbrev", L"--"})
      probe.SetPaletteOverride(label, 0x00102030);
    Check(Is(probe.PaletteForLabel(L"かな"), 0xBEBEBE, 0x808080, 0x8B3E2F) &&
              Is(probe.PaletteForLabel(L"カナ"), 0xBEBEBE, 0x808080, 0x228B22) &&
              Is(probe.PaletteForLabel(L"半カナ"), 0xBEBEBE, 0x808080, 0x8A2BE2) &&
              Is(probe.PaletteForLabel(L"SKK"), 0xBEBEBE, 0x808080, 0x8B8B83) &&
              Is(probe.PaletteForLabel(L"全英"), 0xBEBEBE, 0x808080, 0xFFD700) &&
              Is(probe.PaletteForLabel(L"Abbrev"), 0xBEBEBE, 0x808080, 0x4169E1) &&
              Is(probe.PaletteForLabel(L"--"), 0xBEBEBE, 0x808080, 0x8B8B83),
          "SetPaletteOverride cannot mask any DDSKK default");
  }

  // 7. Live wiring on the real popup window: OS broadcasts, no polling, no
  //    live registry (injected reader).
  ModeIndicatorSetOsDarkReader(&FakeOsDark);
  int callbacks = 0;
  g_fake_os_dark = false;
  indicator.SetThemeChangedCallback(&CountCallback, &callbacks);
  Check(ModeIndicator::IsAppearanceNotification(WM_THEMECHANGED, 0) &&
            ModeIndicator::IsAppearanceNotification(WM_SETTINGCHANGE, reinterpret_cast<LPARAM>(L"ImmersiveColorSet")) &&
            !ModeIndicator::IsAppearanceNotification(WM_SETTINGCHANGE, reinterpret_cast<LPARAM>(L"Policy")) &&
            !ModeIndicator::IsAppearanceNotification(WM_PAINT, 0), "notification filter");
  indicator.SetThemeConfig(defaults);
  indicator.Show(L"かな", POINT{200, 200});
  Check(Is(indicator.PaletteForLabel(L"かな"), 0xBEBEBE, 0x808080, 0x8B3E2F), "popup/taskbar resolver: DDSKK light hiragana");
  g_fake_os_dark = true;
  SendMessageW(window, WM_SETTINGCHANGE, 0, reinterpret_cast<LPARAM>(L"Policy"));
  Check(callbacks == 0 && Is(indicator.PaletteForLabel(L"かな"), 0xBEBEBE, 0x808080, 0x8B3E2F),
        "unrelated setting broadcast is ignored (no registry read)");
  SendMessageW(window, WM_SETTINGCHANGE, 0, reinterpret_cast<LPARAM>(L"ImmersiveColorSet"));
  Check(callbacks == 1 && Is(indicator.PaletteForLabel(L"かな"), 0x2F4F4F, 0xBEBEBE, 0xFFC0CB),
        "ImmersiveColorSet repaints and invalidates the shared palette immediately");
  SendMessageW(window, WM_THEMECHANGED, 0, 0);
  Check(callbacks == 1, "unchanged OS variant does not re-notify");
  g_fake_os_dark = false;
  SendMessageW(window, WM_THEMECHANGED, 0, 0);
  Check(callbacks == 2 && Is(indicator.PaletteForLabel(L"かな"), 0xBEBEBE, 0x808080, 0x8B3E2F), "WM_THEMECHANGED back to light");
  ModeIndicatorThemeConfig fixed = defaults;
  fixed.appearance = ModeIndicatorAppearance::kLight;
  Check(indicator.SetThemeConfig(fixed), "appearance change reports a palette change");
  g_fake_os_dark = true;
  SendMessageW(window, WM_SETTINGCHANGE, 0, reinterpret_cast<LPARAM>(L"ImmersiveColorSet"));
  Check(callbacks == 2 && Is(indicator.PaletteForLabel(L"かな"), 0xBEBEBE, 0x808080, 0x8B3E2F),
        "manual light ignores the OS switch");
  ModeIndicatorThemeConfig corvus = defaults;
  corvus.theme = SKK_THEME_CORVUS;
  corvus.appearance = ModeIndicatorAppearance::kLight;
  Check(indicator.SetThemeConfig(corvus) && Is(indicator.PaletteForLabel(L"半カナ"), 0x8000C0, 0x000000, 0xFFFFFF),
        "theme switch reaches the shared resolver (Corvus half-width)");
  indicator.SetPaletteOverride(L"カナ", 0x00102030);
  Check(indicator.PaletteForLabel(L"カナ").background == Hex(0x00C000) &&
            indicator.PaletteForLabel(L"半カナ").background == Hex(0x8000C0),
        "legacy SetPaletteOverride never tints a selected Corvus theme");
  indicator.ClearPaletteOverrides();
  Check(indicator.PaletteForLabel(L"カナ").background == Hex(0x00C000), "clearing legacy overrides changes nothing");
  ModeIndicatorSetOsDarkReader(nullptr);
  if (g_theme_failures > 0)
    std::fprintf(stderr, "mode_indicator_test: %d theme check(s) failed\n", g_theme_failures);
  return g_theme_failures > 0 ? 1 : 0;
}
}  // namespace

int main() {
  // kana_mode_ false always means the DLL is passing keys through,
  // regardless of what the engine last reported.
  assert(ModeIndicatorLabel(false, L"hiragana") == L"SKK");
  assert(ModeIndicatorLabel(false, L"") == L"SKK");

  assert(ModeIndicatorLabel(true, L"hiragana") == L"かな");
  assert(ModeIndicatorLabel(true, L"katakana") == L"カナ");
  assert(ModeIndicatorLabel(true, L"latin") == L"SKK");
  assert(ModeIndicatorLabel(true, L"wide-latin") == L"全英");
  assert(ModeIndicatorLabel(true, L"abbrev") == L"Abbrev");

  // A conversion in progress is still kana input.
  assert(ModeIndicatorLabel(true, L"preedit") == L"かな");
  assert(ModeIndicatorLabel(true, L"candidate") == L"かな");

  // No fresh engine state (e.g. a langbar-triggered call) falls back to
  // the same default as an ordinary kana transition.
  assert(ModeIndicatorLabel(true, L"") == L"かな");

  // Each active label gets a distinguishable background, and the external
  // disabled "--" state gets a neutral gray background.
  // This is CorvusSKK's "入力モードの色" equivalent, so the mode reads at
  // a glance without needing to read the label text itself.
  const ModeIndicatorPalette kana = ModeIndicatorColors(L"かな");
  const ModeIndicatorPalette katakana = ModeIndicatorColors(L"カナ");
  const ModeIndicatorPalette latin = ModeIndicatorColors(L"SKK");
  const ModeIndicatorPalette wide_latin = ModeIndicatorColors(L"全英");
  const ModeIndicatorPalette abbrev = ModeIndicatorColors(L"Abbrev");
  const ModeIndicatorPalette disabled = ModeIndicatorColors(L"--");

  assert(kana.background != katakana.background);
  assert(kana.background != latin.background);
  assert(kana.background != wide_latin.background);
  assert(kana.background != abbrev.background);
  assert(katakana.background != latin.background);
  assert(katakana.background != wide_latin.background);
  assert(katakana.background != abbrev.background);
  assert(latin.background != wide_latin.background);
  assert(latin.background != abbrev.background);
  assert(wide_latin.background != abbrev.background);
  assert(disabled.background != latin.background);
  assert(GetRValue(disabled.background) == GetGValue(disabled.background));
  assert(GetGValue(disabled.background) == GetBValue(disabled.background));

  // かな (kana) is red and SKK (latin/direct-input) is blue, per the
  // user-requested palette: red channel dominates kana's background, blue
  // channel dominates latin's.
  assert(GetRValue(kana.background) > GetGValue(kana.background));
  assert(GetRValue(kana.background) > GetBValue(kana.background));
  assert(GetBValue(latin.background) > GetRValue(latin.background));
  assert(GetBValue(latin.background) > GetGValue(latin.background));

  // The indicator derives its text color from background luminance
  // (white on a dark/mid background, near-black on a pale one); both new
  // colors must still land on the dark side of that threshold so the
  // label stays legible without a registry override.
  assert(kana.text == RGB(0xFF, 0xFF, 0xFF));
  assert(latin.text == RGB(0xFF, 0xFF, 0xFF));

  // An unrecognized label falls back to the same (blue/SKK) palette.
  const ModeIndicatorPalette unknown = ModeIndicatorColors(L"???");
  assert(unknown.background == latin.background);
  assert(unknown.border == latin.border);
  assert(unknown.text == latin.text);
  g_module = GetModuleHandleW(nullptr);
  ModeIndicator indicator;
  indicator.Show(L"SKK", POINT{200, 200});
  HWND window = FindWindowW(L"DdskkModeIndicatorWindow", nullptr);
  assert(window != nullptr);
  assert(GetWindowThreadProcessId(window, nullptr) == GetCurrentThreadId());
  const LONG_PTR styles = GetWindowLongPtrW(window, GWL_EXSTYLE);
  const LONG_PTR expected = WS_EX_TRANSPARENT | WS_EX_LAYERED |
      WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW;
  assert((styles & expected) == expected);
  assert(SendMessageW(window, WM_NCHITTEST, 0, MAKELPARAM(200, 224)) == HTTRANSPARENT);
  BYTE alpha = 0; DWORD flags = 0; COLORREF color = 0;
  assert(GetLayeredWindowAttributes(window, &color, &alpha, &flags));
  assert(alpha == 255 && (flags & LWA_ALPHA));
  indicator.Hide();
  assert(!IsWindowVisible(window));

  // Selectable DDSKK/Corvus themes, light/dark variants, user overrides and
  // live OS notifications (the cases above are unchanged).
  return RunThemeChecks(window, indicator);
}
