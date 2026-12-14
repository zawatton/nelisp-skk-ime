#pragma once
#include <windows.h>
#include <cstdint>
#include <cstring>

namespace ddskk::machine_loader {
inline bool AllowedFacts(DWORD elevated, DWORD ui_access, DWORD integrity) noexcept {
  return elevated == 0 && ui_access == 0 && integrity <= SECURITY_MANDATORY_MEDIUM_RID;
}

struct NativeTokenApi {
  bool Open(HANDLE* token) noexcept { return OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, token) != FALSE; }
  bool Query(HANDLE token, TOKEN_INFORMATION_CLASS kind, void* data, DWORD capacity, DWORD* bytes) noexcept {
    return GetTokenInformation(token, kind, data, capacity, bytes) != FALSE;
  }
  void Close(HANDLE token) noexcept { CloseHandle(token); }
};

// Read only the primary process token; a thread impersonation cannot relax it.
// The fixed buffer contains both TOKEN_MANDATORY_LABEL and its single-RID SID.
template<class Api>
bool AllowedProcess(Api& api) noexcept {
  struct Lease {
    Api& api; HANDLE token = nullptr;
    ~Lease() { if (token && token != INVALID_HANDLE_VALUE) api.Close(token); }
  } lease{api};
  if (!api.Open(&lease.token) || !lease.token || lease.token == INVALID_HANDLE_VALUE) return false;
  TOKEN_ELEVATION elevation{}; DWORD bytes = 0;
  if (!api.Query(lease.token, TokenElevation, &elevation, sizeof(elevation), &bytes) ||
      bytes != sizeof(elevation)) return false;
  DWORD ui_access = 0;
  if (!api.Query(lease.token, TokenUIAccess, &ui_access, sizeof(ui_access), &bytes) ||
      bytes != sizeof(ui_access)) return false;
  alignas(TOKEN_MANDATORY_LABEL) BYTE buffer[sizeof(TOKEN_MANDATORY_LABEL) + SECURITY_MAX_SID_SIZE]{};
  if (!api.Query(lease.token, TokenIntegrityLevel, buffer, sizeof(buffer), &bytes) ||
      bytes < sizeof(TOKEN_MANDATORY_LABEL) || bytes > sizeof(buffer)) return false;
  const auto* label = reinterpret_cast<const TOKEN_MANDATORY_LABEL*>(buffer);
  const auto begin = reinterpret_cast<uintptr_t>(buffer);
  const auto sid = reinterpret_cast<uintptr_t>(label->Label.Sid);
  if (!(label->Label.Attributes & SE_GROUP_INTEGRITY) ||
      sid < begin + sizeof(TOKEN_MANDATORY_LABEL) || sid > begin + bytes ||
      begin + bytes - sid < GetSidLengthRequired(1)) return false;
  if (*GetSidSubAuthorityCount(label->Label.Sid) != 1 || !IsValidSid(label->Label.Sid)) return false;
  const SID_IDENTIFIER_AUTHORITY mandatory = SECURITY_MANDATORY_LABEL_AUTHORITY;
  if (std::memcmp(GetSidIdentifierAuthority(label->Label.Sid), &mandatory, sizeof(mandatory))) return false;
  return AllowedFacts(elevation.TokenIsElevated, ui_access, *GetSidSubAuthority(label->Label.Sid, 0));
}

inline bool CurrentProcessAllowed() noexcept {
  NativeTokenApi api;
  return AllowedProcess(api);
}
}  // namespace ddskk::machine_loader
