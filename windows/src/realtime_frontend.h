// Copyright (C) 2026 nelisp-skk-ime contributors
// GPL-3.0-or-later

#pragma once

#include "engine_protocol.h"

#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace ddskk {

// Native, allocation-bounded romaji/preedit path.  It deliberately performs
// no dictionary work: conversion providers receive raw_keys() only at the
// conversion barrier, while ordinary typing never waits for NeLisp.
// Registration candidates belong to the provider's editor, even though
// their wire state carries a candidate list for its UI.
inline bool IsDocumentCandidate(const EngineState& state) {
  return state.mode != L"registration" &&
      (state.mode == L"candidate" || !state.candidates.empty());
}

// C-g remains QUIT when replay moves from registration back to its
// provider-owned outer reading. Escape is the same semantic control.
inline bool IsQuitKey(uint32_t virtual_key, bool control) {
  return virtual_key == 0x1b || (virtual_key == 'G' && control);
}

class RealtimeFrontend {
 public:
  // Standard providers (for example Lattice) compose every kana sequence.
  // DDSKK leaves this disabled and starts a conversion reading with an
  // uppercase roman key instead.
  void SetContinuousPreedit(bool enabled) { continuous_preedit_ = enabled; }
  void SetRules(const std::vector<RomajiRule>& rules);
  bool TrySetRulesForReading(const std::vector<RomajiRule>& rules);
  void AdoptMode(const EngineState& state) {
    if (state.composition_start >= 0) return;
    katakana_ = state.mode == L"katakana";
    latin_ = state.mode == L"latin";
    wide_latin_ = state.mode == L"wide-latin";
  }
  std::optional<EngineState> Feed(char32_t key);
  std::optional<EngineState> Backspace();
  // DDSKK clears a pending okuri prefix without removing its marker.
  std::optional<EngineState> BackspaceOkuri() { return FeedAscii(127, true); }
  std::optional<EngineState> Commit();
  std::optional<EngineState> Quit();
  // Re-render the original reading after a provider candidate replaces it.
  EngineState RestorePreedit() const;
  // Reading-only transliteration (DDSKK F6/F7 on a ▽ reading). Unlike
  // ToHiragana/ToKatakana it never changes the input mode, which only the
  // provider-confirmed paths in TextService may do.
  std::optional<EngineState> Transliterate(bool katakana);
  std::optional<EngineState> ToKatakana();
  // DDSKK q in ▽ mode toggles the region and immediately confirms it.
  std::optional<EngineState> CommitKatakana();
  // Only completed hiragana readings have a locally determined DDSKK q result.
  bool CanCommitKatakanaReading() const;
  EngineState ToHiragana();

  void Reset();
  void SetInputMode(const std::wstring& mode) {
    Reset();
    katakana_ = mode == L"katakana";
    latin_ = mode == L"latin";
    wide_latin_ = mode == L"wide-latin";
  }
  // A locally consumed mode key (l, L, q) leaves the target mode here so the
  // caller can forward the same change to the provider in key order. The
  // frontend applies it optimistically for latency but is not the authority.
  std::optional<std::wstring> TakeModeRequest() {
    auto request = std::move(mode_request_);
    mode_request_.reset();
    return request;
  }
  bool composing() const { return preedit_ || !pending_.empty(); }
  bool preedit() const { return preedit_; }
  std::wstring okuri_key() const {
    const auto marker = text_.find(L'*');
    return okuri_started_ && marker != text_.npos ? text_.substr(0, marker) + wchar_t(okuri_letter_) : L"";
  }
  std::wstring okuri_text() const {
    const auto marker = text_.find(L'*');
    return okuri_started_ && marker != text_.npos ? text_.substr(marker + 1) : L"";
  }
  EngineState CancelOkuri();
  bool okuri_started() const { return okuri_started_; }
  bool katakana() const { return katakana_; }
  bool latin() const { return latin_; }
  bool wide_latin() const { return wide_latin_; }
  const std::u32string& raw_keys() const { return raw_keys_; }
  // Completed okuri-nasi reading suitable for a non-authoritative native
  // dictionary preview. Empty means the provider must be the first surface.
  std::wstring preview_reading() const {
    return preedit_ && pending_.empty() && !okuri_started_ ? text_ : L"";
  }

 private:
  std::optional<EngineState> FeedAscii(char key, bool record, unsigned steps = 0);
  EngineState Snapshot(bool terminal = false) const;
  void RebuildPreedit();
  static std::wstring Katakana(const std::wstring& text);

  void NoteModeRequest(const wchar_t* mode) { mode_request_ = mode; }

  std::optional<std::wstring> mode_request_;
  bool preedit_ = false;
  bool katakana_ = false;
  bool latin_ = false;
  bool wide_latin_ = false;
  bool okuri_started_ = false;
  char okuri_letter_ = 0;
  bool continuous_preedit_ = false;
  std::wstring text_;
  std::string pending_;
  std::u32string raw_keys_;
  std::unordered_map<std::string, RomajiRule> rules_;
  std::unordered_set<std::string> prefixes_;
  std::vector<RomajiRule> installed_rules_;
};

}  // namespace ddskk
