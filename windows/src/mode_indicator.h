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

#pragma once

#include <windows.h>

#include "mode_theme.h"

#include <map>
#include <string>

// Maps the DLL's kana_mode_ flag and the engine-reported mode string to the
// short label shown by ModeIndicator. This is the single source of truth
// for that mapping, kept as a free function so it is testable without any
// window/GDI dependency.
//
// `engine_mode` is expected to be one of the ddskk::EngineState::mode
// values ("hiragana", "katakana", "latin", "wide-latin", "abbrev",
// "preedit", "candidate") or empty when no fresh engine state is
// available (e.g. a langbar-triggered call). preedit/candidate map to the
// same label as hiragana because a conversion in progress is still kana
// input; callers rely on the label being unchanged in that case to avoid
// popping the indicator for ordinary conversion keystrokes.
std::wstring ModeIndicatorLabel(bool kana_mode, const std::wstring& engine_mode);

// The background/border/text colors used to paint the indicator for one
// mode label.
struct ModeIndicatorPalette {
  COLORREF background;
  COLORREF border;
  COLORREF text;
};

// Returns the built-in default palette for `label` (one of the strings
// ModeIndicatorLabel() can return: "かな", "カナ", "SKK", "全英",
// "Abbrev"). This is the same idea as CorvusSKK's "入力モードの色"
// setting -- a distinct color per input mode, chosen for quick
// discrimination at a glance -- with sensible built-in defaults;
// TextService::LoadSettings() can override any of them from the registry
// via ModeIndicator::SetPaletteOverride() without a rebuild. Any other
// (unrecognized) label falls back to the same palette as "SKK". Pure and
// testable without any window/GDI dependency, mirroring
// ModeIndicatorLabel().
ModeIndicatorPalette ModeIndicatorColors(const std::wstring& label);

// ---- Selectable mode themes (DDSKK default / Corvus) -----------------------
// See mode_theme.h for the registry contract; the preset colors come from the
// generated mode_theme_palette.h (single source: sumi-ui/indicator/theme-logic.el).
// ModeIndicatorColors() above stays the legacy, theme-less table (kept for
// callers and tests that predate themes); the resolver below is what the popup
// and the shared taskbar palette use.
enum class ModeIndicatorAppearance { kAuto, kLight, kDark };

struct ModeIndicatorThemeConfig {
  struct Entry {
    bool set = false;
    COLORREF value = 0;
  };
  int theme = SKK_THEME_DDSKK;
  ModeIndicatorAppearance appearance = ModeIndicatorAppearance::kAuto;
  // Explicit user overrides of the SELECTED theme: [dark][mode][component].
  // Only valid registry values are stored, so an unset entry always falls back
  // to the theme default and one mode can never leak into another.
  Entry overrides[2][SKK_MODE_COUNT][3];
};

bool operator==(const ModeIndicatorThemeConfig& a, const ModeIndicatorThemeConfig& b);
inline bool operator!=(const ModeIndicatorThemeConfig& a, const ModeIndicatorThemeConfig& b) {
  return !(a == b);
}

// Maps a mode label to SKK_MODE_*: "かな", "カナ", "半カナ", "SKK", "全英",
// "Abbrev" and the closed "--". Unrecognized labels map to SKK_MODE_LATIN, the
// same fallback ModeIndicatorColors() uses.
int ModeIndicatorModeIndex(const std::wstring& label);

// Parses the ModeTheme / ModeAppearance strings (exact lowercase; anything
// else returns false and leaves *out untouched, i.e. the caller keeps defaults).
bool ModeIndicatorParseTheme(const wchar_t* text, int* out);
bool ModeIndicatorParseAppearance(const wchar_t* text, ModeIndicatorAppearance* out);

// Reads ModeTheme, ModeAppearance and the selected theme's ModeColor.* values
// from an already-open settings key (`key` may be null: pure defaults). Wrong
// types, wrong sizes, bad strings and values with a non-zero high byte are
// ignored individually. Never touches any key other than `key`.
void ModeIndicatorLoadThemeConfig(HKEY key, ModeIndicatorThemeConfig* out);

// Single palette resolver. Precedence per component:
//   1. explicit ModeColor.<theme>.<variant>.<mode>.<component> value;
//   2. the generated theme preset for (theme, light|dark, mode).
// The old ModeColor<Mode> background values stay in the registry but never
// take part: a selected preset must not be tinted by them.
ModeIndicatorPalette ModeIndicatorResolvePalette(const ModeIndicatorThemeConfig& config,
                                                 bool os_dark, int mode);

// Whether the OS apps theme is dark: the HKCU value AppsUseLightTheme under
// Software/Microsoft/Windows/CurrentVersion/Themes/Personalize is 0 (missing or
// any other value is light). Tests inject a reader instead of reading the
// registry; passing null restores the default.
using ModeIndicatorOsDarkReader = bool (*)();
bool ModeIndicatorReadOsDark();
void ModeIndicatorSetOsDarkReader(ModeIndicatorOsDarkReader reader);

// Sources are queried lazily in priority order; failure leaves no usable anchor.
// Kept injectable so tests can cover unavailable TSF/inline/system carets.
template <typename Tsf, typename Inline, typename System>
bool ResolveModeIndicatorAnchor(Tsf tsf, Inline inline_caret, System system,
                                POINT* anchor) {
  RECT rect{};
  if (!tsf(&rect) && !inline_caret(&rect) && !system(&rect)) return false;
  *anchor = {rect.left, rect.bottom};
  return true;
}

inline bool FocusedSystemCaret(RECT* rect) {
  GUITHREADINFO info{};
  info.cbSize = sizeof(info);
  if (!GetGUIThreadInfo(0, &info) || !info.hwndFocus ||
      !info.hwndCaret || info.hwndCaret != info.hwndFocus ||
      info.rcCaret.bottom <= info.rcCaret.top) return false;
  POINT top{info.rcCaret.left, info.rcCaret.top};
  POINT bottom{info.rcCaret.right, info.rcCaret.bottom};
  if (!ClientToScreen(info.hwndCaret, &top) ||
      !ClientToScreen(info.hwndCaret, &bottom)) return false;
  *rect = {top.x, top.y, bottom.x, bottom.y};
  return true;
}

// A small always-on-top, non-activating popup window that shows the
// current input mode near an available caret
// for a short time, CorvusSKK-style: CorvusSKK's "入力モードを表示する"
// setting shows "キャレットまたは辞書登録ウィンドウ付近に入力モードを表示
// します" for a configurable duration (default 3000 ms); this class
// implements the same idea for DDSKK.
//
// Must be constructed on (and only ever used from) a thread that pumps a
// Win32 message loop -- a TSF text service thread always does. Window
// class registration is lazy and happens at most once per module.
class ModeIndicator final {
 public:
  ModeIndicator() = default;
  ~ModeIndicator();

  ModeIndicator(const ModeIndicator&) = delete;
  ModeIndicator& operator=(const ModeIndicator&) = delete;

  // Sets how long the indicator stays visible once shown, in
  // milliseconds. The caller (TextService::LoadSettings) is responsible
  // for clamping this to CorvusSKK's documented [1, 60000] range.
  void SetDurationMs(DWORD duration_ms);

  // Legacy API, retained only for source compatibility. Overrides recorded here
  // are NOT applied by PaletteForLabel(): a selected DDSKK/Corvus theme resolves
  // from ModeColor.<theme>.* keys and the generated presets only, and the old
  // ModeColor<Mode> registry values are no longer loaded into it.
  void SetPaletteOverride(const std::wstring& label, COLORREF background);

  // Drops everything recorded through SetPaletteOverride().
  void ClearPaletteOverrides();

  // Installs the selected theme/appearance/user overrides and re-reads the OS
  // appearance once. Returns true when the effective palette inputs changed; a
  // visible popup is repainted immediately. With kAuto appearance the hidden
  // popup window is created so OS broadcasts (WM_SETTINGCHANGE
  // "ImmersiveColorSet", WM_THEMECHANGED) reach this indicator; no polling.
  bool SetThemeConfig(const ModeIndicatorThemeConfig& config);

  // Called (on the indicator's thread) after an OS appearance change altered
  // the resolved light/dark variant, so the owner can refresh derived state.
  // The callback must be cheap and must not re-enter Show().
  void SetThemeChangedCallback(void (*callback)(void*), void* context);

  // True for the OS broadcasts that can change the apps light/dark setting.
  // Pure; used by the window procedure and directly testable.
  static bool IsAppearanceNotification(UINT message, LPARAM lparam);

  // Sets the ModeIndicatorScale registry percentage applied to the font
  // height and padding (100 = built-in size, unscaled). The caller
  // (TextService::LoadSettings) is responsible for clamping this to
  // [50, 300].
  void SetScalePercent(DWORD percent);

  // Shows (or re-shows) the popup with `label`, positioned just below
  // `anchor` and clamped to stay inside the work area of the monitor
  // containing `anchor`. If already visible, this relabels/repositions
  // and resets the auto-hide timer rather than stacking a new one.
  void Show(const std::wstring& label, const POINT& anchor);

  // Hides the popup immediately, if shown.
  void Hide();

  // Resolves `label` to the selected theme's palette: explicit
  // ModeColor.<theme>.* values, else the generated preset (legacy
  // SetPaletteOverride() values are ignored). Public so callers that need the exact colors this
  // indicator would paint -- without re-reading the registry themselves --
  // can reuse it directly; see TextService::CurrentModePalette(), threaded
  // through to the input-mode langbar item's dynamically drawn icon.
  ModeIndicatorPalette PaletteForLabel(const std::wstring& label) const;

 private:
  bool EnsureWindow();
  void Reposition(const POINT& anchor);
  HFONT EnsureFont(UINT dpi);
  // Recreates background_brush_ only when `palette.background` differs
  // from the currently cached brush's color, so repeated Show() calls for
  // the same mode reuse it instead of leaking a fresh GDI object each
  // time, while a real mode (or override) change still frees the old one.
  void EnsureBackgroundBrush(const ModeIndicatorPalette& palette);
  void OnPaint();
  bool ResolvedDark() const;
  // Re-reads the OS appearance (bounded: only on a notification or a settings
  // reload) and, if the resolved variant changed, repaints and notifies.
  void OnAppearanceNotification();
  void RefreshVisiblePalette();
  static LRESULT CALLBACK WindowProc(HWND hwnd, UINT message, WPARAM wparam,
                                     LPARAM lparam);

  HWND hwnd_ = nullptr;
  HFONT font_ = nullptr;
  HBRUSH background_brush_ = nullptr;
  COLORREF background_brush_color_ = 0;
  ModeIndicatorPalette current_palette_ = ModeIndicatorColors(std::wstring());
  std::map<std::wstring, COLORREF> palette_overrides_;
  ModeIndicatorThemeConfig theme_config_;
  bool os_dark_ = false;
  void (*theme_changed_)(void*) = nullptr;
  void* theme_changed_context_ = nullptr;
  std::wstring label_;
  DWORD duration_ms_ = 3000;
  DWORD scale_percent_ = 100;
};
