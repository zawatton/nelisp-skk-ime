;;; skk-user-jisyo.el --- Client-side SKK personal dictionary (learning) -*- lexical-binding: t; -*-

;; Copyright (C) 2026 nelisp-skk-ime contributors

;; This program is free software: you can redistribute it and/or
;; modify it under the terms of the GNU General Public License as
;; published by the Free Software Foundation, either version 3 of
;; the License, or (at your option) any later version.

;; This program is distributed in the hope that it will be
;; useful, but WITHOUT ANY WARRANTY; without even the implied
;; warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
;; PURPOSE.  See the GNU General Public License for more details.

;; You should have received a copy of the GNU General Public License
;; along with this program.  If not, see <http://www.gnu.org/licenses/>.

;;; Commentary:

;; This is the client-side counterpart to the server-side personal
;; dictionary the user already has (`SKK-MY-JISYO.utf8', served by the
;; skkserv `ddskk-engine-server-search' talks to -- see the long
;; comment above `skk-ime-session--initialize-native-buffer' in
;; `ddskk-engine.el' for why `skk-jisyo' is nil and DDSKK's own
;; file-backed jisyo machinery is disabled).  Without this module every
;; conversion returns raw server dictionary order forever; this module
;; makes the engine LEARN: the candidate the user actually confirms
;; moves to the front of its midasi's candidate list, in memory and on
;; disk, so it stays first on the next conversion of the same reading
;; -- and across engine restarts, since it is loaded back from disk at
;; boot.
;;
;; Architecture:
;;   - `ddskk-user-jisyo--table' is the whole learned dictionary in
;;     memory: MIDASI (string) -> ordered candidate-string list,
;;     most-recently-confirmed first, already deduplicated.
;;   - `ddskk-user-jisyo-search' is installed at the FRONT of
;;     `skk-search-prog-list' (ahead of `ddskk-engine-server-search'),
;;     so a learned candidate is offered before the shared dictionary
;;     is even asked.  See "Dedup" below for why this does not produce
;;     duplicate candidates once the server's own results are merged
;;     in on a later SPC press.
;;   - `ddskk-user-jisyo--update' is installed as `skk-update-jisyo-
;;     function' (skk-vars.el's documented indirection point for
;;     `skk-update-jisyo', skk.el:4216-4217: `(funcall skk-update-jisyo-
;;     function word purge)') in place of the stock `skk-update-jisyo-
;;     original', which this engine cannot use -- that function reads
;;     via `skk-get-jisyo-buffer' which is a `(when skk-jisyo ...)' no-
;;     op here.  Read via `skk.el' L2650-2672 (`skk-kakutei'):
;;     `skk-henkan-key' still holds the midasi at the exact call site
;;     that reaches `skk-update-jisyo' (L2672) -- the only `let'-shadow
;;     of `skk-henkan-key' in that function (L2693, prefix/suffix
;;     combining) happens strictly AFTER that call already returned --
;;     so `ddskk-user-jisyo--update' can safely read it, exactly like
;;     `ddskk-engine-server-search' already does for the same variable.
;;
;; Dedup, verified from `vendor/ddskk' source, not assumed:
;;   `skk-search' (skk.el:3906-3927) stops calling further
;;   `skk-search-prog-list' entries as soon as ONE entry returns a
;;   non-nil result -- so on the very first SPC, if this module's
;;   search finds a learned candidate, `ddskk-engine-server-search' is
;;   never even invoked in that same call.  The server IS reached on a
;;   later SPC (`skk-henkan-1', skk.el:1809-1819, keeps calling
;;   `skk-search' while `skk-current-search-prog-list' is non-empty and
;;   no new candidate has been found yet at the current index), and its
;;   results are merged in via `(skk-nunion skk-henkan-list (skk-search))'.
;;   `skk-nunion' (skk-macs.el:761-793) is NOT a plain nconc: it walks
;;   the existing list and only appends a Y-element that is not already
;;   `equal' (also matching across a `;annotation' suffix, L779-790) to
;;   something already in X.  So a candidate this module already put at
;;   the front of `skk-henkan-list' is skipped, not re-appended, when
;;   the server's copy of the same string shows up later.  No separate
;;   dedup layer was needed for the cross-source case; this module still
;;   keeps its OWN per-midasi list internally duplicate-free (see
;;   `ddskk-user-jisyo--move-to-front') so its own results are never
;;   duplicated against themselves either.
;;
;; File format (SKK-JISYO, UTF-8) -- interoperable with other SKK
;; tools, matching the shape of the user's existing server-side
;; dictionary:
;;
;;     ;;; -*- coding: utf-8 -*-
;;     ;; okuri-ari entries.
;;     つk /付/着/[く/着/付/]/[き/付/着/]/
;;     ;; okuri-nasi entries.
;;     かんじ /漢字/幹事/感じ/
;;
;; Okuri ranking blocks are preserved independently of the plain search
;; frontier, and updated by the same engine-only learning writer.
;; Local conversion certifies the ordinary okuri options; other options
;; remain engine-owned.
;;
;; Runtime facts this file was written against (probed empirically on
;; the actual `nelisp.exe' / `nelisp-markerfix2.exe' standalone build
;; used by this repo's own test scripts -- NOT assumed from the task
;; description, which flagged some of these as unconfirmed):
;;   - `write-region' (`dev/nelisp/lisp/nelisp-stdlib-misc.el') takes a
;;     whole STRING as its first argument (not buffer positions),
;;     always truncate-writes, and SIGNALS if APPEND is non-nil -- so
;;     `ddskk-user-jisyo-save' always serializes the entire table and
;;     writes it in exactly one `write-region' call.
;;   - That same `write-region', on this build, ALSO signals a spurious
;;     error whenever its content contains any non-ASCII character --
;;     i.e. on every real save here, since candidates are Japanese.
;;     Probed with strings of precisely known char-vs-byte length: its
;;     internal check compares the actual UTF-8 BYTE count written
;;     against elisp's CHARACTER count of the string and raises on any
;;     mismatch, even though the byte-for-byte disk write itself
;;     already completed correctly.  `ddskk-user-jisyo-save' therefore
;;     never trusts `write-region's own return/signal contract -- it
;;     verifies success independently by reading the path back
;;     afterwards; see that function's docstring for the detail.
;;   - `file-exists-p' / `file-readable-p' / `file-directory-p' (built
;;     on `nelisp--syscall-stat') were fboundp but UNCONDITIONALLY
;;     returned "absent" for every path tried in this build, including
;;     paths just written and successfully read back moments earlier
;;     (both relative and absolute, both `/'- and `\'-separated). This
;;     module therefore never branches on their result: it treats
;;     `nelisp--syscall-read-file' returning nil as "file missing or
;;     unreadable" (its own documented contract), which needs no stat
;;     call at all.
;;   - `make-directory' was fboundp t but did not actually create a
;;     directory on disk in this build (probed: called on a brand-new
;;     nested path, returned normally with no signal, yet a subsequent
;;     `write-region' into that same path still failed with the same
;;     error a genuinely-missing directory produces, and the directory
;;     was independently confirmed absent from the host filesystem).
;;     `ddskk-user-jisyo-save' still calls it as a harmless best effort
;;     (it may work correctly in other builds / on other platforms) but
;;     never depends on it succeeding -- the real safety net is that a
;;     `write-region' failure is always caught and never propagated.
;;   - `float-time' and `current-time' are fboundp t but BOTH returned a
;;     dummy zero value on their first call in this build and then
;;     ABORTED THE WHOLE PROCESS (uncaught, not even a signal
;;     `condition-case' could intercept -- "form aborted without
;;     signal") on their second call within the same process.  This is
;;     a serious, separate hazard from the already-known "nemacs bridge
;;     GUI float is broken" issue (a different runtime target) and is
;;     why this file contains NO in-process timing instrumentation:
;;     save-cost was instead measured externally, over the wire, by the
;;     verification harness (see the task's worklog / chat report for
;;     the numbers). Do not add a second call to either function
;;     anywhere reachable from this engine.
;;
;; Save timing: measured externally (over the wire -- see commentary
;; above for why an in-process measurement was not safe on this
;; runtime) by isolating the CONTROL CONVERT (search only) vs CONTROL
;; COMMIT (search + record + save) round-trip cost for the same midasi.
;; First measurement, with `ddskk-user-jisyo--serialize-entries' still
;; using nested `mapconcat' + lambda per entry/candidate:
;;   - 2-entry table:   CONVERT ~87ms,  COMMIT ~100ms  -> ~13ms delta.
;;   - 351-entry table: CONVERT ~100ms, COMMIT ~1013ms -> ~900ms delta.
;; After rewriting that function to avoid the nested closures (see its
;; docstring), re-measured under the same conditions:
;;   - 351-entry table: CONVERT ~100ms, COMMIT ~424ms  -> ~324ms delta.
;; The delta scales with table size in both versions (every save
;; serializes and writes the WHOLE table -- `write-region' cannot
;; append on this runtime, see above); the closure removal alone cut
;; the per-save cost at this scale by more than half, confirming the
;; earlier hypothesis that interpreted call/closure overhead, not the
;; underlying disk write, dominates.  ~324-900ms for a few hundred
;; entries is still far past any keystroke-latency budget, so saving on
;; every single confirmation (this module's first-cut behavior) does
;; NOT hold up at scale, exactly as anticipated.
;;
;; v1 responded to that by batching the full save itself: `ddskk-user-
;; jisyo--update' saved only every `ddskk-user-jisyo-save-batch-size'
;; confirmations, which amortized the AVERAGE cost but not the worst
;; case (the occasional batched save was still several hundred ms,
;; landing synchronously inside whichever CONTROL COMMIT triggered it)
;; and could lose up to `ddskk-user-jisyo-save-batch-size' minus one
;; confirmations on a crash or hard kill between batches -- observed in
;; practice when the host was restarted for deployment.  `SHUTDOWN'
;; (windows/host/main.cpp) is handled entirely by the C++ host and never
;; reaches this engine at all, so there was no clean-shutdown hook here
;; to flush on either.
;;
;; v2 (current) replaces that with a journal, now that `write-region'
;; APPEND actually works (see `engine/skk-nelisp-compat.el'):
;;   - Every confirmation appends ONE short line to `<path>.journal' --
;;     `ddskk-user-jisyo--journal-append' -- instead of paying the
;;     whole-table serialize.  The line is a full snapshot of that
;;     MIDASI's current candidate list, in the same format as the base
;;     file body, so a later line for the same MIDASI simply supersedes
;;     an earlier one; replaying the journal in file order and
;;     `puthash'-ing each line (`ddskk-user-jisyo--replay-journal',
;;     reusing `ddskk-user-jisyo--parse-into-table') is therefore
;;     idempotent and order-safe regardless of how many lines exist for
;;     the same word.  A crash between the journal append and the next
;;     compaction loses nothing: the journal itself IS the durable
;;     record until compaction folds it into the base file.
;;   - `ddskk-user-jisyo-load' replays `<path>.journal' over the base
;;     file at startup, so a not-yet-compacted journal is never lost
;;     across a restart.
;;   - The expensive whole-table `ddskk-user-jisyo-save' now runs only
;;     from `ddskk-user-jisyo-compact', and only when the journal has
;;     accumulated at least `ddskk-user-jisyo-save-batch-size' entries
;;     (that variable's meaning changes accordingly: a save/compaction
;;     THRESHOLD, not a fixed save INTERVAL) -- and `ddskk-user-jisyo-
;;     compact' is never called from the per-keystroke or per-commit
;;     path at all.  It is wired to the engine's `COMPACT' wire verb
;;     (`engine/ddskk-engine.el'), which the C++ host sends only after
;;     observing the pipe idle, exactly mirroring how `GC' is already
;;     scheduled there -- so commit latency never pays the whole-table
;;     serialize cost measured above.
;;   - `ddskk-user-jisyo-purge' (an explicit, rare user correction) still
;;     flushes immediately via `ddskk-user-jisyo-flush' rather than only
;;     journaling, exactly as v1 did; `ddskk-user-jisyo-flush' now also
;;     empties the journal on a successful save, since every line it held
;;     is already reflected in the base file it just wrote.

;;; Code:

;; --- Storage --------------------------------------------------------------

(defvar ddskk-user-jisyo--table (make-hash-table :test 'equal)
  "MIDASI (string) -> ordered list of candidate strings.
The first element is the most recently confirmed candidate for that
midasi; the list never contains a duplicate (per `equal').")

(defvar ddskk-user-jisyo--okuri-blocks (make-hash-table :test 'equal)
  "MIDASI -> ordered (OKURI . CANDIDATES) blocks in DDSKK file order.")
(defvar ddskk-user-jisyo--sections (make-hash-table :test 'equal)
  "MIDASI -> ari/nasi context retained while loading ordinary source files.
The existing bare-key table still cannot represent both contexts at once.")

(defun ddskk-user-jisyo--blocks (fields)
  "Extract the non-nested DDSKK okuri records from FIELDS."
  (let (blocks current words)
    (dolist (field fields)
      (cond
       ((equal field "]")
        (when current (push (cons current (nreverse words)) blocks))
        (setq current nil words nil))
       ((and (> (length field) 0) (= (aref field 0) ?\[))
        (setq current (substring field 1) words nil))
       (current (push field words))))
    (nreverse blocks)))

(defun ddskk-user-jisyo--record-okuri (key word okuri)
  "Update the matching block in place; append new okuri after old blocks."
  (when (and (stringp okuri) (> (length okuri) 0)
             (eq (or (gethash key ddskk-user-jisyo--sections)
                     (if (ddskk-user-jisyo--okuri-ari-p key) 'ari 'nasi)) 'ari))
    (let* ((blocks (gethash key ddskk-user-jisyo--okuri-blocks))
           (found (assoc okuri blocks)))
      (if found
          (setcdr found (cons word (delete word (cdr found))))
        (setq blocks (append blocks (list (cons okuri (list word))))))
      (puthash key blocks ddskk-user-jisyo--okuri-blocks))))

(defvar ddskk-user-jisyo--last-save-error nil
  "The error signalled by the most recent `ddskk-user-jisyo-save', or nil.
A save failure must never propagate to the caller -- see the file
commentary for why this variable, not a stray stdout write, is this
module's \"debug channel\": stdout is the wire protocol (exactly one
response line per request) and an extra line at an arbitrary point
would desynchronize the host's reads from the engine's own responses.
Inspect this variable directly (e.g. from a test harness loading this
file standalone) to see what went wrong, if anything.")

(defvar ddskk-user-jisyo-save-batch-size
  (let ((env (getenv "DDSKK_USER_JISYO_SAVE_BATCH_SIZE")))
    (if (and env (> (length env) 0) (string-match "\\`[0-9]+\\'" env))
        (max 1 (string-to-number env))
      10))
  "Compaction threshold: journal entries queued before a full save runs.
Formerly \"confirmations between disk saves\" when v1 batched the save
itself directly from `ddskk-user-jisyo--update' (see \"Save timing\"
above for the measurement history); v2 journals every confirmation
individually (cheap -- one short `write-region' APPEND) and only
consults this threshold from `ddskk-user-jisyo-compact', which folds the
journal into a full save of the WHOLE table (this runtime's
`write-region' still cannot incrementally update the base file itself,
only append to the journal) at roughly 2-3ms per entry -- a few hundred
entries already means the better part of a second, which is why
`ddskk-user-jisyo-compact' is wired to the engine's `COMPACT' wire verb
and invoked only when the host observes the pipe idle, never from the
per-keystroke or per-commit path.  DDSKK's own `skk-jisyo-save-count'
defaults to 50 for its much cheaper incremental save; this one is picked
smaller because a compaction here is comparatively expensive AND bounds
how many journal lines (and thus how much replay work) can accumulate
before the next idle window.  `DDSKK_USER_JISYO_SAVE_BATCH_SIZE', when
set to a positive integer, overrides the default -- mirrors the existing
`DDSKK_USER_JISYO' / `DDSKK_ENGINE_DEBUG' env-var pattern, and lets a
test harness set this to 1 to get compact-on-first-entry semantics
without changing production code.")

(defvar ddskk-user-jisyo--journal-pending 0
  "Journal entries appended since the last successful compaction/flush.
Incremented once per ordinary (non-purge) confirmation in `ddskk-user-
jisyo--update', regardless of whether the journal append itself
succeeded -- the counter only decides WHEN to attempt a compaction; the
compaction itself always serializes the authoritative in-memory
`ddskk-user-jisyo--table', so even a run of failed journal appends is
still captured correctly once a compaction (or `ddskk-user-jisyo-flush')
succeeds.  Reset to 0 by `ddskk-user-jisyo-flush', and only on a
SUCCESSFUL save -- see that function's docstring for why a failed save
must not also discard the one record (the journal) that could recover
the pending confirmations.")

(defvar ddskk-user-jisyo-learning-disabled
  (equal (getenv "DDSKK_LEARN_DISABLED") "1")
  "Non-nil disables `ddskk-user-jisyo--update' entirely.
Registry: BehaviorLearnDisabled (docs/design/sumi-indicator-
settings.md \"Tab 動作\").  Mirrors CorvusSKK's private-mode semantics
-- \"変換は続くが学習しない\" (conversion keeps working, nothing new is
learned): `ddskk-user-jisyo-search' (lookups against whatever is
already loaded, including anything learned before this flag was turned
on) and `ddskk-user-jisyo-load' (the base dictionary and any
not-yet-compacted journal) are both completely unaffected -- only
RECORDING a new confirmation is suppressed.  Read once here at module
load, same pattern as `ddskk-user-jisyo-save-batch-size' above; the
settings window's エンジン再起動 button is what makes a changed
registry value actually take effect, since the engine process is not
watching the registry itself.")

;; --- Path resolution --------------------------------------------------

(defun ddskk-user-jisyo--default-path ()
  "Return the default per-user learned-dictionary path, or nil.
Built from `LOCALAPPDATA' at call time -- never a literal PC-specific
path.  This is a NEW file, distinct from the SKK server's own personal
dictionary (`SKK-MY-JISYO.utf8', served by skkserv and read via
`ddskk-engine-server-search'); this engine has never written to that
one and still does not.  Returns nil if `LOCALAPPDATA' is unset, which
callers must treat the same as \"no dictionary available\"."
  (let ((base (getenv "LOCALAPPDATA")))
    (and base (concat base "/DDSKK/user-jisyo.utf8"))))

(defun ddskk-user-jisyo-path ()
  "Return the active user-dictionary path, or nil.
`DDSKK_USER_JISYO', when set, overrides the default entirely -- this
is how tests point the engine at a private, disposable file instead of
ever touching the user's real one, mirroring the existing
`DDSKK_ENGINE_DEBUG' pattern read in `ddskk-engine.el'."
  (or (getenv "DDSKK_USER_JISYO") (ddskk-user-jisyo--default-path)))

(defun ddskk-user-jisyo--journal-path ()
  "Return the journal file path alongside the active user-dictionary, or nil.
Simply `ddskk-user-jisyo-path' with a `.journal' suffix -- nil exactly
when that is nil (no `LOCALAPPDATA' and no `DDSKK_USER_JISYO' override),
which every caller here already treats as \"no dictionary available\"."
  (let ((path (ddskk-user-jisyo-path)))
    (and (stringp path) (concat path ".journal"))))

(defun ddskk-user-jisyo--directory (path)
  "Return the parent directory portion of PATH (text before the last
slash).  Accepts either separator: this runtime's own file syscalls
were confirmed to tolerate both `/' and `\\', including mixed within
one path (see file commentary)."
  (let ((index (length path)) (found nil))
    (while (and (not found) (> index 0))
      (setq index (1- index))
      (when (memq (aref path index) '(?/ ?\\))
        (setq found index)))
    (if found (substring path 0 found) path)))

;; --- Small list helpers -------------------------------------------------

(defun ddskk-user-jisyo--remove-equal (item list)
  "Return a new list: LIST with every element `equal' to ITEM removed."
  (let (out)
    (dolist (x list)
      (unless (equal x item) (push x out)))
    (nreverse out)))

(defun ddskk-user-jisyo--move-to-front (item list)
  "Return a new list: ITEM first, then LIST with ITEM's old occurrence(s)
removed.  This is what keeps a midasi's candidate list duplicate-free
after repeated confirmations of the same word."
  (cons item (ddskk-user-jisyo--remove-equal item list)))

(defun ddskk-user-jisyo--index-of (string char)
  "Return the index of the first occurrence of CHAR in STRING, or nil.
Uses the runtime's native `string-search': an interpreted per-character
loop here dominated engine start-up (see `ddskk-user-jisyo--parse-into-table')."
  (string-search (char-to-string char) string))

;; --- Okuri-ari / okuri-nasi classification -----------------------------

(defun ddskk-user-jisyo--okuri-ari-p (midasi)
  "Infer headerless okuri keys from a non-ASCII stem and lowercase suffix.
Explicit source section headings take precedence during parsing/saving;
ordinary ASCII abbreviations such as skk belong in okuri-nasi."
  (and (> (length midasi) 1)
       (let ((c (aref midasi (1- (length midasi)))))
         (and (>= c ?a) (<= c ?z)
              (let ((index 0) (non-ascii nil))
                (while (< index (1- (length midasi)))
                  (when (> (aref midasi index) 127) (setq non-ascii t))
                  (setq index (1+ index)))
                non-ascii)))))

;; --- Parsing (SKK-JISYO -> in-memory table) ------------------------------

(defvar ddskk-user-jisyo--load-dirty nil
  "Non-nil when loading discarded corrupt candidates or CR line endings.")

(defun ddskk-user-jisyo--clean-candidate (candidate)
  "Return CANDIDATE without CR/LF, or nil if it has no visible content.
Keep ordinary candidate text and annotations unchanged.  Control-only
and whitespace-only fields cannot be inserted or learned as words."
  (when (stringp candidate)
    (let ((index 0) (count (length candidate)) (visible nil) (eol nil))
      ;; Visibility needs only one substantive character. Do not allocate a
      ;; character list for the overwhelmingly common unchanged candidate.
      (while (< index count)
        (let ((ch (aref candidate index)))
          (when (memq ch '(10 13)) (setq eol t))
          (unless (or visible (<= ch 32) (and (>= ch 127) (<= ch 159))
                      (memq ch '(160 5760 8192 8193 8194 8195 8196 8197
                                 8198 8199 8200 8201 8202 8232 8233 8239
                                 8287 12288 65279)))
            (setq visible t)))
        (setq index (1+ index)))
      (when visible
        (if eol
            (let ((position 0) chars)
              (while (< position count)
                (let ((ch (aref candidate position)))
                  (unless (memq ch '(10 13)) (push ch chars)))
                (setq position (1+ position)))
              (apply #'string (nreverse chars)))
          candidate)))))

(defun ddskk-user-jisyo--plainly-visible-p (candidate)
  "Return non-nil when CANDIDATE's first character is substantive.
Such a candidate is visible, so `ddskk-user-jisyo--clean-candidate'
returns it unchanged whenever it also carries no CR/LF."
  (and (> (length candidate) 0)
       (let ((ch (aref candidate 0)))
         (not (or (<= ch 32) (and (>= ch 127) (<= ch 159))
                  (memq ch '(160 5760 8192 8193 8194 8195 8196 8197
                             8198 8199 8200 8201 8202 8232 8233 8239
                             8287 12288 65279)))))))

(defun ddskk-user-jisyo--clean-candidates (candidates &optional no-eol)
  "Filter CANDIDATES, preserving their order and substantive text.
NO-EOL asserts that no candidate contains CR or LF; a candidate whose
first character is substantive is then kept as is without the
per-character scan, which is the common case when loading the file."
  (let (out)
    (dolist (candidate candidates)
      (if (and no-eol (stringp candidate)
               (ddskk-user-jisyo--plainly-visible-p candidate))
          (push candidate out)
        (let ((clean (ddskk-user-jisyo--clean-candidate candidate)))
          (unless (equal clean candidate) (setq ddskk-user-jisyo--load-dirty t))
          (when clean (push clean out)))))
    (nreverse out)))

(defun ddskk-user-jisyo--split-fields (string)
  "Split STRING on `/' into a list of fields, dropping empty fields.
SKK-JISYO candidate fields never contain `/' themselves, so a literal
search is enough -- no regex engine needed.  The search is the runtime's
native `string-search'; an interpreted per-character scan here cost
seconds per engine start on a few-thousand-line dictionary."
  (let ((count (length string)) (fields nil) (start 0) index)
    (while (setq index (string-search "/" string start))
      (when (> index start) (push (substring string start index) fields))
      (setq start (1+ index)))
    (when (> count start) (push (substring string start count) fields))
    (nreverse fields)))

(defun ddskk-user-jisyo--plain-candidates (fields &optional no-eol)
  "Return the ordinary FIELDS prefix before the first okuri-ranking block.
A block starts with a field beginning with `['; stock plain lookup ignores
the remaining suffix. Ranking blocks are retained separately in
`ddskk-user-jisyo--okuri-blocks' for serialization and learning."
  (let (out (skipping nil))
    (dolist (field fields)
      (cond
       ;; Stock's ordinary list ends at the first block; even text after its
       ;; closing bracket is not an ordinary candidate. Blocks are separate.
       (skipping nil)
       ((and (> (length field) 0) (= (aref field 0) ?\[)) (setq skipping t))
       (t (push field out))))
    (ddskk-user-jisyo--clean-candidates (nreverse out) no-eol)))

(defun ddskk-user-jisyo--parse-line (line &optional section)
  "Parse one SKK-JISYO entry LINE into (MIDASI . CANDIDATES), or nil.
Returns nil (\"skip, do not error\") for comment lines (leading `;'),
blank lines, and any line that does not have the `MIDASI /CAND/.../'
shape -- this is what makes `ddskk-user-jisyo-load' tolerant of a
malformed file."
  (if (or (= (length line) 0) (= (aref line 0) ?\;))
      nil
    (let ((space (ddskk-user-jisyo--index-of line ?\s)))
      (when space
        (let ((midasi (substring line 0 space))
              (rest (substring line (1+ space))))
          (when (and (> (length rest) 0) (= (aref rest 0) ?/))
            ;; Literal searches: one `string-match' per line alone cost
            ;; ~0.75 ms on this runtime, seconds over a whole dictionary.
            (when (string-search "//" rest) (setq ddskk-user-jisyo--load-dirty t))
            (let* ((fields (ddskk-user-jisyo--split-fields rest))
                   (no-eol (not (or (string-search "\n" rest)
                                    (string-search "\r" rest))))
                   (mode (or section (gethash midasi ddskk-user-jisyo--sections)
                             (if (ddskk-user-jisyo--okuri-ari-p midasi) 'ari 'nasi)))
                   (candidates (if (eq mode 'ari)
                                   (ddskk-user-jisyo--plain-candidates fields no-eol)
                                 (ddskk-user-jisyo--clean-candidates fields no-eol))))
              (puthash midasi mode ddskk-user-jisyo--sections)
              (puthash midasi (and (eq mode 'ari) (ddskk-user-jisyo--blocks fields))
                       ddskk-user-jisyo--okuri-blocks)
              (cons midasi candidates))))))))

(defun ddskk-user-jisyo--parse-into-table (text table &optional first-key-wins)
  "Parse TEXT (whole SKK-JISYO file contents) and populate TABLE.
TABLE maps MIDASI -> CANDIDATES, in file order (so a freshly loaded
file already reflects whatever priority order it was last saved in).
FIRST-KEY-WINS selects stock linear lookup's first matching base entry.
The default keeps chronological last-record semantics for journal replay."
  (let ((section nil)
        (seen (and first-key-wins (make-hash-table :test 'equal))))
    (when (string-search "\r" text) (setq ddskk-user-jisyo--load-dirty t))
    ;; Native line splitting; an interpreted scan for each newline was the
    ;; largest single cost of engine start-up.  A trailing newline yields
    ;; a final empty line, which parses to nil like any blank line.
    (dolist (raw (split-string text "\n"))
      (let ((end (length raw)))
        (while (and (> end 0) (= (aref raw (1- end)) ?\r))
          (setq end (1- end)))
        (let* ((line (if (= end (length raw)) raw (substring raw 0 end)))
               (_ (cond ((equal line ";; okuri-ari entries.") (setq section 'ari))
                        ((equal line ";; okuri-nasi entries.") (setq section 'nasi))))
               (space (and seen (ddskk-user-jisyo--index-of line ?\s)))
               (key (and space (substring line 0 space)))
               ;; Skip before parsing: parse-line also updates okuri blocks.
               (parsed (unless (and key (gethash key seen))
                         (ddskk-user-jisyo--parse-line line section))))
          (when parsed
            (when seen (puthash (car parsed) t seen))
            (if (cdr parsed)
                (puthash (car parsed) (cdr parsed) table)
              (remhash (car parsed) table))))))))

;; --- Load / Save ------------------------------------------------------

(defun ddskk-user-jisyo--replay-journal ()
  "Overlay `<path>.journal' onto the already-loaded `ddskk-user-jisyo--table'.
Called from `ddskk-user-jisyo-load', strictly AFTER the base file has
been parsed into the table.  Each journal line is a full snapshot of
one MIDASI's candidate list (see `ddskk-user-jisyo--journal-append'),
so simply reusing `ddskk-user-jisyo--parse-into-table' to `puthash'
every line onto the SAME table, in file (== append/chronological) order,
is enough: only the LAST line for a given MIDASI matters, and that is
exactly what a sequence of `puthash' calls in order already produces --
no separate merge logic is needed.  A missing journal, or one that fails
to read, is silently treated as empty (nothing to replay), matching
`ddskk-user-jisyo-load's own tolerance for a missing base file; a
malformed individual line is skipped by `ddskk-user-jisyo--parse-line'
itself, same contract as the base file."
  (let ((path (ddskk-user-jisyo--journal-path)))
    (when (stringp path)
      (let ((text (ignore-errors (nelisp--syscall-read-file path))))
        (when (stringp text)
          (ignore-errors
            (ddskk-user-jisyo--parse-into-table text ddskk-user-jisyo--table)))))))

(defun ddskk-user-jisyo--journal-signature (text)
  "Return the scalar count and exact journal identity for checkpoint v2."
  (concat (number-to-string (length text)) " "
          (if (= (length text) 0) "-"
            (mapconcat (lambda (char) (format "%06x" char)) text ""))))

(defun ddskk-user-jisyo-load ()
  "Populate the in-memory personal dictionary from disk.
Called once at engine start.  A missing or unreadable file is NOT an
error -- an empty table is exactly the correct starting state -- and a
malformed file degrades to whatever entries did parse.  This never
signals.  See the file commentary for why this deliberately never
calls `file-exists-p' / `file-readable-p' (both were found to always
report \"absent\" on this runtime build) and instead relies purely on
`nelisp--syscall-read-file's own documented nil-on-failure contract.

Replays the not-yet-compacted journal (`ddskk-user-jisyo--replay-
journal') over the base file afterwards, so any confirmation recorded
since the last compaction is not lost across a restart -- see the
\"v2 (current)\" architecture note at the top of this file."
  (clrhash ddskk-user-jisyo--table)
  (clrhash ddskk-user-jisyo--okuri-blocks)
  (clrhash ddskk-user-jisyo--sections)
  (setq ddskk-user-jisyo--load-dirty nil)
  (let ((path (ddskk-user-jisyo-path)) checkpoint-v2)
    (when (stringp path)
      (let ((text (ignore-errors (nelisp--syscall-read-file path))))
        (when (stringp text)
          (dolist (line (split-string text "\n" t))
            (when (and (> (length line) 16) (equal (substring line 0 16) ";; EG2 revision "))
              (setq ddskk-user-jisyo-local-revision
                    (max ddskk-user-jisyo-local-revision (string-to-number (substring line 16))))))
          (let ((journal (ignore-errors
                           (nelisp--syscall-read-file (concat path ".journal")))))
            (when (stringp journal)
              (setq checkpoint-v2
                    (member (concat ";; EG2 journal "
                                    (ddskk-user-jisyo--journal-signature journal))
                            (split-string text "\n" t)))))
          (ignore-errors
            (ddskk-user-jisyo--parse-into-table text ddskk-user-jisyo--table t)))))
    (unless checkpoint-v2 (ddskk-user-jisyo--replay-journal)))
  ;; Replay first: only a verified base save may discard the journal.
  (when ddskk-user-jisyo--load-dirty (ddskk-user-jisyo-flush))
  t)

(defun ddskk-user-jisyo--serialize-entries (entries)
  "Render ENTRIES (list of (MIDASI . CANDIDATES)) as SKK-JISYO lines.
Builds the output with `dolist' + `push' + a single trailing `concat'
rather than nested `mapconcat' + lambda calls -- on this runtime, every
interpreted function/closure call has real, measurable overhead (see
the \"Save timing\" commentary at the top of this file), and the
nested form was one closure invocation per entry PLUS one per
candidate.  This version keeps `car'/`cdr' access and string literals
only, no per-item closures."
  (let (chunks)
    (dolist (entry entries)
      (push (car entry) chunks)
      (push " /" chunks)
      (dolist (candidate (cdr entry))
        (push candidate chunks)
        (push "/" chunks))
      (dolist (block (gethash (car entry) ddskk-user-jisyo--okuri-blocks))
        (push "[" chunks) (push (car block) chunks) (push "/" chunks)
        (dolist (word (cdr block)) (push word chunks) (push "/" chunks))
        (push "]/" chunks))
      (push "\n" chunks))
    (apply #'concat (nreverse chunks))))

(defun ddskk-user-jisyo--serialize ()
  "Return the whole in-memory personal dictionary as one SKK-JISYO string.
Both section headers are always emitted, even when a section is empty,
so the file stays parseable (by this module and by other SKK-JISYO
tools) regardless of which kind of word was learned first."
  (let (ari nasi)
    (maphash (lambda (midasi candidates)
               (if (eq (or (gethash midasi ddskk-user-jisyo--sections)
                           (if (ddskk-user-jisyo--okuri-ari-p midasi) 'ari 'nasi)) 'ari)
                   (push (cons midasi candidates) ari)
                 (push (cons midasi candidates) nasi)))
             ddskk-user-jisyo--table)
    (concat ";;; -*- coding: utf-8 -*-\n"
            (if (fboundp 'ddskk-local-metadata) (ddskk-local-metadata) "")
            ";; okuri-ari entries.\n"
            (ddskk-user-jisyo--serialize-entries ari)
            ";; okuri-nasi entries.\n"
            (ddskk-user-jisyo--serialize-entries nasi))))

(defvar ddskk-engine--learning-worker nil
  "Non-nil only after the native host negotiates checkpoint worker v2.")
(defvar ddskk-engine--learning-dirty nil)
(defvar ddskk-engine--learning-keys nil)

(defun ddskk-user-jisyo-save ()
  "Write the whole in-memory personal dictionary to disk in one call.
`write-region' on this runtime truncate-writes only (it signals on
APPEND), so the whole table is always serialized and written as a
single call, never incrementally -- see file commentary.

This runtime build's `write-region' was found, empirically, to raise a
SPURIOUS error whenever the content contains any non-ASCII character
-- which every real save here does, since candidates are Japanese: its
internal check compares the actual UTF-8 BYTE count written against
elisp's CHARACTER count of the string and signals on any mismatch,
even though the byte-for-byte disk write itself already completed
correctly (confirmed by probing with strings of precisely known
char-vs-byte length; see file commentary).  So this function does not
trust `write-region's own return/signal contract: it swallows
whatever `write-region' does locally, then independently verifies
success the same way `ddskk-user-jisyo-load' establishes \"file
present\" -- by reading the path back and comparing it, byte for byte,
against the content just asked to be written.  Genuine failures (e.g.
a missing parent directory, where nothing was written at all) still
surface as a mismatch here and are reported as an error like any other.

A write failure is caught and never propagated -- a broken personal-
dictionary save must not turn an otherwise-normal keystroke
confirmation into an ERR response.  Sets
`ddskk-user-jisyo--last-save-error' to nil on success or to the
signalled error on failure; never signals itself."
  (if ddskk-engine--learning-worker
      (progn (setq ddskk-engine--learning-dirty t) t)
  (setq ddskk-user-jisyo--last-save-error nil)
  (condition-case err
      (let ((path (ddskk-user-jisyo-path))
            (content (ddskk-user-jisyo--serialize)))
        (unless (stringp path)
          (signal 'error (list "DDSKK_USER_JISYO/LOCALAPPDATA unresolved, cannot save")))
        (when (fboundp 'make-directory)
          ;; Best effort only -- probed non-functional in this runtime
          ;; build (see file commentary), but harmless to attempt, and
          ;; may work on other builds/platforms.
          (ignore-errors (make-directory (ddskk-user-jisyo--directory path) t)))
        ;; Swallow whatever `write-region' itself reports (see docstring
        ;; above for why it cannot be trusted here) and verify the real
        ;; outcome by reading the path back.
        (let ((coding-system-for-write 'utf-8-unix))
          (condition-case nil (write-region content nil path) (error nil)))
        (unless (equal (nelisp--syscall-read-file path) content)
          (signal 'error (list "write-region verification read-back mismatch" path)))
        t)
    (error
     (setq ddskk-user-jisyo--last-save-error err)
     nil))))

(defun ddskk-user-jisyo--journal-append (midasi)
  "Append MIDASI's complete current candidate list to the journal.
Writes ONE line, `MIDASI /cand1/cand2/.../\\n' -- the exact same shape
`ddskk-user-jisyo--serialize-entries' already produces for the base
file body, so `ddskk-user-jisyo--parse-line'/`ddskk-user-jisyo--replay-
journal' read it back unchanged -- via the fixed `write-region' APPEND
(`engine/skk-nelisp-compat.el').  This is a full snapshot of MIDASI's
CURRENT list, not a delta: see the \"v2 (current)\" architecture note
at the top of this file for why that makes replay idempotent and
order-safe with no extra bookkeeping.

A journal write failure is caught and never propagated, same policy as
`ddskk-user-jisyo-save': losing the LATEST journal line for one word
must not turn an otherwise-normal keystroke confirmation into an ERR
response -- the word is still correct in `ddskk-user-jisyo--table' and
will be captured by the next successful append or by the next
compaction/flush regardless."
  (if ddskk-engine--learning-worker
      (progn
        (setq ddskk-engine--learning-dirty t)
        (unless (member midasi ddskk-engine--learning-keys)
          (push midasi ddskk-engine--learning-keys)))
  (let ((path (ddskk-user-jisyo--journal-path)))
    (when (stringp path)
      (let ((coding-system-for-write 'utf-8-unix))
        (condition-case nil
            (write-region
             (ddskk-user-jisyo--serialize-entries
              (list (cons midasi (gethash midasi ddskk-user-jisyo--table))))
             nil path t)
          (error nil)))))))

(defun ddskk-user-jisyo--truncate-journal ()
  "Empty the journal file, if one is configured.
Called only after a full save has already succeeded (`ddskk-user-jisyo-
flush', `ddskk-user-jisyo-compact'): every line the journal held up to
that point is now redundant, since the base file it was just folded
into already reflects the same in-memory table state.  Overwrites with
an empty string via `write-region' (APPEND nil) rather than
`delete-file': the file commentary above documents `file-exists-p' /
`file-directory-p' as unconditionally reporting \"absent\" on this
runtime build regardless of real filesystem state, so a delete-then-
recreate cycle through that family of syscalls is not trusted here
either -- truncating through the same `write-region' path this module
already relies on for byte-accurate writes is the more conservative
choice.  A failure here is caught and never propagated, same as every
other disk operation in this module."
  (unless ddskk-engine--learning-worker
    (let ((path (ddskk-user-jisyo--journal-path)))
      (when (stringp path)
        (condition-case nil (write-region "" nil path) (error nil))))))

(defun ddskk-user-jisyo-flush ()
  "Save the whole table immediately, then empty the journal.
Used by `ddskk-user-jisyo-purge' (an explicit, rare user correction that
still always flushes rather than only journaling, exactly as v1 did)
and by `ddskk-user-jisyo-compact' once it decides to compact.

The journal is truncated ONLY when `ddskk-user-jisyo-save' actually
succeeded: on failure, the journal (and `ddskk-user-jisyo--journal-
pending') is left untouched, because it is still the only durable
record of whatever confirmations have not made it into the base file --
discarding it on a failed save would silently lose them.  Returns
`ddskk-user-jisyo-save's own result."
  ;; Once local ACK identities exist, compaction must preserve them with
  ;; the same flushed atomic checkpoint used by the learning transaction.
  ;; The default path with no local learning retains its original writer.
  (let ((ok (if (and (boundp 'ddskk-local-operations)
                     (> (hash-table-count ddskk-local-operations) 0)
                     (fboundp 'ddskk-local-save))
                (ddskk-local-save)
              (ddskk-user-jisyo-save))))
    (when ok
      (setq ddskk-user-jisyo--journal-pending 0)
      (ddskk-user-jisyo--truncate-journal))
    ok))

(defun ddskk-user-jisyo-compact ()
  "Fold the journal into the base file once enough entries have queued.
No-op, returning nil immediately, while `ddskk-user-jisyo--journal-
pending' is below `ddskk-user-jisyo-save-batch-size' -- this in-memory
counter check is the whole reason a normal confirmation only pays for
one short journal append (`ddskk-user-jisyo--journal-append') instead
of this function's expensive whole-table `ddskk-user-jisyo-save'.
Callers are expected to invoke this only when the host has observed the
wire protocol's pipe sitting idle (the `COMPACT' verb in
`engine/ddskk-engine.el'), mirroring how `GC' is already scheduled
there, never from the per-keystroke or per-commit path.

Unlike `ddskk-user-jisyo-save'/`ddskk-user-jisyo-flush' (which always
swallow their own errors, because a broken save must never turn an
ordinary keystroke confirmation into an ERR response), this function
DOES signal on a genuine save failure: it is the direct target of the
`COMPACT' wire verb, and that verb's `condition-case' is what turns a
signal here into an `ERR COMPACT' reply -- unlike an in-band keystroke,
whoever sent COMPACT explicitly asked for a save and needs to know it
did not succeed.

Returns t when it actually compacted, nil when it was a no-op below
threshold."
  (if (< ddskk-user-jisyo--journal-pending ddskk-user-jisyo-save-batch-size)
      nil
    (unless (ddskk-user-jisyo-flush)
      (signal 'error (list "ddskk-user-jisyo-compact: save failed"
                            ddskk-user-jisyo--last-save-error)))
    t))

;; --- Search / record / purge API ---------------------------------------

(defun ddskk-user-jisyo-search ()
  "Search the learned personal dictionary for the current midasi.
Installed at the FRONT of `skk-search-prog-list' in `ddskk-engine.el',
ahead of `ddskk-engine-server-search'.  DDSKK binds `skk-henkan-key' to
the midasi for the duration of the search (same contract
`ddskk-engine-server-search' already relies on)."
  (gethash skk-henkan-key ddskk-user-jisyo--table))

(defvar ddskk-user-jisyo-local-revision 0
  "Revision for host overlay publication; never an input-session epoch.")

(defun ddskk-user-jisyo-record (midasi candidate)
  "Move CANDIDATE to the front of MIDASI's learned candidate list.
Creates the list if MIDASI has never been learned before."
  (let ((clean (ddskk-user-jisyo--clean-candidate candidate)))
    (when clean
      (setq ddskk-user-jisyo-local-revision (1+ ddskk-user-jisyo-local-revision))
      (puthash midasi
               (ddskk-user-jisyo--move-to-front
                clean (gethash midasi ddskk-user-jisyo--table))
               ddskk-user-jisyo--table))))

(defun ddskk-user-jisyo-purge (midasi candidate)
  "Remove CANDIDATE from MIDASI's learned list.
Drops the MIDASI key entirely once its candidate list becomes empty,
so an emptied entry does not linger as a spurious (but harmless, since
empty-list and absent-key both `gethash' to nil) table entry."
  (setq ddskk-user-jisyo-local-revision (1+ ddskk-user-jisyo-local-revision))
  (let ((remaining (ddskk-user-jisyo--remove-equal
                     candidate (gethash midasi ddskk-user-jisyo--table))))
    (if remaining
        (puthash midasi remaining ddskk-user-jisyo--table)
      (remhash midasi ddskk-user-jisyo--table))))

;; --- `skk-update-jisyo-function' override -------------------------------

(defun ddskk-user-jisyo--update (word &optional purge)
  "Learn WORD as the confirmed candidate for the current midasi.
Installed as `skk-update-jisyo-function' -- see `skk.el's
`skk-update-jisyo' (\"(funcall skk-update-jisyo-function word purge)\")
-- in place of the stock `skk-update-jisyo-original', which this
engine cannot use (it reads via `skk-get-jisyo-buffer', a `(when skk-
jisyo ...)' no-op here since `skk-jisyo' is nil by design; see
`ddskk-engine.el').  `skk-henkan-key' still holds the midasi at the
call site that reaches here -- see the file commentary for the exact
source line trace confirming this.  PURGE non-nil removes WORD instead
of learning it, mirroring `skk-update-jisyo-original's contract, and
always flushes to disk immediately via `ddskk-user-jisyo-flush' (an
explicit user correction, and rare enough that journaling it away is
not worth the risk of losing it).

An ordinary (non-purge) confirmation records in memory, appends ONE
journal line for the midasi (`ddskk-user-jisyo--journal-append'), and
increments `ddskk-user-jisyo--journal-pending' -- it no longer decides
to save on its own at all.  The expensive whole-table save only ever
runs from `ddskk-user-jisyo-compact', invoked out of band by the
engine's `COMPACT' wire verb; see the \"v2 (current)\" architecture
note at the top of this file for why that replaced the old save-every-
`ddskk-user-jisyo-save-batch-size'-confirmations trigger that used to
live in this function.

The entire body below is a no-op when `ddskk-user-jisyo-learning-
disabled' is non-nil -- no table update, no journal append, and (since
PURGE also routes through here) no purge either.  Lookups
(`ddskk-user-jisyo-search') and whatever is already loaded stay fully
usable; this function is the sole write path into the learned
dictionary, so gating it here is sufficient on its own."
  (unless ddskk-user-jisyo-learning-disabled
    (setq word (ddskk-user-jisyo--clean-candidate word))
    (when (and (boundp 'skk-henkan-key) (stringp skk-henkan-key) word)
      (when ddskk-engine--learning-worker
        (unless (member skk-henkan-key ddskk-engine--learning-keys)
          (push skk-henkan-key ddskk-engine--learning-keys)))
      (if purge
          (progn
            (ddskk-user-jisyo-purge skk-henkan-key word)
            (ddskk-user-jisyo-flush))
        (ddskk-user-jisyo-record skk-henkan-key word)
        (when (boundp 'skk-henkan-okurigana)
          (ddskk-user-jisyo--record-okuri skk-henkan-key word skk-henkan-okurigana))
        (ddskk-user-jisyo--journal-append skk-henkan-key)
        (setq ddskk-user-jisyo--journal-pending
              (1+ ddskk-user-jisyo--journal-pending))))))

(provide 'skk-user-jisyo)

;;; skk-user-jisyo.el ends here
