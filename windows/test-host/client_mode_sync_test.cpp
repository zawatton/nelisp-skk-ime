#include "../host/client_mode_sync.h"

#include <cstdio>
#include <stdexcept>

namespace {
void Require(bool condition, const char* message) {
  if (!condition) throw std::runtime_error(message);
}
}

int main() {
  const auto root = L"Software\\NativeIME-test-mode-sync-" + std::to_wstring(GetCurrentProcessId());
  SetEnvironmentVariableW(L"NATIVEIME_REGISTRY_KEY", root.c_str());
  HKEY key = nullptr;
  int result = 1;
  try {
    const std::string pending = "STATE hiragana 0 -1 - 000068 -1 -";
    Require(ddskk::host::NormalizePendingComposition(pending) ==
        "STATE hiragana 0 0 - 000068 -1 -", "pending prefix retains provider ownership");
    Require(ddskk::host::NormalizePendingComposition("STATE hiragana 1 -1 003093 00006b -1 -") ==
        "STATE hiragana 1 1 003093 00006b -1 -", "retain text before pending prefix");
    Require(ddskk::host::NormalizePendingComposition("STATE hiragana 2 -1 01f600 00006b -1 -") ==
        "STATE hiragana 2 2 01f600 00006b -1 -", "composition start uses UTF-16 coordinates");
    const std::string committed = "STATE hiragana 1 -1 00306f - -1 -";
    Require(ddskk::host::NormalizePendingComposition(committed) == committed, "preserve committed text");
    const std::string malformed = "STATE hiragana 0 -1 - 00d800 -1 -";
    Require(ddskk::host::NormalizePendingComposition(malformed) == malformed, "reject malformed scalar");
    Require(ddskk::host::EnableClientModePublication(GetCurrentProcessId()), "enable live publication");
    wchar_t image[32768]{};
    GetModuleFileNameW(nullptr, image, _countof(image));
    std::wstring name(image);
    name.erase(0, name.find_last_of(L"\\/") + 1);
    CharLowerBuffW(name.data(), static_cast<DWORD>(name.size()));
    const auto app = root + L"\\Apps\\" + name;
    DWORD disabled = 0;
    RegSetKeyValueW(HKEY_CURRENT_USER, app.c_str(), L"PublishState", REG_DWORD, &disabled, sizeof(disabled));
    Require(!ddskk::host::EnableClientModePublication(GetCurrentProcessId()), "preserve explicit opt-out");
    DWORD bytes = sizeof(disabled);
    Require(RegGetValueW(HKEY_CURRENT_USER, app.c_str(), L"PublishState", RRF_RT_REG_DWORD,
        nullptr, &disabled, &bytes) == ERROR_SUCCESS && disabled == 0, "opt-out remains disabled");
    const auto path = root + L"\\Clients\\" + std::to_wstring(GetCurrentProcessId());
    Require(RegCreateKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, nullptr, 0,
        KEY_ALL_ACCESS, nullptr, &key, nullptr) == ERROR_SUCCESS, "create private snapshot");
    const auto write = [key](const wchar_t* name, DWORD value) {
      Require(RegSetValueExW(key, name, 0, REG_DWORD,
          reinterpret_cast<const BYTE*>(&value), sizeof(value)) == ERROR_SUCCESS, "write snapshot");
    };
    const wchar_t mode[] = L"hiragana";
    RegSetValueExW(key, L"mode", 0, REG_SZ, reinterpret_cast<const BYTE*>(mode), sizeof(mode));
    write(L"open", 1);
    write(L"composing", 0);
    write(L"sequence", 7);
    write(L"revision", 14);
    ddskk::host::ClientModePublication publication;
    Require(ddskk::host::ReadClientModePublication(GetCurrentProcessId(), &publication), "stable snapshot");
    Require(publication.sequence == 7 && publication.mode == L"hiragana" && publication.open &&
        !publication.composing, "snapshot fields");
    write(L"revision", 15);
    Require(!ddskk::host::ReadClientModePublication(GetCurrentProcessId(), &publication), "reject partial write");
    write(L"revision", 16);
    Require(!ddskk::host::ReadClientModePublication(GetCurrentProcessId(), &publication), "reject mismatched sequence");

    ddskk::host::ClientWorkerMode worker;
    Require(!worker.Consume(publication), "unknown worker mode is not a mode command");
    worker.mode = "latin";
    publication.sequence = 8;
    Require(worker.Consume(publication), "fresh idle kana edge");
    Require(!worker.Consume(publication), "edge is consumed once");
    publication.sequence = 7;
    Require(!worker.Consume(publication), "reject stale snapshot");
    publication.sequence = 8;
    Require(!worker.Consume(publication), "stale snapshot cannot rewind sequence");
    publication.sequence = 9;
    publication.mode = L"latin";
    Require(!worker.Consume(publication), "preserve explicit Latin input");
    publication.sequence = 10;
    publication.mode = L"hiragana";
    publication.composing = true;
    Require(!worker.Consume(publication), "preserve client composition");
    publication.sequence = 11;
    publication.composing = false;
    worker.composing = true;
    Require(!worker.Consume(publication), "preserve worker composition");
    publication.sequence = 12;
    worker.composing = false;
    publication.open = false;
    Require(!worker.Consume(publication), "preserve closed IME");
    publication.sequence = 13;
    publication.open = true;
    worker.mode = "hiragana";
    Require(!worker.Consume(publication), "matching mode needs no control");
    ddskk::host::ClientWorkerMode late_publication;
    late_publication.mode = "latin";
    Require(late_publication.Consume(publication), "reconcile first publication after measured Latin reply");
    std::puts("CLIENT-MODE-SYNC-PASS registry-fences and idle-mode controls");
    result = 0;
  } catch (const std::exception& error) {
    std::fprintf(stderr, "CLIENT-MODE-SYNC-FAIL %s\n", error.what());
  }
  if (key) RegCloseKey(key);
  RegDeleteTreeW(HKEY_CURRENT_USER, root.c_str());
  SetEnvironmentVariableW(L"NATIVEIME_REGISTRY_KEY", nullptr);
  return result;
}
