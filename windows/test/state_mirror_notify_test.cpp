// GPL-3.0-or-later
// Include the real host publisher; no provider process or live UI is started.
#define wmain host_program_main
#ifndef NATIVEIME_NOTIFY_HOST_SOURCE
#define NATIVEIME_NOTIFY_HOST_SOURCE "../host/main.cpp"
#endif
#include NATIVEIME_NOTIFY_HOST_SOURCE
#undef wmain
#include "../src/local_conversion.h"

namespace {
constexpr wchar_t kEndpointClass[] = L"NeLispSumiSettingsV1";
constexpr wchar_t kMessageName[] = L"NativeIME.Sumi.StateChanged.v1";
struct Observations { volatile LONG count, invalid, strict, entered, renamed, clutter; };
Observations* observations = nullptr;
NativeStateMirror* observed_mirror = nullptr;
HANDLE observed_writer = nullptr;
UINT state_message = 0;
std::wstring endpoint_identity;
LONG same_process_text_requests = 0;
LRESULT CALLBACK SameProcessProc(HWND window, UINT message, WPARAM wp, LPARAM lp) {
  if (message == WM_GETTEXT) { ++same_process_text_requests; return 0; }
  return DefWindowProcW(window, message, wp, lp);
}
LRESULT CALLBACK EndpointProc(HWND window, UINT message, WPARAM wp, LPARAM lp) {
  if (message == state_message) {
    if (wp || lp) InterlockedIncrement(&observations->invalid);
    if (observations->strict) {
      const LONG sequence = observed_mirror->sequence;
      const DWORD acquired = WaitForSingleObject(observed_writer, 0);
      if ((sequence & 1) || acquired != WAIT_OBJECT_0 ||
          std::strncmp(observed_mirror->line, "STATE ", 6) ||
          !std::memchr(observed_mirror->line, 0, sizeof(observed_mirror->line)))
        InterlockedIncrement(&observations->invalid);
      if (acquired == WAIT_OBJECT_0) ReleaseMutex(observed_writer);
    }
    InterlockedIncrement(&observations->count);
    return 0;
  }
  if (message == WM_APP + 1) { InterlockedExchange(&observations->entered, 1); Sleep(300); return 0; }
  if (message == WM_APP + 2) {
    SetWindowTextW(window, (endpoint_identity + (wp ? L"-renamed" : L"")).c_str());
    InterlockedExchange(&observations->renamed, wp ? 1 : 0);
    return 0;
  }
  if (message == WM_APP + 3) {
    for (unsigned n = 0; n != 32; ++n)
      CreateWindowExW(0, kEndpointClass, (endpoint_identity + L"-clutter-" + std::to_wstring(n)).c_str(), 0,
          0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
    InterlockedExchange(&observations->clutter, 1);
    return 0;
  }
  if (message == WM_CLOSE) { DestroyWindow(window); PostQuitMessage(0); return 0; }
  return DefWindowProcW(window, message, wp, lp);
}
int RunEndpoint(const wchar_t* identity, const wchar_t* pipe, const wchar_t* control) {
  endpoint_identity = identity;
  HANDLE mapping = OpenFileMappingW(FILE_MAP_WRITE, FALSE, control);
  observations = static_cast<Observations*>(MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, sizeof(Observations)));
  HANDLE mirror = OpenFileMappingW(FILE_MAP_READ, FALSE, NativeStateMirrorName(pipe).c_str());
  observed_mirror = static_cast<NativeStateMirror*>(MapViewOfFile(mirror, FILE_MAP_READ, 0, 0, sizeof(NativeStateMirror)));
  observed_writer = OpenMutexW(SYNCHRONIZE | MUTEX_MODIFY_STATE, FALSE, (NativeStateMirrorName(pipe) + L"-writer").c_str());
  state_message = RegisterWindowMessageW(kMessageName);
  WNDCLASSW cls{}; cls.lpfnWndProc = EndpointProc; cls.lpszClassName = kEndpointClass;
  RegisterClassW(&cls);
  HWND window = CreateWindowExW(0, kEndpointClass, identity, 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
  HANDLE ready = OpenEventW(EVENT_MODIFY_STATE, FALSE, (std::wstring(control) + L"-ready").c_str());
  if (!window || !observations || !observed_mirror || !observed_writer || !ready) return 2;
  SetEvent(ready); CloseHandle(ready);
  MSG message{}; while (GetMessageW(&message, nullptr, 0, 0) > 0) DispatchMessageW(&message);
  UnmapViewOfFile(observations); UnmapViewOfFile(observed_mirror);
  CloseHandle(mapping); CloseHandle(mirror); CloseHandle(observed_writer);
  return 0;
}
struct Endpoint {
  std::wstring identity, pipe, control;
  HANDLE mapping = nullptr, ready = nullptr;
  Observations* view = nullptr;
  PROCESS_INFORMATION process{};
  HWND window = nullptr;
  Endpoint(std::wstring id, std::wstring p, std::wstring name) : identity(std::move(id)), pipe(std::move(p)), control(std::move(name)) {
    mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(Observations), control.c_str());
    view = static_cast<Observations*>(MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, sizeof(Observations)));
    ready = CreateEventW(nullptr, TRUE, FALSE, (control + L"-ready").c_str());
  }
  bool Start() {
    *view = {}; view->strict = 1; ResetEvent(ready);
    wchar_t executable[32768]{}; GetModuleFileNameW(nullptr, executable, _countof(executable));
    std::wstring command = L"\"" + std::wstring(executable) + L"\" --endpoint \"" + identity + L"\" \"" + pipe + L"\" \"" + control + L"\"";
    STARTUPINFOW startup{}; startup.cb = sizeof(startup); startup.dwFlags = STARTF_USESHOWWINDOW; startup.wShowWindow = SW_HIDE;
    if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process)) return false;
    if (WaitForSingleObject(ready, 3000) != WAIT_OBJECT_0) return false;
    window = FindWindowExW(HWND_MESSAGE, nullptr, kEndpointClass, identity.c_str());
    return window != nullptr;
  }
  void Stop() {
    if (!process.hProcess) return;
    PostMessageW(window, WM_CLOSE, 0, 0);
    if (WaitForSingleObject(process.hProcess, 3000) != WAIT_OBJECT_0) {
      // Only this fixture's exact owned child can be terminated.
      TerminateProcess(process.hProcess, 3); WaitForSingleObject(process.hProcess, 1000);
    }
    CloseHandle(process.hThread); CloseHandle(process.hProcess); process = {}; window = nullptr;
  }
  ~Endpoint() { Stop(); if (view) UnmapViewOfFile(view); if (mapping) CloseHandle(mapping); if (ready) CloseHandle(ready); }
};
bool WaitCount(Observations* view, LONG value) {
  const auto deadline = GetTickCount64() + 1000;
  while (view->count < value && GetTickCount64() < deadline) Sleep(1);
  return view->count >= value;
}
void BenchmarkPublisher(const char* label) {
  constexpr size_t samples = 10000;
  std::vector<double> elapsed(samples);
  LARGE_INTEGER frequency{}; QueryPerformanceFrequency(&frequency);
  const std::string states[] = {"STATE bench-a 0 -1 - - -1 -", "STATE bench-b 0 -1 - - -1 -"};
  for (size_t n = 0; n != 256; ++n) PublishStateMirror(states[n & 1]);
  double sum = 0;
  for (size_t n = 0; n != samples; ++n) {
    LARGE_INTEGER begin{}, end{}; QueryPerformanceCounter(&begin);
    PublishStateMirror(states[n & 1]);
    QueryPerformanceCounter(&end);
    elapsed[n] = 1000000.0 * static_cast<double>(end.QuadPart - begin.QuadPart) / frequency.QuadPart;
    sum += elapsed[n];
  }
  std::sort(elapsed.begin(), elapsed.end());
  std::printf("NOTIFY_BENCH scenario=%s samples=%zu mean_us=%.3f p50_us=%.3f p95_us=%.3f max_us=%.3f\n",
      label, samples, sum / samples, elapsed[samples / 2], elapsed[samples * 95 / 100], elapsed.back());
}
}
int wmain(int argc, wchar_t** argv) {
  if (argc == 5 && std::wcscmp(argv[1], L"--endpoint") == 0) return RunEndpoint(argv[2], argv[3], argv[4]);
  int checks = 0, failures = 0;
  const auto check = [&](bool value, const char* name) { ++checks; if (!value) { ++failures; std::fprintf(stderr, "FAIL %s\n", name); } };
  const auto suffix = std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
  const auto identity = L"Software\\NativeIME-Tests\\notify-" + suffix;
  const auto pipe = L"\\\\.\\pipe\\nativeime-notify-" + suffix;
  SetEnvironmentVariableW(L"NATIVEIME_REGISTRY_KEY", identity.c_str());
  SetEnvironmentVariableW(L"DDSKK_PIPE_NAME", pipe.c_str());
  SetEnvironmentVariableW(L"DDSKK_SKKSERV_ENABLE", L"0");
  wchar_t temp[32768]{}; GetTempPathW(_countof(temp), temp);
  const auto directory = std::filesystem::path(temp) / (L"nativeime-notify-" + suffix);
  std::filesystem::create_directories(directory);
  SetEnvironmentVariableW(L"LOCALAPPDATA", directory.c_str());
  InitializeStateMirror(pipe);
  check(g_state_view && g_state_owner && g_state_writer, "private mirror initialized");
  if (!g_state_view || !g_state_owner || !g_state_writer) return 2;
  auto started = GetTickCount64();
  PublishStateMirror("STATE hiragana 0 -1 - - -1 -");
  check(GetTickCount64() - started < 100 && !(g_state_view->sequence & 1), "missing endpoint preserves completed nonblocking publication");
  WNDCLASSW same_process_class{}; same_process_class.lpfnWndProc = SameProcessProc; same_process_class.lpszClassName = kEndpointClass;
  RegisterClassW(&same_process_class);
  HWND same_process_window = CreateWindowExW(0, kEndpointClass, identity.c_str(), 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
  Sleep(280); PublishStateMirror("STATE same-process 0 -1 - - -1 -");
  check(same_process_window && same_process_text_requests == 0, "same-process endpoint is skipped before synchronous text retrieval");
  check(!(g_state_view->sequence & 1) && std::strstr(g_state_view->line, "same-process"), "same-process endpoint retains completed mirror fallback");
  DestroyWindow(same_process_window);
  Endpoint foreign(identity + L"-foreign", pipe, L"Local\\notify-foreign-" + suffix);
  check(foreign.Start(), "foreign private endpoint starts");
  Endpoint matching(identity, pipe, L"Local\\notify-match-" + suffix);
  check(matching.Start(), "matching private endpoint starts");
  Sleep(280); // Bounded discovery backoff after the deliberate absent endpoint.
  PublishStateMirror("STATE katakana 0 -1 - - -1 -");
  check(WaitCount(matching.view, 1), "actual host publication wakes matching endpoint");
  check(matching.view->invalid == 0, "posted host state is complete even and writer released with zero payload");
  check(foreign.view->count == 0, "foreign registry identity receives nothing");
  const LONG stable = matching.view->count;
  PublishStateMirror("STATE katakana 0 -1 - - -1 -"); Sleep(30);
  check(matching.view->count == stable, "unchanged host payload does not notify");
  PostMessageW(matching.window, WM_APP + 2, 1, 0);
  for (unsigned n = 0; n != 500 && !matching.view->renamed; ++n) Sleep(1);
  PublishStateMirror("STATE renamed 0 -1 - - -1 -"); Sleep(30);
  check(matching.view->renamed && matching.view->count == stable, "cached handle with foreign title receives nothing");
  PostMessageW(matching.window, WM_APP + 2, 0, 0);
  for (unsigned n = 0; n != 500 && matching.view->renamed; ++n) Sleep(1);
  Sleep(280);
  PublishStateMirror("STATE katakana 0 -1 - - -1 -");
  check(WaitCount(matching.view, stable + 1), "title identity restoration recovers after bounded retry");
  const LONG restored = matching.view->count;
  g_state_owner->local_owner = GetCurrentProcessId(); g_state_owner->requested_owner = 7;
  PublishStateMirror("STATE refused 0 -1 - - -1 -"); Sleep(30);
  check(matching.view->count == restored && std::strstr(g_state_view->line, "katakana"), "host ownership refusal does not notify or replace payload");
  g_state_owner->local_owner = 0; g_state_owner->requested_owner = 0;
  {
    ddskk::local::Store store; store.Start();
    ddskk::EngineState state; state.mode = L"hiragana"; state.composition_start = -1;
    bool published = false;
    for (unsigned n = 0; n != 200 && !published; ++n) { published = store.PublishState(state); if (!published) Sleep(5); }
    check(published && WaitCount(matching.view, restored + 1), "actual Store publication wakes endpoint");
    const LONG local_stable = matching.view->count;
    check(matching.view->invalid == 0, "Store posts only complete even unlocked state");
    check(store.PublishState(state), "unchanged Store publication succeeds"); Sleep(30);
    check(matching.view->count == local_stable, "unchanged Store payload does not notify");
    InterlockedExchange(&g_state_owner->requested_owner, 12345);
    state.mode = L"ascii";
    check(store.PublishState(state, false), "superseded Store retry succeeds harmlessly"); Sleep(30);
    check(matching.view->count == local_stable, "refused Store ownership does not notify");
    store.Stop(); store.ReleaseState();
  }
  g_state_owner->local_owner = 0; g_state_owner->requested_owner = 0;
  matching.Stop(); check(matching.Start(), "endpoint restarts");
  Sleep(280);
  PublishStateMirror("STATE restarted 0 -1 - - -1 -");
  check(WaitCount(matching.view, 1), "cached endpoint recovers after destroy and recreate");
  matching.view->strict = 0;
  PostMessageW(matching.window, WM_APP + 1, 0, 0);
  for (unsigned n = 0; n != 500 && !matching.view->entered; ++n) Sleep(1);
  started = GetTickCount64();
  for (unsigned n = 0; n != 20000; ++n) PublishStateMirror("STATE flood " + std::to_string(n) + " -1 - - -1 -");
  check(GetTickCount64() - started < 2000, "flood remains bounded while endpoint is unresponsive");
  Sleep(350);
  const auto concurrent_before = matching.view->count;
  std::vector<std::thread> publishers;
  for (unsigned t = 0; t != 4; ++t) publishers.emplace_back([t] { for (unsigned n = 0; n != 1000; ++n) PublishStateMirror("STATE concurrent " + std::to_string(t * 1000 + n) + " -1 - - -1 -"); });
  for (auto& publisher : publishers) publisher.join();
  Sleep(300); PublishStateMirror("STATE final 0 -1 - - -1 -");
  check(WaitCount(matching.view, concurrent_before + 1) && !(g_state_view->sequence & 1), "concurrent host publishers safely complete and wake receiver");
  check(matching.view->invalid == 0 && foreign.view->count == 0, "flood and concurrent sends preserve zero payload and identity isolation");
  PostMessageW(foreign.window, WM_APP + 3, 0, 0);
  for (unsigned n = 0; n != 500 && !foreign.view->clutter; ++n) Sleep(1);
  const auto endpoint_rank = [&] {
    HWND window = nullptr;
    for (unsigned rank = 1; rank <= 100; ++rank) {
      window = FindWindowExW(HWND_MESSAGE, window, kEndpointClass, nullptr);
      if (!window) break;
      if (window == matching.window) return rank;
    }
    return 0u;
  };
  if (endpoint_rank() <= 16) { matching.Stop(); matching.Start(); matching.view->strict = 0; }
  check(foreign.view->clutter && endpoint_rank() > 16, "matching endpoint sits beyond first bounded discovery page");
  // Reset only this fixture's initialized context; calls still use the actual
  // production host publisher and notifier, without substituting either body.
  g_state_notifier = std::make_unique<NativeStateMirrorNotifier>(identity);
  const LONG paged_before = matching.view->count;
  PublishStateMirror("STATE page-first 0 -1 - - -1 -"); Sleep(30);
  check(matching.view->count == paged_before, "first bounded scan does not cross its sixteen-window limit");
  for (unsigned n = 0; n != 8 && matching.view->count == paged_before; ++n) {
    Sleep(280); PublishStateMirror("STATE page-next " + std::to_string(n) + " -1 - - -1 -"); Sleep(30);
  }
  check(matching.view->count > paged_before && foreign.view->count == 0, "bounded discovery cursor advances to later matching endpoint");
  g_state_notifier = std::make_unique<NativeStateMirrorNotifier>(identity);
  PublishStateMirror("STATE cursor-before-destroy 0 -1 - - -1 -");
  foreign.Stop();
  const LONG destroyed_before = matching.view->count;
  for (unsigned n = 0; n != 4 && matching.view->count == destroyed_before; ++n) {
    Sleep(280); PublishStateMirror("STATE cursor-after-destroy " + std::to_string(n) + " -1 - - -1 -"); Sleep(30);
  }
  check(matching.view->count > destroyed_before, "destroyed discovery cursor resets and eventually wraps");
  {
    auto longest_identity = identity;
    longest_identity.append(1023 - longest_identity.size(), L'x');
    Endpoint longer_foreign(longest_identity + L"x", pipe, L"Local\\notify-boundary-" + suffix);
    check(longer_foreign.Start(), "long foreign identity endpoint starts");
    g_state_notifier = std::make_unique<NativeStateMirrorNotifier>(longest_identity);
    PublishStateMirror("STATE title-boundary 0 -1 - - -1 -"); Sleep(30);
    check(longer_foreign.view->count == 0, "1023-character identity rejects longer foreign title with identical prefix");
    g_state_notifier = std::make_unique<NativeStateMirrorNotifier>(identity);
  }
  if (argc == 2 && std::wcscmp(argv[1], L"--bench") == 0) {
    BenchmarkPublisher("alive");
    matching.Stop(); BenchmarkPublisher("missing");
    check(matching.Start(), "benchmark endpoint restarts"); matching.view->strict = 0;
    Sleep(280);
    LARGE_INTEGER begin{}, end{}, frequency{}; QueryPerformanceFrequency(&frequency); QueryPerformanceCounter(&begin);
    PublishStateMirror("STATE bench-restart 0 -1 - - -1 -"); QueryPerformanceCounter(&end);
    std::printf("NOTIFY_BENCH scenario=restart-discovery samples=1 elapsed_us=%.3f\n",
        1000000.0 * static_cast<double>(end.QuadPart - begin.QuadPart) / frequency.QuadPart);
    check(WaitCount(matching.view, 1), "benchmark restarted endpoint recovers");
    BenchmarkPublisher("restarted");
  }
  matching.Stop(); foreign.Stop();
  UnmapViewOfFile(g_state_view); CloseHandle(g_state_map); g_state_view = nullptr;
  UnmapViewOfFile(g_state_owner); CloseHandle(g_state_owner_map); CloseHandle(g_state_writer);
  std::filesystem::remove_all(directory);
  std::printf("state mirror notify: %d checks, %d failures\n", checks, failures);
  return failures ? 1 : 0;
}
