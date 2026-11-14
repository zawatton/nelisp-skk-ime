#!/usr/bin/env bash
# Usage: NELISP_ROOT=<nelisp checkout with lisp/nelisp-aot-dll-objects*.el> build.sh OUT.dll [good|no-rules]
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
: "${NELISP_ROOT:?set NELISP_ROOT to the NeLisp checkout}"
OUT="$1"; V="${2:-good}"
# OUT is spliced into an Elisp string literal: use forward slashes.
OUT="${OUT//\\//}"
case "$V" in good) SYM=nil ;; no-rules|no-euc|no-learn|no-okuri|no-server) SYM="'$V" ;; *) echo "bad variant $V"; exit 2 ;; esac
(ulimit -v 8388608; timeout 900 emacs -Q --batch -L "$NELISP_ROOT/lisp" -L "$HERE" -l skk-min.el \
   --eval "(skk-min-build \"$OUT\" $SYM)")
