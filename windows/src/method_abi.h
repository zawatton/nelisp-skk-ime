// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// ABI of a native input-method DLL (backend "native" in input-method.json).
//
// The DLL exports one C symbol:
//     const NativeImeMethodApi* NativeImeGetMethodApi(uint32_t version);
// It returns the table for `version` (or nullptr when unsupported). The table
// is static and outlives the DLL's loaded lifetime.
//
// Results are written as one UTF-8 STATE line (no trailing newline needed) into
// the caller's buffer, in exactly the encoding the runtime backend receives
// over the pipe and ParseStateResponse() accepts, so one parser serves both
// backends. Every function returns the byte length written (>= 0) or a
// negative error: NATIVEIME_METHOD_ERR_*.  A call that produces no state
// change still returns the current STATE line.
//
// Threading: calls for one session are serialised by the core; the core never
// calls into a method from a thread it does not own.  The DLL must not assume
// a particular thread, must not keep global state that outlives close(), and
// must not write to the core's memory other than `out`.
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NATIVEIME_METHOD_ABI_VERSION 1u

#define NATIVEIME_METHOD_ERR_FAILED (-1)
#define NATIVEIME_METHOD_ERR_BUFFER (-2)    // `out` too small; nothing consumed
#define NATIVEIME_METHOD_ERR_UNSUPPORTED (-3)

typedef struct NativeImeMethodApi {
  uint32_t size;     // sizeof(NativeImeMethodApi) of the DLL's build
  uint32_t version;  // NATIVEIME_METHOD_ABI_VERSION
  // Create a session. Returns 0 on success and stores the handle in *session.
  int32_t (*open)(void** session);
  void (*close)(void* session);
  // One key as a Unicode scalar (the same value as "KEY <n>" on the wire).
  int32_t (*key)(void* session, uint32_t codepoint, char* out, uint32_t capacity);
  // `name` is the wire control name without "CONTROL ", e.g. "BACKSPACE".
  int32_t (*control)(void* session, const char* name, char* out, uint32_t capacity);
  // Atomic reset, replay `keys` and convert (the CONVERT-KEYS barrier).
  int32_t (*convert)(void* session, const uint32_t* keys, uint32_t count,
                     char* out, uint32_t capacity);
  // Jump to candidate `index`; commit != 0 also commits it.
  int32_t (*select)(void* session, uint32_t index, int32_t commit,
                    char* out, uint32_t capacity);
  int32_t (*reset)(void* session, char* out, uint32_t capacity);
  // A "RULES ..." line as accepted by ParseRomajiRules(); may be an empty set.
  int32_t (*rules)(void* session, char* out, uint32_t capacity);
} NativeImeMethodApi;

typedef const NativeImeMethodApi* (*NativeImeGetMethodApiFn)(uint32_t version);

#ifdef __cplusplus
}
#endif
