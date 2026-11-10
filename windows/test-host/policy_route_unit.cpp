// Exercise the production adapter with an owned fake HP2 child, without an engine.
#include <windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cwctype>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "../src/registry_settings.h"
std::atomic<bool> g_stopping{false};
std::mutex log_mutex;
std::vector<std::string> events;
void LogEvent(const std::string& text) { std::lock_guard lock(log_mutex); events.push_back(text); }
void Close(HANDLE& handle) { if (handle) CloseHandle(handle); handle = nullptr; }
bool WriteAll(HANDLE handle, const std::string& value) {
  DWORD written = 0; return WriteFile(handle, value.data(), DWORD(value.size()), &written, nullptr) && written == value.size();
}
#include "../host/policy_bundle.h"
#include "../host/native_adapter.h"

namespace native_adapter {
struct ShadowPolicyTest {
  static int Child(int argc, wchar_t** argv) {
    wchar_t route[32]{}; GetEnvironmentVariableW(L"DDSKK_TEST_POLICY_ROUTE", route, 32);
    BOOL owned = FALSE; IsProcessInJob(GetCurrentProcess(), nullptr, &owned);
    const bool args = std::wstring(route) == L"native" ? argc == 1 :
        argc == 3 && std::wstring(argv[1]) == L"--load" && std::wstring(argv[2]) == L"engine/host-policy.el";
    wchar_t extra[32]{}; GetEnvironmentVariableW(L"DDSKK_TEST_EXTRA_HANDLE", extra, 32);
    DWORD flags = 0;
    const bool leaked = GetHandleInformation(reinterpret_cast<HANDLE>(_wcstoui64(extra, nullptr, 10)), &flags);
    bool qualified = true;
    if (GetEnvironmentVariableW(L"DDSKK_TEST_VALIDATE_SELECTION", extra, 32)) {
      wchar_t current[32768]{}, image[32768]{};
      GetCurrentDirectoryW(32768, current); GetModuleFileNameW(nullptr, image, 32768);
      qualified = !ShadowPolicy::SelectedExecutable().empty() &&
          policy_bundle::Compatible(image, current, ShadowPolicy::SelectedExecutable());
    }
    if (!WriteAll(GetStdHandle(STD_OUTPUT_HANDLE), owned && args && !leaked && qualified ? "HP2 READY\n" : "BAD CHILD CONTRACT\n")) return 2;
    std::string line;
    for (;;) {
      char ch; DWORD read = 0;
      if (!ReadFile(GetStdHandle(STD_INPUT_HANDLE), &ch, 1, &read, nullptr) || read != 1) return 0;
      if (ch != '\n') { line += ch; continue; }
      if (line.size() != 22 || !line.starts_with("HP2Q")) return 3;
      const auto reply = "HP2R" + line.substr(4, 11) + ShadowPolicy::Digits(line[15] == 34 ? 2 : 0, 3) + "\n";
      if (!WriteAll(GetStdHandle(STD_OUTPUT_HANDLE), reply)) return 4;
      line.clear();
    }
  }
  static int Run() {
    int checks = 0, failures = 0;
    auto check = [&](bool pass, const char* name) { ++checks; if (!pass) { ++failures; std::printf("FAIL %s\n", name); } };
    auto logged = [](const std::string& token) {
      std::lock_guard lock(log_mutex);
      return std::any_of(events.begin(), events.end(), [&](const auto& event) { return event.find(token) != std::string::npos; });
    };
    auto wait = [](auto predicate) {
      const auto end = GetTickCount64() + 6000;
      while (GetTickCount64() < end) { if (predicate()) return true; Sleep(10); }
      return false;
    };
    wchar_t self_buffer[32768]{}; GetModuleFileNameW(nullptr, self_buffer, 32768);
    const std::wstring self(self_buffer);
    auto root = std::filesystem::path(self).parent_path() / (L"route-" + std::to_wstring(GetCurrentProcessId()));
    std::filesystem::create_directories(root / "engine");
    std::ofstream(root / "engine/host-policy.el") << "canonical test fixture";
    const auto registry = L"Software\\NativeIME-test-route-" + std::to_wstring(GetCurrentProcessId());
    SetEnvironmentVariableW(L"NATIVEIME_REGISTRY_KEY", registry.c_str());
    SetEnvironmentVariableW(L"DDSKK_HOST_BUNDLE_MANIFEST", nullptr);
    SetEnvironmentVariableW(L"DDSKK_HOST_POLICY_EXECUTABLE", nullptr);
    check(ShadowPolicy::SelectedExecutable().empty(), "absent selection is legacy");
    check(ShadowPolicy::ValidExecutable(self), "absolute executable accepted");
    check(!ShadowPolicy::ValidExecutable(L"fake.exe"), "relative rejected");
    check(!ShadowPolicy::ValidExecutable(self + L" --load evil"), "command rejected");
    check(!ShadowPolicy::ValidExecutable(L"\"" + self + L"\""), "quoted command rejected");
    check(!ShadowPolicy::ValidExecutable(self + L"\n"), "control character rejected");
    HKEY key = nullptr; RegCreateKeyExW(HKEY_CURRENT_USER, registry.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr);
    const std::wstring registered = (root / "registry.exe").wstring();
    RegSetValueExW(key, L"HostPolicyExecutable", 0, REG_SZ, reinterpret_cast<const BYTE*>(registered.c_str()), DWORD((registered.size()+1)*2));
    check(ShadowPolicy::SelectedExecutable() == registered, "registry selection");
    SetEnvironmentVariableW(L"DDSKK_HOST_POLICY_EXECUTABLE", self.c_str());
    check(ShadowPolicy::SelectedExecutable() == self, "environment overrides registry");
    RegCloseKey(key); RegDeleteTreeW(HKEY_CURRENT_USER, registry.c_str());
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE extra = CreateEventW(&sa, TRUE, FALSE, nullptr);
    SetEnvironmentVariableW(L"DDSKK_TEST_EXTRA_HANDLE", std::to_wstring(reinterpret_cast<uintptr_t>(extra)).c_str());
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{}; limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    check(SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits)), "job established");
    for (bool native : {false, true}) {
      SetEnvironmentVariableW(L"DDSKK_TEST_POLICY_ROUTE", native ? L"native" : L"legacy");
      ShadowPolicy policy; policy.runtime_ = self; policy.repository_ = root.wstring(); policy.job_ = job;
      if (native) policy.policy_executable_ = self;
      std::string ready;
      check(policy.Launch() && policy.Line(ready, 2000) && ready == "HP2 READY", native ? "native argv and inheritance" : "legacy argv and inheritance");
      policy.Retire();
    }
    auto manifest = [&](bool native) {
      std::string text = std::string("schema=") + (native ? "2" : "1") + "\ncontract=engine-host-v1\npolicy_ipc=HP2\nmode=policy\n";
      text += "host_sha256=" + policy_bundle::Sha256(self) + "\nruntime_sha256=" + policy_bundle::Sha256(self);
      text += "\npolicy_sha256=" + policy_bundle::Sha256((root / "engine/host-policy.el").wstring()) + "\n";
      if (native) text += "policy_executable_sha256=" + policy_bundle::Sha256(self) + "\npolicy_build_receipt_sha256=" + policy_bundle::Sha256(policy_bundle::BuildReceipt(self)) + "\n";
      std::ofstream(root / "bundle.manifest", std::ios::binary) << text;
    };
    std::ofstream(policy_bundle::BuildReceipt(self)) << "test build identity";
    SetEnvironmentVariableW(L"DDSKK_HOST_BUNDLE_MANIFEST", (root / "bundle.manifest").c_str());
    manifest(false);
    check(policy_bundle::Compatible(self, root.wstring()), "schema1 legacy");
    check(!policy_bundle::Compatible(self, root.wstring(), self), "schema1 cannot qualify native");
    manifest(true);
    check(policy_bundle::Compatible(self, root.wstring(), self), "schema2 native");
    check(!policy_bundle::Compatible(self, root.wstring()), "schema2 cannot qualify legacy");
    RegCreateKeyExW(HKEY_CURRENT_USER, registry.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr);
    auto registry_string = [&](const wchar_t* name, const std::wstring& value) {
      RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()), DWORD((value.size()+1)*sizeof(wchar_t)));
    };
    registry_string(L"HostPolicyExecutable", self);
    registry_string(L"HostPolicyBundleManifest", (root / "bundle.manifest").wstring());
    SetEnvironmentVariableW(L"DDSKK_HOST_POLICY_EXECUTABLE", nullptr);
    SetEnvironmentVariableW(L"DDSKK_HOST_BUNDLE_MANIFEST", nullptr);
    SetEnvironmentVariableW(L"DDSKK_HOST_POLICY_SHADOW", L"1");
    SetEnvironmentVariableW(L"DDSKK_TEST_VALIDATE_SELECTION", L"1");
    {
      ShadowPolicy persistent; persistent.Start(self, root.wstring(), job);
      check(wait([&] { std::lock_guard lock(persistent.mutex_); return persistent.healthy_; }), "fresh child registry-only executable and bundle");
      persistent.Stop();
    }
    SetEnvironmentVariableW(L"DDSKK_TEST_VALIDATE_SELECTION", nullptr);
    SetEnvironmentVariableW(L"DDSKK_HOST_BUNDLE_MANIFEST", (root / "missing.manifest").c_str());
    check(!policy_bundle::Compatible(self, root.wstring(), self), "manifest environment overrides persistent value");
    SetEnvironmentVariableW(L"DDSKK_HOST_BUNDLE_MANIFEST", nullptr);
    registry_string(L"HostPolicyBundleManifest", (root / "missing.manifest").wstring());
    check(!policy_bundle::Compatible(self, root.wstring(), self), "corrupt persistent manifest falls back");
    registry_string(L"HostPolicyBundleManifest", (root / "bundle.manifest").wstring());
    const wchar_t embedded[] = L"valid\0hidden";
    RegSetValueExW(key, L"HostPolicyBundleManifest", 0, REG_SZ, reinterpret_cast<const BYTE*>(embedded), sizeof(embedded));
    check(!policy_bundle::Compatible(self, root.wstring(), self), "embedded NUL persistent manifest rejected");
    RegCloseKey(key); RegDeleteTreeW(HKEY_CURRENT_USER, registry.c_str());
    SetEnvironmentVariableW(L"DDSKK_HOST_BUNDLE_MANIFEST", (root / "bundle.manifest").c_str());
    std::ofstream(policy_bundle::BuildReceipt(self), std::ios::app) << "corrupt";
    check(!policy_bundle::Compatible(self, root.wstring(), self), "independent receipt corruption");
    manifest(true);
    const auto missing = (root / "missing.exe").wstring();
    check(!policy_bundle::Compatible(self, root.wstring(), missing), "selected missing image rejected");
    SetEnvironmentVariableW(L"DDSKK_HOST_BUNDLE_MANIFEST", nullptr);
    SetEnvironmentVariableW(L"DDSKK_HOST_POLICY_EXECUTABLE", missing.c_str());
    SetEnvironmentVariableW(L"DDSKK_TEST_POLICY_ROUTE", L"native");
    SetEnvironmentVariableW(L"DDSKK_HOST_POLICY_SHADOW", L"1");
    for (const auto* name : {L"SOURCES", L"CACHE", L"RESTART", L"PUBLICATION", L"LEARNING"})
      SetEnvironmentVariableW((std::wstring(L"DDSKK_HOST_POLICY_") + name).c_str(), std::wstring(name) == L"SOURCES" ? L"1" : L"0");
    ShadowPolicy policy; policy.Start(self, root.wstring(), job);
    Observation value{PolicyKind::Sources, 0, 0, 1, 1, 0, 1};
    check(policy.Enabled() && policy.Decide(value) == 1, "missing selected route uses native fallback");
    check(wait([&] { return logged("policy-launch-failed selected=native-hp2 executed=none"); }), "missing route logged");
    check(CopyFileW(self.c_str(), missing.c_str(), TRUE), "recover selected image");
    check(wait([&] { return policy.Decide(value) == 2; }), "recovered route supplies cached authority");
    check(logged("executed=native-hp2") && logged("policy-ready"), "executed route explicit");
    policy.Stop();
    check(policy.decisions_.empty() && !policy.healthy_, "retirement clears cached authority");
    Close(extra); Close(job);
    std::filesystem::remove(policy_bundle::BuildReceipt(self));
    std::filesystem::remove_all(root);
    std::printf("policy route unit: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
  }
};
}
int wmain(int argc, wchar_t** argv) {
  wchar_t child[32]{};
  // The child is distinguished by its inherited route fixture. The parent
  // clears that fixture initially and sets it only before owned launches.
  if (GetEnvironmentVariableW(L"DDSKK_TEST_POLICY_ROUTE", child, 32))
    return native_adapter::ShadowPolicyTest::Child(argc, argv);
  return native_adapter::ShadowPolicyTest::Run();
}
