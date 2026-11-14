/* probe.c -- drives a native method DLL (method_abi.h) from the command line.
 * Usage: probe.exe DLL TOKEN...   TOKEN: a single ASCII char = KEY, "K<n>" = KEY n,
 *   "C:NAME" = CONTROL NAME, "CONV:k,k,..." = convert(keys), "SEL:i[:commit]", "RESET", "RULES".
 * Prints "<token> -> <STATE line>" per step; exit 1 if a call fails. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../src/method_abi.h"

int main(int argc, char **argv) {
  if (argc < 2) return 2;
  HMODULE m = LoadLibraryA(argv[1]);
  if (!m) { printf("LoadLibrary failed %lu\n", GetLastError()); return 2; }
  NativeImeGetMethodApiFn get = (NativeImeGetMethodApiFn)GetProcAddress(m, "NativeImeGetMethodApi");
  const NativeImeMethodApi *api = get ? get(1) : 0;
  if (!api || api->size < sizeof *api) { puts("no api"); return 2; }
  void *s = 0;
  if (api->open(&s) != 0 || !s) { puts("open failed"); return 2; }
  static char out[65536];
  int rc = 0;
  for (int i = 2; i < argc; i++) {
    const char *t = argv[i];
    int n;
    if (!strncmp(t, "C:", 2)) n = api->control(s, t + 2, out, sizeof out);
    else if (!strncmp(t, "CONV:", 5)) {
      unsigned keys[64]; unsigned cnt = 0; const char *p = t + 5;
      while (*p && cnt < 64) { keys[cnt++] = strtoul(p, (char **)&p, 10); if (*p == ',') p++; }
      n = api->convert(s, keys, cnt, out, sizeof out);
    } else if (!strncmp(t, "SEL:", 4)) {
      unsigned idx = strtoul(t + 4, (char **)&t, 10); int commit = (*t == ':') ? atoi(t + 1) : 0;
      n = api->select(s, idx, commit, out, sizeof out);
      t = argv[i];
    } else if (!strcmp(t, "SPACE")) n = api->key(s, 32, out, sizeof out);
    else if (!strcmp(t, "ENTER")) n = api->control(s, "COMMIT", out, sizeof out);
    else if (!strcmp(t, "RESET")) n = api->reset(s, out, sizeof out);
    else if (!strcmp(t, "RULES")) n = api->rules(s, out, sizeof out);
    else if (t[0] == 'K' && t[1] >= '0' && t[1] <= '9') n = api->key(s, atoi(t + 1), out, sizeof out);
    else n = api->key(s, (unsigned char)t[0], out, sizeof out);
    if (n < 0) { printf("%s -> ERR %d\n", t, n); rc = 1; continue; }
    out[n] = 0;
    if (!strcmp(t, "RULES")) printf("%s -> %.200s... (%d bytes)\n", t, out, n);
    else printf("%s -> %s\n", t, out);
  }
  api->close(s);
  return rc;
}
