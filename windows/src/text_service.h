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

#include "core_abi.h"
#include "engine_client.h"
#include "inproc_backend.h"
#include "background_engine_backend.h"
#include "background_input.h"
#include "realtime_frontend.h"
#include "auto_pair.h"
#include "candidate_ui.h"
#include "display_attribute.h"
#include "guids.h"
#include "langbar_button.h"
#include "mode_indicator.h"
#include "registry_watcher.h"
#include "inline_preedit.h"
#include "local_conversion.h"

#include <atomic>
#include <array>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <msctf.h>
#include <ctffunc.h>
#include <windows.h>

class TextService final : public ITfTextInputProcessor, public ITfKeyEventSink,
                          public ITfDisplayAttributeProvider,
                          public ITfFunctionProvider,
                          public ITfFnConfigure,
                          public ITfCompositionSink,
                          public ITfCompartmentEventSink,
                          public CandidateUIHandler,
                          public LangBarButtonHandler {
 public:
  TextService();
  void SetShimCallbacks(const NativeImeCallbacks& callbacks) { shim_ = callbacks; }
  bool CoreQuiescent() const;
  HRESULT ExportCoreState(NativeImeSnapshot* state);
  HRESULT ImportCoreState(const NativeImeSnapshot* state);

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) override;
  ULONG STDMETHODCALLTYPE AddRef() override;
  ULONG STDMETHODCALLTYPE Release() override;

  HRESULT STDMETHODCALLTYPE Activate(ITfThreadMgr* thread_manager,
                                     TfClientId client_id) override;
  HRESULT STDMETHODCALLTYPE Deactivate() override;

  HRESULT STDMETHODCALLTYPE OnSetFocus(BOOL foreground) override;
  HRESULT STDMETHODCALLTYPE OnTestKeyDown(ITfContext* context, WPARAM wparam,
                                          LPARAM lparam, BOOL* eaten) override;
  HRESULT STDMETHODCALLTYPE OnKeyDown(ITfContext* context, WPARAM wparam,
                                      LPARAM lparam, BOOL* eaten) override;
  HRESULT STDMETHODCALLTYPE OnTestKeyUp(ITfContext* context, WPARAM wparam,
                                        LPARAM lparam, BOOL* eaten) override;
  HRESULT STDMETHODCALLTYPE OnKeyUp(ITfContext* context, WPARAM wparam,
                                    LPARAM lparam, BOOL* eaten) override;
  HRESULT STDMETHODCALLTYPE OnPreservedKey(ITfContext* context, REFGUID guid,
                                           BOOL* eaten) override;
  HRESULT STDMETHODCALLTYPE EnumDisplayAttributeInfo(
      IEnumTfDisplayAttributeInfo** enumerator) override;
  HRESULT STDMETHODCALLTYPE GetDisplayAttributeInfo(
      REFGUID guid, ITfDisplayAttributeInfo** info) override;
  HRESULT STDMETHODCALLTYPE GetType(GUID* guid) override;
  HRESULT STDMETHODCALLTYPE GetDescription(BSTR* description) override;
  HRESULT STDMETHODCALLTYPE GetFunction(REFGUID guid, REFIID iid,
                                         IUnknown** function) override;
  HRESULT STDMETHODCALLTYPE GetDisplayName(BSTR* name) override;
  HRESULT STDMETHODCALLTYPE Show(HWND parent, LANGID language,
                                 REFGUID profile) override;
  HRESULT STDMETHODCALLTYPE OnCompositionTerminated(
      TfEditCookie ecWrite, ITfComposition* composition) override;
  HRESULT STDMETHODCALLTYPE OnChange(REFGUID guid) override;

  HRESULT ApplyEngineState(TfEditCookie edit_cookie, ITfContext* context,
                           const ddskk::EngineState& state,
                           ddskk::AutoPairCaretUpdate* pair_caret = nullptr,
                           ITfRange* insertion_start = nullptr,
                           ITfRange** committed_end = nullptr,
                           bool force_result_composition = false);
  void UpdateCandidateUI(ITfContext* context,
                         const ddskk::EngineState& state);
  HRESULT RequestEdit(ITfContext* context, ITfEditSession* edit, HRESULT* result,
                      const wchar_t* path = L"engine", uint64_t sequence = 0);
  void StateSessionCreated() { ++pending_state_edits_; }
  void StateSessionExecuted() {
    --pending_state_edits_; ScheduleConfirmationReplay();
    if (!pending_state_edits_ && !provider_pending_.load()) StartQueuedCandidateAction();
  }
  void ScheduleConfirmationReplay();
  void ResumeConfirmedKeys();
  void ConfirmationFinished(ITfContext* context, uint64_t generation, HRESULT result, ITfRange* end);
  void RememberConfirmation(const ddskk::EngineState& state) { confirmation_state_ = state; confirmation_pending_ = true; }
  void RetryConfirmation();
  bool ReplayingConfirmation() const { return replaying_confirmation_ || (confirmation_replay_ && !confirmation_pending_); }
  ITfRange* TakeConfirmationAnchor() { auto* range = confirmation_anchor_; confirmation_anchor_ = nullptr; return range; }
  uint64_t EditGeneration() const { return edit_generation_; }
  bool StateEditAllowed(ITfContext* context, uint64_t generation) const;
  void FinishStateEdit(ITfContext* context, const ddskk::EngineState& state, HRESULT result);
  void TracePhase(const wchar_t* phase, uint64_t sequence, const wchar_t* path,
                  HRESULT result = S_OK, DWORD flags = 0);
  uint64_t KeySequence() const { return edit_trace_sequence_ ? edit_trace_sequence_ : key_sequence_; }
  uint64_t SetEditTraceSequence(uint64_t sequence) {
    const auto saved = edit_trace_sequence_; edit_trace_sequence_ = sequence; return saved;
  }
  void FlushDebugLog();
  void RefreshMetadataSettings();
  void FlushMetadataLog();
  HRESULT SelectCandidate(UINT index) override;
  HRESULT FinalizeCandidate() override;
  HRESULT AbortCandidate() override;
  void SelectInputEngine(bool ddskk) override;
  void SelectEngineId(const std::string& id) override;
  void ReloadEngine() override;
  void ToggleInputMode() override;
  void ShowSettings() override;
  void SelectInputMode(const std::wstring& label) override;
  std::wstring CurrentModeLabel() const override;
  ModeIndicatorPalette CurrentModePalette() const override;

 private:
  friend struct DisplayAttributeRegression;
  friend struct CandidateActionRegression;
  ~TextService();
  void UnadviseKeySink();
  HRESULT AdviseOpenCloseCompartment();
  void UnadviseOpenCloseCompartment();
  bool ReadKeyboardOpen(bool fallback) const;
  void ApplyKeyboardOpenChange();
  static std::optional<char32_t> TranslateKey(WPARAM wparam, LPARAM lparam,
                                     const BYTE* event_state = nullptr, HKL event_layout = nullptr);
  // Whether this VK would be part of OnTestKeyDown's claimed set, given
  // `composing' (= composition_ != nullptr || engine_pending_, computed
  // identically at every call site). Assumes ddskk_engine_ && kana_mode_
  // are already established by the caller (matches where OnTestKeyDown's
  // own claim logic runs); does not re-check either. Shared by
  // OnTestKeyDown and OnKeyDown's direct-call fallback -- see both for
  // why the two must ask the identical question.
  bool WouldClaimKey(WPARAM wparam, bool composing, const BYTE* event_state) const;
  HRESULT RequestStateEdit(const ddskk::EngineState& state);
  HRESULT ApplyDisplayAttribute(TfEditCookie edit_cookie, ITfContext* context,
                                ITfRange* range, REFGUID guid);
  HRESULT AddLangBarButton();
  void RemoveLangBarButton();
  void LoadSettings();
  struct ProviderSettings {
    std::string engine;
    std::wstring host, executable, repository, pipe;
    bool operator==(const ProviderSettings&) const = default;
  };
  ProviderSettings ReadProviderSettings(const std::string& engine);
  void QueueProviderSettings(const std::string& engine);
  void StartProviderSettingsWorker();
  bool ApplyProviderSettings(DWORD timeout_ms = 5000); // provider mutex, worker only
  bool ProviderWorkCurrent(uint64_t sequence);          // provider mutex, worker only
  bool WaitForProviderSettings(ULONGLONG deadline); // same mutex, worker only
  bool TryLocalConversionFallback();
  void RetainProviderConversion();
  bool ProviderConversionSettingsPending(bool settings_ready, bool provider_unavailable);
  void LoadApplicationSettings();
  void QueuePublishedState(const ddskk::EngineState* state);
  void FlushPublishedState();
  void HandleInlineEvent();
  void ApplyRequestedInlineMode();
  InlinePreedit::ModeRequest requested_inline_mode_{};
  void ClearInlineEpisode();
  InlinePreedit inline_channel_;
  bool inline_enabled_ = false;
  bool preedit_episode_ = false;
  uint64_t inline_epoch_ = 0;
  ddskk::EngineState inline_state_;
  void RemovePublishedState();
  struct PublishedState {
    std::wstring mode;
    DWORD open = 0, composing = 0, sequence = 0;
  };
  std::wstring application_open_mode_ = L"restore";
  bool publish_state_ = false;
  bool publication_active_ = false;
  bool publication_registered_ = false;
  bool publication_queued_ = false;
  DWORD published_composing_ = 0;
  std::deque<PublishedState> publications_;
  PublishedState last_publication_;
  void FollowSettings();
  void RefreshDebugSettings();
  void QueueMetadataRefresh();
  void MetadataTrace(const wchar_t* phase, uint64_t sequence, const wchar_t* path,
                     HRESULT result = S_OK, DWORD flags = 0);
  void MetadataControl(const wchar_t* phase, WPARAM key, bool control, bool shift,
                       bool event_valid, int claimed, const wchar_t* branch = L"key",
                       HRESULT result = S_OK);
  DWORD MetadataStateFlags() const;
  void SettleIdleProviderState();
  void ReleaseFailedConfirmation();
  bool CommitNativeKatakana(ITfContext* context, bool replay = false);
  mutable uint64_t quiescence_trace_ = UINT64_MAX;
  NativeImeCallbacks shim_{};
  RegistryWatcher settings_watcher_{false};
  void EnsureEngineHost();
  void CaptureCaretRect(TfEditCookie edit_cookie, ITfContext* context,
                        ITfRange* range);
  // `force` is only for an explicit user command that targets the mode that is
  // already current (e.g. Ctrl+J in hiragana): it bypasses the same-label
  // dedupe below and nothing else (the enable/per-app/anchor rules still apply).
  void MaybeShowModeIndicator(ITfContext* context,
                              const ddskk::EngineState* state, bool force = false);
  void FlushModeIndicator();
  bool indicator_update_queued_ = false;
  POINT mode_indicator_anchor_{};
  bool mode_indicator_anchor_valid_ = false;
  int application_mode_indicator_ = -1;  // absent: use global setting
  // Closes the candidate-selection UI element (if open) and clears the
  // per-candidate state tracked alongside it (candidate_context_/
  // candidate_count_/candidate_index_). Safe to call whether or not a
  // candidate UI is currently open. See its definition for the harness
  // evidence behind why every path that can abandon a composition must
  // call this, not just UpdateCandidateUI()'s normal empty-candidates case.
  void CloseCandidateUi();
  // Emergency fallback used only after the engine stopped answering
  // Ctrl+G.  Removes the document composition locally and makes the next
  // engine transaction start with RESET, so a wedged conversion cannot
  // leave the application trapped in IME-owned input.
  void ForceCancelComposition(ITfContext* context);
  // Finalize the old document's visible preedit as plain text (stripping
  // the ▽/▼ UI marker) before accepting input in a newly focused context.
  void SettleContextComposition(ITfContext* context);
  void TrackEndingComposition(ITfComposition* composition);
  void UntrackEndingComposition(ITfComposition* composition);
  bool AcknowledgeEndingComposition(ITfComposition* composition);
  // Drop local TSF composition state and mark this client's engine checkpoint
  // for reset when focus/context loss abandons unconfirmed input.
  void ResetAbandonedComposition();
  // Appends one line to %LOCALAPPDATA%\DDSKK\dll-debug.log when
  // DebugLog (or legacy DllDebug) is 1 in the selected settings key. No-op
  // otherwise, so this is safe to call unconditionally from hot paths.
  void DebugLog(const wchar_t* format, ...);
  struct ProviderResult;
  enum class RegistrationLearningStatus { pending, completed, failed };
  struct RegistrationLearningResult;
  void ApplyRegistrationLearning(const RegistrationLearningResult& result);
  static LRESULT CALLBACK ProviderWindowProc(HWND window, UINT message,
                                              WPARAM wparam, LPARAM lparam);
  bool CreateProviderWindow();
  void ResolveLocalFallback();
  ULONGLONG provider_deadline_ = 0;
  bool BeginProviderConversion(const std::u32string& keys, bool registration = false, size_t skip = 0,
                               std::wstring preview_reading = {});
  bool BeginProviderControl(ddskk::EngineControl control, bool apply_state = true,
                            int candidate_target = -1, bool candidate_action = false,
                            char32_t follow_key = 0, bool mode_request = false,
                            bool explicit_indicator = false);
  // Input-mode authority: see the block comment before ModeRequestOutstanding
  // in text_service.cpp.
  bool RequestInputMode(const std::wstring& mode);
  void ForwardInputModeToProvider(const std::wstring& mode);
  bool BeginProviderModeRequest(uint8_t target);
  bool ModeRequestOutstanding() const;
  void AdoptProviderMode(const ddskk::EngineState& state);
  std::optional<ddskk::EngineState> FeedFrontend(char32_t key);
  void NoteCompositionPhase(const std::wstring& phase);
  void ResetModeState(const std::wstring& mode);
  void SaveModeBeforeClose();
  bool HasPendingProviderWork() const;
  void RestoreModeAfterReopen();
  void RestoreSnapshotMode(bool kana, bool closed_kana, const std::wstring& mode,
                           const std::wstring& closed_mode);
  HRESULT QueueCandidateAction(int index, std::optional<ddskk::EngineControl> terminal = {});
  bool StartQueuedCandidateAction();
  bool candidate_action_pending_ = false;
  bool candidate_terminal_pending_ = false;
  int queued_candidate_index_ = -1;
  std::optional<ddskk::EngineControl> queued_candidate_terminal_;
  bool BeginProviderKey(char32_t key, bool may_convert = false);
  void PrepareProviderReading();
  bool BeginProviderKeys(const std::u32string& keys, bool sync = false);
  void CancelPendingProvider();
  void ReleaseEngineConversion();
  void ApplyProviderResult(ProviderResult* result);
  void ReplayDeferredProviderKeys();
  void ShowProviderBusy(ITfContext* context);
  void RenderLocalOkuri(ITfContext* context);
  HRESULT ApplyLocalState(ITfContext* context, const ddskk::EngineState& state,
                          bool confirmation = false);
  HRESULT CommitLocal(ITfContext* context, bool confirmation = true);
  void ObserveRegistrationLearning(const ddskk::EngineState& state,
      const std::optional<ddskk::EngineState>& learning = std::nullopt);
  void ObserveRegistrationLearning(const ddskk::EngineState& state,
      const std::optional<ddskk::EngineState>& learning, bool learning_pending);
  void CancelLocalRetry();
  void ScheduleLocalRetry();
  void RetryLocalConversion();
  void PublishLocalObserver(const ddskk::EngineState& state);
  std::optional<ddskk::EngineState> local_observer_retry_;
  ULONGLONG local_observer_deadline_ = 0;
  std::optional<ddskk::local::Conversion> local_conversion_retry_;
  ULONGLONG local_retry_deadline_ = 0;
  bool local_server_next_ = false, local_server_menu_ = false;
  ULONGLONG local_server_deadline_ = 0;
  mutable ddskk::local::Store local_store_;
  mutable ULONGLONG local_handoff_requested_ = 0;
  ddskk::local::Conversion local_conversion_;
  ddskk::local::Selection local_okuri_snapshot_;
  bool local_enabled_ = false;
  int application_local_conversion_ = -1;
  uint64_t local_rule_generation_ = 0;
  std::shared_ptr<const ddskk::local::Index> local_rule_snapshot_;
  uint64_t local_conversion_sequence_ = 0;

  struct DeferredProviderKey {
    WPARAM virtual_key = 0;
    char32_t codepoint = 0;
    bool has_codepoint = false;
    bool shift = false;
    bool ctrl_j = false;
    bool control = false;
    bool caps = false;
    bool latin_switch = false;
    // Non-zero: an input-mode request (1 hiragana, 2 katakana, 3 latin,
    // 4 wide-latin) queued in key order instead of a key.
    uint8_t mode_target = 0;
  };

  LONG ref_count_ = 1;
  ITfThreadMgr* thread_manager_ = nullptr;
  TfClientId client_id_ = TF_CLIENTID_NULL;
  std::unique_ptr<ddskk::EngineBackend> engine_ = ddskk::CreateEngineBackend();
  ddskk::RealtimeFrontend realtime_frontend_;
  ddskk::AutoPair auto_pair_;
  ddskk::AutoPairCaret auto_pair_caret_ = ddskk::AutoPairCaret::Selection;
  HWND provider_window_ = nullptr;
  std::mutex provider_engine_mutex_;
  std::atomic<std::shared_ptr<const ProviderSettings>> provider_settings_;
  std::atomic<std::shared_ptr<const ProviderSettings>> applied_provider_settings_;
  std::shared_ptr<const ProviderSettings> connecting_provider_settings_; // worker mutex
  std::atomic<bool> provider_settings_worker_{false};
  std::atomic<uint64_t> provider_sequence_{0};
  std::atomic<uint64_t> provider_close_epoch_{0};  // sequence at last explicit close; 0 = none
  std::atomic<uint64_t> preparation_sequence_{0};
  std::atomic<bool> provider_pending_{false};
  uint64_t provider_printable_sequence_ = 0;  // sequence of the current printable key/batch request; 0 = none
  std::atomic<unsigned> registration_learning_pending_{0};
  bool registration_learning_shutdown_ = false;
  // Retain a failed lookup's identity until cancellation or a new request,
  // so Ctrl+G restores its reading even after the worker has timed out.
  bool provider_conversion_active_ = false;
  bool provider_conversion_retry_ = false;
  bool provider_conversion_registration_ = false;
  size_t provider_conversion_skip_ = 0;
  void TraceOkuriCandidate(bool local);
  LONGLONG okuri_conversion_started_qpc_ = 0;
  uint64_t okuri_conversion_sequence_ = 0;
  ULONGLONG provider_conversion_started_ = 0;
  bool provider_cleanup_pending_ = false;
  bool okuri_test_failure_used_ = false;
  bool candidate_control_test_failure_used_ = false;
  std::optional<ddskk::EngineState> provider_candidate_state_;
  bool okuri_handoff_active_ = false;
  bool okuri_handoff_retry_ = false;
  bool okuri_handoff_failed_ = false;
  size_t okuri_mirrored_keys_ = 0;
  std::u32string okuri_handoff_keys_;
  std::deque<DeferredProviderKey> deferred_provider_keys_;
  bool confirmation_pending_ = false;
  bool confirmation_replay_ = false;
  bool confirmation_delivery_pending_ = false;
  bool replaying_confirmation_ = false;
  bool dispatching_registration_key_ = false;
  bool confirmation_resume_posted_ = false;
  uint64_t confirmation_dispatch_sequence_ = 0;
  ITfRange* confirmation_anchor_ = nullptr;
  std::optional<ddskk::EngineState> confirmation_state_;
  ITfComposition* composition_ = nullptr;
  // AddRef'd identities of compositions ended by this TIP. Some hosts delay
  // OnCompositionTerminated; a vector preserves every outstanding identity
  // when a fast typist completes another episode before the earlier callback.
  std::vector<ITfComposition*> ending_compositions_;
  // Stable document range parked when Corvus-style registration begins.
  // Some real TSF hosts terminate composition_ before the registration
  // result arrives; this range still lets the result replace the original
  // reading instead of inserting again at the caret.
  ITfRange* registration_range_ = nullptr;
  bool registration_commit_pending_ = false;
  // Set when a claimed key could not obtain an engine STATE.  The next
  // Ctrl+G must not wait on the same unresponsive pipe again; it takes the
  // local emergency-cancel path instead.
  bool engine_roundtrip_failed_ = false;
  ITfContext* active_context_ = nullptr;
  CandidateUI* candidate_ui_ = nullptr;
  DWORD candidate_ui_id_ = TF_INVALID_UIELEMENTID;
  ITfContext* candidate_context_ = nullptr;
  int candidate_index_ = -1;
  size_t candidate_count_ = 0;
  bool kana_mode_ = false;
  // True while DDSKK holds an active conversion (▽/▼) or an unfinished
  // romaji prefix.  Backspace / Enter / Escape belong to the IME only in
  // that state; otherwise they must reach the application.
  bool engine_pending_ = false;
  // True when a provider owns the converted composition. Lattice can have
  // one candidate and still report "preedit", so mode alone is insufficient.
  bool provider_composition_active_ = false;
  // True while the engine's modal CorvusSKK-style dictionary registration
  // editor owns input. The document composition remains parked on the
  // reading while its checkpointed engine session edits registration text.
  bool registration_mode_ = false;
  // True while the registration editor is the dedicated code editor
  // (EngineState::registration_purpose == L"code"). Reset with registration_mode_.
  bool registration_code_ = false;
  std::wstring registration_reading_, registration_okuri_;
  // TSF may release/update Ctrl between OnTestKeyDown and OnKeyDown.
  // Remember the modifier decision made for G so a claimed Ctrl+G cannot
  // turn into an ordinary "g" by the time the real key callback arrives.
  // Modifier snapshot captured in OnTestKeyDown.  Edge/Terminal can update
  // the thread keyboard state before the paired OnKeyDown arrives; keeping
  // it makes every Ctrl chord (not only Ctrl+G) reliably pass through.
  bool tested_control_down_ = false;
  // Preserve the event translation across TestKeyDown/KeyDown. Settings,
  // connection work and message dispatch may update thread keyboard state.
  WPARAM tested_virtual_key_ = 0;
  LPARAM tested_lparam_ = 0;
  BYTE tested_keyboard_state_[256]{};
  HKL tested_keyboard_layout_ = nullptr;
  bool tested_key_valid_ = false;
  // Queued printable keys already have an exact translation; do not
  // translate their VK again against a later keyboard layout/modifier state.
  std::optional<char32_t> replay_codepoint_;
  bool replaying_key_ = false;  // OnKeyDown is replaying a queued key
  bool replaying_latin_switch_ = false;

  // Mirrors TSF's standard keyboard-open compartment.  External clients
  // such as Emacs' `w32-set-ime-open-status' change this value; false is
  // CorvusSKK's direct/"--" state and must claim no keys.
  bool keyboard_open_ = true;
  bool mode_before_close_kana_ = true;
  std::wstring engine_mode_before_close_ = L"hiragana";
  // Last non-composition mode the core adopted or requested.
  std::wstring last_input_mode_ = L"hiragana";
  bool provider_reset_on_close_ = false;
  bool provider_mode_request_in_flight_ = false;
  bool in_deferred_replay_ = false;
  DWORD open_close_cookie_ = TF_INVALID_COOKIE;
  // True while an engine that composes owns the keyboard; false under
  // passthrough, where OnTestKeyDown/OnKeyDown bail out immediately.
  bool ddskk_engine_ = true;
  // The engine the settings chose.  Kept as its wire id rather than a
  // boolean because the engine process hosts more than DDSKK, and because
  // toggling the language bar off and back on must return to the engine the
  // user configured rather than to DDSKK.
  std::string engine_id_ = "ddskk";
  LangBarButton* settings_button_ = nullptr;
  // GUID_LBI_INPUTMODE: the item Windows 10/11's taskbar "A/あ" input
  // indicator renders. See AddLangBarButton()/RemoveLangBarButton().
  LangBarButton* input_mode_button_ = nullptr;
  ModeIndicator mode_indicator_;
  std::wstring last_mode_label_;
  // The most recent ddskk::EngineState::mode string MaybeShowModeIndicator
  // observed (or empty if none yet). Paired with kana_mode_ everywhere the
  // latter is written from a fresh state, so CurrentModeLabel() can derive
  // the same label MaybeShowModeIndicator would without needing its own
  // ITfContext/EngineState -- used by the input-mode langbar item's
  // GetIcon()/OnClick().
  std::wstring last_engine_mode_;
  RECT last_caret_rect_{};
  bool last_caret_valid_ = false;
  bool mode_indicator_enabled_ = true;
  // HKCU\Software\NativeIME\DebugLog == 1 (DllDebug remains compatible).
  bool debug_log_ = false;
  std::mutex debug_mutex_;
  std::string debug_lines_;
  struct MetadataLine { char text[384]{}; DWORD size = 0; };
  struct MetadataBuffer { std::array<MetadataLine, 512> lines; size_t count = 0; };
  std::atomic<ULONGLONG> metadata_until_{0};
  std::atomic<unsigned> metadata_dropped_{0};
  std::mutex metadata_mutex_;
  std::unique_ptr<MetadataBuffer> metadata_buffer_;
  bool metadata_refresh_posted_ = false;
  ULONGLONG metadata_heartbeat_ = 0;
  uint64_t key_sequence_ = 0;
  uint64_t edit_trace_sequence_ = 0;
  uint64_t edit_generation_ = 0;
  unsigned pending_state_edits_ = 0;

  // Opt-in background input profile (NELISP_IME_BACKGROUND_POLL=1, private
  // process only). Declared after engine_: the dispatcher worker uses it and is
  // always stopped and joined first (StopBackground) before HWND/engine death.
  class BackgroundSink;
  void StartBackgroundIfRequested();
  void StopBackground();
  void DrainBackground();
  void BackgroundBarrier(bool reset);
  HRESULT BackgroundKeyDown(WPARAM wparam, bool ctrl, bool shift, bool have_state,
                            const BYTE* state, const std::function<std::optional<char32_t>()>& codepoint,
                            BOOL* eaten);
  HRESULT BackgroundCandidateAction(std::optional<unsigned> select, ddskk::EngineControl control);
  void BackgroundReport(const char* what, const ddskk::BackgroundEvent& event);
  void BackgroundApplied(const ddskk::EngineState& state);
  std::unique_ptr<ddskk::EngineClientBackend> background_backend_;
  std::unique_ptr<BackgroundSink> background_sink_;
  std::shared_ptr<std::atomic<bool>> background_post_pending_;
  std::shared_ptr<ddskk::BackgroundInput> background_;
  unsigned background_reports_ = 0;
  // Separate client fetches the rule export off the key thread. The shared
  // holder lets a module-leased worker finish after this service is gone.
  using RuleExport = std::vector<ddskk::RomajiRule>;
  std::shared_ptr<std::atomic<std::shared_ptr<const RuleExport>>> fallback_rules_;
  std::shared_ptr<const RuleExport> fallback_rule_snapshot_;

};

extern HMODULE g_module;
extern LONG g_object_count;
extern LONG g_lock_count;
