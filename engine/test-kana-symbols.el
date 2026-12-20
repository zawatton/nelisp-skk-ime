;;; test-kana-symbols.el --- Kana-mode symbols without a rom-kana rule -*- lexical-binding: t; -*-

;; Run from the repository root with --load.  Keys that have no DDSKK
;; rom-kana rule reach `skk-emulate-original-map'; it must insert them
;; as Emacs's global map would instead of dropping them.
(load "engine/ddskk-engine.el")
(setq skk-search-prog-list nil)

(defvar kana-symbols-test--checks 0)
(defun kana-symbols-test--check (condition label)
  (unless condition (error "Kana symbol regression: %s" label))
  (setq kana-symbols-test--checks (1+ kana-symbols-test--checks)))

(defun kana-symbols-test--request (session request)
  (string-trim-right
   (ddskk-engine-dispatch-line (concat "SESSION " session " " request))))

;; Each symbol alone in hiragana mode is inserted literally.
(dolist (key (string-to-list "<>=~|_+}`"))
  (kana-symbols-test--check
   (equal (kana-symbols-test--request (format "sym-%d" key)
                                      (format "KEY %d" key))
          (format "STATE hiragana 1 -1 %06x - -1 -" key))
   (format "%c is inserted in kana mode" key)))

;; After kana the reply carries only the newly typed symbol (the kana was
;; already reported by the previous KEY).
(kana-symbols-test--request "seq" "KEY 97")
(kana-symbols-test--check
 (equal (kana-symbols-test--request "seq" "KEY 126")
        "STATE hiragana 1 -1 00007e - -1 -")
 "~ follows committed kana")

;; A pending romaji prefix is finished by DDSKK before the symbol.
(kana-symbols-test--request "pre" "KEY 107")
(kana-symbols-test--check
 (not (string-match-p
       "STATE hiragana 0 "
       (kana-symbols-test--request "pre" "KEY 62")))
 "> after a pending prefix is not dropped")

;; Inside a ▽ reading > keeps its DDSKK meaning (prefix conversion), so it
;; must not be inserted as a literal character after the reading.
(kana-symbols-test--request "midashi" "KEY 75")
(kana-symbols-test--request "midashi" "KEY 97")
(kana-symbols-test--check
 (not (string-match-p
       "STATE preedit [0-9]+ [0-9-]+ 0025bd00304b00003e "
       (kana-symbols-test--request "midashi" "KEY 62")))
 "> inside a reading is not inserted literally")

(nelisp--write-stdout-bytes
 (concat "PASS kana-symbols assertions="
         (number-to-string kana-symbols-test--checks) "\n"))
