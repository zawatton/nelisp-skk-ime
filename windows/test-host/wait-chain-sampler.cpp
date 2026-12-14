// Read-only Windows wait-chain metadata. No suspend, attach, dump or UI calls.
#include <windows.h>
#include <tlhelp32.h>
#include <wct.h>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

struct Chain {
  BOOL ok = FALSE, cycle = FALSE;
  DWORD count = WCT_MAX_NODE_COUNT, error = 0;
  WAITCHAIN_NODE_INFO nodes[WCT_MAX_NODE_COUNT]{};
};
Chain Read(HWCT session, DWORD tid) {
  Chain c;
  c.ok = GetThreadWaitChain(session, 0, WCTP_GETINFO_ALL_FLAGS, tid,
                           &c.count, c.nodes, &c.cycle);
  if (!c.ok) c.error = GetLastError();
  return c;
}
bool Complete(const Chain& c) {
  if (!c.ok) return false;
  for (DWORD i = 0; i < c.count; ++i)
    if (c.nodes[i].ObjectStatus == WctStatusNoAccess ||
        c.nodes[i].ObjectStatus == WctStatusUnknown ||
        c.nodes[i].ObjectStatus == WctStatusError) return false;
  return true;
}
void Print(DWORD tid, const Chain& c) {
  std::printf("{\"schema\":1,\"thread\":%lu,\"status\":\"%s\",\"error\":%lu,\"cycle\":%s,\"nodes\":[",
              tid, Complete(c) ? "OBSERVED" : "UNKNOWN", c.error, c.cycle ? "true" : "false");
  if (c.ok) for (DWORD i = 0; i < c.count; ++i) {
    const auto& n = c.nodes[i];
    std::printf("%s{\"type\":%u,\"state\":%u", i ? "," : "",
                static_cast<unsigned>(n.ObjectType), static_cast<unsigned>(n.ObjectStatus));
    if (n.ObjectType == WctThreadType)
      std::printf(",\"pid\":%lu,\"tid\":%lu,\"wait_time_raw\":%lu,\"context_switches\":%lu",
                  n.ThreadObject.ProcessId, n.ThreadObject.ThreadId,
                  n.ThreadObject.WaitTime, n.ThreadObject.ContextSwitches);
    std::printf("}");
  }
  std::printf("]}\n"); std::fflush(stdout);
}
bool HasCriticalSection(const Chain& c) {
  for (DWORD i = 0; c.ok && i < c.count; ++i)
    if (c.nodes[i].ObjectType == WctCriticalSectionType) return true;
  return false;
}
struct Control {
  CRITICAL_SECTION lock{};
  HANDLE entered = nullptr, acquired = nullptr;
  std::atomic<bool> stop{false};
};
DWORD WINAPI Worker(void* data) {
  auto& c = *static_cast<Control*>(data);
  SetEvent(c.entered);
  EnterCriticalSection(&c.lock);
  LeaveCriticalSection(&c.lock);
  SetEvent(c.acquired);
  while (!c.stop.load()) Sleep(10);
  return 0;
}
int SelfTest(HWCT session, bool negative) {
  Control c; InitializeCriticalSection(&c.lock);
  c.entered = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  c.acquired = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  EnterCriticalSection(&c.lock);
  DWORD tid = 0; HANDLE thread = CreateThread(nullptr, 0, Worker, &c, 0, &tid);
  WaitForSingleObject(c.entered, 1000); Sleep(50);
  const auto blocked = Read(session, tid); Print(tid, blocked);
  LeaveCriticalSection(&c.lock);
  const bool acquired = WaitForSingleObject(c.acquired, 1000) == WAIT_OBJECT_0;
  const auto released = Read(session, tid); Print(tid, released);
  c.stop = true; WaitForSingleObject(thread, 2000);
  CloseHandle(thread); CloseHandle(c.entered); CloseHandle(c.acquired);
  DeleteCriticalSection(&c.lock);
  const bool pass = Complete(blocked) && Complete(released) && acquired &&
      HasCriticalSection(blocked) && !HasCriticalSection(released) && !released.cycle;
  // The negative deliberately demands the removed lock still be present.
  const bool verdict = pass && (!negative || HasCriticalSection(released));
  std::printf("{\"control\":\"%s\",\"blocked_cs\":%s,\"released_cs\":%s,\"passed\":%s}\n",
      negative ? "deliberately_wrong" : "owned_lock",
      HasCriticalSection(blocked) ? "true" : "false",
      HasCriticalSection(released) ? "true" : "false", verdict ? "true" : "false");
  return verdict ? 0 : 1;
}
int main(int argc, char** argv) {
  HWCT session = OpenThreadWaitChainSession(0, nullptr);
  if (!session) {
    std::printf("{\"status\":\"UNKNOWN\",\"api\":\"OpenThreadWaitChainSession\",\"error\":%lu}\n", GetLastError());
    return 1;
  }
  if (argc == 2 && (std::strcmp(argv[1], "--self-test") == 0 ||
                    std::strcmp(argv[1], "--self-test-negative") == 0)) {
    const int rc = SelfTest(session, std::strcmp(argv[1], "--self-test-negative") == 0);
    CloseThreadWaitChainSession(session); return rc;
  }
  DWORD pid = 0, requested = 0;
  for (int i = 1; i + 1 < argc; i += 2) {
    char* end = nullptr; const unsigned long value = std::strtoul(argv[i + 1], &end, 10);
    if (!end || *end || !value) return 2;
    if (std::strcmp(argv[i], "--pid") == 0) pid = value;
    else if (std::strcmp(argv[i], "--thread") == 0) requested = value;
    else return 2;
  }
  if (!pid || argc % 2 != 1) return 2;
  HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid);
  if (!process) {
    std::printf("{\"pid\":%lu,\"status\":\"UNKNOWN\",\"error\":%lu}\n", pid, GetLastError());
    CloseThreadWaitChainSession(session); return 1;
  }
  FILETIME created{}, exited{}, kernel{}, user{};
  const bool identity = GetProcessTimes(process, &created, &exited, &kernel, &user) != FALSE;
  std::printf("{\"schema\":1,\"pid\":%lu,\"creation_time\":\"%08lx%08lx\",\"identity_valid\":%s}\n",
      pid, created.dwHighDateTime, created.dwLowDateTime, identity ? "true" : "false");
  HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
  THREADENTRY32 entry{}; entry.dwSize = sizeof(entry);
  bool complete = identity && snapshot != INVALID_HANDLE_VALUE;
  unsigned sampled = 0, omitted = 0;
  if (complete && Thread32First(snapshot, &entry)) do {
    if (entry.th32OwnerProcessID != pid || (requested && entry.th32ThreadID != requested)) continue;
    if (sampled >= 128) { ++omitted; complete = false; continue; }
    if (WaitForSingleObject(process, 0) != WAIT_TIMEOUT) { complete = false; break; }
    const auto chain = Read(session, entry.th32ThreadID); Print(entry.th32ThreadID, chain);
    complete = complete && Complete(chain); ++sampled;
  } while (Thread32Next(snapshot, &entry));
  if (!sampled) complete = false;
  std::printf("{\"pid\":%lu,\"status\":\"%s\",\"sampled\":%u,\"omitted\":%u,\"hang_verdict\":\"UNDETERMINED\"}\n",
      pid, complete ? "OBSERVED" : "UNKNOWN", sampled, omitted);
  if (snapshot != INVALID_HANDLE_VALUE) CloseHandle(snapshot);
  CloseHandle(process); CloseThreadWaitChainSession(session);
  return complete ? 0 : 1;
}
