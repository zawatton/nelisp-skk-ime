#!/usr/bin/env python3
"""Generate engine/skk-code-jis-map.el: JIS X 0213 row/cell -> string data.

Deterministic, stdlib only.  Uses the Python iso2022_jp_2004 codec (strict) with explicit designators
plus documented GNU Emacs coordinate overrides.
Usage: generate-skk-jis-map.py [--output PATH] [--check]
"""
import argparse
import os
import sys

CODEC = "iso2022_jp_2004"
SIZE = 94
# Explicit designations (strict decoding => unassigned cells are None):
#   plane 1: ESC $ ( Q  (JIS X 0213:2004 plane 1), plane 2: ESC $ ( P
# Plane 2 is NOT read through euc_jis_2004: that codec accepts JIS X 0212
# fallback rows via 0x8F (8503 cells) which are not JIS X 0213 plane 2 cells.
DESIGNATION = {1: b"$(Q", 2: b"$(P"}
RESET = b"(B"

# Documented coordinate overrides (plane, row, cell) -> (string, evidence).
# Goal: match stock DDSKK on GNU Emacs, where a cell maps to a single Unicode
# character.  Evidence: GNU Emacs 31.1, (make-char 'japanese-jisx0213.2004-1
# ROW+32 CELL+32) for plane 1 (cells 1-29, 2-18, 2-54, 2-55); the Python codec
# differs from GNU at exactly these cells.  Multi-codepoint (combining) cells
# that GNU leaves unmapped (e.g. 4-87 = U+304B U+309A) keep the codec value.
OVERRIDES = {
    (1, 1, 29): ("—", "GNU U+2014 EM DASH; codec U+2015 HORIZONTAL BAR"),
    (1, 2, 18): ("～", "GNU U+FF5E FULLWIDTH TILDE; codec U+007E ASCII tilde"),
    (1, 2, 54): ("｟", "GNU U+FF5F FULLWIDTH LEFT WHITE PARENTHESIS; codec U+2985"),
    (1, 2, 55): ("｠", "GNU U+FF60 FULLWIDTH RIGHT WHITE PARENTHESIS; codec U+2986"),
}


def codec_decode(plane, row, cell):
    raw = DESIGNATION[plane] + bytes([row + 0x20, cell + 0x20]) + RESET
    try:
        return raw.decode(CODEC, "strict")
    except UnicodeDecodeError:
        return None


def decode(plane, row, cell):
    """Return the string for a row/cell, or None when unassigned."""
    if (plane, row, cell) in OVERRIDES:
        return OVERRIDES[(plane, row, cell)][0]
    text = codec_decode(plane, row, cell)
    if not text or any(ord(c) < 0x20 or ord(c) == 0x7F for c in text):
        return None
    return text


def literal(text):
    if text is None:
        return "nil"
    return '"' + text.replace("\\", "\\\\").replace('"', '\\"') + '"'


def render():
    out = [
        ";;; skk-code-jis-map.el --- JIS X 0213 row/cell to string map  -*- lexical-binding: t; -*-",
        "",
        ";; GENERATED FILE.  Do not edit by hand.",
        ";; Generator: tools/ai/generate-skk-jis-map.py",
        ";; Source codec: Python %s (strict); plane 1 ESC $ ( Q, plane 2 ESC $ ( P; unassigned cells are nil." % CODEC,
        ";; Overrides to match GNU Emacs (single-Unicode cells): %s." % ", ".join(
            "%d-%d-%d=U+%04X" % (k + (ord(v[0]),)) for k, v in sorted(OVERRIDES.items())),
        ";; Each plane is a row-major vector of %d*%d entries; index = (row-1)*%d + (cell-1)." % (SIZE, SIZE, SIZE),
        ";; Cell (row, cell) is the JIS 94x94 code (row+#x20, cell+#x20) in the plane.",
        ";; An entry is a string (possibly a combining sequence) or nil.",
        "",
    ]
    for plane in (1, 2):
        out.append("(defconst ddskk-code-input--jis-plane-%d" % plane)
        out.append("  [")
        for row in range(1, SIZE + 1):
            out.append("   " + " ".join(literal(decode(plane, row, c)) for c in range(1, SIZE + 1)))
        out.append("   ]")
        out.append('  "JIS X 0213 plane %d row-major string vector (row/cell 1..94)."' % plane)
        out.append(")")
        out.append("")
    out.append("(provide 'skk-code-jis-map)")
    out.append("")
    out.append(";;; skk-code-jis-map.el ends here")
    return "\n".join(out) + "\n"


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    default = os.path.normpath(os.path.join(here, "..", "..", "engine", "skk-code-jis-map.el"))
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--output", default=default)
    ap.add_argument("--check", action="store_true", help="fail if OUTPUT differs; never writes")
    args = ap.parse_args()
    data = render().encode("utf-8")
    if args.check:
        try:
            with open(args.output, "rb") as f:
                same = f.read() == data
        except OSError:
            same = False
        print("OK" if same else "STALE: artifact differs from generator output")
        return 0 if same else 1
    with open(args.output, "wb") as f:
        f.write(data)
    return 0


if __name__ == "__main__":
    sys.exit(main())
