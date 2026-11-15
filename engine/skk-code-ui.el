;;; skk-code-ui.el --- Client-local code editor and JIS list for DDSKK  -*- lexical-binding: t; -*-

;; State machine behind DDSKK backslash code input in the native IME.  It
;; lives entirely in one extended registration frame:
;;   [CHECKPOINT READING HAD-CANDIDATES EDITOR PURPOSE CONTEXT]
;; Slots 0-3 keep the normal frame layout (EDITOR is a [TEXT CURSOR] vector
;; holding the raw CODE), so generic reset/destroy stays safe.  PURPOSE is
;; `code'; CONTEXT is a plist (:session :checkpoint :phase :message ...).
;; The frame stack is saved per SESSION client, so nothing here is global.
;; No dictionary is ever read or written.  Pure resolution and paging come
;; from skk-code-input.el.

;;; Code:

(defvar ddskk-engine--session)
(defvar ddskk-engine--registration-stack)
(defvar ddskk-engine--registration-max-depth)
(defvar ddskk-engine--debug-errors)
(defvar skk-kcode-method)
(defvar skk-henkan-mode)

(defconst ddskk-code-ui--dir
  (let ((file (or (and (boundp 'load-file-name) load-file-name)
                  (and (boundp 'buffer-file-name) buffer-file-name))))
    (and file (file-name-directory file)))
  "Directory this file was loaded from.")

(unless (featurep 'skk-code-input)
  (load (expand-file-name "skk-code-input.el"
                          (or ddskk-code-ui--dir default-directory))
        nil t))

(defconst ddskk-code-ui--letters "asdfjkl" "Selection keys of the JIS list.")
(defconst ddskk-code-ui--page-size 7)
(defconst ddskk-code-ui--max-code-length 16)

;; --- Frame access ---------------------------------------------------------

(defun ddskk-code-ui--frame ()
  "Return the TOP registration frame when its purpose is `code'."
  (let ((frame (car ddskk-engine--registration-stack)))
    (and (vectorp frame) (>= (length frame) 6) (eq (aref frame 4) 'code)
         frame)))

(defun ddskk-code-ui-active-p ()
  "Return non-nil when the TOP registration frame is a code frame."
  (and (ddskk-code-ui--frame) t))

(defun ddskk-code-ui--get (key)
  (plist-get (aref (ddskk-code-ui--frame) 5) key))

(defun ddskk-code-ui--put (&rest pairs)
  "Store KEY VALUE PAIRS in the context of the code frame."
  (let* ((frame (ddskk-code-ui--frame))
         (context (aref frame 5)))
    (while pairs
      (setq context (plist-put context (car pairs) (car (cdr pairs)))
            pairs (cdr (cdr pairs))))
    (aset frame 5 context)))

(defun ddskk-code-ui--log (err)
  "Record an unexpected ERR through the engine's debug facility."
  (let ((token (if (fboundp 'ddskk-engine--error-token)
                   (ddskk-engine--error-token "ERR CODE-UI" err)
                 "ERR CODE-UI")))
    (when (and (boundp 'ddskk-engine--debug-errors) ddskk-engine--debug-errors
               (fboundp 'message))
      (message "%s" token))
    token))

(defun ddskk-code-ui--explain (err)
  "Return a Japanese message for ERR; log it when it is unexpected."
  (let ((text (if (and (eq (car err) 'error) (stringp (car (cdr err))))
                  (car (cdr err))
                "")))
    (cond
     ((string-match "Invalid code input\\|Invalid JIS row/cell" text)
      "コードの形式が正しくありません")
     ((string-match "Unassigned" text) "この区点には文字が割り当てられていません")
     ((string-match "out of range" text) "コードが範囲外です")
     ((string-match "Invalid Unicode" text) "無効なUnicode値です")
     (t (ddskk-code-ui--log err)
        "内部エラーのため処理できませんでした"))))

;; --- Entry and exit -------------------------------------------------------

(defun ddskk-code-ui--load-page (plane start history)
  "Show the list page of PLANE at START, remembering HISTORY."
  (let ((page (ddskk-code-input-menu-page plane start ddskk-code-ui--page-size)))
    (ddskk-code-ui--put :phase 'menu :plane plane :start start
                        :history history :sel 0
                        :items (plist-get page :items)
                        :next (plist-get page :next)
                        :message (cond ((plist-get page :items) nil)
                                       (t "該当する文字がありません")))))

(defun ddskk-code-ui-begin (&optional _arg)
  "Begin the raw ASCII code editor as a new code frame (stock ARG ignored)."
  (if (>= (length ddskk-engine--registration-stack)
           (if (boundp 'ddskk-engine--registration-max-depth)
               ddskk-engine--registration-max-depth 8))
      (error "Code input nesting depth exceeded")
    (let* ((session ddskk-engine--session)
           (checkpoint (skk-ime-session-checkpoint session))
           (snapshot (skk-ime-session-snapshot session))
           (parent (car ddskk-engine--registration-stack))
           (reading (if (and (vectorp parent) (stringp (aref parent 1)))
                        (aref parent 1)
                      (concat (or (plist-get snapshot :text) "")
                              (or (plist-get snapshot :pending-romaji) ""))))
           (frame (vector checkpoint reading nil (vector "" 0) 'code
                          (list :session session :checkpoint checkpoint
                                :phase 'edit :message nil))))
      (setq ddskk-engine--registration-stack
            (cons frame ddskk-engine--registration-stack))
      (when (and (boundp 'skk-kcode-method) (eq skk-kcode-method 'char-list))
        (ddskk-code-ui--load-page 1 0 nil))))
  nil)

(defun ddskk-code-ui--cancel ()
  "Restore the exact checkpoint taken at begin and pop the frame."
  (let ((session (ddskk-code-ui--get :session))
        (checkpoint (ddskk-code-ui--get :checkpoint)))
    (setq ddskk-engine--registration-stack (cdr ddskk-engine--registration-stack))
    (skk-ime-session-restore session checkpoint)
    t))

(defun ddskk-code-ui--finish (text)
  "Pop the frame, restore the target and insert TEXT with `skk-insert-str'."
  (let ((session (ddskk-code-ui--get :session))
        (checkpoint (ddskk-code-ui--get :checkpoint)))
    (setq ddskk-engine--registration-stack (cdr ddskk-engine--registration-stack))
    (skk-ime-session-restore session checkpoint)
    (with-current-buffer (skk-ime-session-buffer session)
      (when (eq skk-henkan-mode 'active) (skk-kakutei))
      (skk-insert-str text))
    t))

;; --- Editing and list navigation -------------------------------------------

(defun ddskk-code-ui--edit (op &optional key)
  "Apply OP (insert backspace delete left right home end) to the raw code."
  (let* ((editor (aref (ddskk-code-ui--frame) 3))
         (text (aref editor 0))
         (cursor (aref editor 1)))
    (cond
     ((eq op 'insert)
      (when (< (length text) ddskk-code-ui--max-code-length)
        (setq text (concat (substring text 0 cursor) (char-to-string key)
                           (substring text cursor))
              cursor (1+ cursor))))
     ((eq op 'backspace)
      (when (> cursor 0)
        (setq text (concat (substring text 0 (1- cursor)) (substring text cursor))
              cursor (1- cursor))))
     ((eq op 'delete)
      (when (< cursor (length text))
        (setq text (concat (substring text 0 cursor) (substring text (1+ cursor))))))
     ((eq op 'left) (when (> cursor 0) (setq cursor (1- cursor))))
     ((eq op 'right) (when (< cursor (length text)) (setq cursor (1+ cursor))))
     ((eq op 'home) (setq cursor 0))
     ((eq op 'end) (setq cursor (length text))))
    (aset editor 0 text)
    (aset editor 1 cursor)
    (ddskk-code-ui--put :message nil)
    t))

(defun ddskk-code-ui--commit-code ()
  "Resolve the typed code: insert a character or open the JIS list."
  (let* ((result (ddskk-code-input-resolve (aref (aref (ddskk-code-ui--frame) 3) 0))))
    (cond
     ((eq (plist-get result :kind) 'character)
      (ddskk-code-ui--finish (plist-get result :text)))
     (t (ddskk-code-ui--load-page
         (plist-get result :plane)
         (+ (* (1- (plist-get result :row)) 94) (1- (plist-get result :cell)))
         nil)))))

(defun ddskk-code-ui--select (index)
  "Insert the list entry INDEX of the current page, if it exists."
  (let ((item (nth index (ddskk-code-ui--get :items))))
    (when item (ddskk-code-ui--finish (plist-get item :text)))))

(defun ddskk-code-ui--move (delta)
  (let ((last (1- (length (ddskk-code-ui--get :items)))))
    (ddskk-code-ui--put :sel (max 0 (min (max last 0) (+ (ddskk-code-ui--get :sel) delta))))))

(defun ddskk-code-ui--page-next ()
  (let ((next (ddskk-code-ui--get :next)))
    (cond (next (ddskk-code-ui--load-page
                 (ddskk-code-ui--get :plane) next
                 (cons (ddskk-code-ui--get :start) (ddskk-code-ui--get :history))))
          (t (ddskk-code-ui--put :message "最終ページです")))))

(defun ddskk-code-ui--page-back ()
  "Go to the previous page, or back to the code field from the first page."
  (let ((history (ddskk-code-ui--get :history)))
    (cond (history (ddskk-code-ui--load-page (ddskk-code-ui--get :plane)
                                             (car history) (cdr history)))
          (t (ddskk-code-ui--put :phase 'edit :message nil)))))

(defun ddskk-code-ui--letter-index (key)
  "Return the 0-based list slot for selection KEY, or nil."
  (let ((key (if (and (>= key ?A) (<= key ?Z)) (+ key 32) key))
        (i 0) (slot nil))
    (while (< i (length ddskk-code-ui--letters))
      (when (= key (aref ddskk-code-ui--letters i)) (setq slot i))
      (setq i (1+ i)))
    slot))

(defun ddskk-code-ui--key (key)
  "Handle raw printable or editor KEY."
  (let ((menu (eq (ddskk-code-ui--get :phase) 'menu)))
    (cond
     ((or (= key 27) (= key 7)) (ddskk-code-ui--cancel))
     ((or (= key 13) (= key 10)) (ddskk-code-ui--control "COMMIT"))
     ((or (= key 127) (= key 8)) (ddskk-code-ui--control "BACKSPACE"))
     ((and menu (= key 32)) (ddskk-code-ui--page-next))
     ((and menu (= key ?/))
      (ddskk-code-ui--load-page (cond ((eq (ddskk-code-ui--get :plane) 1) 2) (t 1))
                                0 nil))
     (menu (let ((slot (ddskk-code-ui--letter-index key)))
             (when slot (ddskk-code-ui--select slot))))
     ((and (> key 32) (< key 127)) (ddskk-code-ui--edit 'insert key)))))

(defun ddskk-code-ui--control (name)
  "Handle the CONTROL command NAME (without the CONTROL prefix)."
  (let ((menu (eq (ddskk-code-ui--get :phase) 'menu)))
    (cond
     ((or (equal name "QUIT") (equal name "CANCEL")) (ddskk-code-ui--cancel))
     ((equal name "COMMIT")
      (cond (menu (ddskk-code-ui--select (ddskk-code-ui--get :sel)))
            (t (ddskk-code-ui--commit-code))))
     ((equal name "BACKSPACE")
      (cond (menu (ddskk-code-ui--page-back)) (t (ddskk-code-ui--edit 'backspace))))
     ((equal name "CONVERT") (when menu (ddskk-code-ui--page-next)))
     ((equal name "PREVIOUS") (when menu (ddskk-code-ui--page-back)))
     ((member name '("LEFT" "UP"))
      (cond (menu (ddskk-code-ui--move -1))
            ((equal name "LEFT") (ddskk-code-ui--edit 'left))))
     ((member name '("RIGHT" "DOWN"))
      (cond (menu (ddskk-code-ui--move 1))
            ((equal name "RIGHT") (ddskk-code-ui--edit 'right))))
     ((equal name "HOME")
      (cond (menu (ddskk-code-ui--put :sel 0)) (t (ddskk-code-ui--edit 'home))))
     ((equal name "END")
      (cond (menu (ddskk-code-ui--move 99)) (t (ddskk-code-ui--edit 'end))))
     ((equal name "DELETE") (unless menu (ddskk-code-ui--edit 'delete))))))

(defun ddskk-code-ui--register (word)
  "Handle a REGISTER payload: it is only ever a code, never a dictionary word."
  (cond
   ((eq (ddskk-code-ui--get :phase) 'menu)
    (ddskk-code-ui--select (ddskk-code-ui--get :sel)))
   (t (let ((editor (aref (ddskk-code-ui--frame) 3)))
        (when (and (stringp word) (> (length word) 0)
                   (<= (length word) ddskk-code-ui--max-code-length))
          (aset editor 0 word)
          (aset editor 1 (length word)))
        (ddskk-code-ui--commit-code)))))

(defun ddskk-code-ui-dispatch (line)
  "Handle the KEY, CONTROL or REGISTER protocol LINE while code is active."
  (when (ddskk-code-ui-active-p)
    (condition-case err
        (cond
         ((string-match "\\`KEY \\([0-9]+\\)\\'" line)
          (ddskk-code-ui--key (string-to-number (match-string 1 line))))
         ((and (> (length line) 18)
               (member (substring line 0 18)
                       '("CONTROL FEED-KEYS " "CONTROL FEED-UTF8 ")))
          (let ((keys (ddskk-engine--request-keys line 18)))
            (dolist (key (and (stringp keys) (string-to-list keys)))
              (when (ddskk-code-ui-active-p) (ddskk-code-ui--key key)))))
         ((string-match "\\`REGISTER \\([0-9a-f]+\\)\\'" line)
          (ddskk-code-ui--register (ddskk-engine--unhex (match-string 1 line))))
         ((string-match "\\`CONTROL \\([A-Z]+\\)\\'" line)
          (ddskk-code-ui--control (match-string 1 line))))
      (error
       (let ((message (ddskk-code-ui--explain err)))
         (when (ddskk-code-ui-active-p)
           (ddskk-code-ui--put :message message)))))
    t))

;; --- Display ----------------------------------------------------------------

(defun ddskk-code-ui--edit-text ()
  "Return (TEXT . CURSOR) of the code field display."
  (let* ((editor (aref (ddskk-code-ui--frame) 3))
         (prompt "コード入力: ")
         (message (ddskk-code-ui--get :message)))
    (cons (concat prompt (aref editor 0)
                  "  [U+3042 / 2422 / 2-4-2  Enter:確定 空Enter:一覧 Esc:取消]"
                  (if message (concat "  ※" message) ""))
          (+ (length prompt) (aref editor 1)))))

(defun ddskk-code-ui--menu-text ()
  "Return (TEXT . CURSOR) of the JIS list display."
  (let ((i 0) (parts nil) (selected (ddskk-code-ui--get :sel))
        (message (ddskk-code-ui--get :message)))
    (dolist (item (ddskk-code-ui--get :items))
      (setq parts
            (cons (concat (if (= i selected) "▶" "")
                          (char-to-string (aref ddskk-code-ui--letters i)) ":"
                          (plist-get item :text) "("
                          (number-to-string (plist-get item :row)) "-"
                          (number-to-string (plist-get item :cell)) ")")
                  parts)
            i (1+ i)))
    (let ((text (concat "JIS第" (number-to-string (ddskk-code-ui--get :plane)) "面 "
                        (mapconcat #'identity (nreverse parts) " ")
                        "  [文字キー/Enter:挿入 Space:次 BS:前 ←→:選択 /:面切替 Esc:取消]"
                        (if message (concat "  ※" message) ""))))
      (cons text (length text)))))

(defun ddskk-code-ui-display-state ()
  "Return the registration-mode state plist for the active code frame."
  (let ((frame (ddskk-code-ui--frame)))
    (unless frame (error "The code input is not active"))
    (let* ((view (cond ((eq (ddskk-code-ui--get :phase) 'menu) (ddskk-code-ui--menu-text))
                       (t (ddskk-code-ui--edit-text))))
           (state (copy-sequence (skk-ime-session-snapshot ddskk-engine--session))))
      (setq state (plist-put state :mode 'registration))
      (setq state (plist-put state :text (car view)))
      (setq state (plist-put state :cursor (cdr view)))
      (setq state (plist-put state :composition-start nil))
      (setq state (plist-put state :pending-romaji ""))
      (setq state (plist-put state :candidate-index -1))
      (setq state (plist-put state :candidates nil))
      (setq state (plist-put state :registration-reading (aref frame 1)))
      (plist-put state :registration-purpose "code"))))

(provide 'skk-code-ui)

;;; skk-code-ui.el ends here
