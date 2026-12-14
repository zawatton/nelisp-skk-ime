// Exercise the production metadata logger with a disposable registry and folder.
#include "../src/text_service.h"
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <cstdio>
namespace fs = std::filesystem;
static unsigned checks = 0;
static void Require(bool value, const char* label) {
  ++checks; if (!value) throw std::runtime_error(label);
}
static std::string Read(const fs::path& path) {
  std::ifstream stream(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}
int wmain() {
  wchar_t temporary[32768]{}; GetTempPathW(_countof(temporary), temporary);
  const auto id = std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
  const auto directory = fs::path(temporary) / (L"nativeime-metadata-" + id);
  const auto key_name = L"Software\\NativeIME-test-metadata-" + id;
  fs::create_directories(directory);
  SetEnvironmentVariableW(L"LOCALAPPDATA", directory.c_str());
  SetEnvironmentVariableW(L"NATIVEIME_REGISTRY_KEY", key_name.c_str());
  HKEY key = nullptr;
  RegCreateKeyExW(HKEY_CURRENT_USER, key_name.c_str(), 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, &key, nullptr);
  const auto file = directory / L"DDSKK" / (L"ime-metadata-" + std::to_wstring(GetCurrentProcessId()) + L".log");
  auto* service = new TextService();
  int exit = 0;
  auto set = [&](DWORD pid, ULONGLONG until) {
    RegSetValueExW(key, L"MetadataTracePid", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&pid), sizeof(pid));
    RegSetValueExW(key, L"MetadataTraceUntil", 0, REG_QWORD, reinterpret_cast<const BYTE*>(&until), sizeof(until));
    service->RefreshMetadataSettings();
  };
  try {
    service->RefreshMetadataSettings();
    service->TracePhase(L"engine-lookup-start", 1, L"engine"); service->FlushMetadataLog();
    Require(!fs::exists(file), "missing values must not log");
    for (const auto& item : {std::pair<DWORD, ULONGLONG>{GetCurrentProcessId() + 1, GetTickCount64() + 1000},
                            {GetCurrentProcessId(), GetTickCount64() - 1},
                            {GetCurrentProcessId(), GetTickCount64() + 120001}}) {
      set(item.first, item.second);
      service->TracePhase(L"engine-lookup-start", 2, L"engine"); service->FlushMetadataLog();
      Require(!fs::exists(file), "mismatch/expired/out-of-range must not log");
    }
    const auto until = GetTickCount64() + 1000;
    set(GetCurrentProcessId(), until);
    service->TracePhase(L"engine-lookup-start", 3, L"PRIVATE_READING_SENTINEL");
    service->TracePhase(L"PRIVATE_CANDIDATE_SENTINEL", 4, L"engine");
    using Client = ddskk::EngineClient;
    using Kind = Client::MetadataReplyKind;
    for (const auto& item : {
        std::pair<const char*, Kind>{"", Kind::none},
        {"STATE registration 0 -1 - - -1 -", Kind::state_valid},
        {"STATE PRIVATE_CANDIDATE_SENTINEL", Kind::state_malformed},
        {"ERR REQUEST PRIVATE_READING_SENTINEL", Kind::err_request},
        {"ERR SESSION NOT PREPARED", Kind::err_session_not_prepared},
        {"ERR SESSION LOST", Kind::err_session_lost},
        {"ERR SESSION KEYS", Kind::err_session_keys},
        {"ERR SESSION PRIVATE_READING_SENTINEL", Kind::err_session_other},
        {"ERR DICTIONARY PREPARE", Kind::err_dictionary},
        {"ERR CONVERT PRIVATE_READING_SENTINEL", Kind::err_convert},
        {"ERR CONVERT-KEYS", Kind::err_convert_keys},
        {"ERR STATE", Kind::err_state},
        {"ERR REGISTRATION", Kind::err_registration},
        {"ERR LOCAL STORAGE", Kind::err_local},
        {"ERR PRIVATE_CANDIDATE_SENTINEL", Kind::err_other},
        {"PRIVATE_READING_SENTINEL", Kind::other}}) {
      const auto parsed = ddskk::ParseStateResponse(item.first);
      const auto kind = Client::ClassifyMetadataReply(item.first, parsed.has_value(), true);
      Require(kind == item.second, "production reply classifier");
      service->TracePhase(L"convert-reply", 4, Client::MetadataReplyLabel(kind));
    }
    Require(Client::ClassifyMetadataReply("", false, false) == Kind::disconnected_none, "disconnected reply class");
    service->TracePhase(L"convert-reply", 4, L"not-attempted");
    service->FlushMetadataLog();
    const auto first = Read(file);
    Require(first.find("phase=trace-enabled") != std::string::npos, "enabled header");
    Require(first.find("phase=engine-lookup-start") != std::string::npos, "enabled phase");
    Require(first.find("PRIVATE_") == std::string::npos, "sentinel privacy");
    Require(first.find("path=not-attempted") != std::string::npos, "early failure label");
    service->RefreshMetadataSettings(); service->FlushMetadataLog();
    Require(Read(file) == first, "same deadline reread must not restart lease/header");
    for (unsigned i = 0; i < 3000; ++i) service->TracePhase(L"engine-lookup-start", i, L"engine");
    service->FlushMetadataLog();
    const auto bounded = Read(file);
    Require(bounded.size() - first.size() <= 512 * 384, "bounded queue");
    service->TracePhase(L"engine-lookup-end", 5, L"engine"); service->FlushMetadataLog();
    Require(Read(file).find("dropped=2488") != std::string::npos, "overflow drop count");
    set(GetCurrentProcessId(), GetTickCount64() + 30);
    service->FlushMetadataLog();
    const auto expiring = Read(file);
    Sleep(60);
    service->TracePhase(L"engine-lookup-end", 6, L"engine"); service->FlushMetadataLog();
    service->RefreshMetadataSettings();
    service->TracePhase(L"engine-lookup-end", 7, L"engine"); service->FlushMetadataLog();
    Require(Read(file) == expiring, "expiry and reread must emit nothing");
    set(0, 0); service->TracePhase(L"engine-lookup-start", 8, L"engine"); service->FlushMetadataLog();
    Require(Read(file) == expiring, "disabled after enable must emit nothing");
    std::printf("METADATA_TEST checks=%u PASS\n", checks);
  } catch (const std::exception& error) {
    std::printf("METADATA_TEST FAIL %s\n", error.what()); exit = 1;
  }
  service->Release(); RegCloseKey(key); RegDeleteKeyW(HKEY_CURRENT_USER, key_name.c_str());
  fs::remove_all(directory);
  return exit;
}
