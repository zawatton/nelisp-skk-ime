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

#include "engine_client.h"
#include "local_index.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <sstream>
#include <vector>

namespace ddskk {
namespace {
constexpr wchar_t kPipeName[] = L"\\\\.\\pipe\\ddskk-ime-v1";
std::wstring PipeName() {
  wchar_t value[256]{};
  const DWORD size = GetEnvironmentVariableW(L"DDSKK_PIPE_NAME", value, 256);
  return size > 0 && size < 256 ? value : kPipeName;
}
}

std::wstring EngineClient::Endpoint() { return PipeName(); }

bool EngineClient::TryStartHost(const std::wstring& host, const std::wstring& executable,
                                const std::wstring& repository, const std::wstring& pipe) {
  if (host.empty() || executable.empty()) return false;
  std::wstring suffix = pipe;
  for (auto& ch : suffix) if (ch == L'\\') ch = L'_';
  const std::wstring singleton = L"Local\\ddskk-engine-host-" + suffix;
  auto owned = [&] {
    HANDLE existing = OpenMutexW(SYNCHRONIZE, FALSE, singleton.c_str());
    if (existing) { CloseHandle(existing); return true; }
    return GetLastError() != ERROR_FILE_NOT_FOUND; // Fail closed on access denial.
  };
  if (owned()) return false;
  const std::wstring lease_name = singleton + L"-starting";
  SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
  HANDLE lease = CreateMutexW(&security, FALSE, lease_name.c_str());
  if (!lease) return false;
  const DWORD created = GetLastError();
  if (created == ERROR_ALREADY_EXISTS || owned()) { CloseHandle(lease); return false; }
  if (WaitNamedPipeW(pipe.c_str(), 1) ||
      (GetLastError() != ERROR_FILE_NOT_FOUND && GetLastError() != ERROR_PATH_NOT_FOUND)) {
    CloseHandle(lease); return false;
  }
  static std::atomic<ULONGLONG> last_spawn{0};
  const auto now = GetTickCount64();
  auto previous = last_spawn.load();
  if ((previous && now - previous < 5000) || !last_spawn.compare_exchange_strong(previous, now)) {
    CloseHandle(lease); return false;
  }
  std::wstring command = L"\"" + host + L"\" \"" + executable + L"\"";
  if (!repository.empty()) command += L" \"" + repository + L"\"";
  // The child inherits ONLY the launch lease. It stays alive across DLL unload
  // until the starting host exits; no detached code executes in an unloaded core.
  SIZE_T bytes = 0;
  InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
  std::vector<BYTE> attributes(bytes);
  auto* list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.data());
  if (!InitializeProcThreadAttributeList(list, 1, 0, &bytes)) {
    CloseHandle(lease); return false;
  }
  if (!UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                &lease, sizeof(lease), nullptr, nullptr)) {
    DeleteProcThreadAttributeList(list); CloseHandle(lease); return false;
  }
  STARTUPINFOEXW startup{}; startup.StartupInfo.cb = sizeof(startup);
  startup.StartupInfo.dwFlags = STARTF_USESHOWWINDOW;
  startup.StartupInfo.wShowWindow = SW_HIDE;
  startup.lpAttributeList = list;
  PROCESS_INFORMATION process{};
  const bool started = CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE,
      EXTENDED_STARTUPINFO_PRESENT, nullptr,
      repository.empty() ? nullptr : repository.c_str(), &startup.StartupInfo, &process) != FALSE;
  DeleteProcThreadAttributeList(list);
  CloseHandle(lease);
  if (!started) return false;
  CloseHandle(process.hThread); CloseHandle(process.hProcess);
  return true;
}

EngineClient::EngineClient() {
  static std::atomic<uint64_t> next_session{1};
  LARGE_INTEGER nonce{};
  QueryPerformanceCounter(&nonce);
  // A core reload can reuse the module address and restart its counter.
  // Preserve logical identities through RestoreCoreSession, never by reuse.
  session_id_ = std::to_string(GetCurrentProcessId()) + "-" +
                std::to_string(reinterpret_cast<uintptr_t>(&next_session)) + "-" +
                std::to_string(nonce.QuadPart) + "-" +
                std::to_string(next_session.fetch_add(1));
}

std::string EngineClient::SessionRequest(const std::string& request) const {
  std::string line = request;
  while (!line.empty() && (line.back() == '\n' || line.back() == '\r'))
    line.pop_back();
  return "SESSION " + session_id_ + " " + line + "\n";
}

EngineClient::~EngineClient() { Disconnect(); }

bool EngineClient::Connect(DWORD timeout_ms) {
  std::lock_guard<std::recursive_mutex> transaction_lock(transaction_mutex_);
  if (pipe_.load(std::memory_order_acquire) != INVALID_HANDLE_VALUE) return true;
  const std::wstring pipe_name = PipeName();
  if (!WaitNamedPipeW(pipe_name.c_str(), timeout_ms)) {
    connection_error_.store(GetLastError()); return false;
  }
  // FILE_FLAG_OVERLAPPED is required so Transact()/RawTransact() can bound
  // WriteFile/ReadFile with timeout_ms via WaitForSingleObject; without it
  // both calls block indefinitely regardless of any timeout passed here.
  HANDLE opened = CreateFileW(pipe_name.c_str(), GENERIC_READ | GENERIC_WRITE,
                              0, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED,
                              nullptr);
  if (opened == INVALID_HANDLE_VALUE) {
    connection_error_.store(GetLastError()); return false;
  }
  connection_error_.store(ERROR_SUCCESS);
  pipe_.store(opened, std::memory_order_release);
  DWORD mode = PIPE_READMODE_MESSAGE;
  if (!SetNamedPipeHandleState(opened, &mode, nullptr, nullptr)) {
    Disconnect();
    return false;
  }
  return true;
}

void EngineClient::Disconnect() {
  std::lock_guard<std::recursive_mutex> transaction_lock(transaction_mutex_);
  const HANDLE pipe = pipe_.exchange(INVALID_HANDLE_VALUE,
                                     std::memory_order_acq_rel);
  if (pipe != INVALID_HANDLE_VALUE) CloseHandle(pipe);
  sessions_checked_ = false;
  sessions_v2_ = false;
  prepared_keys_.clear();
}

void EngineClient::CancelPendingIo() {
  const HANDLE pipe = pipe_.load(std::memory_order_acquire);
  if (pipe != INVALID_HANDLE_VALUE) CancelIoEx(pipe, nullptr);
}

void EngineClient::MarkNeedsResync() { abandon_context_ = true; needs_resync_ = true; }

HRESULT EngineClient::ExportCorePipe(HANDLE* duplicate) const {
  std::lock_guard<std::recursive_mutex> transaction_lock(transaction_mutex_);
  *duplicate = INVALID_HANDLE_VALUE;
  const HANDLE pipe = pipe_.load(std::memory_order_acquire);
  if (pipe == INVALID_HANDLE_VALUE) return S_OK;
  return DuplicateHandle(GetCurrentProcess(), pipe, GetCurrentProcess(), duplicate,
      0, FALSE, DUPLICATE_SAME_ACCESS) ? S_OK : HRESULT_FROM_WIN32(GetLastError());
}
HRESULT EngineClient::RestoreCoreSession(const char* session, bool resync, HANDLE borrowed_pipe) {
  std::lock_guard<std::recursive_mutex> transaction_lock(transaction_mutex_);
  std::string id(session);
  HANDLE duplicate = INVALID_HANDLE_VALUE;
  if (borrowed_pipe != INVALID_HANDLE_VALUE && !DuplicateHandle(GetCurrentProcess(),
      borrowed_pipe, GetCurrentProcess(), &duplicate, 0, FALSE, DUPLICATE_SAME_ACCESS))
    return HRESULT_FROM_WIN32(GetLastError());
  Disconnect();
  session_id_ = std::move(id); needs_resync_ = resync;
  pipe_.store(duplicate, std::memory_order_release);
  return S_OK;
}


std::optional<std::string> EngineClient::Transact(const std::string& request,
                                                  DWORD timeout_ms,
                                                  const std::wstring& dictionary_reading) {
  std::lock_guard<std::recursive_mutex> transaction_lock(transaction_mutex_);
  const auto deadline = GetTickCount64() + timeout_ms;
  const auto remaining = [&]() -> DWORD {
    const auto now = GetTickCount64();
    return now < deadline ? static_cast<DWORD>(deadline - now) : 0;
  };
  std::string reading_hex;
  if (local::LocalReading(dictionary_reading)) {
    constexpr char digits[] = "0123456789abcdef";
    for (size_t n = 0; n < dictionary_reading.size(); ++n) {
      uint32_t scalar = dictionary_reading[n];
      if (IS_HIGH_SURROGATE(scalar) && n + 1 < dictionary_reading.size() &&
          IS_LOW_SURROGATE(dictionary_reading[n + 1])) {
        scalar = 0x10000 + ((scalar - 0xd800) << 10) + (dictionary_reading[++n] - 0xdc00);
      } else if (IS_HIGH_SURROGATE(scalar) || IS_LOW_SURROGATE(scalar)) {
        reading_hex.clear(); break;
      }
      for (int shift = 20; shift >= 0; shift -= 4) reading_hex += digits[(scalar >> shift) & 15];
    }
  }
  bool prepared_response = false;
  const auto send = [&](const std::string& wire, bool prepare = false) -> std::optional<std::string> {
    prepared_response = false;
    if (!remaining()) return std::nullopt;
    // A wrapper owns one request only. Keep recovery history unwrapped and
    // wrap the actual conversion again after an explicit session-loss reply.
    const std::string envelope = "DICTIONARY-PREPARE " + reading_hex + " " + wire;
    if (!prepare || reading_hex.empty() || envelope.size() > 8192)
      return RawTransact(wire, remaining());
    auto reply = RawTransact(envelope, remaining());
    constexpr std::string_view prefix = "DICTIONARY-REPLY ";
    if (reply && reply->starts_with(prefix)) {
      prepared_response = true;
      return reply->substr(prefix.size());
    }
    // Accepted wrappers always wrap even errors. Only this unwrapped reply
    // proves an old host rejected the envelope without dispatching its body.
    if (reply && *reply == "ERR REQUEST" && remaining()) return RawTransact(wire, remaining());
    if (reply) { Disconnect(); needs_resync_ = true; }
    return std::nullopt;
  };
  last_response_.clear();
  if (!remaining() || !Connect(remaining())) {
    needs_resync_ = true;
    if (connection_failure_) connection_failure_();
    return std::nullopt;
  }
  if (needs_resync_) {
    // A previous transaction on an earlier connection may have timed out
    // (or hit an I/O error) after the request had already reached the
    // host; the host can still be processing it and mutate the shared
    // engine session after we stopped listening for the reply. RESET on
    // this fresh connection forces the session back to a known-empty
    // state first, so the display here and the engine's actual state
    // can't silently diverge. Only clear needs_resync_ once RESET itself
    // is confirmed to have gone through -- if it fails too, RawTransact()
    // has already disconnected us again and the flag stays set for the
    // next attempt.
    if (!sessions_checked_ && (!remaining() || !OpenPersistentSession(remaining()))) return std::nullopt;
    const auto reset = send(SessionRequest("RESET"));
    if (!reset || !ParseStateResponse(*reset)) {
      RecordConversionPreflightFailure(2, reset);
      return std::nullopt;
    }
    if (!abandon_context_.exchange(false) && recovery_safe_) {
      for (auto previous : recovery_requests_) {
        if (!sessions_v2_) {
          if (previous.starts_with("PREPARE 2 ")) previous.replace(0, 10, "CONTROL SYNC-KEYS ");
          else if (previous.starts_with("CONVERT-LIVE 2 ")) previous.replace(0, 15, "CONTROL CONVERT-KEYS ");
          else if (previous.starts_with("SPACE 2")) previous = "CONTROL CONVERT";
        }
        const auto restored = send(SessionRequest(sessions_v2_ ? "V2 " + previous : previous));
        if (!restored || !ParseStateResponse(*restored)) {
          RecordConversionPreflightFailure(3, restored);
          return std::nullopt;
        }
      }
    } else { recovery_requests_.clear(); }
    needs_resync_ = false;
  }
  const bool editing = request.starts_with("KEY ") || request.starts_with("CONTROL ") ||
      request.starts_with("SELECT-CANDIDATE ") ||
      request.starts_with("PREPARE 2 ") || request.starts_with("CONVERT-LIVE 2 ") ||
      request.starts_with("RESET") || request.starts_with("SPACE 2");
  auto response = send(SessionRequest(sessions_v2_ && editing ? "V2 " + request : request), true);
  if (request.starts_with("CONVERT-LIVE 2 ") || request.starts_with("CONTROL CONVERT-KEYS ") || request == "SPACE 2")
    RecordConversionReply(response);
  if (response && *response == "ERR SESSION LOST") {
    if (!remaining() || !OpenPersistentSession(remaining())) return std::nullopt;
    // Only uncommitted requests are retained. Never repeat an acknowledged
    // commit or learning operation when an engine/session disappears.
    const bool full_reading = request.starts_with("PREPARE 2 ") ||
                              request.starts_with("CONVERT-LIVE 2 ");
    if (!full_reading && !recovery_safe_) {
      MarkNeedsResync();
      return std::nullopt;  // Never replay an acknowledged implicit commit.
    }
    if (!full_reading) {
      for (const auto& previous : recovery_requests_) {
        const auto restored = send(SessionRequest("V2 " + previous));
        if (!restored || !ParseStateResponse(*restored)) return std::nullopt;
      }
    }
    response = send(SessionRequest("V2 " + request), true);
    RecordConversionReply(response);
  }
  if (response && *response == "ERR REQUEST" && sessions_v2_ && !prepared_response &&
      !request.starts_with("SELECT-CANDIDATE ")) {
    // An old engine can be published behind an existing pipe during hot swap.
    // Version 1 does not understand V2; use the complete reading fallback.
    sessions_v2_ = false;
    if (conversion_diagnostic_active_) {
      conversion_diagnostic_.fetch_or(1u << 17);
      SetConversionFamily(1);
    }
    if (!recovery_safe_ && !request.starts_with("PREPARE 2 ") && !request.starts_with("CONVERT-LIVE 2 ")) {
      MarkNeedsResync(); return std::nullopt;
    }
    std::string fallback = request.starts_with("SPACE 2") ? "CONTROL CONVERT" : request;
    if (fallback.starts_with("CONVERT-LIVE 2 "))
      fallback.replace(0, 15, "CONTROL CONVERT-KEYS ");
    else if (fallback.starts_with("PREPARE 2 "))
      fallback.replace(0, 10, "CONTROL SYNC-KEYS ");
    if (!request.starts_with("PREPARE 2 ") && !request.starts_with("CONVERT-LIVE 2 ")) {
      const auto reset = send(SessionRequest("RESET"));
      if (!reset || !ParseStateResponse(*reset)) return std::nullopt;
      for (auto previous : recovery_requests_) {
        if (previous.starts_with("PREPARE 2 ")) previous.replace(0, 10, "CONTROL SYNC-KEYS ");
        else if (previous.starts_with("CONVERT-LIVE 2 ")) previous.replace(0, 15, "CONTROL CONVERT-KEYS ");
          else if (previous.starts_with("SPACE 2")) previous = "CONTROL CONVERT";
        const auto restored = send(SessionRequest(previous));
        if (!restored || !ParseStateResponse(*restored)) return std::nullopt;
      }
    }
    response = send(SessionRequest(fallback), true);
    RecordConversionReply(response);
    recovery_requests_.clear();
  }
  if (response && editing && sessions_v2_) {
    const auto state = ParseStateResponse(*response);
    if (state) {
      if (request.starts_with("RESET") || request.starts_with("PREPARE 2 ") ||
          request.starts_with("CONVERT-LIVE 2 ")) { recovery_requests_.clear(); recovery_safe_ = true; }
      if (recovery_requests_.size() >= 4096) {
        needs_resync_ = true;
        return std::nullopt;
      }
      recovery_requests_.push_back(request);
      if ((state->composition_start > 0) ||
          (state->composition_start < 0 && !state->text.empty() && state->mode != L"registration")) {
        // A DDSKK key can confirm a candidate and begin another word at once.
        // The core's full-reading fallback must recover that new word; replay
        // of the old history would learn/commit acknowledged text twice.
        recovery_requests_.clear();
        recovery_safe_ = state->composition_start < 0 && state->pending_romaji.empty();
      }
      if (state->composition_start < 0 && state->mode != L"registration" && state->pending_romaji.empty()) {
        recovery_requests_.clear(); recovery_safe_ = true;
      }
    }
  }
  if (response) last_response_ = *response;
  return response;
}

std::optional<std::string> EngineClient::RawTransact(const std::string& request,
                                                      DWORD timeout_ms) {
  std::lock_guard<std::recursive_mutex> transaction_lock(transaction_mutex_);
  const HANDLE pipe = pipe_.load(std::memory_order_acquire);
  if (pipe == INVALID_HANDLE_VALUE) return std::nullopt;
  const auto started = GetTickCount64();
  const auto remaining = [&]() -> DWORD {
    const auto elapsed = GetTickCount64() - started;
    return elapsed < timeout_ms ? static_cast<DWORD>(timeout_ms - elapsed) : 0;
  };
  OVERLAPPED overlapped{};
  overlapped.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (overlapped.hEvent == nullptr) return std::nullopt;

  // Cancels whatever is still in flight and waits for the cancellation (or
  // a late completion) to actually land -- CancelIoEx is asynchronous, and
  // the OVERLAPPED/response buffers must outlive it -- before
  // disconnecting and flagging the session for a resync on the next
  // Transact(). Only valid once an operation has actually been queued to
  // the driver (WriteFile/ReadFile returned TRUE, or FALSE with
  // ERROR_IO_PENDING); otherwise there is nothing pending to cancel and
  // GetOverlappedResult(..., TRUE) below would block forever waiting on a
  // completion event nobody will ever signal.
  const auto cancel_pending_and_fail = [this, pipe, &overlapped] {
    CancelIoEx(pipe, &overlapped);
    DWORD ignored = 0;
    GetOverlappedResult(pipe, &overlapped, &ignored, TRUE);
    CloseHandle(overlapped.hEvent);
    Disconnect();
    needs_resync_ = true;
    if (connection_failure_) connection_failure_();
  };
  // Used when WriteFile/ReadFile failed outright (anything other than
  // ERROR_IO_PENDING): nothing was queued, so skip the cancel/wait dance
  // above -- it would hang on the never-to-be-signaled event.
  const auto fail_immediately = [this, &overlapped] {
    CloseHandle(overlapped.hEvent);
    Disconnect();
    needs_resync_ = true;
    if (connection_failure_) connection_failure_();
  };

  DWORD written = 0;
  if (!WriteFile(pipe, request.data(), static_cast<DWORD>(request.size()),
                 &written, &overlapped) &&
      GetLastError() != ERROR_IO_PENDING) {
    fail_immediately();
    return std::nullopt;
  }
  // Whether WriteFile completed synchronously or is still pending, the
  // event is signaled on completion either way, so waiting here is safe
  // (and returns immediately in the synchronous case).
  const DWORD write_wait = WaitForSingleObject(overlapped.hEvent, remaining());
  if (write_wait != WAIT_OBJECT_0 ||
      !GetOverlappedResult(pipe, &overlapped, &written, FALSE) ||
      written != request.size()) {
    const DWORD error = write_wait == WAIT_TIMEOUT ? ERROR_TIMEOUT : GetLastError();
    if (GetEnvironmentVariableW(L"DDSKK_HARNESS_DIAGNOSTICS", nullptr, 0)) {
      std::printf("PROVIDER_IO phase=write wait=%lu error=%lu budget_ms=%lu elapsed_ms=%llu request=%.*s\n",
                  write_wait, error, timeout_ms, GetTickCount64() - started,
                  static_cast<int>(std::min<size_t>(160, request.find_first_of("\r\n"))), request.c_str());
      std::fflush(stdout);
    }
    cancel_pending_and_fail();
    return std::nullopt;
  }

  ResetEvent(overlapped.hEvent);
  // Preserve the existing 64 KiB inner-response capacity when a host adds
  // the bounded acknowledgement prefix. No candidate/source truncation.
  std::array<char, 65536 + sizeof("DICTIONARY-REPLY ") - 1> response{};
  const DWORD response_limit = request.starts_with("DICTIONARY-PREPARE ")
      ? static_cast<DWORD>(response.size() - 1) : 65535;
  DWORD read = 0;
  if (!ReadFile(pipe, response.data(), response_limit,
               &read, &overlapped) &&
      GetLastError() != ERROR_IO_PENDING) {
    fail_immediately();
    return std::nullopt;
  }
  const DWORD read_wait = WaitForSingleObject(overlapped.hEvent, remaining());
  if (read_wait != WAIT_OBJECT_0 ||
      !GetOverlappedResult(pipe, &overlapped, &read, FALSE)) {
    const DWORD error = read_wait == WAIT_TIMEOUT ? ERROR_TIMEOUT : GetLastError();
    if (GetEnvironmentVariableW(L"DDSKK_HARNESS_DIAGNOSTICS", nullptr, 0)) {
      std::printf("PROVIDER_IO phase=read wait=%lu error=%lu budget_ms=%lu elapsed_ms=%llu request=%.*s\n",
                  read_wait, error, timeout_ms, GetTickCount64() - started,
                  static_cast<int>(std::min<size_t>(160, request.find_first_of("\r\n"))), request.c_str());
      std::fflush(stdout);
    }
    cancel_pending_and_fail();
    return std::nullopt;
  }
  CloseHandle(overlapped.hEvent);
  return std::string(response.data(), read);
}

std::optional<EngineState> EngineClient::SendKey(char32_t codepoint,
                                                  DWORD timeout_ms) {
  const std::string request = EncodeKeyRequest(codepoint);
  if (request.empty()) return std::nullopt;
  const auto response = Transact(request, timeout_ms);
  return response ? ParseStateResponse(*response) : std::nullopt;
}

bool EngineClient::OpenPersistentSession(DWORD timeout_ms) {
  const auto started = GetTickCount64();
  const auto remaining = [&]() -> DWORD {
    const auto elapsed = GetTickCount64() - started;
    return elapsed < timeout_ms ? static_cast<DWORD>(timeout_ms - elapsed) : 0;
  };
  for (unsigned attempt = 0; attempt < 2; ++attempt) {
    const auto budget = remaining();
    if (!budget || !Connect(budget)) {
      if (!attempt) RecordOpenNegotiation(7);
      needs_resync_ = true;
      if (connection_failure_) connection_failure_();
      return false;
    }
    const auto read_budget = remaining();
    if (!read_budget) {
      if (!attempt) RecordOpenNegotiation(7);
      return false;
    }
    const auto response = RawTransact(SessionRequest("OPEN 2"), read_budget);
    const bool v2 = response && *response == "OK OPEN 2";
    const bool legacy = response && *response == "ERR REQUEST";
    if (!attempt) {
      DWORD reason = 7;
      if (v2) reason = 1;
      else if (legacy) reason = 2;
      else if (response && !response->empty()) {
        const auto kind = ClassifyMetadataReply(*response, false, IsConnected());
        reason = kind == MetadataReplyKind::state_malformed ? 4 :
            kind == MetadataReplyKind::err_session_other || kind == MetadataReplyKind::err_session_keys ||
            kind == MetadataReplyKind::err_session_lost || kind == MetadataReplyKind::err_session_not_prepared ? 3 :
            response->starts_with("ERR") ? 5 : 6;
      }
      RecordOpenNegotiation(reason);
    }
    if (v2 || legacy) {
      sessions_checked_ = true;
      sessions_v2_ = v2;
      return true;
    }
    // An ambiguous complete reply cannot authorize an editing request.
    // Keep logical recovery policy, but discard that channel before one retry.
    Disconnect();
    needs_resync_ = true;
    if (!response || response->empty()) return false;
  }
  return false;
}

bool EngineClient::PrepareKeys(const std::u32string& keys, DWORD timeout_ms) {
  std::lock_guard<std::recursive_mutex> transaction_lock(transaction_mutex_);
  if (keys.empty()) return false;
  if (!sessions_checked_ && !OpenPersistentSession(timeout_ms)) return false;
  if (!sessions_v2_) return false;  // An old engine keeps its replay path.
  auto request = EncodeConvertKeysRequest(keys);
  request.replace(0, 21, "PREPARE 2 ");
  const auto response = Transact(request, timeout_ms);
  const bool prepared = response && ParseStateResponse(*response).has_value();
  if (prepared) prepared_keys_ = keys;
  return prepared;
}

EngineClient::MetadataReplyKind EngineClient::ClassifyMetadataReply(
    std::string_view reply, bool state_valid, bool connected) {
  if (state_valid) return MetadataReplyKind::state_valid;
  if (reply.empty()) return connected ? MetadataReplyKind::none : MetadataReplyKind::disconnected_none;
  const auto prefix = [&](std::string_view value) {
    return reply.starts_with(value) && (reply.size() == value.size() || reply[value.size()] == ' ');
  };
  if (prefix("STATE")) return MetadataReplyKind::state_malformed;
  if (prefix("ERR REQUEST")) return MetadataReplyKind::err_request;
  if (prefix("ERR SESSION NOT PREPARED")) return MetadataReplyKind::err_session_not_prepared;
  if (prefix("ERR SESSION LOST")) return MetadataReplyKind::err_session_lost;
  if (prefix("ERR SESSION KEYS")) return MetadataReplyKind::err_session_keys;
  if (prefix("ERR SESSION")) return MetadataReplyKind::err_session_other;
  if (prefix("ERR DICTIONARY")) return MetadataReplyKind::err_dictionary;
  if (prefix("ERR CONVERT-KEYS")) return MetadataReplyKind::err_convert_keys;
  if (prefix("ERR CONVERT")) return MetadataReplyKind::err_convert;
  if (prefix("ERR STATE")) return MetadataReplyKind::err_state;
  if (prefix("ERR REGISTRATION")) return MetadataReplyKind::err_registration;
  if (prefix("ERR LOCAL")) return MetadataReplyKind::err_local;
  if (prefix("ERR")) return MetadataReplyKind::err_other;
  return MetadataReplyKind::other;
}

const wchar_t* EngineClient::MetadataReplyLabel(MetadataReplyKind kind) {
  switch (kind) {
    case MetadataReplyKind::none: return L"none";
    case MetadataReplyKind::disconnected_none: return L"disconnected-none";
    case MetadataReplyKind::state_frame: return L"state-frame";
    case MetadataReplyKind::state_malformed: return L"state-malformed";
    case MetadataReplyKind::state_valid: return L"state-valid";
    case MetadataReplyKind::err_request: return L"err-request";
    case MetadataReplyKind::err_session_not_prepared: return L"err-session-not-prepared";
    case MetadataReplyKind::err_session_lost: return L"err-session-lost";
    case MetadataReplyKind::err_session_other: return L"err-session-other";
    case MetadataReplyKind::err_dictionary: return L"err-dictionary";
    case MetadataReplyKind::err_other: return L"err-other";
    case MetadataReplyKind::err_convert: return L"err-convert";
    case MetadataReplyKind::err_convert_keys: return L"err-convert-keys";
    case MetadataReplyKind::err_state: return L"err-state";
    case MetadataReplyKind::err_registration: return L"err-registration";
    case MetadataReplyKind::err_local: return L"err-local";
    case MetadataReplyKind::err_session_keys: return L"err-session-keys";
    default: return L"other";
  }
}

void EngineClient::RecordOpenNegotiation(DWORD reason) {
  const DWORD marker = reason << 28;
  open_negotiation_diagnostic_.store(marker);
  if (conversion_diagnostic_active_)
    conversion_diagnostic_.store((conversion_diagnostic_.load() & 0x0fffffffu) | marker);
}

void EngineClient::SetConversionFamily(DWORD family) {
  auto word = conversion_diagnostic_.load();
  if (!(word & 6u)) word |= family << 1;
  conversion_diagnostic_.store((word & ~24u) | (family << 3));
}

void EngineClient::RecordConversionPreflightFailure(DWORD stage, const std::optional<std::string>& reply) {
  if (!conversion_diagnostic_active_) return;
  const auto kind = ClassifyMetadataReply(reply ? std::string_view(*reply) : std::string_view{}, false, IsConnected());
  conversion_diagnostic_.fetch_or((stage << 18) | (static_cast<DWORD>(kind) << 20));
}

void EngineClient::RecordConversionReply(const std::optional<std::string>& reply) {
  if (!conversion_diagnostic_active_) return;
  const auto kind = reply && reply->starts_with("STATE ") ? MetadataReplyKind::state_frame :
      ClassifyMetadataReply(reply ? std::string_view(*reply) : std::string_view{}, false, IsConnected());
  auto word = conversion_diagnostic_.load();
  if (!(word & (1u << 16))) word |= (1u << 16) | (static_cast<DWORD>(kind) << 8);
  if (kind == MetadataReplyKind::err_session_lost) word |= 1u << 6;
  if (kind == MetadataReplyKind::err_session_not_prepared) word |= 1u << 7;
  conversion_diagnostic_.store(word);
}

std::optional<EngineState> EngineClient::ConvertKeys(
    const std::u32string& keys, DWORD timeout_ms, const std::wstring& dictionary_reading) {
  std::lock_guard<std::recursive_mutex> transaction_lock(transaction_mutex_);
  conversion_diagnostic_.store(open_negotiation_diagnostic_.load());
  conversion_diagnostic_active_ = true;
  struct DiagnosticScope { bool& active; ~DiagnosticScope() { active = false; } } diagnostic_scope{conversion_diagnostic_active_};
  const auto deadline = GetTickCount64() + timeout_ms;
  const auto remaining = [&]() -> DWORD {
    const auto now = GetTickCount64();
    return now < deadline ? static_cast<DWORD>(deadline - now) : 0;
  };
  std::string request = EncodeConvertKeysRequest(keys);
  if (request.empty()) return std::nullopt;
  if (!sessions_checked_ && (!remaining() || !OpenPersistentSession(remaining()))) return std::nullopt;
  if (sessions_v2_) request.replace(0, 21, "CONVERT-LIVE 2 ");
  const bool prepared = sessions_v2_ && !needs_resync_.load() && prepared_keys_ == keys;
  SetConversionFamily(prepared ? 3 : sessions_v2_ ? 2 : 1);
  auto response = Transact(prepared ? "SPACE 2" : request, remaining(), dictionary_reading);
  if (response && *response == "ERR SESSION NOT PREPARED") {
    conversion_diagnostic_.fetch_or(1u << 5);
    SetConversionFamily(sessions_v2_ ? 2 : 1);
    response = Transact(request, remaining(), dictionary_reading);
  }
  prepared_keys_.clear();
  return response ? ParseStateResponse(*response) : std::nullopt;
}

std::optional<EngineState> EngineClient::SendKeys(
    const std::u32string& keys, DWORD timeout_ms) {
  const std::string request = EncodeFeedKeysRequest(keys);
  if (request.empty()) return std::nullopt;
  const auto response = Transact(request, timeout_ms);
  return response ? ParseStateResponse(*response) : std::nullopt;
}

std::optional<EngineState> EngineClient::Reset(DWORD timeout_ms) {
  const auto response = Transact("RESET\n", timeout_ms);
  // RESET is the recovery primitive.  If even it cannot complete (including
  // failure before a pipe connection is established), the next successful
  // transaction must try RESET first rather than continuing a possibly
  // stranded candidate/registration session.
  if (!response) needs_resync_ = true;
  return response ? ParseStateResponse(*response) : std::nullopt;
}

std::optional<EngineState> EngineClient::SendControl(EngineControl control,
                                                     DWORD timeout_ms) {
  const auto response = Transact(EncodeControlRequest(control), timeout_ms);
  return response ? ParseStateResponse(*response) : std::nullopt;
}

std::optional<EngineState> EngineClient::SelectCandidate(UINT index, int current,
    size_t count, bool commit, DWORD timeout_ms, const std::function<bool()>& cancelled) {
  if (index >= count || current < 0 || (cancelled && cancelled())) return std::nullopt;
  const ULONGLONG deadline = GetTickCount64() + timeout_ms;
  const auto remaining = [&] {
    const auto now = GetTickCount64();
    return now < deadline ? static_cast<DWORD>(deadline - now) : DWORD{0};
  };
  const auto response = index > 255 ? std::optional<std::string>{"ERR REQUEST"} :
      Transact("SELECT-CANDIDATE " + std::to_string(index) + (commit ? " COMMIT" : " SELECT"), timeout_ms);
  if (!response) return std::nullopt;
  if (*response != "ERR REQUEST") return ParseStateResponse(*response);
  std::optional<EngineState> state;
  for (size_t attempts = 0; current != static_cast<int>(index) && attempts < count; ++attempts) {
    const auto budget = remaining();
    if ((cancelled && cancelled()) || !budget) return std::nullopt;
    const int previous = current;
    state = SendControl(current < static_cast<int>(index) ? EngineControl::kConvert : EngineControl::kPrevious,
        budget);
    if (!state || state->candidate_index == previous || state->candidate_index < 0) return std::nullopt;
    current = state->candidate_index;
  }
  if (current != static_cast<int>(index) || (cancelled && cancelled())) return std::nullopt;
  if (commit) {
    const auto budget = remaining();
    if (!budget) return std::nullopt;
    return SendControl(EngineControl::kCommit, budget);
  }
  // Same-index calls are normally elided by the service. Keep the fallback
  // state authoritative for callers that explicitly request a refresh.
  return state;
}

std::optional<std::vector<std::wstring>> EngineClient::PreviewCandidates(
    const std::wstring& reading, DWORD timeout_ms) {
  if (reading.empty() || !Connect(timeout_ms)) return std::nullopt;
  const int utf8_size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
      reading.data(), static_cast<int>(reading.size()), nullptr, 0, nullptr,
      nullptr);
  if (utf8_size <= 0) return std::nullopt;
  std::string utf8(static_cast<size_t>(utf8_size), '\0');
  if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, reading.data(),
      static_cast<int>(reading.size()), utf8.data(), utf8_size, nullptr,
      nullptr) != utf8_size) return std::nullopt;
  static constexpr char hex[] = "0123456789abcdef";
  std::string request = "PREVIEW ";
  request.reserve(request.size() + utf8.size() * 2 + 1);
  for (const unsigned char value : utf8) {
    request.push_back(hex[value >> 4]);
    request.push_back(hex[value & 0x0f]);
  }
  request.push_back('\n');
  const auto response = RawTransact(request, timeout_ms);
  if (!response || !response->starts_with("PREVIEW ")) return std::nullopt;
  if (*response == "PREVIEW -") return std::vector<std::wstring>{};
  std::vector<std::wstring> candidates;
  const std::string_view raw(response->data() + 8, response->size() - 8);
  size_t start = 0;
  while (start <= raw.size()) {
    size_t end = raw.find('/', start);
    if (end == std::string_view::npos) end = raw.size();
    if (end > start) {
      const std::string_view candidate = raw.substr(start, end - start);
      const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
          candidate.data(), static_cast<int>(candidate.size()), nullptr, 0);
      if (size <= 0) return std::nullopt;
      std::wstring wide(static_cast<size_t>(size), L'\0');
      if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
          candidate.data(), static_cast<int>(candidate.size()), wide.data(),
          size) != size) return std::nullopt;
      candidates.push_back(std::move(wide));
    }
    if (end >= raw.size()) break;
    start = end + 1;
  }
  return candidates;
}

std::optional<std::vector<std::string>> EngineClient::ListEngines(
    DWORD timeout_ms) {
  const auto response = Transact("ENGINE LIST\n", timeout_ms);
  if (!response || !response->starts_with("ENGINES ")) return std::nullopt;
  std::istringstream input(response->substr(8));
  std::vector<std::string> engines;
  for (std::string id; input >> id;) engines.push_back(std::move(id));
  return engines;
}

std::optional<std::vector<RomajiRule>> EngineClient::RomajiRules(DWORD timeout_ms) {
  if (!Connect(timeout_ms)) return std::nullopt;
  const auto response = RawTransact("ROMAJI RULES 1\n", timeout_ms);
  return response ? ParseRomajiRules(*response) : std::nullopt;
}

std::optional<uint64_t> EngineClient::LearnLocal(const std::string& id, const std::string& key,
                              const std::string& candidate, DWORD timeout_ms, const std::string& okuri) {
  if (!Connect(timeout_ms)) return std::nullopt;
  const auto response = RawTransact("LOCAL LEARN " + id + " " + key + " " + candidate + (okuri.empty() ? "" : " " + okuri) + "\n", timeout_ms);
  last_response_ = response ? *response : "";
  if (!response || !response->starts_with("ACK " + id + " ")) return std::nullopt;
  try { return std::stoull(response->substr(id.size() + 5)); } catch (...) { return std::nullopt; }
}

std::optional<EngineState> EngineClient::RegisterLocal(const std::u32string& keys, DWORD timeout_ms) {
  auto request = EncodeConvertKeysRequest(keys);
  request.replace(0, 21, "CONTROL REGISTER-KEYS ");
  const auto response = Transact(request, timeout_ms);
  return response ? ParseStateResponse(*response) : std::nullopt;
}

std::optional<EngineState> EngineClient::RegistrationLearning(DWORD timeout_ms) {
  const auto response = Transact("REGISTRATION-LEARNING", timeout_ms);
  constexpr std::string_view prefix = "REGISTRATION-LEARNED ";
  if (!response || !response->starts_with(prefix)) return std::nullopt;
  return ParseStateResponse("STATE registration 0 -1 " + response->substr(prefix.size()));
}

std::optional<EngineState> EngineClient::SyncKeys(const std::u32string& keys,
                                                DWORD timeout_ms) {
  auto request = EncodeFeedKeysRequest(keys);
  if (request.empty()) return std::nullopt;
  request.replace(0, 18, "CONTROL SYNC-KEYS ");
  const auto response = Transact(request, timeout_ms);
  return response ? ParseStateResponse(*response) : std::nullopt;
}

std::optional<std::string> EngineClient::CurrentEngine(DWORD timeout_ms) {
  const auto response = Transact("ENGINE CURRENT\n", timeout_ms);
  if (!response || !response->starts_with("ENGINE ")) return std::nullopt;
  return response->substr(7);
}

bool EngineClient::SelectEngine(const std::string& engine_id, DWORD timeout_ms) {
  if (engine_id.empty() || engine_id.find_first_not_of(
      "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_") !=
      std::string::npos) return false;
  const auto response = Transact("ENGINE SET " + engine_id + "\n", timeout_ms);
  return response && (*response == "OK ENGINE " + engine_id ||
                      *response == "OK SWITCHING " + engine_id);
}

bool EngineClient::Ping(DWORD timeout_ms) {
  return Transact("GC\n", timeout_ms).has_value();
}

bool EngineClient::ReloadEngine(DWORD timeout_ms) {
  const auto response = Transact("ENGINE RELOAD\n", timeout_ms);
  return response && *response == "OK RELOADING";
}

}  // namespace ddskk

namespace ddskk {
BackgroundReply EngineClient::PollBackground(DWORD timeout_ms) {
  const auto response = Transact(EncodePollRequest(), timeout_ms);
  if (!response) return {};
  auto parsed = ParseBackgroundStateResponse(*response);
  // A POLL reply without both canonical keyed fields is a wire mismatch, not
  // "nothing pending": surface it as a failure instead of stopping polls.
  if (!parsed || !parsed->has_proposal || !parsed->has_pending) return {};
  return std::move(*parsed);
}

BackgroundReply EngineClient::PublishProposal(uint64_t token, DWORD timeout_ms) {
  const auto request = EncodePublishRequest(token);
  if (request.empty()) return {};
  const auto response = Transact(request, timeout_ms);
  if (!response) return {};
  auto parsed = ParseBackgroundStateResponse(*response);
  return parsed ? std::move(*parsed) : BackgroundReply{};
}

bool EngineClient::DiscardProposal(uint64_t token, DWORD timeout_ms) {
  const auto request = EncodeDiscardRequest(token);
  if (request.empty()) return false;
  const auto response = Transact(request, timeout_ms);
  return response && ParseBackgroundStateResponse(*response).has_value();
}
}  // namespace ddskk
