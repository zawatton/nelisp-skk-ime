// SPDX-License-Identifier: GPL-3.0-or-later
// InlinePreedit against an in-process loopback server: capability HELLO,
// rejection fallback, CONTEXT parsing, reset and ESCAPE ordering.
#include "inline_fake_server.h"
#include "../src/inline_preedit.h"
#include <cstdio>
#include <functional>
#include <stdexcept>

namespace {
std::atomic<unsigned> g_messages{0};
constexpr UINT kMessage = WM_APP + 41;
LRESULT CALLBACK Proc(HWND window, UINT message, WPARAM w, LPARAM l) {
  if (message == kMessage) { ++g_messages; return 0; }
  return DefWindowProcW(window, message, w, l);
}
void Require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
void WaitFor(const std::function<bool()>& done, const char* what, DWORD limit = 8000) {
  const auto deadline = GetTickCount64() + limit;
  while (!done() && GetTickCount64() < deadline) {
    MSG message{};
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&message);
    Sleep(5);
  }
  Require(done(), what);
}
bool WithContext(const std::string& hello) {
  return hello.size() > 8 && hello.compare(hello.size() - 8, 8, " context") == 0;
}
size_t Index(const std::vector<std::string>& lines, const std::string& prefix, size_t from = 0) {
  for (size_t i = from; i < lines.size(); ++i) if (lines[i].rfind(prefix, 0) == 0) return i;
  return std::string::npos;
}
}

int wmain() {
  int result = 1;
  try {
    WNDCLASSW cls{}; cls.lpfnWndProc = Proc; cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpszClassName = L"InlinePreeditTestWindow"; RegisterClassW(&cls);
    HWND window = CreateWindowExW(0, cls.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, cls.hInstance, nullptr);
    Require(window != nullptr, "message window");
    wchar_t temp[MAX_PATH]{}; GetTempPathW(MAX_PATH, temp);
    const auto directory = std::filesystem::path(temp) / (L"inline-preedit-test-" + std::to_wstring(GetCurrentProcessId()));
    {
      FakeInlineServer server(directory);
      InlinePreedit channel;
      Require(channel.Context() == ModalContext::Text, "initial context is Text");
      channel.Start(window, kMessage);
      WaitFor([&] { return server.Authenticated() == 1 && channel.Epoch() != 0; }, "first connection");
      auto hellos = server.Hellos();
      Require(hellos.size() == 1 && WithContext(hellos[0]), "first HELLO carries the context word");
      Require(hellos[0] == "HELLO 1 " + FakeInlineServer::Token() + " " + std::to_string(GetCurrentProcessId()) + " context",
              "HELLO layout");
      Require(channel.Context() == ModalContext::Text, "Text after connect");
      std::puts("PASS HELLO announces context");

      // Each context, posting only on change; unknown operands are ignored.
      const unsigned base = g_messages;
      server.Send("CONTEXT command");
      WaitFor([&] { return channel.Context() == ModalContext::Command; }, "command context");
      server.Send("CONTEXT command");   // unchanged: no message
      server.Send("CONTEXT bogus");     // unknown: ignored, connection kept
      server.Send("CONTEXT");           // no operand: ignored
      server.Send("CONTEXT insert");
      WaitFor([&] { return channel.Context() == ModalContext::Insert; }, "insert context");
      server.Send("CONTEXT text");
      WaitFor([&] { return channel.Context() == ModalContext::Text; }, "text context");
      WaitFor([&] { return g_messages == base + 3; }, "one message per change");
      Sleep(100);
      WaitFor([&] { return g_messages == base + 3; }, "no message for unchanged or unknown operands");
      Require(server.Accepted() == 1 && channel.Epoch() != 0 && server.Connected(), "connection survived unknown operand");
      std::puts("PASS CONTEXT command/insert/text, unknown ignored, posts on change only");

      // ESCAPE is queued after CLEAR, only for a live epoch in Insert.
      const auto epoch = channel.Epoch();
      Require(!channel.ReportEscape(epoch), "ESCAPE refused in Text");
      server.Send("CONTEXT command");
      WaitFor([&] { return channel.Context() == ModalContext::Command; }, "command again");
      Require(!channel.ReportEscape(epoch), "ESCAPE refused in Command");
      server.Send("CONTEXT insert");
      WaitFor([&] { return channel.Context() == ModalContext::Insert; }, "insert again");
      Require(!channel.ReportEscape(0) && !channel.ReportEscape(epoch + 1), "ESCAPE refused for a stale epoch");
      Require(channel.Publish(epoch, L"\u304b", 1), "publish");
      WaitFor([&] { return Index(server.Received(), "PREEDIT ") != std::string::npos; }, "preedit sent");
      channel.Clear(epoch);
      Require(channel.ReportEscape(epoch), "ESCAPE accepted in Insert");
      WaitFor([&] { return Index(server.Received(), "ESCAPE") != std::string::npos; }, "escape sent");
      const auto lines = server.Received();
      const auto clear = Index(lines, "CLEAR "), escape = Index(lines, "ESCAPE");
      Require(clear != std::string::npos && escape == clear + 1, "ESCAPE directly follows CLEAR");
      Require(Index(lines, "ESCAPE", escape + 1) == std::string::npos, "exactly one ESCAPE");
      std::puts("PASS ESCAPE ordered after CLEAR; refused in Text, Command and for stale epochs");

      // Disconnect resets to Text and a new connection starts at Text.
      server.Disconnect();
      WaitFor([&] { return channel.Epoch() == 0 && channel.Context() == ModalContext::Text; }, "reset on disconnect");
      WaitFor([&] { return server.Authenticated() == 2 && channel.Epoch() != 0; }, "reconnect");
      Require(channel.Context() == ModalContext::Text, "Text on the new connection");
      Require(!channel.ReportEscape(channel.Epoch()), "ESCAPE refused after reset");
      std::puts("PASS context resets to Text on disconnect and on a new connection");

      // Old Emacs package: it closes the socket on the unknown HELLO word.
      server.RejectHelloWords(true);
      server.Disconnect();
      WaitFor([&] { return server.Authenticated() == 3; }, "fallback connection", 10000);
      hellos = server.Hellos();
      Require(hellos.size() >= 4 && WithContext(hellos[hellos.size() - 2]) && !WithContext(hellos.back()), "plain HELLO after a rejection");
      Require(channel.Epoch() != 0, "old server accepted the plain HELLO");
      std::puts("PASS fallback to plain HELLO after rejection");

      // Rejections alternate: context -> plain -> context -> plain.
      server.RejectHelloWords(false);
      server.RejectAll(true);
      const size_t before = server.Hellos().size();
      server.Disconnect();
      WaitFor([&] { return server.Hellos().size() >= before + 3; }, "three rejections", 10000);
      server.RejectAll(false);
      WaitFor([&] { return server.Authenticated() == 4; }, "accepted again", 10000);
      hellos = server.Hellos();
      Require(hellos.size() == before + 4 && WithContext(hellos[before]) && !WithContext(hellos[before + 1]) &&
              WithContext(hellos[before + 2]) && !WithContext(hellos[before + 3]),
              "context, plain, context, plain alternation");
      std::puts("PASS HELLO alternates on each pre-authentication rejection");

      // A failed TCP connect is not a rejection.
      const size_t n = server.Hellos().size();
      server.RejectAll(true);
      server.Disconnect();
      WaitFor([&] { return server.Hellos().size() == n + 1; }, "one rejection", 10000);
      server.PointAtDeadPort();
      Sleep(2600);  // two or more refused connects
      server.RejectAll(false);
      server.RestoreDiscovery();
      WaitFor([&] { return server.Hellos().size() >= n + 2; }, "next attempt", 10000);
      hellos = server.Hellos();
      // The rejection of the context HELLO selects the plain one; refused
      // connects in between must not flip it back.
      Require(WithContext(hellos[n]) && !WithContext(hellos[n + 1]), "refused connects kept the HELLO choice");
      std::puts("PASS failed TCP connects do not count as rejections");

      channel.Stop();
      Require(channel.Context() == ModalContext::Text && channel.Epoch() == 0, "Stop resets");
      std::puts("PASS Stop resets context");
    }
    std::error_code ignored; std::filesystem::remove_all(directory, ignored);
    DestroyWindow(window);
    result = 0;
  } catch (const std::exception& error) { std::printf("FAIL %s\n", error.what()); }
  return result;
}
