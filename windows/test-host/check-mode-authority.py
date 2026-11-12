#!/usr/bin/env python3
# Copyright (C) 2026 nelisp-skk-ime contributors
# GPL-3.0-or-later
"""Guard: the provider is the single authority for the input mode.

Scans windows/src/*.cpp and *.h and fails (exit 1, listing file:line) when
code outside a small allowlist of function bodies

  * assigns kana_mode_, last_engine_mode_, mode_before_close_kana_ or
    engine_mode_before_close_, or
  * calls realtime_frontend_.SetInputMode / ToHiragana / ToLatin /
    ToKatakana / ToWideLatin / AdoptMode.

Every legitimate mode change goes through one of the allowlisted helpers:
the request helpers (RequestInputMode, FeedFrontend) apply a change
optimistically and also send it to the provider in key order; the adoption
helpers (AdoptProviderMode, RestoreSnapshotMode) take the mode from a provider
reply or snapshot; ResetModeState, NoteCompositionPhase and SaveModeBeforeClose
are constructor/reset/bookkeeping writes.

  check-mode-authority.py              scan the tree
  check-mode-authority.py --self-test  prove the scan catches a planted write
"""
import argparse
import os
import re
import shutil
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.normpath(os.path.join(HERE, '..', 'src'))

# Function names (last component of Class::Name) whose bodies may write the
# mode state.  Anything else must call one of these.
ALLOWED = {
    'RequestInputMode',     # R1: optimistic apply + ordered provider request
    'FeedFrontend',         # R1: frontend-consumed l/L/q forwarded to provider
    'AdoptProviderMode',    # R2: mode comes from a provider reply
    'RestoreSnapshotMode',  # R2: hot-swap snapshot of the provider-reported mode
    'ResetModeState',       # constructor/reset: settings load, passthrough switch
    'NoteCompositionPhase', # phase marker only (preedit), not an input mode
    'SaveModeBeforeClose',  # bookkeeping copy of the last input mode
}

ASSIGN = re.compile(
    r'\b(kana_mode_|last_engine_mode_|mode_before_close_kana_|engine_mode_before_close_)'
    r'\s*=(?!=)')
CALL = re.compile(
    r'\brealtime_frontend_\s*\.\s*'
    r'(SetInputMode|ToHiragana|ToLatin|ToKatakana|ToWideLatin|AdoptMode)\s*\(')


def strip_noncode(text):
    """Blank out comments and string/char literals, keeping line structure."""
    out = []
    i, n = 0, len(text)
    while i < n:
        c = text[i]
        two = text[i:i + 2]
        if two == '//':
            while i < n and text[i] != '\n':
                out.append(' ')
                i += 1
        elif two == '/*':
            while i < n and text[i:i + 2] != '*/':
                out.append('\n' if text[i] == '\n' else ' ')
                i += 1
            out.append('  ')
            i += 2
        elif c in '"\'':
            quote = c
            out.append(' ')
            i += 1
            while i < n and text[i] != quote:
                if text[i] == '\\':
                    out.append(' ')
                    i += 1
                out.append('\n' if text[i] == '\n' else ' ')
                i += 1
            out.append(' ')
            i += 1
        else:
            out.append(c)
            i += 1
    return ''.join(out)


def function_name(header):
    """Name of the function defined by `header` (text before the brace)."""
    paren = header.find('(')
    if paren < 0:
        return None
    head = header[:paren]
    match = re.search(r'([~\w]+)\s*$', head)
    if not match:
        return None
    return match.group(1)


def scan_file(path, rel):
    text = strip_noncode(open(path, encoding='utf-8', errors='replace').read())
    violations = []
    stack = []          # entries: function name or None (namespace/class/etc.)
    header_start = 0
    line = 1
    line_starts = [0]
    for index, ch in enumerate(text):
        if ch == '\n':
            line_starts.append(index + 1)

    def line_of(offset):
        low, high = 0, len(line_starts) - 1
        while low < high:
            mid = (low + high + 1) // 2
            if line_starts[mid] <= offset:
                low = mid
            else:
                high = mid - 1
        return low + 1

    def current_function():
        for entry in reversed(stack):
            if entry:
                return entry
        return None

    # Collect forbidden matches with offsets, then attribute to functions by
    # replaying the brace structure.
    matches = sorted([(m.start(), m.group(0)) for m in ASSIGN.finditer(text)] +
                     [(m.start(), m.group(0)) for m in CALL.finditer(text)])
    mi = 0
    for index, ch in enumerate(text):
        while mi < len(matches) and matches[mi][0] <= index:
            offset, token = matches[mi]
            mi += 1
            function = current_function()
            # Declarations (class members) outside any function are fine.
            if function is not None and function not in ALLOWED:
                violations.append((rel, line_of(offset), function, ' '.join(token.split())))
        if ch == '{':
            header = text[header_start:index]
            # Reduce to the declaration just before the brace.
            header = header.split(';')[-1]
            name = function_name(header) if '(' in header else None
            if name in ('if', 'for', 'while', 'switch', 'catch', 'else'):
                name = None
            # Control-flow and lambda bodies inside a function keep the
            # enclosing function's identity.
            stack.append(name if (name and current_function() is None) else None)
            header_start = index + 1
        elif ch == '}':
            if stack:
                stack.pop()
            header_start = index + 1
        elif ch == ';':
            header_start = index + 1
    return violations


def scan_tree(src_dir):
    violations = []
    for name in sorted(os.listdir(src_dir)):
        if name.endswith(('.cpp', '.h')):
            violations += scan_file(os.path.join(src_dir, name), name)
    return violations


def report(violations):
    for rel, line, function, token in violations:
        print('%s:%d: mode write `%s` in %s (allowed only in: %s)' %
              (rel, line, token, function, ', '.join(sorted(ALLOWED))))


def self_test():
    clean = scan_tree(SRC)
    if clean:
        print('self-test: the clean tree already has violations:')
        report(clean)
        return 1
    with tempfile.TemporaryDirectory() as tmp:
        planted = os.path.join(tmp, 'src')
        shutil.copytree(SRC, planted)
        target = os.path.join(planted, 'text_service.cpp')
        with open(target, 'a', encoding='utf-8') as handle:
            handle.write('\nvoid TextService::PlantedLocalModeWrite() {\n'
                         '  kana_mode_ = false;\n'
                         '  realtime_frontend_.SetInputMode(L"latin");\n'
                         '}\n')
        found = scan_tree(planted)
    functions = {v[2] for v in found}
    if 'PlantedLocalModeWrite' not in functions or len(found) < 2:
        print('self-test FAILED: planted write was not detected (%d findings)' % len(found))
        return 1
    print('self-test OK: clean tree passes; planted writes detected:')
    report(found)
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    parser.add_argument('--self-test', action='store_true')
    args = parser.parse_args()
    if args.self_test:
        return self_test()
    violations = scan_tree(SRC)
    if violations:
        report(violations)
        print('FAIL: %d mode write(s) outside the allowlist' % len(violations))
        return 1
    print('OK: no mode writes outside the allowlist (%s)' % ', '.join(sorted(ALLOWED)))
    return 0


if __name__ == '__main__':
    sys.exit(main())
