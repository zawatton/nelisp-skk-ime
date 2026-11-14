// SPDX-License-Identifier: GPL-3.0-or-later
// Test-only native input method: commits every printable ASCII key as itself
// ("echo"). Exercises the EngineBackend seam / method ABI (method_abi.h)
// before real NeLisp-built method DLLs exist.
#include "../src/method_abi.h"

#include <stdio.h>
#include <string.h>

namespace {
struct Session { int keys; };

int32_t Write(const char* line, char* out, uint32_t capacity) {
  const size_t length = strlen(line);
  if (length >= capacity) return NATIVEIME_METHOD_ERR_BUFFER;
  memcpy(out, line, length + 1);
  return static_cast<int32_t>(length);
}

int32_t Idle(char* out, uint32_t capacity) {
  return Write("STATE hiragana 0 -1 - - -1 -", out, capacity);
}

int32_t Open(void** session) { *session = new Session{0}; return 0; }
void Close(void* session) { delete static_cast<Session*>(session); }

int32_t Key(void* session, uint32_t codepoint, char* out, uint32_t capacity) {
  if (codepoint < 0x20 || codepoint > 0x7e) return Idle(out, capacity);
  static_cast<Session*>(session)->keys++;
  char line[96];
  snprintf(line, sizeof(line), "STATE hiragana 1 -1 %06x - -1 -", codepoint);
  return Write(line, out, capacity);
}

int32_t Control(void*, const char*, char* out, uint32_t capacity) { return Idle(out, capacity); }

int32_t Convert(void*, const uint32_t*, uint32_t, char* out, uint32_t capacity) {
  return Idle(out, capacity);
}

int32_t Select(void*, uint32_t, int32_t, char* out, uint32_t capacity) { return Idle(out, capacity); }
int32_t Reset(void*, char* out, uint32_t capacity) { return Idle(out, capacity); }
int32_t Rules(void*, char* out, uint32_t capacity) { return Write("RULES 1 ", out, capacity); }

const NativeImeMethodApi kApi = {sizeof(NativeImeMethodApi), NATIVEIME_METHOD_ABI_VERSION,
                                 Open, Close, Key, Control, Convert, Select, Reset, Rules};
}  // namespace

extern "C" __declspec(dllexport) const NativeImeMethodApi* NativeImeGetMethodApi(uint32_t version) {
  return version == NATIVEIME_METHOD_ABI_VERSION ? &kApi : nullptr;
}
