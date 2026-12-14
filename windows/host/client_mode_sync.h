#pragma once

#include "../src/registry_settings.h"

#include <cstdint>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ddskk::host {

inline std::optional<size_t> WireTextLength(std::string_view text) {
  if (text == "-") return 0;
  if (text.empty() || text.size() % 6) return std::nullopt;
  size_t length = 0;
  for (size_t offset = 0; offset < text.size(); offset += 6) {
    uint32_t scalar = 0;
    for (size_t digit = 0; digit < 6; ++digit) {
      const char value = text[offset + digit];
      if (!((value >= '0' && value <= '9') || (value >= 'a' && value <= 'f')))
        return std::nullopt;
      scalar = scalar * 16 + (value <= '9' ? value - '0' : value - 'a' + 10);
    }
    if (scalar > 0x10ffff || (scalar >= 0xd800 && scalar <= 0xdfff)) return std::nullopt;
    length += scalar >= 0x10000 ? 2 : 1;
  }
  return length;
}

inline std::string NormalizePendingComposition(const std::string& response) {
  std::istringstream input(response);
  std::vector<std::string> fields;
  for (std::string field; input >> field;) fields.push_back(std::move(field));
  if ((fields.size() != 8 && fields.size() != 9) || fields[0] != "STATE" ||
      (fields[1] != "hiragana" && fields[1] != "katakana") ||
      fields[3] != "-1" || fields[5] == "-") return response;
  const auto text_length = WireTextLength(fields[4]);
  const auto pending_length = WireTextLength(fields[5]);
  if (!text_length || !pending_length || !*pending_length) return response;
  // The client already renders text + pending_romaji as composition. Its
  // deferred-key routing also needs an explicit start to retain provider
  // ownership, rather than replay the next letter through a local frontend.
  fields[3] = std::to_string(*text_length);
  std::string normalized;
  for (const auto& field : fields) {
    if (!normalized.empty()) normalized += ' ';
    normalized += field;
  }
  return normalized;
}

struct ClientModePublication {
  DWORD sequence = 0;
  bool open = false;
  bool composing = false;
  std::wstring mode;
};

inline bool EnableClientModePublication(DWORD pid) {
  HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (!process) return false;
  wchar_t image[32768]{};
  DWORD length = _countof(image);
  const bool queried = QueryFullProcessImageNameW(process, 0, image, &length) != FALSE;
  CloseHandle(process);
  if (!queried) return false;
  std::wstring name(image, length);
  const auto separator = name.find_last_of(L"\\/");
  if (separator != std::wstring::npos) name.erase(0, separator + 1);
  CharLowerBuffW(name.data(), static_cast<DWORD>(name.size()));
  HKEY key = nullptr;
  const auto path = NativeImeRegistryKey() + L"\\Apps\\" + name;
  if (RegCreateKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, nullptr, 0,
      KEY_QUERY_VALUE | KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS) return false;
  DWORD value = 0, bytes = sizeof(value);
  const auto status = RegGetValueW(key, nullptr, L"PublishState", RRF_RT_REG_DWORD,
      nullptr, &value, &bytes);
  if (status != ERROR_FILE_NOT_FOUND) {
    RegCloseKey(key);
    return status == ERROR_SUCCESS && value == 1;
  }
  value = 1;
  const bool result = RegSetValueExW(key, L"PublishState", 0, REG_DWORD,
      reinterpret_cast<const BYTE*>(&value), sizeof(value)) == ERROR_SUCCESS;
  RegCloseKey(key);
  return result;
}

inline bool ReadClientModePublication(DWORD pid, ClientModePublication* result) {
  HKEY key = nullptr;
  const auto path = NativeImeRegistryKey() + L"\\Clients\\" + std::to_wstring(pid);
  if (RegOpenKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS)
    return false;
  const auto dword = [key](const wchar_t* name, DWORD* value) {
    DWORD bytes = sizeof(*value);
    return RegGetValueW(key, nullptr, name, RRF_RT_REG_DWORD,
        nullptr, value, &bytes) == ERROR_SUCCESS;
  };
  DWORD first = 0, last = 0, sequence = 0, open = 0, composing = 0;
  wchar_t mode[32]{};
  DWORD bytes = sizeof(mode);
  const bool valid = dword(L"revision", &first) && !(first & 1) &&
      RegGetValueW(key, nullptr, L"mode", RRF_RT_REG_SZ, nullptr, mode, &bytes) == ERROR_SUCCESS &&
      dword(L"open", &open) && dword(L"composing", &composing) &&
      dword(L"sequence", &sequence) && dword(L"revision", &last) &&
      first == last && sequence != 0 && last == sequence * 2;
  RegCloseKey(key);
  if (!valid) return false;
  *result = {sequence, open == 1, composing != 0, mode};
  return true;
}

struct ClientWorkerMode {
  DWORD worker_pid = 0;
  DWORD publication_sequence = 0;
  bool publication_seen = false;
  bool composing = false;
  std::string mode;

  bool Consume(const ClientModePublication& publication) {
    if (publication_seen &&
        static_cast<int32_t>(publication.sequence - publication_sequence) <= 0) return false;
    // Publication may become available after the first worker reply. A
    // measured Latin worker and this client's stable hiragana snapshot
    // already establish a mismatch, even without an earlier snapshot.
    publication_seen = true;
    publication_sequence = publication.sequence;
    return publication.open && !publication.composing && !composing &&
        publication.mode == L"hiragana" && (mode == "latin" || mode == "wide-latin");
  }
};

}  // namespace ddskk::host
