;;; test-user-jisyo-parse.el --- Personal dictionary parser parity and speed -*- lexical-binding: t; -*-
;; SPDX-License-Identifier: GPL-3.0-or-later
;; Run from the repository root with --load and a private DDSKK_USER_JISYO.
(load "engine/ddskk-engine.el" nil t)
;; The character-by-character parser that native searches replaced, kept as
;; the oracle.
(defun jisyo-reference-index-of (string char)
  "Return the index of the first occurrence of CHAR in STRING, or nil."
  (let ((count (length string)) (index 0) (found nil))
    (while (and (not found) (< index count))
      (when (= (aref string index) char) (setq found index))
      (setq index (1+ index)))
    found))
(defun jisyo-reference-clean-candidates (candidates)
  "Filter CANDIDATES, preserving their order and substantive text."
  (let (out)
    (dolist (candidate candidates)
      (let ((clean (ddskk-user-jisyo--clean-candidate candidate)))
        (unless (equal clean candidate) (setq ddskk-user-jisyo--load-dirty t))
        (when clean (push clean out))))
    (nreverse out)))
(defun jisyo-reference-split-fields (string)
  "Split STRING on `/' into a list of fields, dropping empty fields.
SKK-JISYO candidate fields never contain `/' themselves, so a manual
scan (mirroring `ddskk-engine--parse-server-reply's style in
`ddskk-engine.el') is enough -- no regex engine needed."
  (let ((count (length string)) (fields nil) (start 0) (index 0))
    (while (< index count)
      (when (= (aref string index) ?/)
        (when (> index start) (push (substring string start index) fields))
        (setq start (1+ index)))
      (setq index (1+ index)))
    (when (> count start) (push (substring string start count) fields))
    (nreverse fields)))
(defun jisyo-reference-plain-candidates (fields)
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
    (jisyo-reference-clean-candidates (nreverse out))))
(defun jisyo-reference-parse-line (line &optional section)
  "Parse one SKK-JISYO entry LINE into (MIDASI . CANDIDATES), or nil.
Returns nil (\"skip, do not error\") for comment lines (leading `;'),
blank lines, and any line that does not have the `MIDASI /CAND/.../'
shape -- this is what makes `ddskk-user-jisyo-load' tolerant of a
malformed file."
  (if (or (= (length line) 0) (= (aref line 0) ?\;))
      nil
    (let ((space (jisyo-reference-index-of line ?\s)))
      (when space
        (let ((midasi (substring line 0 space))
              (rest (substring line (1+ space))))
          (when (and (> (length rest) 0) (= (aref rest 0) ?/))
            (when (string-match "//" rest) (setq ddskk-user-jisyo--load-dirty t))
            (let* ((fields (jisyo-reference-split-fields rest))
                   (mode (or section (gethash midasi ddskk-user-jisyo--sections)
                             (if (ddskk-user-jisyo--okuri-ari-p midasi) 'ari 'nasi)))
                   (candidates (if (eq mode 'ari)
                                   (jisyo-reference-plain-candidates fields)
                                 (jisyo-reference-clean-candidates fields))))
              (puthash midasi mode ddskk-user-jisyo--sections)
              (puthash midasi (and (eq mode 'ari) (ddskk-user-jisyo--blocks fields))
                       ddskk-user-jisyo--okuri-blocks)
              (cons midasi candidates))))))))
(defun jisyo-reference-parse-into-table (text table &optional first-key-wins)
  "Parse TEXT (whole SKK-JISYO file contents) and populate TABLE.
TABLE maps MIDASI -> CANDIDATES, in file order (so a freshly loaded
file already reflects whatever priority order it was last saved in).
FIRST-KEY-WINS selects stock linear lookup's first matching base entry.
The default keeps chronological last-record semantics for journal replay."
  (let ((len (length text)) (pos 0) (section nil)
        (seen (and first-key-wins (make-hash-table :test 'equal))))
    (when (string-match "\r" text) (setq ddskk-user-jisyo--load-dirty t))
    (while (< pos len)
      (let ((nl pos))
        (while (and (< nl len) (/= (aref text nl) ?\n))
          (setq nl (1+ nl)))
        (let ((end nl))
          (while (and (> end pos) (= (aref text (1- end)) ?\r))
            (setq end (1- end)))
          (let* ((line (substring text pos end))
                 (_ (cond ((equal line ";; okuri-ari entries.") (setq section 'ari))
                          ((equal line ";; okuri-nasi entries.") (setq section 'nasi))))
                 (space (and seen (jisyo-reference-index-of line ?\s)))
                 (key (and space (substring line 0 space)))
                 ;; Skip before parsing: parse-line also updates okuri blocks.
                 (parsed (unless (and key (gethash key seen))
                           (jisyo-reference-parse-line line section))))
            (when parsed
              (when seen (puthash (car parsed) t seen))
              (if (cdr parsed)
                  (puthash (car parsed) (cdr parsed) table)
                (remhash (car parsed) table)))))
        (setq pos (1+ nl))))))

(defvar jisyo-parse-seed 20261220)
(defun jisyo-parse-random (n)
  (setq jisyo-parse-seed (% (+ (* jisyo-parse-seed 1103515245) 12345) 2147483648))
  (% (/ jisyo-parse-seed 65536) n))
(defun jisyo-parse-pick (list) (nth (jisyo-parse-random (length list)) list))
(defvar jisyo-parse-words
  (list "亜" "漢字;注釈" "ok" "😀" "" " " "\t" (string 160) (string 12288) (string 12288 ?x)
        (string 127) (string 65279) (string 8203) "a\rb" "\r" "\r漢" " 字" "[く" "]" "[" "#1;n" "(concat \"a\\057b\")"))
(defun jisyo-parse-line ()
  (let ((kind (jisyo-parse-random 12)))
    (cond
     ((= kind 0) "")
     ((= kind 1) (jisyo-parse-pick '(";; okuri-ari entries." ";; okuri-nasi entries." ";; note" ";")))
     ((= kind 2) (jisyo-parse-pick '("nospace" "key " " /a/" "key nofields" "key /" "key //" "key /unterminated" "\r")))
     ((= kind 3) "かk /書/描/[く/書/]/[き/描/]/")
     (t (let ((line (concat (jisyo-parse-pick '("かな" "かk" "あ" "abc" "#" "よm")) " /")))
          (dotimes (_ (1+ (jisyo-parse-random 4)))
            (setq line (concat line (jisyo-parse-pick jisyo-parse-words) "/")))
          line)))))
(defun jisyo-parse-text ()
  (let ((text ""))
    (dotimes (_ (jisyo-parse-random 9))
      (setq text (concat text (jisyo-parse-line) (jisyo-parse-pick '("\n" "\n" "\n" "\r\n" "\r\r\n" "\n\n")))))
    ;; Often no final newline.
    (if (= (jisyo-parse-random 3) 0) (concat text (jisyo-parse-line)) text)))
(defun jisyo-parse-dump (table)
  (let (rows)
    (maphash (lambda (key value) (push (cons key value) rows)) table)
    (sort rows (lambda (a b) (string< (car a) (car b))))))
(defun jisyo-parse-run (parser text first)
  "Return everything PARSER changes while it loads TEXT."
  (let ((table (make-hash-table :test 'equal)))
    ;; An invalid-only line must also remove an older entry.
    (puthash "あ" '("旧") table)
    (clrhash ddskk-user-jisyo--sections)
    (clrhash ddskk-user-jisyo--okuri-blocks)
    (setq ddskk-user-jisyo--load-dirty nil)
    (funcall parser text table first)
    (list (jisyo-parse-dump table) (jisyo-parse-dump ddskk-user-jisyo--sections)
          (jisyo-parse-dump ddskk-user-jisyo--okuri-blocks) ddskk-user-jisyo--load-dirty)))
(defvar jisyo-parse-dirty 0)
(dotimes (n 1500)
  (let* ((text (jisyo-parse-text)) (first (= (% n 2) 0))
         (expected (jisyo-parse-run 'jisyo-reference-parse-into-table text first))
         (actual (jisyo-parse-run 'ddskk-user-jisyo--parse-into-table text first)))
    (when (nth 3 expected) (setq jisyo-parse-dirty (1+ jisyo-parse-dirty)))
    (unless (equal actual expected)
      (error "Parser parity: %S -> %S, expected %S" text actual expected))))
;; Both outcomes of the dirty flag must have been exercised.
(unless (< 100 jisyo-parse-dirty 1400) (error "Parser parity: weak cases %d" jisyo-parse-dirty))
(let* ((text (mapconcat (lambda (n) (format "よみ%04d /候補%d;注釈/別候補%d/" n n n))
                        (number-sequence 0 999) "\n"))
       (start (float-time))
       (expected (jisyo-parse-run 'jisyo-reference-parse-into-table text t))
       (middle (float-time))
       (actual (jisyo-parse-run 'ddskk-user-jisyo--parse-into-table text t))
       (end (float-time)))
  (unless (and (equal actual expected) (= (length (car actual)) 1001))
    (error "Parser parity: 1000 entries"))
  (nelisp--write-stdout-bytes
   (format "1000 entries: reference %.2f s, current %.2f s\n" (- middle start) (- end middle)))
  (unless (< (* 2 (- end middle)) (- middle start)) (error "Parser is not twice as fast")))
(nelisp--write-stdout-bytes
 (format "PASS user dictionary parser: 1500 parity cases, %d dirty\n" jisyo-parse-dirty))
