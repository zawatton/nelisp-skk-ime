// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The seam between the TSF core and whatever produces EngineState for it.
//
// Two backends exist:
//   PipeBackend   (= EngineClient)   the runtime path: engine host + named pipe
//   InprocBackend (inproc_backend.h) a native method DLL loaded in-process
// TextService holds only an EngineBackend, so the editing logic is identical
// for both.  Every result is an EngineState parsed from the shared STATE line
// encoding (engine_protocol.h).
//
// Default arguments live here and in EngineClient and must stay identical:
// default arguments are bound statically, not through the vtable.
#include "background_dispatcher.h"
#include "engine_protocol.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>
#include <windows.h>

namespace ddskk {

class EngineBackend {
 public:
  virtual ~EngineBackend() = default;

  // "pipe" or "inproc"; used for diagnostics and to skip pipe-only helpers.
  virtual const char* BackendName() const = 0;

  virtual bool Connect(DWORD timeout_ms = 25) = 0;
  virtual bool IsConnected() const = 0;
  virtual DWORD ConnectionError() const = 0;
  virtual DWORD ConversionDiagnostic() const = 0;
  virtual void Disconnect() = 0;
  virtual void CancelPendingIo() = 0;
  virtual void MarkNeedsResync() = 0;
  virtual const std::string& CoreSession() const = 0;
  virtual bool CoreNeedsResync() const = 0;
  virtual HRESULT ExportCorePipe(HANDLE* duplicate) const = 0;
  virtual HRESULT RestoreCoreSession(const char* session, bool resync, HANDLE borrowed_pipe) = 0;
  virtual void SetConnectionFailureHandler(std::function<void()> handler) = 0;

  virtual std::optional<EngineState> Reset(DWORD timeout_ms = 25) = 0;
  virtual std::optional<EngineState> SendKey(char32_t codepoint, DWORD timeout_ms = 25) = 0;
  virtual bool PrepareKeys(const std::u32string& keys, DWORD timeout_ms = 1500) = 0;
  virtual std::optional<EngineState> ConvertKeys(const std::u32string& keys,
                                                 DWORD timeout_ms = 1500,
                                                 const std::wstring& dictionary_reading = {}) = 0;
  virtual std::optional<EngineState> SendKeys(const std::u32string& keys,
                                              DWORD timeout_ms = 1500) = 0;
  virtual std::optional<EngineState> SendControl(EngineControl control,
                                                 DWORD timeout_ms = 25) = 0;
  virtual std::optional<EngineState> SelectCandidate(UINT index, int current, size_t count,
      bool commit = false, DWORD timeout_ms = 1500,
      const std::function<bool()>& cancelled = {}) = 0;
  virtual std::optional<std::vector<std::wstring>> PreviewCandidates(
      const std::wstring& reading, DWORD timeout_ms = 8) = 0;
  virtual std::optional<std::vector<std::string>> ListEngines(DWORD timeout_ms = 1000) = 0;
  virtual std::optional<std::string> CurrentEngine(DWORD timeout_ms = 1000) = 0;
  virtual bool SelectEngine(const std::string& engine_id, DWORD timeout_ms = 1000) = 0;
  virtual bool ReloadEngine(DWORD timeout_ms = 1000) = 0;
  virtual bool Ping(DWORD timeout_ms) = 0;
  virtual std::optional<std::vector<RomajiRule>> RomajiRules(DWORD timeout_ms = 8) = 0;
  virtual std::optional<uint64_t> LearnLocal(const std::string& id, const std::string& key,
      const std::string& candidate, DWORD timeout_ms = 1500, const std::string& okuri = {}) = 0;
  virtual std::optional<EngineState> RegisterLocal(const std::u32string& keys,
                                                   DWORD timeout_ms = 5000) = 0;
  virtual std::optional<EngineState> RegistrationLearning(DWORD timeout_ms = 1500) = 0;
  virtual std::optional<EngineState> SyncKeys(const std::u32string& keys,
                                              DWORD timeout_ms = 1500) = 0;
  virtual BackgroundReply PollBackground(DWORD timeout_ms = 1500) = 0;
  virtual BackgroundReply PublishProposal(uint64_t token, DWORD timeout_ms = 1500) = 0;
  virtual bool DiscardProposal(uint64_t token, DWORD timeout_ms = 1500) = 0;
  virtual const std::string& last_response() const = 0;
};

}  // namespace ddskk
