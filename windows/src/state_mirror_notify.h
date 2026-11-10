// GPL-3.0-or-later
#pragma once
#include <windows.h>
#include <atomic>
#include <cwchar>
#include <string>
#include <utility>

// A best-effort wakeup, independent of the mirror's byte layout and ownership.
// Identity is captured with its mapping, never shared across private contexts.
class NativeStateMirrorNotifier {
 public:
  explicit NativeStateMirrorNotifier(std::wstring identity)
      : identity_(std::move(identity)), message_(RegisterWindowMessageW(L"NativeIME.Sumi.StateChanged.v1")) {}

  void Notify() noexcept {
    // Concurrent host publishers may skip a redundant wakeup; they never wait
    // for a cache lock. Sumi's existing timer remains the fallback in all cases.
    if (!message_ || busy_.test_and_set(std::memory_order_acquire)) return;
    struct Unlock {
      std::atomic_flag& flag;
      ~Unlock() { flag.clear(std::memory_order_release); }
    } unlock{busy_};
    const auto now = GetTickCount64();
    if (window_ && !Matches(window_)) window_ = nullptr;
    if (!window_) {
      if (now < retry_at_) return;
      retry_at_ = now + 250;
      // Enumerate by class only: title-based FindWindowEx can synchronously
      // request text from a same-process window. Bound discovery work as well
      // as retry frequency, regardless of unrelated message-only endpoints.
      HWND candidate = search_after_;
      for (unsigned n = 0; n != 16; ++n) {
        candidate = FindWindowExW(HWND_MESSAGE, candidate, kClass, nullptr);
        search_after_ = candidate;
        if (!candidate) break;
        if (Matches(candidate)) { window_ = candidate; search_after_ = nullptr; break; }
      }
      // Retaining the cursor prevents repeated bounded scans from starving
      // an endpoint beyond the first page. A destroyed cursor resets at EOF.
    }
    if (window_ && !PostMessageW(window_, message_, 0, 0)) {
      window_ = nullptr;
      retry_at_ = now + 250;
    }
  }

 private:
  bool Matches(HWND window) const noexcept {
    DWORD process = 0;
    if (!GetWindowThreadProcessId(window, &process) || !process ||
        process == GetCurrentProcessId()) return false;
    wchar_t name[64]{};
    if (!GetClassNameW(window, name, _countof(name)) || std::wcscmp(name, kClass)) return false;
    // Registry identities have at most 1023 characters. Read one character
    // beyond that limit so a longer foreign caption cannot match a prefix.
    wchar_t title[1025]{};
    // For a different process GetWindowText uses the OS-cached caption and
    // does not send WM_GETTEXT. Same-process settings safely use polling.
    const int count = GetWindowTextW(window, title, _countof(title));
    return count > 0 && static_cast<size_t>(count) == identity_.size() && identity_ == title;
  }
  static constexpr wchar_t kClass[] = L"NeLispSumiSettingsV1";
  const std::wstring identity_;
  const UINT message_;
  std::atomic_flag busy_ = ATOMIC_FLAG_INIT;
  HWND window_ = nullptr;
  HWND search_after_ = nullptr;
  ULONGLONG retry_at_ = 0;
};
