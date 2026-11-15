;;; skk-code-input.el --- Pure code resolver and JIS menu paging  -*- lexical-binding: t; -*-

;; Pure helpers for the DDSKK code input (Ctrl+\) flow: resolve a typed code
;; string to a character or to a menu position, and page through a JIS X 0213
;; plane.  No minibuffer calls, no UI state, no dictionary writes.
;;
;; Syntax and flags come from the genuine `skk-kcode-parse-code-string'.  The
;; runtime has no `make-char', so JIS characters come from the generated
;; table in skk-code-jis-map.el (index = (row-1)*94 + cell-1).

;;; Code:

(defconst ddskk-code-input--dir
  (let ((file (or (and (boundp 'load-file-name) load-file-name)
                  (and (boundp 'buffer-file-name) buffer-file-name))))
    (and file (file-name-directory file)))
  "Directory this file was loaded from; used to find the JIS map.")

(defconst ddskk-code-input--plane-size 8836
  "Number of cells (94 * 94) in one JIS plane.")

(defun ddskk-code-input--plane-vector (plane)
  "Return the string vector for JIS PLANE (1 or 2), loading the map lazily."
  (unless (memq plane '(1 2))
    (error "Invalid JIS plane: %S" plane))
  (unless (boundp 'ddskk-code-input--jis-plane-1)
    (load (expand-file-name "skk-code-jis-map.el"
                            (or ddskk-code-input--dir default-directory))
          nil t))
  (symbol-value (if (eq plane 1)
                    'ddskk-code-input--jis-plane-1
                  'ddskk-code-input--jis-plane-2)))

(defun ddskk-code-input--coordinate-p (n)
  "Return non-nil if N is a valid row or cell number (1..94)."
  (and (integerp n) (>= n 1) (<= n 94)))

(defun ddskk-code-input-jis-character (plane row cell)
  "Return the string at JIS PLANE (1/2), ROW and CELL (1..94), or nil.
Nil means the cell is unassigned.  Invalid coordinates signal an error."
  (unless (and (ddskk-code-input--coordinate-p row)
               (ddskk-code-input--coordinate-p cell))
    (error "Invalid JIS row/cell: %S %S" row cell))
  (aref (ddskk-code-input--plane-vector plane)
        (+ (* (- row 1) 94) (- cell 1))))

(defun ddskk-code-input--parse (text)
  "Call the stock parser on TEXT, loading `skk-kcode' when needed."
  (unless (fboundp 'skk-kcode-parse-code-string)
    (require 'skk-kcode nil t))
  (unless (fboundp 'skk-kcode-parse-code-string)
    (error "skk-kcode-parse-code-string is not available"))
  (skk-kcode-parse-code-string text))

(defun ddskk-code-input--unicode-string (scalar)
  "Return the string for Unicode SCALAR, rejecting surrogates and overflow."
  (when (or (< scalar 0) (> scalar #x10FFFF)
            (and (>= scalar #xD800) (<= scalar #xDFFF)))
    (error "Invalid Unicode scalar value: U+%X" scalar))
  (char-to-string scalar))

(defun ddskk-code-input--syntax (text)
  "Classify TEXT as `unicode', `full', `partial' or nil (malformed).
`partial' is a row without a cell: \"RR\" (hex), \"R-\" or \"P-R-\"."
  (cond
   ((string-match "\\`[uU]\\+[0-9a-fA-F]\\{1,6\\}\\'" text) 'unicode)
   ((string-match "\\`[2-7a-fA-F][0-9a-fA-F][0-9a-fA-F][0-9a-fA-F]\\'" text)
    'full)
   ((string-match "\\`\\([12]-\\)?[0-9]\\{1,2\\}-[0-9]\\{1,2\\}\\'" text) 'full)
   ((string-match "\\`[2-7a-fA-F][0-9a-fA-F]\\'" text) 'partial)
   ((string-match "\\`\\([12]-\\)?[0-9]\\{1,2\\}-\\'" text) 'partial)))

(defun ddskk-code-input--menu (plane row)
  "Return the menu plist for PLANE and ROW, starting at cell 1."
  (list :kind 'menu :plane plane :row row :cell 1))

(defun ddskk-code-input--resolve-jis (flag n1 n2)
  "Return the character plist for stock FLAG with EUC coordinates N1 N2."
  (let ((plane (if (eq flag 'x0213-2) 2 1))
        (row (- n1 160))
        (cell (- n2 160)))
    (unless (and (ddskk-code-input--coordinate-p row)
                 (ddskk-code-input--coordinate-p cell))
      (error "JIS code out of range: row %d cell %d" row cell))
    (let ((string (ddskk-code-input-jis-character plane row cell)))
      (unless string
        (error "Unassigned JIS X 0213 cell: %d-%d-%d" plane row cell))
      (list :kind 'character :text string))))

(defun ddskk-code-input-resolve (text)
  "Resolve code TEXT to (:kind character :text STRING) or a menu plist.
The menu plist is (:kind menu :plane P :row R :cell C), returned for empty
or partial-row input.  Accepts U+XXXX, 4-digit JIS (7/8-bit), kuten R-C and
plane-qualified P-R-C.  Malformed or unassigned codes signal an error."
  (unless (stringp text)
    (error "Code input must be a string: %S" text))
  (if (string= text "")
      (ddskk-code-input--menu 1 1)
    (let ((syntax (ddskk-code-input--syntax text)))
      (unless syntax
        (error "Invalid code input: %s" text))
      (if (eq syntax 'partial)
          (ddskk-code-input--resolve-partial text)
        (let* ((parsed (ddskk-code-input--parse text))
               (flag (nth 0 parsed)))
          (if (eq flag 'unicode)
              (list :kind 'character
                    :text (ddskk-code-input--unicode-string (nth 3 parsed)))
            (ddskk-code-input--resolve-jis flag (nth 1 parsed)
                                           (nth 2 parsed))))))))

(defun ddskk-code-input--resolve-partial (text)
  "Return the menu plist for the partial-row TEXT."
  (let* ((hex (not (string-match "-" text)))
         (parsed (ddskk-code-input--parse (concat text (if hex "00" "0"))))
         (row (- (nth 1 parsed) 160)))
    (unless (ddskk-code-input--coordinate-p row)
      (error "JIS row out of range: %s" text))
    (ddskk-code-input--menu (if (eq (nth 0 parsed) 'x0213-2) 2 1) row)))

(defun ddskk-code-input-menu-page (plane start &optional count)
  "Return a page of up to COUNT (default 7) assigned cells of JIS PLANE.
START is a 0-based linear cell index (0..8835).  The result is
\(:items ((:index I :row R :cell C :text S) ...) :next NEXT), where NEXT is
the index of the next assigned cell after the page, or nil at the end.
Unassigned cells are skipped; the page may be empty."
  (let ((vector (ddskk-code-input--plane-vector plane))
        (count (or count 7))
        (index start)
        (items nil)
        (next nil))
    (unless (and (integerp start) (>= start 0)
                 (< start ddskk-code-input--plane-size))
      (error "Invalid menu start index: %S" start))
    (unless (and (integerp count) (> count 0))
      (error "Invalid menu count: %S" count))
    (while (and (< index ddskk-code-input--plane-size) (null next))
      (let ((string (aref vector index)))
        (when string
          (if (< (length items) count)
              (setq items (cons (list :index index
                                      :row (+ (/ index 94) 1)
                                      :cell (+ (% index 94) 1)
                                      :text string)
                                items))
            (setq next index))))
      (setq index (+ index 1)))
    (list :items (nreverse items) :next next)))

(provide 'skk-code-input)

;;; skk-code-input.el ends here
