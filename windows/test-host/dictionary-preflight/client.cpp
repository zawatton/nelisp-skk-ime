// GPL-3.0-or-later
// Native-client transport controls and genuine-provider driver share this binary.
#include "engine_client.h"
#include <atomic>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <string>
#include <thread>

namespace {
constexpr char kState[] = "STATE candidate 3 0 0025bc0066280065e5 - 0 0066280065e5";
int controls() {
  int checks = 0;
  for (const std::string scenario : {"accepted-error", "old-host", "timeout", "session-lost", "invalid-hint", "envelope-bound", "malformed-reply", "cancel", "reply-bound"}) {
    const auto name = L"\\\\.\\pipe\\dictionary-client-" + std::to_wstring(GetCurrentProcessId()) +
        L"-" + std::to_wstring(checks);
    SetEnvironmentVariableW(L"DDSKK_PIPE_NAME", name.c_str());
    HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    std::atomic<int> requests{0}, mutations{0}, envelopes{0};
    std::thread peer([&] {
      HANDLE pipe = CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX,
          PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT, 1, 8192, 8192, 1000, nullptr);
      SetEvent(ready);
      ConnectNamedPipe(pipe, nullptr);
      bool lost = false;
      for (;;) {
        char buffer[8192]{}; DWORD read = 0, written = 0;
        if (!ReadFile(pipe, buffer, sizeof(buffer), &read, nullptr) || !read) break;
        std::string wire(buffer, read), reply;
        ++requests;
        const bool wrapped = wire.starts_with("DICTIONARY-PREPARE ");
        if (wire.find("OPEN 2") != wire.npos) reply = "OK OPEN 2";
        else if (wrapped) {
          ++envelopes;
          if (scenario == "old-host") reply = "ERR REQUEST";
          else if (scenario == "timeout" || scenario == "cancel") { Sleep(120); reply = "DICTIONARY-REPLY " + std::string(kState); }
          else if (scenario == "malformed-reply") reply = "STATE invalid";
          else if (scenario == "reply-bound") {
            std::string inner = "STATE candidate 0 0 - - 0 ";
            while (inner.size() + 6 <= 65535) inner += "000061";
            ++mutations; reply = "DICTIONARY-REPLY " + inner;
          }
          else if (scenario == "accepted-error") { ++mutations; reply = "DICTIONARY-REPLY ERR REQUEST"; }
          else if (!lost) { lost = true; reply = "DICTIONARY-REPLY ERR SESSION LOST"; }
          else { ++mutations; reply = "DICTIONARY-REPLY " + std::string(kState); }
        } else { ++mutations; reply = kState; }
        if (!WriteFile(pipe, reply.data(), static_cast<DWORD>(reply.size()), &written, nullptr)) break;
      }
      DisconnectNamedPipe(pipe); CloseHandle(pipe);
    });
    WaitForSingleObject(ready, 1000); CloseHandle(ready);
    ddskk::EngineClient client;
    std::thread cancellation;
    if (scenario == "cancel") cancellation = std::thread([&] { Sleep(25); client.CancelPendingIo(); });
    const auto started = GetTickCount64();
    const auto result = client.ConvertKeys(scenario == "envelope-bound" ? std::u32string(2200, U'a') : U"Kinou",
        scenario == "timeout" ? 30 : 1500, scenario == "invalid-hint" ? L"bad reading" :
        scenario == "envelope-bound" ? std::wstring(256, L'あ') : L"きのう");
    const auto elapsed = GetTickCount64() - started;
    const auto raw = client.last_response();
    client.Disconnect(); peer.join();
    if (cancellation.joinable()) cancellation.join();
    bool pass = false;
    if (scenario == "accepted-error") pass = !result && raw == "ERR REQUEST" && requests == 2 && mutations == 1;
    if (scenario == "old-host") pass = result && requests == 3 && mutations == 1 && envelopes == 1;
    if (scenario == "timeout") pass = !result && requests == 2 && mutations == 0 && elapsed < 100;
    if (scenario == "session-lost") pass = result && requests == 4 && mutations == 1 && envelopes == 2;
    if (scenario == "invalid-hint") pass = result && requests == 2 && envelopes == 0;
    if (scenario == "envelope-bound") pass = result && requests == 2 && envelopes == 0;
    if (scenario == "malformed-reply") pass = !result && requests == 2 && mutations == 0;
    if (scenario == "cancel") pass = !result && requests == 2 && mutations == 0 && elapsed < 100;
    if (scenario == "reply-bound") pass = result && raw.size() > 65518 && raw.size() <= 65535 && requests == 2 && mutations == 1;
    std::printf("%s requests=%d mutations=%d envelopes=%d ms=%llu %s\n", scenario.c_str(),
        requests.load(), mutations.load(), envelopes.load(), elapsed, pass ? "PASS" : "FAIL");
    if (!pass) return 1;
    ++checks;
  }
  std::printf("native dictionary controls: %d PASS\n", checks);
  return 0;
}
}
int wmain(int argc, wchar_t** argv) {
  if (argc == 2 && std::wstring(argv[1]) == L"--controls") return controls();
  if (argc != 7) return 2;
  // RESULT KEYS READING HINT TIMEOUT PREPARE
  std::u32string keys;
  for (const wchar_t* p = argv[2]; *p; ++p) keys.push_back(*p);
  ddskk::EngineClient client;
  if (std::wstring(argv[6]) == L"1" && !client.PrepareKeys(keys, 5000)) return 3;
  const auto started = std::chrono::steady_clock::now();
  const auto state = client.ConvertKeys(keys, wcstoul(argv[5], nullptr, 10),
      std::wstring(argv[4]) == L"1" ? std::wstring(argv[3]) : std::wstring{});
  const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
  std::ofstream output(argv[1]);
  output << "{\"ms\":" << ms << ",\"state\":" << (state ? "true" : "false")
      << ",\"candidateCount\":" << (state ? state->candidates.size() : 0)
      << ",\"raw\":\"" << client.last_response() << "\"}";
  return state ? 0 : (std::wstring(argv[5]) == L"30" ? 0 : 1);
}
