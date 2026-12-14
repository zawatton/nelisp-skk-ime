;;; ddskk-engine-stdio.el --- DDSKK native-host stdio runner -*- lexical-binding: t; -*-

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

;; Line protocol (UTF-8, one request/response per line):
;;   HELLO 1                  -> OK 1
;;   KEY <decimal-codepoint>  -> STATE <mode> <cursor> <start|-1> <hex-text> <hex-prefix>
;;   RESET                    -> STATE ...
;;   QUIT                     -> OK BYE
;;   malformed request        -> ERR <ASCII-token>
;; Strings are UTF-8 bytes represented as lowercase hex, keeping framing
;; independent from whitespace, newline, and future candidate annotations.
;; A host may negotiate WIRE UTF8 1. STATE2 then has a one-line numeric
;; header followed by scalar-count-prefixed UTF-8 fields and one final LF.
;; The host restores the existing DLL-facing STATE encoding. Negotiated
;; batch requests carry UTF-8; host dictionary replies carry LIST data for
;; the native reader. Legacy peers retain the line protocol above.

(load "engine/ddskk-engine.el")

;; Explicitly opt in only for private profiling runs. PHASE lines are
;; consumed by the host and never become protocol responses.
(when (equal (getenv "DDSKK_CONVERSION_PROFILE") "1")
  (load "engine/conversion-profile.el"))

;; Readiness includes cold preparation. Run before accepting commands, so no
;; active client can queue behind a background conversion or lose its state.
(ddskk-engine-prepare-cold-conversion)

;; The host gives each blue-green child its own selection. DDSKK used to
;; require an ENGINE SET from the first client even for passthrough startup.
(when (equal (getenv "NELISP_IME_ENGINE") "passthrough")
  (ddskk-engine-dispatch-line "ENGINE SET passthrough"))

;; Stdin framing: a primitive read is a byte chunk, never a protocol line.
(defconst ddskk-engine-stdio-max-command-line-bytes 8192
  "Maximum command payload bytes, excluding its LF or CRLF terminator.")

(defconst ddskk-engine-stdio-max-provider-line-bytes (* 1024 1024)
  "Maximum provider reply payload bytes, including LIST string escaping.")

(defconst ddskk-engine-stdio-read-chunk-bytes 8192
  "Maximum bytes allocated by each stdin read.")

(defvar ddskk-engine--stdio-pending ""
  "Unconsumed raw bytes from the most recent stdin read.")

(defun ddskk-engine--stdio-add-fragment (fragments bytes)
  "Add nonempty BYTES to the binary-coalesced FRAGMENTS stack.
Equal ranks merge older bytes before newer bytes.  Since each fragment has
at least one byte, a bounded line keeps only logarithmically many entries,
even when the operating system returns one byte per read."
  (let ((rank 0))
    (while (and fragments (= rank (caar fragments)))
      (setq bytes (concat (cdar fragments) bytes)
            fragments (cdr fragments)
            rank (1+ rank)))
    (cons (cons rank bytes) fragments)))

(defun ddskk-engine-read-stdio-line (&optional maximum)
  "Read a complete LF-terminated protocol line, or return nil at EOF.
MAXIMUM bounds payload bytes, defaulting to the command limit.  Provider
callbacks explicitly select the larger provider limit.  Strip one CR before
LF; preserve other bytes, including UTF-8 scalars split between reads.
Discard an incomplete final line at EOF.  An oversized line is drained
through LF and returned as the invalid request marker \"INVALID OVERSIZE\",
leaving any following lines available to the next call.  Retained fragments
are bounded by MAXIMUM plus one possible CR and one read-sized remainder."
  (let ((limit (or maximum ddskk-engine-stdio-max-command-line-bytes))
        (bytes 0) fragments oversized complete line)
    (while (not complete)
      (when (= (length ddskk-engine--stdio-pending) 0)
        (let ((chunk (read-stdin-bytes ddskk-engine-stdio-read-chunk-bytes)))
          (if (or (not chunk) (= (string-bytes chunk) 0))
              (setq complete t)
            ;; Do not decode a partial UTF-8 scalar.  Byte-indexed slicing
            ;; and concat retain its original bytes until LF completes it.
            (setq ddskk-engine--stdio-pending (string-as-unibyte chunk)))))
      (unless complete
        (let* ((count (length ddskk-engine--stdio-pending))
               ;; The native literal scanner leaves regexp match data alone.
               (newline (string-search "\n" ddskk-engine--stdio-pending))
               (end (or newline count)))
          (setq bytes (+ bytes end))
          (when (> bytes (1+ limit))
            (setq oversized t fragments nil))
          (unless (or oversized (= end 0))
            (setq fragments
                  (ddskk-engine--stdio-add-fragment
                   fragments (substring ddskk-engine--stdio-pending 0 end))))
          (setq ddskk-engine--stdio-pending
                (substring ddskk-engine--stdio-pending
                           (if (< end count) (1+ end) end)))
          (when (< end count)
            (setq complete t)
            (if oversized
                (setq line "INVALID OVERSIZE")
              (let* ((raw (apply #'concat (mapcar #'cdr (nreverse fragments))))
                     (size (length raw))
                     (has-cr (and (> size 0) (= (aref raw (1- size)) 13))))
                (if (> (- size (if has-cr 1 0)) limit)
                    (setq line "INVALID OVERSIZE")
                  (setq line (string-as-multibyte
                              (if has-cr (substring raw 0 (1- size)) raw))))))))))
    line))

(defun ddskk-engine-run-stdio ()
  (let ((running t)
        request)
    (while running
      (setq request (ddskk-engine-read-stdio-line))
      (if (not request)
          (setq running nil)
        (progn
          ;; Keep every request on the session dispatcher. A separate KEY
          ;; path bypasses modal registration and legacy session ownership.
          (ddskk-engine-dispatch-line-to-stdout request)
          (when (equal request "QUIT") (setq running nil)))))
    (ddskk-engine-stop)))

(defvar ddskk-engine-stdio-library-only nil
  "When non-nil, expose native framing without entering the input loop.")
(unless ddskk-engine-stdio-library-only (ddskk-engine-run-stdio))
