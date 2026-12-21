// End-to-end popup probe for the native mode-popup theme chain:
//   private registry key  ->  production ModeIndicatorLoadThemeConfig
//   ->  production ModeIndicator popup  ->  captured raster pixels.
//
// Usage: popup_probe.exe <output-dir>
// Creates and finally deletes its OWN private key Software\NativeIME-Tests\
// POPUP-<pid>-<tick>; never touches Software\NativeIME or any OS preference
// (the OS light/dark reader is injected). Never activates the popup
// (WS_EX_NOACTIVATE), sends no input. Run on a private desktop.
//
// Painter geometry (mode_indicator.cpp OnPaint): the client area is filled with
// the background brush, FrameRect draws a 1 px border on the client edge, and
// the label is DrawText-centered (padding >= 6 px horizontally), so:
//   edge midpoints  = border, (2,2) and (w-3,h-3) = background, ink = text.
#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <string>
#include <vector>

#include "mode_indicator.h"

#ifndef PW_RENDERFULLCONTENT
#define PW_RENDERFULLCONTENT 0x00000002
#endif

// Referenced by mode_indicator.cpp for the popup window class/instance.
HMODULE g_module = nullptr;

namespace {

int g_checks = 0, g_failures = 0;
void Check(bool ok, const char* what, const std::wstring& detail = std::wstring()) {
  ++g_checks;
  if (ok) return;
  ++g_failures;
  if (g_failures <= 60) {  // bounded output
    std::printf("FAIL %s%s%ls\n", what, detail.empty() ? "" : " | ", detail.c_str());
  }
}

std::wstring Hex6(COLORREF c) {
  wchar_t text[16];
  swprintf_s(text, L"#%02X%02X%02X", GetRValue(c), GetGValue(c), GetBValue(c));
  return text;
}
std::wstring Pair(COLORREF got, COLORREF want) { return L"got " + Hex6(got) + L" want " + Hex6(want); }

bool KeyAllowed(const std::wstring& key) {
  static const wchar_t kPrefix[] = L"Software\\NativeIME-Tests\\";
  const size_t prefix = (sizeof(kPrefix) / sizeof(wchar_t)) - 1;
  return key.size() > prefix && _wcsnicmp(key.c_str(), kPrefix, prefix) == 0 &&
         key.find(L"..") == std::wstring::npos && key.find(L'/') == std::wstring::npos &&
         key.back() != L'\\';
}

void Pump(DWORD milliseconds) {  // dispatch window messages only; no input is synthesized
  const ULONGLONG end = GetTickCount64() + milliseconds;
  do {
    MSG message;
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
      TranslateMessage(&message);
      DispatchMessageW(&message);
    }
    Sleep(5);
  } while (GetTickCount64() < end);
}

struct Shot {
  int w = 0, h = 0;
  const char* method = "none";
  std::vector<BYTE> px;  // top-down BGRA
  COLORREF At(int x, int y) const {
    const BYTE* p = &px[(static_cast<size_t>(y) * w + x) * 4];
    return RGB(p[2], p[1], p[0]);
  }
};

// Captures the popup's client raster. PrintWindow(PW_RENDERFULLCONTENT) is tried
// first (layered window), then a screen BitBlt(CAPTUREBLT) of the window rect on
// the thread's own desktop. A capture is accepted only if the interior pixel
// matches the expected background, so a blank/black/stale capture never passes.
bool Grab(HWND window, COLORREF gate_background, Shot* shot) {
  RECT client{};
  if (!GetClientRect(window, &client)) return false;
  shot->w = client.right - client.left;
  shot->h = client.bottom - client.top;
  if (shot->w < 12 || shot->h < 8) return false;
  for (int attempt = 0; attempt < 2; ++attempt) {
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(bmi.bmiHeader);
    bmi.bmiHeader.biWidth = shot->w;
    bmi.bmiHeader.biHeight = -shot->h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HDC screen = GetDC(nullptr);
    HDC memory = CreateCompatibleDC(screen);
    HBITMAP bitmap = CreateDIBSection(screen, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    bool ok = false;
    if (memory != nullptr && bitmap != nullptr && bits != nullptr) {
      HGDIOBJ previous = SelectObject(memory, bitmap);
      std::memset(bits, 0, static_cast<size_t>(shot->w) * shot->h * 4);
      if (attempt == 0) {
        ok = PrintWindow(window, memory, PW_RENDERFULLCONTENT) != FALSE;
      } else {
        POINT origin{0, 0};
        ok = ClientToScreen(window, &origin) &&
             BitBlt(memory, 0, 0, shot->w, shot->h, screen, origin.x, origin.y,
                    SRCCOPY | CAPTUREBLT) != FALSE;
      }
      GdiFlush();
      shot->px.assign(static_cast<BYTE*>(bits),
                      static_cast<BYTE*>(bits) + static_cast<size_t>(shot->w) * shot->h * 4);
      SelectObject(memory, previous);
    }
    if (bitmap != nullptr) DeleteObject(bitmap);
    if (memory != nullptr) DeleteDC(memory);
    ReleaseDC(nullptr, screen);
    if (ok && !shot->px.empty() && shot->At(2, 2) == gate_background) {
      shot->method = attempt == 0 ? "PrintWindow" : "BitBlt";
      return true;
    }
  }
  shot->method = "none";
  return false;
}

bool SaveBmp(const std::wstring& path, const Shot& shot) {
  HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) return false;
  BITMAPFILEHEADER header{};
  BITMAPINFOHEADER info{};
  const DWORD bytes = static_cast<DWORD>(shot.px.size());
  header.bfType = 0x4D42;
  header.bfOffBits = sizeof(header) + sizeof(info);
  header.bfSize = header.bfOffBits + bytes;
  info.biSize = sizeof(info);
  info.biWidth = shot.w;
  info.biHeight = -shot.h;
  info.biPlanes = 1;
  info.biBitCount = 32;
  info.biCompression = BI_RGB;
  std::vector<BYTE> opaque = shot.px;
  for (size_t i = 3; i < opaque.size(); i += 4) opaque[i] = 0xFF;
  DWORD written = 0;
  const bool ok = WriteFile(file, &header, sizeof(header), &written, nullptr) &&
                  WriteFile(file, &info, sizeof(info), &written, nullptr) &&
                  WriteFile(file, opaque.data(), bytes, &written, nullptr) && written == bytes;
  CloseHandle(file);
  return ok;
}

int Dist(COLORREF a, COLORREF b) {
  const int dr = GetRValue(a) - GetRValue(b), dg = GetGValue(a) - GetGValue(b),
            db = GetBValue(a) - GetBValue(b);
  return std::abs(dr) + std::abs(dg) + std::abs(db);
}

struct Expect { COLORREF background, border, text; };

void CheckRaster(const Shot& s, const Expect& e, const std::string& tag) {
  const std::string border_tag = tag + " raster border";
  struct { const char* name; int x, y; } const edges[] = {
      {"top", s.w / 2, 0}, {"bottom", s.w / 2, s.h - 1}, {"left", 0, s.h / 2}, {"right", s.w - 1, s.h / 2}};
  for (const auto& edge : edges)
    Check(s.At(edge.x, edge.y) == e.border, (border_tag + " " + edge.name).c_str(),
          Pair(s.At(edge.x, edge.y), e.border));
  Check(s.At(2, 2) == e.background, (tag + " raster background (2,2)").c_str(),
        Pair(s.At(2, 2), e.background));
  Check(s.At(s.w - 3, s.h - 3) == e.background, (tag + " raster background (w-3,h-3)").c_str(),
        Pair(s.At(s.w - 3, s.h - 3), e.background));
  // Text ink: interior pixels nearer the text color than background or border.
  int count = 0, min_x = s.w, max_x = -1, min_y = s.h, max_y = -1;
  for (int y = 1; y < s.h - 1; ++y)
    for (int x = 1; x < s.w - 1; ++x) {
      const COLORREF c = s.At(x, y);
      const int to_text = Dist(c, e.text);
      if (to_text < Dist(c, e.background) && to_text < Dist(c, e.border)) {
        ++count;
        if (x < min_x) min_x = x;
        if (x > max_x) max_x = x;
        if (y < min_y) min_y = y;
        if (y > max_y) max_y = y;
      }
    }
  wchar_t detail[96];
  swprintf_s(detail, L"ink=%d bbox=(%d,%d)-(%d,%d) size=%dx%d via %hs", count, min_x, min_y, max_x,
             max_y, s.w, s.h, s.method);
  Check(count >= 3, (tag + " raster text ink present").c_str(), detail);
  if (count >= 3) {
    Check(min_x >= 2 && max_x <= s.w - 3 && min_y >= 1 && max_y <= s.h - 2 &&
              std::abs((min_x + max_x) / 2 - s.w / 2) <= s.w / 4 &&
              std::abs((min_y + max_y) / 2 - s.h / 2) <= s.h / 4,
          (tag + " raster text centered inside the frame").c_str(), detail);
  }
}

struct ModeCase { const wchar_t* label; const char* name; int mode; };
const ModeCase kModes[] = {
    {L"かな", "hiragana", SKK_MODE_HIRAGANA}, {L"カナ", "katakana", SKK_MODE_KATAKANA},
    {L"半カナ", "jisx0201", SKK_MODE_JISX0201}, {L"SKK", "latin", SKK_MODE_LATIN},
    {L"全英", "wide-latin", SKK_MODE_WIDE_LATIN}, {L"Abbrev", "abbrev", SKK_MODE_ABBREV},
    {L"--", "closed", SKK_MODE_CLOSED}};

HWND PopupWindow() {
  HWND window = FindWindowW(L"DdskkModeIndicatorWindow", nullptr);
  return window != nullptr && GetWindowThreadProcessId(window, nullptr) == GetCurrentThreadId() ? window
                                                                                                 : nullptr;
}



Expect Preset(int theme, int dark, int mode) {
  return Expect{static_cast<COLORREF>(skk_mode_theme_preset(theme, dark, mode, SKK_COLOR_BACKGROUND)),
                static_cast<COLORREF>(skk_mode_theme_preset(theme, dark, mode, SKK_COLOR_BORDER)),
                static_cast<COLORREF>(skk_mode_theme_preset(theme, dark, mode, SKK_COLOR_TEXT))};
}

bool g_os_dark = false;
bool FakeOsDark() { return g_os_dark; }

void SetString(HKEY key, const wchar_t* name, const wchar_t* value) {
  RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value),
                 static_cast<DWORD>((std::wcslen(value) + 1) * sizeof(wchar_t)));
}
void SetDword(HKEY key, const wchar_t* name, DWORD value) {
  RegSetValueExW(key, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value));
}

// Verifies an already-visible (or freshly shown) popup: title/visibility/palette/raster.
void CheckPopup(ModeIndicator& indicator, const ModeCase& mode, const Expect& want, const std::string& tag,
                const std::wstring& outdir, bool show) {
  if (show) indicator.Show(mode.label, POINT{300, 300});
  HWND window = PopupWindow();
  Check(window != nullptr, (tag + " popup window exists on this thread").c_str());
  if (window == nullptr) return;
  RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
  Pump(40);
  UpdateWindow(window);
  wchar_t title[32]{};
  GetWindowTextW(window, title, 32);
  Check(std::wstring(title) == mode.label, (tag + " window title equals the painted label").c_str(), title);
  Check(IsWindowVisible(window) != FALSE, (tag + " popup visible").c_str());
  Check(GetForegroundWindow() != window, (tag + " popup did not take the foreground").c_str());
  const ModeIndicatorPalette palette = indicator.PaletteForLabel(mode.label);
  Check(palette.background == want.background, (tag + " palette background").c_str(), Pair(palette.background, want.background));
  Check(palette.border == want.border, (tag + " palette border").c_str(), Pair(palette.border, want.border));
  Check(palette.text == want.text, (tag + " palette text").c_str(), Pair(palette.text, want.text));
  Shot shot;
  const bool grabbed = Grab(window, want.background, &shot);
  Check(grabbed, (tag + " raster capture usable").c_str(),
        L"capture did not show the expected background (stale repaint or capture unsupported)");
  if (!grabbed) return;
  CheckRaster(shot, want, tag);
  std::string safe = tag;
  for (char& c : safe) if (c == ' ') c = '-';
  const std::wstring file = outdir + L"\\" + std::wstring(safe.begin(), safe.end()) + L".bmp";
  Check(SaveBmp(file, shot), (tag + " bitmap saved").c_str(), file);
}

// Same logic TextService::LoadModeTheme uses: arm the change notification, then read.
struct Watch {
  HKEY key = nullptr;
  HANDLE event = nullptr;
  ~Watch() { if (key) RegCloseKey(key); if (event) CloseHandle(event); }
  bool Arm(const std::wstring& path, ModeIndicatorThemeConfig* config) {
    if (key) { RegCloseKey(key); key = nullptr; }
    if (!event) event = CreateEventW(nullptr, FALSE, FALSE, nullptr); else ResetEvent(event);
    if (RegOpenKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, KEY_QUERY_VALUE | KEY_NOTIFY, &key) != ERROR_SUCCESS)
      return false;
    const bool armed = RegNotifyChangeKeyValue(key, FALSE, REG_NOTIFY_CHANGE_LAST_SET, event, TRUE) == ERROR_SUCCESS;
    ModeIndicatorLoadThemeConfig(key, config);
    return armed;
  }
  bool Signaled() const { return WaitForSingleObject(event, 2000) == WAIT_OBJECT_0; }
};

}  // namespace

int wmain(int argc, wchar_t** argv) {
  // Match the TSF host's pixel coordinate space; DPI virtualization otherwise
  // filters the right/bottom one-pixel frame in PrintWindow captures.
  using SetDpiContext = BOOL(WINAPI*)(HANDLE);
  const auto set_dpi = reinterpret_cast<SetDpiContext>(
      GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetProcessDpiAwarenessContext"));
  if (set_dpi != nullptr) set_dpi(reinterpret_cast<HANDLE>(-4));
  else SetProcessDPIAware();
  if (argc != 2) {
    std::printf("usage: popup_probe <output-dir>\n");
    return 2;
  }
  const std::wstring outdir = argv[1];
  g_module = GetModuleHandleW(nullptr);
  ModeIndicatorSetOsDarkReader(&FakeOsDark);
  CreateDirectoryW(outdir.c_str(), nullptr);

  const std::wstring path = L"Software\\NativeIME-Tests\\POPUP-" + std::to_wstring(GetCurrentProcessId()) +
                            L"-" + std::to_wstring(GetTickCount64());
  if (!KeyAllowed(path)) return 2;
  HKEY key = nullptr;
  if (RegCreateKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, &key, nullptr) !=
      ERROR_SUCCESS) {
    std::printf("FAIL cannot create private key\n");
    return 1;
  }
  // Legacy sentinel: must never reach a rendered pixel while a theme applies.
  SetDword(key, L"ModeColorKana", 0x00123456);
  SetDword(key, L"ModeColorKatakana", 0x00123456);

  // Literal anchors, independent of the generated table.
  Check(skk_mode_theme_preset(SKK_THEME_DDSKK, 0, SKK_MODE_HIRAGANA, SKK_COLOR_TEXT) == 0x002F3E8BUL &&
            skk_mode_theme_preset(SKK_THEME_CORVUS, 1, SKK_MODE_HIRAGANA, SKK_COLOR_BACKGROUND) == 0x002A204AUL &&
            skk_mode_theme_preset(SKK_THEME_CORVUS, 0, SKK_MODE_HIRAGANA, SKK_COLOR_BACKGROUND) == 0x000000C0UL,
        "literal palette anchors");

  {
    ModeIndicator indicator;  // owns and destroys its popup window
    indicator.SetDurationMs(60000);
    Watch watch;
    ModeIndicatorThemeConfig config;
    Check(watch.Arm(path, &config), "watch armed");
    g_os_dark = false;

    // 1. Defaults: DDSKK, auto, OS light.
    indicator.SetThemeConfig(config);
    for (const ModeCase& mode : kModes)
      CheckPopup(indicator, mode, Preset(SKK_THEME_DDSKK, 0, mode.mode), std::string("ddskk-light-") + mode.name,
                 outdir, true);

    // 2. Theme switch ddskk -> corvus while the popup is VISIBLE: repaint with no new Show().
    SetString(key, L"ModeTheme", L"corvus");
    Check(watch.Signaled(), "registry change notification fired for ModeTheme");
    Check(watch.Arm(path, &config), "watch re-armed");
    indicator.Show(kModes[0].label, POINT{300, 300});
    CheckPopup(indicator, kModes[0], Preset(SKK_THEME_DDSKK, 0, SKK_MODE_HIRAGANA), "before-apply-hiragana", outdir, false);
    indicator.SetThemeConfig(config);
    CheckPopup(indicator, kModes[0], Preset(SKK_THEME_CORVUS, 0, SKK_MODE_HIRAGANA), "live-theme-switch-hiragana", outdir,
               false);
    for (const ModeCase& mode : kModes)
      CheckPopup(indicator, mode, Preset(SKK_THEME_CORVUS, 0, mode.mode), std::string("corvus-light-") + mode.name,
                 outdir, true);

    // 3. Appearance switch light -> dark (stored setting), visible popup.
    // The loop above left the last mode visible; show hiragana first so the
    // live repaint is checked against the label actually on screen.
    indicator.Show(kModes[0].label, POINT{300, 300});
    SetString(key, L"ModeAppearance", L"dark");
    Check(watch.Signaled(), "registry change notification fired for ModeAppearance");
    Check(watch.Arm(path, &config), "watch re-armed");
    indicator.SetThemeConfig(config);
    CheckPopup(indicator, kModes[0], Preset(SKK_THEME_CORVUS, 1, SKK_MODE_HIRAGANA), "live-appearance-dark-hiragana",
               outdir, false);
    for (const ModeCase& mode : kModes)
      CheckPopup(indicator, mode, Preset(SKK_THEME_CORVUS, 1, mode.mode), std::string("corvus-dark-") + mode.name,
                 outdir, true);

    // 4. Override: dark hiragana text + border; neighbours stay at the preset.
    SetDword(key, L"ModeColor.corvus.dark.hiragana.text", 0x000A0B0C);
    SetDword(key, L"ModeColor.corvus.dark.hiragana.border", 0x00445566);
    SetDword(key, L"ModeColor.corvus.dark.katakana.background", 0x01FFFFFF);  // invalid: must fall back
    Check(watch.Signaled(), "registry change notification fired for an override");
    Check(watch.Arm(path, &config), "watch re-armed");
    indicator.SetThemeConfig(config);
    Expect hira = Preset(SKK_THEME_CORVUS, 1, SKK_MODE_HIRAGANA);
    hira.text = 0x000A0B0C;
    hira.border = 0x00445566;
    CheckPopup(indicator, kModes[0], hira, "override-hiragana", outdir, true);
    CheckPopup(indicator, kModes[1], Preset(SKK_THEME_CORVUS, 1, SKK_MODE_KATAKANA), "invalid-override-katakana", outdir,
               true);
    CheckPopup(indicator, kModes[3], Preset(SKK_THEME_CORVUS, 1, SKK_MODE_LATIN), "override-isolated-latin", outdir, true);

    // 5. Auto appearance follows the OS: broadcast flips the visible popup live.
    SetString(key, L"ModeAppearance", L"auto");
    Check(watch.Arm(path, &config), "watch re-armed");
    g_os_dark = false;
    indicator.SetThemeConfig(config);
    indicator.Show(kModes[1].label, POINT{300, 300});
    CheckPopup(indicator, kModes[1], Preset(SKK_THEME_CORVUS, 0, SKK_MODE_KATAKANA), "auto-os-light-katakana", outdir,
               false);
    g_os_dark = true;
    HWND window = PopupWindow();
    Check(window != nullptr, "popup window for the OS broadcast");
    if (window != nullptr) SendMessageW(window, WM_SETTINGCHANGE, 0, reinterpret_cast<LPARAM>(L"ImmersiveColorSet"));
    CheckPopup(indicator, kModes[1], Preset(SKK_THEME_CORVUS, 1, SKK_MODE_KATAKANA), "auto-os-dark-katakana", outdir,
               false);
    indicator.Hide();
    Pump(20);
  }
  Check(PopupWindow() == nullptr, "popup window destroyed with its owner");
  RegCloseKey(key);
  RegDeleteTreeW(HKEY_CURRENT_USER, path.c_str());

  std::printf("mode-theme-popup %s: checks=%d failures=%d\n", g_failures == 0 ? "PASS" : "FAIL", g_checks,
              g_failures);
  return g_failures == 0 ? 0 : 1;
}
