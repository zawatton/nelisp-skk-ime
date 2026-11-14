// SPDX-License-Identifier: GPL-3.0-or-later
#include "inproc_backend.h"

#include "engine_client.h"
#include "registry_settings.h"

#include <vector>

namespace ddskk {
namespace {
constexpr uint32_t kBufferBytes = 64 * 1024;

bool ReadString(const std::wstring& key, const wchar_t* name, std::wstring* out) {
  wchar_t value[1024]{};
  DWORD size = sizeof(value) - sizeof(wchar_t);
  if (RegGetValueW(HKEY_CURRENT_USER, key.c_str(), name, RRF_RT_REG_SZ, nullptr, value, &size) !=
      ERROR_SUCCESS)
    return false;
  *out = value;
  return true;
}

// Lower-case file name of the host process, the same name LoadApplicationSettings uses for
// <key>\Apps\<exe>.
std::wstring ProcessExeName() {
  wchar_t path[32768]{};
  const DWORD length = GetModuleFileNameW(nullptr, path, _countof(path));
  if (length == 0 || length >= _countof(path)) return std::wstring();
  std::wstring name(path, length);
  name = name.substr(name.find_last_of(L"\\/") + 1);
  CharLowerBuffW(name.data(), static_cast<DWORD>(name.size()));
  return name;
}

// A per-application value (<key>\Apps\<exe>\<name>) wins over the global one; a missing
// per-application value falls through to the global value, then to empty.
std::wstring ReadSetting(const wchar_t* name) {
  const std::wstring key = NativeImeRegistryKey();
  const std::wstring exe = ProcessExeName();
  std::wstring value;
  if (!exe.empty() && ReadString(key + L"\\Apps\\" + exe, name, &value)) return value;
  return ReadString(key, name, &value) ? value : std::wstring();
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
