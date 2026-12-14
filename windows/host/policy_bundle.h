// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <wincrypt.h>
#include <filesystem>

namespace policy_bundle {
// Nonempty environment overrides persistent private/live configuration. Return
// a failing path for malformed values rather than falling back to another route.
inline std::wstring SelectedPath(const wchar_t* environment, const wchar_t* registry) {
  wchar_t value[32768]{};
  const DWORD length = GetEnvironmentVariableW(environment, value, 32768);
  if (length) return length < 32768 ? std::wstring(value) : std::wstring(L"<overlong>");
  DWORD bytes = sizeof(value);
  const auto result = RegGetValueW(HKEY_CURRENT_USER, NativeImeRegistryKey().c_str(),
      registry, RRF_RT_REG_SZ, nullptr, value, &bytes);
  if (result == ERROR_FILE_NOT_FOUND || result == ERROR_PATH_NOT_FOUND) return {};
  if (result != ERROR_SUCCESS || bytes != (wcslen(value) + 1) * sizeof(wchar_t))
    return L"<invalid-registry-value>";
  return value;
}
inline std::string Sha256(const std::wstring& path) {
  HCRYPTPROV provider = 0; HCRYPTHASH hash = 0;
  if (!CryptAcquireContextW(&provider, nullptr, nullptr, PROV_RSA_AES,
                            CRYPT_VERIFYCONTEXT)) return {};
  std::string result;
  if (CryptCreateHash(provider, CALG_SHA_256, 0, 0, &hash)) {
    std::ifstream input(path, std::ios::binary);
    char buffer[65536]; bool ok = input.is_open();
    while (ok && input.read(buffer, sizeof(buffer)).gcount()) {
      ok = CryptHashData(hash, reinterpret_cast<BYTE*>(buffer),
                         static_cast<DWORD>(input.gcount()), 0) != FALSE;
    }
    BYTE digest[32]; DWORD size = sizeof(digest);
    if (ok && input.eof() && CryptGetHashParam(hash, HP_HASHVAL, digest, &size, 0)) {
      constexpr char hex[] = "0123456789abcdef";
      for (BYTE byte : digest) { result += hex[byte >> 4]; result += hex[byte & 15]; }
    }
    CryptDestroyHash(hash);
  }
  CryptReleaseContext(provider, 0); return result;
}
inline std::wstring BuildReceipt(const std::wstring& executable) {
  auto path = std::filesystem::path(executable); path.replace_extension(L".build.json");
  return path.wstring();
}
// An absent manifest preserves S1-S4 startup. A supplied incompatible bundle
// disables every managed switch before any child starts; CLI stays unchanged.
inline bool Compatible(const std::wstring& runtime, const std::wstring& repository,
                       const std::wstring& policy_executable = {}) {
  const auto path = SelectedPath(L"DDSKK_HOST_BUNDLE_MANIFEST", L"HostPolicyBundleManifest");
  if (path.empty()) return true;
  std::map<std::string, std::string> fields;
  std::ifstream input(path, std::ios::binary); std::string line;
  bool valid = input.is_open(); size_t bytes = 0;
  while (valid && std::getline(input, line)) {
    bytes += line.size(); if (bytes > 16384) { valid = false; break; }
    if (!line.empty() && line.back() == '\r') line.pop_back();
    const auto equal = line.find('=');
    if (equal == std::string::npos || !fields.emplace(line.substr(0, equal), line.substr(equal+1)).second)
      valid = false;
  }
  wchar_t executable[32768]{}; GetModuleFileNameW(nullptr, executable, 32768);
  auto matches = [&](const char* key, const std::wstring& file) {
    const auto actual = Sha256(file);
    return !actual.empty() && fields[key] == actual;
  };
  const bool interpreted = fields["schema"] == "1" && fields.size() == 7 && policy_executable.empty();
  const bool compiled = fields["schema"] == "2" && fields.size() == 9 && !policy_executable.empty() &&
      matches("policy_executable_sha256", policy_executable) &&
      matches("policy_build_receipt_sha256", BuildReceipt(policy_executable));
  valid = valid && input.eof() && (interpreted || compiled) &&
      fields["contract"] == "engine-host-v1" && fields["policy_ipc"] == "HP2" &&
      (fields["mode"] == "native" || fields["mode"] == "policy") &&
      matches("host_sha256", executable) && matches("runtime_sha256", runtime) &&
      matches("policy_sha256", (std::filesystem::path(repository) / "engine/host-policy.el").wstring());
  LogEvent(valid ? "bundle-compatible contract=engine-host-v1 ipc=HP2 schema=" + fields["schema"] :
      "policy-fallback native reason=incompatible-bundle-image-or-protocol");
  return valid && fields["mode"] == "policy";
}
}
