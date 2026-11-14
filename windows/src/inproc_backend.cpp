// SPDX-License-Identifier: GPL-3.0-or-later
#include "inproc_backend.h"

#include "engine_client.h"
#include "registry_settings.h"

#include <vector>

namespace ddskk {
namespace {
constexpr uint32_t kBufferBytes = 64 * 1024;

std::wstring ReadSetting(const wchar_t* name) {
  const std::wstring key = NativeImeRegistryKey();
  wchar_t value[1024]{};
  DWORD size = sizeof(value) - sizeof(wchar_t);
  const LSTATUS status = RegGetValueW(HKEY_CURRENT_USER, key.c_str(), name, RRF_RT_REG_SZ, nullptr,
                                      value, &size);
  return status == ERROR_SUCCESS ? std::wstring(value) : std::wstring();
}
}  // namespace

InprocBackend::InprocBackend(const std::wstring& module_path) {
  if (module_path.size() < 3 || module_path[1] != L':') {
    load_error_ = ERROR_INVALID_PARAMETER;  // only absolute paths are loaded
    return;
  }
  module_ = LoadLibraryExW(module_path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
  if (!module_) { load_error_ = GetLastError(); return; }
  const auto get = reinterpret_cast<NativeImeGetMethodApiFn>(
      GetProcAddress(module_, "NativeImeGetMethodApi"));
  if (!get) { load_error_ = ERROR_PROC_NOT_FOUND; return; }
  api_ = get(NATIVEIME_METHOD_ABI_VERSION);
  if (!api_ || api_->version != NATIVEIME_METHOD_ABI_VERSION ||
      api_->size < sizeof(NativeImeMethodApi) || !api_->open || !api_->close || !api_->key ||
      !api_->control || !api_->convert || !api_->select || !api_->reset || !api_->rules) {
    api_ = nullptr;
    load_error_ = ERROR_BAD_FORMAT;
    return;
  }
  void* session = nullptr;
  if (api_->open(&session) != 0 || !session) { api_ = nullptr; load_error_ = ERROR_GEN_FAILURE; return; }
  session_ = session;
  load_error_ = ERROR_SUCCESS;
}

InprocBackend::~InprocBackend() {
  if (session_ && api_) api_->close(session_);
  session_ = nullptr;
  if (module_) FreeLibrary(module_);
}

template <typename Call>
std::optional<std::string> InprocBackend::Invoke(Call&& call) {
  if (!session_) return std::nullopt;
  std::lock_guard lock(mutex_);
  std::vector<char> out(kBufferBytes);
  const int32_t length = call(out.data(), kBufferBytes);
  if (length < 0 || static_cast<uint32_t>(length) >= kBufferBytes) return std::nullopt;
  last_response_.assign(out.data(), static_cast<size_t>(length));
  return last_response_;
}

std::optional<EngineState> InprocBackend::State(const std::optional<std::string>& line) {
  return line ? ParseStateResponse(*line) : std::nullopt;
}

std::optional<EngineState> InprocBackend::Reset(DWORD) {
  return State(Invoke([&](char* out, uint32_t cap) { return api_->reset(session_, out, cap); }));
}

std::optional<EngineState> InprocBackend::SendKey(char32_t codepoint, DWORD) {
  return State(Invoke([&](char* out, uint32_t cap) {
    return api_->key(session_, static_cast<uint32_t>(codepoint), out, cap);
  }));
}

std::optional<EngineState> InprocBackend::ConvertKeys(const std::u32string& keys, DWORD,
                                                      const std::wstring&) {
  return State(Invoke([&](char* out, uint32_t cap) {
    return api_->convert(session_, reinterpret_cast<const uint32_t*>(keys.data()),
                         static_cast<uint32_t>(keys.size()), out, cap);
  }));
}

std::optional<EngineState> InprocBackend::SendKeys(const std::u32string& keys, DWORD timeout) {
  std::optional<EngineState> state;
  for (char32_t key : keys) {
    state = SendKey(key, timeout);
    if (!state) return std::nullopt;
  }
  return state;
}

std::optional<EngineState> InprocBackend::SendControl(EngineControl control, DWORD) {
  std::string name = EncodeControlRequest(control);  // "CONTROL NAME\n"
  constexpr size_t kPrefix = 8;
  if (name.size() <= kPrefix) return std::nullopt;
  name = name.substr(kPrefix, name.size() - kPrefix - 1);
  return State(Invoke([&](char* out, uint32_t cap) {
    return api_->control(session_, name.c_str(), out, cap);
  }));
}

std::optional<EngineState> InprocBackend::SelectCandidate(UINT index, int, size_t, bool commit,
                                                          DWORD, const std::function<bool()>&) {
  return State(Invoke([&](char* out, uint32_t cap) {
    return api_->select(session_, index, commit ? 1 : 0, out, cap);
  }));
}

std::optional<std::vector<RomajiRule>> InprocBackend::RomajiRules(DWORD) {
  const auto line = Invoke([&](char* out, uint32_t cap) { return api_->rules(session_, out, cap); });
  return line ? ParseRomajiRules(*line) : std::nullopt;
}

std::unique_ptr<EngineBackend> CreateEngineBackend() {
  if (ReadSetting(L"InputMethodBackend") == L"native")
    return std::make_unique<InprocBackend>(ReadSetting(L"InputMethodModule"));
  return std::make_unique<EngineClient>();
}

}  // namespace ddskk
