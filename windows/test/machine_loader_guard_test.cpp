#include "machine_loader_guard.h"
#include "guids.h"
#include <msctf.h>
#include <initializer_list>
#include <cstdio>
#include <cstdlib>

namespace {
unsigned checks = 0;
void Check(bool value) { if (!value) { std::puts("FAIL machine loader token guard"); std::exit(1); } ++checks; }
struct Api {
  DWORD elevated = 0, ui = 0, integrity = SECURITY_MANDATORY_MEDIUM_RID;
  bool open = true, short_size = false, invalid_sid = false, outside_sid = false, wrong_authority = false;
  bool excessive_size = false, extra_rid = false;
  TOKEN_INFORMATION_CLASS failure = TokenUser;
  unsigned closed = 0;
  bool Open(HANDLE* token) noexcept { if (!open) return false; *token = reinterpret_cast<HANDLE>(1); return true; }
  void Close(HANDLE) noexcept { ++closed; }
  bool Query(HANDLE, TOKEN_INFORMATION_CLASS kind, void* data, DWORD capacity, DWORD* bytes) noexcept {
    if (kind == failure) return false;
    if (kind == TokenElevation) {
      static_cast<TOKEN_ELEVATION*>(data)->TokenIsElevated = elevated; *bytes = sizeof(TOKEN_ELEVATION);
    } else if (kind == TokenUIAccess) {
      *static_cast<DWORD*>(data) = ui; *bytes = sizeof(DWORD);
    } else {
      Check(kind == TokenIntegrityLevel && capacity >= sizeof(TOKEN_MANDATORY_LABEL) + GetSidLengthRequired(1));
      auto* label = static_cast<TOKEN_MANDATORY_LABEL*>(data);
      label->Label.Sid = static_cast<BYTE*>(data) + sizeof(TOKEN_MANDATORY_LABEL);
      SID_IDENTIFIER_AUTHORITY authority = SECURITY_MANDATORY_LABEL_AUTHORITY;
      if (wrong_authority) authority.Value[5] = 5;
      InitializeSid(label->Label.Sid, &authority, 1);
      *GetSidSubAuthority(label->Label.Sid, 0) = integrity;
      label->Label.Attributes = SE_GROUP_INTEGRITY;
      if (invalid_sid) static_cast<SID*>(label->Label.Sid)->Revision = 0;
      if (extra_rid) static_cast<SID*>(label->Label.Sid)->SubAuthorityCount = 2;
      if (outside_sid) label->Label.Sid = static_cast<BYTE*>(data) + capacity;
      *bytes = sizeof(TOKEN_MANDATORY_LABEL) + GetSidLengthRequired(1);
      if (excessive_size) *bytes = capacity + 1;
    }
    if (short_size) *bytes = 0;
    return true;
  }
};
bool RealPrivilegedProcess() {
  // A query failure is not evidence that this is a genuinely privileged host.
  HANDLE token = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
  TOKEN_ELEVATION elevated{}; DWORD ui = 0, bytes = 0;
  alignas(TOKEN_MANDATORY_LABEL) BYTE buffer[sizeof(TOKEN_MANDATORY_LABEL) + SECURITY_MAX_SID_SIZE]{};
  const bool read = GetTokenInformation(token, TokenElevation, &elevated, sizeof(elevated), &bytes) &&
      bytes == sizeof(elevated) && GetTokenInformation(token, TokenUIAccess, &ui, sizeof(ui), &bytes) &&
      bytes == sizeof(ui) && GetTokenInformation(token, TokenIntegrityLevel, buffer, sizeof(buffer), &bytes);
  CloseHandle(token);
  if (!read || bytes < sizeof(TOKEN_MANDATORY_LABEL) || bytes > sizeof(buffer)) return false;
  const auto* label = reinterpret_cast<const TOKEN_MANDATORY_LABEL*>(buffer);
  const auto begin = reinterpret_cast<uintptr_t>(buffer);
  const auto sid = reinterpret_cast<uintptr_t>(label->Label.Sid);
  if (!(label->Label.Attributes & SE_GROUP_INTEGRITY) ||
      sid < begin + sizeof(TOKEN_MANDATORY_LABEL) || sid > begin + bytes ||
      begin + bytes - sid < GetSidLengthRequired(1)) return false;
  if (*GetSidSubAuthorityCount(label->Label.Sid) != 1 || !IsValidSid(label->Label.Sid)) return false;
  const SID_IDENTIFIER_AUTHORITY mandatory = SECURITY_MANDATORY_LABEL_AUTHORITY;
  if (std::memcmp(GetSidIdentifierAuthority(label->Label.Sid), &mandatory, sizeof(mandatory))) return false;
  return elevated.TokenIsElevated != 0 || ui != 0 ||
      *GetSidSubAuthority(label->Label.Sid, 0) > SECURITY_MANDATORY_MEDIUM_RID;
}
int DeniedActivation(const wchar_t* path) {
  if (!RealPrivilegedProcess()) {
    std::puts("REFUSE activation-denied requires a disallowed primary process token"); return 2;
  }
  if (GetModuleHandleW(L"ddskk-ime-core.dll")) return 3;
  HMODULE module = LoadLibraryExW(path, nullptr,
      LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
  if (!module) return 4;
  using Entry = HRESULT(WINAPI*)(REFCLSID, REFIID, void**);
  auto entry = reinterpret_cast<Entry>(GetProcAddress(module, "DllGetClassObject"));
  IClassFactory* factory = nullptr; ITfTextInputProcessor* tip = nullptr;
  HRESULT hr = entry ? entry(CLSID_DdskkTextService, IID_IClassFactory,
      reinterpret_cast<void**>(&factory)) : E_NOINTERFACE;
  if (SUCCEEDED(hr)) hr = factory->CreateInstance(nullptr, IID_ITfTextInputProcessor,
      reinterpret_cast<void**>(&tip));
  bool passed = false;
  if (tip && !GetModuleHandleW(L"ddskk-ime-core.dll")) {
    hr = tip->Activate(nullptr, 0);
    passed = hr == E_ACCESSDENIED && !GetModuleHandleW(L"ddskk-ime-core.dll");
  }
  if (tip) tip->Release(); if (factory) factory->Release(); FreeLibrary(module);
  std::printf("%s actual denied activation hr=%08lx core_loaded=%u\n",
      passed ? "PASS" : "FAIL", static_cast<unsigned long>(hr),
      GetModuleHandleW(L"ddskk-ime-core.dll") ? 1u : 0u);
  return passed ? 0 : 5;
}
}
int wmain(int argc, wchar_t** argv) {
  if (argc == 3 && !wcscmp(argv[1], L"--activation-denied")) return DeniedActivation(argv[2]);
  if (argc != 1) return 2;
  using namespace ddskk::machine_loader;
  Check(AllowedFacts(0, 0, SECURITY_MANDATORY_UNTRUSTED_RID));
  Check(AllowedFacts(0, 0, SECURITY_MANDATORY_LOW_RID));
  Check(AllowedFacts(0, 0, SECURITY_MANDATORY_MEDIUM_RID));
  Check(!AllowedFacts(1, 0, SECURITY_MANDATORY_MEDIUM_RID));
  Check(!AllowedFacts(0, 1, SECURITY_MANDATORY_MEDIUM_RID));
  for (DWORD level : {DWORD(SECURITY_MANDATORY_MEDIUM_PLUS_RID), DWORD(SECURITY_MANDATORY_HIGH_RID), DWORD(SECURITY_MANDATORY_SYSTEM_RID), DWORD(MAXDWORD)})
    Check(!AllowedFacts(0, 0, level));
  Api normal; Check(AllowedProcess(normal) && normal.closed == 1);
  Api denied; denied.open = false; Check(!AllowedProcess(denied) && denied.closed == 0);
  for (auto failure : {TokenElevation, TokenUIAccess, TokenIntegrityLevel}) {
    Api failed; failed.failure = failure; Check(!AllowedProcess(failed) && failed.closed == 1);
  }
  Api short_data; short_data.short_size = true; Check(!AllowedProcess(short_data) && short_data.closed == 1);
  Api invalid; invalid.invalid_sid = true; Check(!AllowedProcess(invalid) && invalid.closed == 1);
  Api outside; outside.outside_sid = true; Check(!AllowedProcess(outside) && outside.closed == 1);
  Api authority; authority.wrong_authority = true; Check(!AllowedProcess(authority) && authority.closed == 1);
  Api excessive; excessive.excessive_size = true; Check(!AllowedProcess(excessive) && excessive.closed == 1);
  Api extra; extra.extra_rid = true; Check(!AllowedProcess(extra) && extra.closed == 1);
  std::printf("PASS machine loader token facts, query failures and SID bounds; checks=%u actual_allowed=%u\n",
      checks, CurrentProcessAllowed() ? 1u : 0u);
}
