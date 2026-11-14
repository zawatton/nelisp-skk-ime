#!/usr/bin/env bash
# Usage: NELISP_ROOT=<nelisp checkout with lisp/nelisp-aot-dll-objects*.el> \
#        build.sh OUT.dll [good|wrong-map]
# OUT must be a Windows-readable path (use `cygpath -m` under MSYS).
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
: "${NELISP_ROOT:?set NELISP_ROOT to the NeLisp checkout}"
OUT="$1"; V="${2:-good}"
# OUT is spliced into an Elisp string literal: use forward slashes.
OUT="${OUT//\\//}"
case "$V" in good) SYM=nil ;; wrong-map) SYM="'wrong-map" ;; *) echo "bad variant $V"; exit 2 ;; esac
(ulimit -v 8388608; timeout 900 emacs -Q --batch -L "$NELISP_ROOT/lisp" -L "$HERE" -l example-upcase.el \
   --eval "(example-upcase-build \"$OUT\" $SYM)")
