;;; test-marker-backspace.el --- Backspace over an empty reading -*- lexical-binding: t; -*-
;; SPDX-License-Identifier: GPL-3.0-or-later
;; Run from the repository root with --load and a private DDSKK_USER_JISYO.
;; The wire-level companion of `live-input-backspace-over-empty-preedit-...'.
(load "engine/ddskk-engine.el" nil t)
(setq skk-search-prog-list nil)
(defvar marker-bs-checks 0)
(defun marker-bs-check (value label)
  (unless value (error "Marker backspace: %s" label))
  (setq marker-bs-checks (1+ marker-bs-checks)))
(defun marker-bs-request (session request)
  (ddskk-engine-dispatch-line (concat "SESSION " session " " request)))
(defun marker-bs-keys (session keys)
  (let (reply)
    (dolist (key (string-to-list keys) reply)
      (setq reply (marker-bs-request session (format "KEY %d" key))))))
(let ((fresh (marker-bs-keys "fresh" "Kyou")) reply)
  (marker-bs-check (string-prefix-p "STATE preedit 4 " fresh) fresh)
  (marker-bs-keys "erased" "Kyou")
  (dotimes (_ 4) (setq reply (marker-bs-request "erased" "CONTROL BACKSPACE")))
  (marker-bs-check (string-prefix-p "STATE hiragana 0 " reply)
                   (concat "reading erased -> " reply))
  (setq reply (marker-bs-keys "erased" "Kyou"))
  (marker-bs-check (equal reply fresh) (concat "typed again -> " reply)))
(nelisp--write-stdout-bytes
 (concat "PASS marker backspace checks=" (number-to-string marker-bs-checks) "\n"))
