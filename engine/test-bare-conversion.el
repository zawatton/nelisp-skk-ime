;;; test-bare-conversion.el --- Conversion with only the engine loaded -*- lexical-binding: t; -*-
;; Run in a disposable process with a private user dictionary.  Load nothing
;; else first: the point is that the engine needs no preloaded cl library.
(load "engine/ddskk-engine.el" nil t)
(defvar bare-checks 0)
(defun bare-check (value label)
  (unless value (error "Bare conversion: %s" label))
  (setq bare-checks (1+ bare-checks)))
(defun ddskk-engine--server-request (reading)
  (cond ((equal reading "かな") "1/仮名;first/哉;second/仮名;again/仮名/")
        ((equal reading "かk") "1/書/描/")
        (t "4")))
(defun bare-convert (keys)
  (ddskk-engine-dispatch-line "RESET")
  (ddskk-engine-dispatch-line
   (concat "CONTROL CONVERT-KEYS "
           (mapconcat #'number-to-string (string-to-list keys) ","))))
(dolist (keys '("Kana" "KaKu" "Kana"))
  (let ((reply (bare-convert keys)))
    (bare-check (string-prefix-p "STATE candidate " reply)
                (concat keys " -> " reply))))
;; Words already offered and repeats are dropped; non-strings are ignored.
(let ((skk-henkan-list (list "委託" '("pair" . "x") "依託;known")))
  (bare-check (equal (ddskk-engine--drop-shadowed-candidates
                      (list "委託;任せる" "依託" "医託;a" "医託;b" "異託"))
                     '("医託;a" "異託"))
              "shadowed candidates"))
(let ((skk-henkan-list nil))
  (bare-check (equal (ddskk-engine--drop-shadowed-candidates (list "a;1" "b" "a"))
                     '("a;1" "b"))
              "empty candidate list"))
(nelisp--write-stdout-bytes
 (concat "PASS bare conversion checks=" (number-to-string bare-checks) "\n"))
