// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// InprocBackend: EngineBackend over a native method DLL (method_abi.h).
//
// A DLL that cannot be loaded or does not export a usable API leaves the
// backend permanently disconnected (Connect() false, ConnectionError() says
// why); the core then treats the engine as unavailable instead of crashing.
#include "engine_backend.h"
#include "method_abi.h"

#include <memory>
#include <mutex>

namespace ddskk {

class InprocBackend final : public EngineBackend {
 public:
  // `module_path` must be absolute. Loading happens here, once.
  explicit InprocBackend(const std::wstring& module_path);
  ~InprocBackend() override;
  InprocBackend(const InprocBackend&) = delete;
  InprocBackend& operator=(const InprocBackend&) = delete;

  const char* BackendName() const override { return "inproc"; }
  bool Connect(DWORD = 25) override { return session_ != nullptr; }
  bool IsConnected() const override { return session_ != nullptr; }
  DWORD ConnectionError() const override { return load_error_; }
  DWORD ConversionDiagnostic() const override { return 0; }
  void Disconnect() override {}
  void CancelPendingIo() override {}
  void MarkNeedsResync() override {}  // no pipe to resynchronise
  const std::string& CoreSession() const override { return empty_; }
  bool CoreNeedsResync() const override { return false; }
  HRESULT ExportCorePipe(HANDLE*) const override { return E_NOTIMPL; }
  HRESULT RestoreCoreSession(const char*, bool, HANDLE) override { return E_NOTIMPL; }
  void SetConnectionFailureHandler(std::function<void()>) override {}

  std::optional<EngineState> Reset(DWORD = 25) override;
  std::optional<EngineState> SendKey(char32_t codepoint, DWORD = 25) override;
  bool PrepareKeys(const std::u32string&, DWORD = 1500) override { return IsConnected(); }
  std::optional<EngineState> ConvertKeys(const std::u32string& keys, DWORD = 1500,
                                         const std::wstring& = {}) override;
  std::optional<EngineState> SendKeys(const std::u32string& keys, DWORD = 1500) override;
  std::optional<EngineState> SendControl(EngineControl control, DWORD = 25) override;
  std::optional<EngineState> SelectCandidate(UINT index, int, size_t, bool commit = false,
      DWORD = 1500, const std::function<bool()>& = {}) override;
  std::optional<std::vector<std::wstring>> PreviewCandidates(const std::wstring&, DWORD = 8) override {
    return std::nullopt;
  }
  std::optional<std::vector<std::string>> ListEngines(DWORD = 1000) override { return std::nullopt; }
  std::optional<std::string> CurrentEngine(DWORD = 1000) override { return std::nullopt; }
  // The method is fixed by the module; engine selection never reaches a DLL.
  bool SelectEngine(const std::string&, DWORD = 1000) override { return IsConnected(); }
  bool ReloadEngine(DWORD = 1000) override { return false; }
  bool Ping(DWORD) override { return IsConnected(); }
  std::optional<std::vector<RomajiRule>> RomajiRules(DWORD = 8) override;
  std::optional<uint64_t> LearnLocal(const std::string&, const std::string&, const std::string&,
                                     DWORD = 1500, const std::string& = {}) override {
    return std::nullopt;
  }
  std::optional<EngineState> RegisterLocal(const std::u32string&, DWORD = 5000) override {
    return std::nullopt;
  }
  std::optional<EngineState> RegistrationLearning(DWORD = 1500) override { return std::nullopt; }
  std::optional<EngineState> SyncKeys(const std::u32string& keys, DWORD timeout = 1500) override {
    return ConvertKeys(keys, timeout);
  }
  BackgroundReply PollBackground(DWORD = 1500) override { return {}; }
  BackgroundReply PublishProposal(uint64_t, DWORD = 1500) override { return {}; }
  bool DiscardProposal(uint64_t, DWORD = 1500) override { return false; }
  const std::string& last_response() const override { return last_response_; }

 private:
  template <typename Call>
  std::optional<std::string> Invoke(Call&& call);
  static std::optional<EngineState> State(const std::optional<std::string>& line);

  HMODULE module_ = nullptr;
  const NativeImeMethodApi* api_ = nullptr;
  void* session_ = nullptr;
  DWORD load_error_ = ERROR_MOD_NOT_FOUND;
  std::mutex mutex_;
  std::string last_response_;
  const std::string empty_;
};

// Backend chosen by the settings key (NATIVEIME_REGISTRY_KEY aware):
// InputMethodBackend=native with InputMethodModule=<absolute dll> selects an
// InprocBackend; anything else, or an unset value, is the pipe backend.
std::unique_ptr<EngineBackend> CreateEngineBackend();

}  // namespace ddskk
