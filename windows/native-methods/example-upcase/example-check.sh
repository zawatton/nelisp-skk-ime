#!/usr/bin/env bash
# One-command check of the example method, without the TSF harness:
#   1. build the DLL (and a deliberately wrong build) with build.sh,
#   2. build the ABI probe (windows/native-methods/skk-min/probe.c, MSVC),
#   3. the probe loads the DLL, asks NativeImeGetMethodApi(1), checks the table
#      size and runs a key / reset STATE round trip,
#   4. the wrong build must NOT produce the expected STATE (negative control).
# Env: NELISP_ROOT (required).  Exit 0 = PASS.  Needs emacs, MSVC (vcvars64).
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
: "${NELISP_ROOT:?set NELISP_ROOT to the NeLisp checkout}"
SKK="$HERE/../skk-min"
WORK="$(mktemp -d "${TMPDIR:-/tmp}/example-upcase.XXXXXX")" || exit 1
trap 'rm -rf "$WORK"' EXIT
W="$(cygpath -m "$WORK")"
fail() { echo "FAIL: $*"; exit 1; }

bash "$HERE/build.sh" "$W/good.dll" good >"$WORK/b1.log" 2>&1 || { tail -3 "$WORK/b1.log"; fail "build good"; }
bash "$HERE/build.sh" "$W/wrong.dll" wrong-map >"$WORK/b2.log" 2>&1 || { tail -3 "$WORK/b2.log"; fail "build wrong-map"; }
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$(cygpath -w "$SKK/build-probe.ps1")" \
  -OutDir "$(cygpath -w "$WORK")" >"$WORK/probe.log" 2>&1
[ -f "$WORK/probe.exe" ] || { tail -5 "$WORK/probe.log"; fail "build probe (MSVC)"; }

# a -> full-width A (U+FF21), Z -> U+FF3A, 1 -> unchanged, RESET -> idle STATE.
OUT="$("$WORK/probe.exe" "$W/good.dll" a Z 1 RESET 2>&1)" || { echo "$OUT"; fail "probe failed on the good DLL"; }
echo "$OUT"
want() { echo "$OUT" | grep -qF -- "$1" || fail "missing: $1"; }
want "a -> STATE hiragana 1 -1 00ff21 - -1 -"
want "Z -> STATE hiragana 1 -1 00ff3a - -1 -"
want "1 -> STATE hiragana 1 -1 000031 - -1 -"
want "RESET -> STATE hiragana 0 -1 - - -1 -"

BAD="$("$WORK/probe.exe" "$W/wrong.dll" a 2>&1)"
if echo "$BAD" | grep -qF "00ff21"; then fail "negative control NOT detected (wrong mapping passed)"; fi
echo "negative control: wrong mapping detected -> $(echo "$BAD" | head -1)"
echo "PASS: example-upcase (exports, STATE round trip, negative control)"
