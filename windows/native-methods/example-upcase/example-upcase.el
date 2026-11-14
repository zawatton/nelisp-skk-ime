;;; example-upcase.el --- smallest useful native input method  -*- lexical-binding: t; -*-

;; SPDX-License-Identifier: GPL-3.0-or-later

;;; Commentary:

;; Types every ASCII letter as the full-width UPPERCASE letter (a -> U+FF21).
;; Other keys are committed unchanged.  It shows the whole shape of a native
;; method (windows/src/method_abi.h) in about 100 lines:
;;   - raw subset code only for the heap, the ABI table and the entry point;
;;   - object-mode `odefun's for everything else;
;;   - one region per session, reset at the start of every call (nothing that
;;     lives across calls is an object, so no copying is needed);
;;   - results are one UTF-8 STATE line copied into the caller's buffer.
;; See docs/guide/native-input-methods.org in the manifest repository.
;; VARIANT `wrong-map' is the negative control used by example-check.sh.

;;; Code:

(require 'cl-lib)
(require 'nelisp-aot-dll-objects-expand)
(require 'nelisp-com-dsl)

(defconst example-upcase-raw-forms
  '((defun ex_halloc (n)
      (let* ((h (extern-call GetProcessHeap)) (p (extern-call HeapAlloc h 8 n))) p))
    (defun ex_hfree (p)
      (let ((h (extern-call GetProcessHeap))) (extern-call HeapFree h 0 p)))
    (defun NativeImeGetMethodApi (version)
      (if (= (logand version 4294967295) 1) (data-addr ex_api) 0))))

(defconst example-upcase-blobs
  ;; size=72, version=1, then open close key control convert select reset rules.
  '((data-blob ex_api (72 0 0 0 1 0 0 0  0 0 0 0 0 0 0 0  0 0 0 0 0 0 0 0
                       0 0 0 0 0 0 0 0  0 0 0 0 0 0 0 0  0 0 0 0 0 0 0 0
                       0 0 0 0 0 0 0 0  0 0 0 0 0 0 0 0  0 0 0 0 0 0 0 0)
               data
               ((8 ex_open 0) (16 ex_close 0) (24 ex_key 0) (32 ex_control 0)
                (40 ex_convert 0) (48 ex_select 0) (56 ex_reset 0) (64 ex_rules 0)))))

(defun example-upcase-defs (variant)
  `((odefun u32m (w) (box (logand (unbox w) 4294967295)))
    (odefun rgn-cur (r) (box (dlo_region_set_current (unbox r))))
    (odefun hexd (n) (if (< n 10) (+ 48 n) (+ 87 n)))
    (odefun hex6 (cp)
      (concat (char-to-string (hexd (mod (/ cp 1048576) 16)))
              (char-to-string (hexd (mod (/ cp 65536) 16)))
              (char-to-string (hexd (mod (/ cp 4096) 16)))
              (char-to-string (hexd (mod (/ cp 256) 16)))
              (char-to-string (hexd (mod (/ cp 16) 16)))
              (char-to-string (hexd (mod cp 16)))))
    ;; The method itself: a-z and A-Z become full-width A-Z.
    (odefun map-key (cp)
      (cond ((and (>= cp 97) (<= cp 122)) (+ (- cp 32) ,(if (eq variant 'wrong-map) 65247 65248)))
            ((and (>= cp 65) (<= cp 90)) (+ cp 65248))
            (t cp)))
    ;; STATE <mode> <cursor> <composition_start> <text> <pending> <cand-index> <cands>
    (odefun committed (cp) (concat "STATE hiragana 1 -1 " (hex6 (map-key cp)) " - -1 -"))
    (odefun idle () "STATE hiragana 0 -1 - - -1 -")
    ;; Start a call: reset the session region and make it current.
    (odefun begin (sess)
      (let ((r (word-ref sess 0))) (region-reset r) (rgn-cur r) r))
    (odefun finish (line out cap)
      (let ((n (string-copy-out line out cap))) (rgn-cur (box 0)) n))
    (odefun-export ex_open (ps)
      (let ((s (box (ex_halloc 16))) (r (box (dlo_region_new 65536))))
        (word-set s 0 r)
        (box (ptr-write-u64 (unbox ps) 0 (unbox s)))
        0))
    (odefun-export ex_close (sess)
      (progn (box (dlo_region_destroy (unbox (word-ref sess 0))))
             (box (ex_hfree (unbox sess)))
             0))
    (odefun-export ex_key (sess cp out cap)
      (progn (begin sess)
             (finish (if (< (u32m cp) 32) (idle) (committed (u32m cp))) out (u32m cap))))
    (odefun-export ex_control (sess name out cap)
      (progn (begin sess) (finish (idle) out (u32m cap))))
    ;; Replay KEYS and report the last one.
    (odefun-export ex_convert (sess keys count out cap)
      (progn (begin sess)
             (finish (if (= (u32m count) 0) (idle)
                       (committed (box (ptr-read-u32 (+ (unbox keys) (* 4 (- (unbox (u32m count)) 1))) 0))))
                     out (u32m cap))))
    (odefun-export ex_select (sess index commit out cap)
      (progn (begin sess) (finish (idle) out (u32m cap))))
    (odefun-export ex_reset (sess out cap)
      (progn (begin sess) (finish (idle) out (u32m cap))))
    ;; An empty rule set is allowed: the core then uses its own tables.
    (odefun-export ex_rules (sess out cap)
      (progn (begin sess) (finish "RULES 1 " out (u32m cap))))))

(defun example-upcase-build (path &optional variant)
  "Build the method DLL at PATH (a Windows-readable path).  VARIANT: nil or `wrong-map'."
  (setq max-lisp-eval-depth (max max-lisp-eval-depth 100000))
  (nelisp-com-build-dll
   path
   (append (nelisp-aot-dll-objects-forms)
           example-upcase-raw-forms
           (nelisp-aot-obj-forms (example-upcase-defs variant))
           nelisp-aot-dll-objects-blobs
           example-upcase-blobs)
   :exports '("NativeImeGetMethodApi")
   :imports nelisp-aot-dll-objects-imports
   :dll-name (file-name-nondirectory path))
  path)

(provide 'example-upcase)
;;; example-upcase.el ends here
