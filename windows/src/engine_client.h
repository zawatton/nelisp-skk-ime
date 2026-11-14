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

#include "background_dispatcher.h"
#include "engine_backend.h"
#include "engine_protocol.h"

#include <atomic>
#include <functional>
#include <optional>
#include <mutex>
#include <string>
#include <string_view>
#include <windows.h>

namespace ddskk {

// PipeBackend: the runtime path. Behaviour is unchanged by the seam.
class EngineClient : public EngineBackend {
 public:
  EngineClient();
  ~EngineClient() override;
  EngineClient(const EngineClient&) = delete;
  EngineClient& operator=(const EngineClient&) = delete;
  const char* BackendName() const override { return "pipe"; }

  bool Connect(DWORD timeout_ms = 25) override;
  bool IsConnected() const override { return pipe_.load() != INVALID_HANDLE_VALUE; }
  DWORD ConnectionError() const override { return connection_error_.load(); }
  enum class MetadataReplyKind : uint32_t {
    none = 0, disconnected_none, state_frame, state_malformed, state_valid,
    err_request, err_session_not_prepared, err_session_lost, err_session_other,
    err_dictionary, err_other, other, err_convert, err_convert_keys, err_state,
    err_registration, err_local, err_session_keys
  };
  static MetadataReplyKind ClassifyMetadataReply(std::string_view reply, bool state_valid, bool connected);
  static const wchar_t* MetadataReplyLabel(MetadataReplyKind kind);
  DWORD ConversionDiagnostic() const override { return conversion_diagnostic_.load(); }
  static std::wstring Endpoint();
  // Worker only: pipe-scoped startup lease and existing host singleton.
  static bool TryStartHost(const std::wstring& host, const std::wstring& executable,
                           const std::wstring& repository, const std::wstring& pipe);
  void Disconnect() override;
  // Interrupt an overlapped read/write without closing the pipe. Safe to
  // call from the UI thread while a provider worker owns Transact().
  void CancelPendingIo() override;
  // Defer RESET until this client next performs a real transaction.  Used
  // on focus/composition abandonment so an old application's late callback
  // cannot reset the single shared engine while another app is typing.
  void MarkNeedsResync() override;
  const std::string& CoreSession() const override { return session_id_; }
  bool CoreNeedsResync() const override { return needs_resync_; }
  HRESULT ExportCorePipe(HANDLE* duplicate) const override;
  HRESULT RestoreCoreSession(const char* session, bool resync, HANDLE borrowed_pipe) override;
  void SetConnectionFailureHandler(std::function<void()> handler) override {
    connection_failure_ = std::move(handler);
  }
  std::optional<EngineState> Reset(DWORD timeout_ms = 25) override;
  std::optional<EngineState> SendKey(char32_t codepoint, DWORD timeout_ms = 25) override;
  bool PrepareKeys(const std::u32string& keys, DWORD timeout_ms = 1500) override;
  // Worker-only optional reading hint: preflight external I/O outside the
  // interpreter, then perform the same genuine conversion. Mismatched or
  // absent hints retain legacy lookup; one deadline covers the whole call.
  std::optional<EngineState> ConvertKeys(const std::u32string& keys,
                                         DWORD timeout_ms = 1500,
                                         const std::wstring& dictionary_reading = {}) override;
  std::optional<EngineState> SendKeys(const std::u32string& keys,
                                      DWORD timeout_ms = 1500) override;
  std::optional<EngineState> SendControl(EngineControl control,
                                         DWORD timeout_ms = 25) override;
  // Worker-only atomic index jump. Legacy stepping is used solely after an
  // explicit unsupported reply, with one total deadline rather than N waits.
  std::optional<EngineState> SelectCandidate(UINT index, int current, size_t count,
      bool commit = false, DWORD timeout_ms = 1500,
      const std::function<bool()>& cancelled = {}) override;
  // Host-local immutable dictionary preview. This never evaluates NeLisp or
  // mutates the provider session; authoritative conversion still follows.
  std::optional<std::vector<std::wstring>> PreviewCandidates(
      const std::wstring& reading, DWORD timeout_ms = 8) override;
  std::optional<std::vector<std::string>> ListEngines(DWORD timeout_ms = 1000) override;
  std::optional<std::string> CurrentEngine(DWORD timeout_ms = 1000) override;
  bool SelectEngine(const std::string& engine_id, DWORD timeout_ms = 1000) override;
  bool ReloadEngine(DWORD timeout_ms = 1000) override;
  // Sends a lightweight "GC\n" request and reports whether the host
  // answered within timeout_ms. Used by TextService::Activate's warm-up
  // thread to pay the engine's cold-load cost off the UI thread instead of
  // on the user's first keystroke.
  bool Ping(DWORD timeout_ms) override;
  std::optional<std::vector<RomajiRule>> RomajiRules(DWORD timeout_ms = 8) override;
  // Metadata/learning uses a separate client, never an editing session.
  std::optional<uint64_t> LearnLocal(const std::string& id, const std::string& key,
                  const std::string& candidate, DWORD timeout_ms = 1500, const std::string& okuri = {}) override;
  std::optional<EngineState> RegisterLocal(const std::u32string& keys, DWORD timeout_ms = 5000) override;
  // Completion metadata uses registration STATE fields: reading, word and
  // okuri (in pending_romaji). It never describes an editor/document state.
  std::optional<EngineState> RegistrationLearning(DWORD timeout_ms = 1500) override;
  std::optional<EngineState> SyncKeys(const std::u32string& keys,
                                     DWORD timeout_ms = 1500) override;
  // Opt-in background profile (NELISP_IME_BACKGROUND_POLL): scoped POLL
  // returns the normal STATE plus a proposal token and a pending flag; it
  // never publishes backend-visible state. PUBLISH/DISCARD settle one token.
  // Called only by the single background command worker.
  BackgroundReply PollBackground(DWORD timeout_ms = 1500) override;
  BackgroundReply PublishProposal(uint64_t token, DWORD timeout_ms = 1500) override;
  bool DiscardProposal(uint64_t token, DWORD timeout_ms = 1500) override;
  const std::string& last_response() const override { return last_response_; }

 private:
  bool OpenPersistentSession(DWORD timeout_ms);
  void SetConversionFamily(DWORD family);
  void RecordConversionReply(const std::optional<std::string>& reply);
  void RecordConversionPreflightFailure(DWORD stage, const std::optional<std::string>& reply);
  void RecordOpenNegotiation(DWORD reason);
  std::atomic<DWORD> open_negotiation_diagnostic_{0};
  std::atomic<DWORD> conversion_diagnostic_{0};
  bool conversion_diagnostic_active_ = false; // Existing transaction mutex owns writes.
  std::vector<std::string> recovery_requests_;
  bool sessions_v2_ = false;
  bool recovery_safe_ = true;
  std::u32string prepared_keys_;
  bool sessions_checked_ = false;
  std::string SessionRequest(const std::string& request) const;
  std::optional<std::string> Transact(const std::string& request,
                                      DWORD timeout_ms,
                                      const std::wstring& dictionary_reading = {});
  // One write followed by one read over the already-connected pipe_, using
  // overlapped I/O + WaitForSingleObject so timeout_ms actually bounds both
  // directions (plain blocking WriteFile/ReadFile ignore timeout_ms
  // entirely -- the caller-visible bug this fixes). On timeout or I/O
  // error this cancels the pending I/O, disconnects, and sets
  // needs_resync_ so the next Transact() resynchronizes the session before
  // sending anything else.
  std::optional<std::string> RawTransact(const std::string& request,
                                         DWORD timeout_ms);
  std::atomic<HANDLE> pipe_{INVALID_HANDLE_VALUE};
  std::atomic<DWORD> connection_error_{ERROR_FILE_NOT_FOUND};
  std::string session_id_;
  mutable std::recursive_mutex transaction_mutex_;
  // Set whenever a transaction is abandoned mid-flight, or when this
  // client abandons a document composition. RESET is sent for this client's
  // scoped engine checkpoint only when it next becomes active and transacts.
  // Focus/cancellation callbacks can mark the session while its cancelled
  // provider transaction is still unwinding on the worker.
  std::atomic<bool> needs_resync_{false};
  std::atomic<bool> abandon_context_{false};
  std::function<void()> connection_failure_;
  // Raw reply retained for diagnostics when a version/protocol mismatch
  // makes ParseStateResponse fail. Never used to drive behavior.
  std::string last_response_;
};

}  // namespace ddskk
