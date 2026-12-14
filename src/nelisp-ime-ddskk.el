;;; nelisp-ime-ddskk.el --- DDSKK engine for nelisp-ime -*- lexical-binding: t; -*-
;; SPDX-License-Identifier: GPL-3.0-or-later

(require 'nelisp-ime)

(defconst nelisp-ime-ddskk--root
  (file-name-directory (directory-file-name
                        (file-name-directory (or load-file-name buffer-file-name)))))
(defvar nelisp-ime-ddskk--functions nil)
(defvar nelisp-ime-ddskk--loaded nil)
(defvar ddskk-engine-stdio-library-only nil)
(defvar nelisp-ime-ddskk--load-function (symbol-function 'load))

(defun nelisp-ime-ddskk--load (file &rest arguments)
  "Resolve DDSKK resources inside its package rather than the caller's cwd."
  (let ((path file))
    (cond ((or (string-prefix-p "engine/" file)
               (string-prefix-p "vendor/ddskk/" file))
           (setq path (expand-file-name file nelisp-ime-ddskk--root)))
          ((equal file "../nelisp/src/nelisp-buffer.el")
           (setq path
                 (or (getenv "NELISP_IME_BUFFER_SOURCE")
                     (let ((packaged (expand-file-name "runtime/nelisp-buffer.el"
                                                       nelisp-ime-ddskk--root)))
                       (if (file-exists-p packaged) packaged
                         (expand-file-name "../../../nelisp/src/nelisp-buffer.el"
                                           nelisp-ime-ddskk--root)))))))
    (apply nelisp-ime-ddskk--load-function path arguments)))

(defun nelisp-ime-ddskk--install (column)
  "Install function COLUMN from the saved DDSKK compatibility boundary."
  (dolist (entry nelisp-ime-ddskk--functions)
    (fset (car entry) (nth column entry))))

(defun nelisp-ime-ddskk--ensure ()
  "Load the genuine DDSKK engine while retaining the host's function cells."
  (unless nelisp-ime-ddskk--loaded
    (let (before completed
          (ddskk-engine-stdio-library-only t)
          (load-path (cons (expand-file-name "vendor/ddskk" nelisp-ime-ddskk--root) load-path))
          (nelisp--current-buffer (and (boundp 'nelisp--current-buffer)
                                       nelisp--current-buffer)))
      (mapatoms (lambda (symbol)
                  (when (fboundp symbol)
                    (push (cons symbol (symbol-function symbol)) before))))
      (unwind-protect
          (progn
            (fset 'load #'nelisp-ime-ddskk--load)
            (load "engine/ddskk-engine-stdio.el" nil t)
            (setq completed t))
        (dolist (entry before)
          (unless (eq (cdr entry) (symbol-function (car entry)))
            (push (list (car entry) (cdr entry) (symbol-function (car entry)))
                  nelisp-ime-ddskk--functions)
            (fset (car entry) (cdr entry)))))
      (setq nelisp-ime-ddskk--loaded completed))))

(defun nelisp-ime-ddskk-call (id command &optional stdout)
  "Run native COMMAND for ID with DDSKK's compatibility functions scoped."
  (nelisp-ime-ddskk--ensure)
  (let ((load-path (cons (expand-file-name "vendor/ddskk" nelisp-ime-ddskk--root) load-path))
        (nelisp--current-buffer (and (boundp 'nelisp-buffer--current)
                                    nelisp-buffer--current)))
    (unwind-protect
        (progn (nelisp-ime-ddskk--install 2)
               (cond (stdout (ddskk-engine-dispatch-line-to-stdout command))
                     (id (ddskk-engine--dispatch-session-line id command))
                     (t (ddskk-engine-dispatch-line command))))
      (nelisp-ime-ddskk--install 1))))

(defun nelisp-ime-ddskk--unhex (hex)
  "Decode a native protocol HEX field."
  (if (equal hex "-") ""
    (let ((index 0) scalars)
      (while (< index (length hex))
        (push (string-to-number (substring hex index (+ index 6)) 16) scalars)
        (setq index (+ index 6)))
      (apply #'string (nreverse scalars)))))

(defun nelisp-ime-ddskk--state (id session line)
  "Publish native STATE LINE through the common framework snapshot API."
  (unless (string-prefix-p "STATE " line)
    (error "nelisp-ime-ddskk: %s" line))
  (let* ((fields (split-string line " " t))
         (mode (intern (nth 1 fields)))
         (text (nelisp-ime-ddskk--unhex (nth 4 fields)))
         (pending (nelisp-ime-ddskk--unhex (nth 5 fields)))
         (start (string-to-number (nth 3 fields)))
         (committed (and (< start 0) (equal pending "") text))
         (candidate-text (and (nth 7 fields) (nth 7 fields)))
         (candidates (unless (or (null candidate-text) (equal candidate-text "-"))
                       (mapcar #'nelisp-ime-ddskk--unhex
                               (split-string candidate-text "," t)))))
    (setq session (plist-put session :ddskk-mode mode))
    (setq session (plist-put session :preedit (if committed "" text)))
    (setq session (plist-put session :reading (if committed "" text)))
    (setq session (plist-put session :pending pending))
    (setq session (plist-put session :candidates
                             (mapcar (lambda (surface) (list :surface surface)) candidates)))
    (setq session (plist-put session :candidate-index (string-to-number (nth 6 fields))))
    (puthash id session nelisp-ime-sessions)
    (let ((snapshot (nelisp-ime--snapshot session committed)))
      ;; Native STATE uses absolute text positions, whereas the common API
      ;; separates a completed commit from its remaining preedit.
      (plist-put snapshot :composition-start (if committed -1 start)))))

(defun nelisp-ime-ddskk--feed (id session event)
  "Translate normalized EVENT into genuine DDSKK commands."
  (let* ((op (plist-get event :op)) (key (plist-get event :key)) command result)
    (setq command
          (cond ((eq op :insert) nil)
                ((eq op :key)
                 (cond ((equal key "Enter") "CONTROL COMMIT")
                       ((equal key "Backspace") "CONTROL BACKSPACE")
                       ((equal key "Escape") "CONTROL QUIT")
                       ((equal key "Space") "KEY 32")
                       ((and (stringp key) (= (length key) 1))
                        (concat "KEY " (number-to-string (aref key 0))))
                       (t (error "nelisp-ime-ddskk: unsupported key %s" key))))
                ((eq op :backspace) "CONTROL BACKSPACE")
                ((eq op :convert) "CONTROL CONVERT")
                ((eq op :previous) "CONTROL PREVIOUS")
                ((eq op :commit) "CONTROL COMMIT")
                ((eq op :cancel) "CONTROL CANCEL")
                ((eq op :revert) "CONTROL QUIT")
                ((eq op :select-candidate)
                 (concat "SELECT-CANDIDATE " (number-to-string (plist-get event :index)) " SELECT"))
                (t (error "nelisp-ime-ddskk: unsupported operation %s" op))))
    (if command (setq result (nelisp-ime-ddskk-call id command))
      (let ((text (plist-get event :text)) (index 0) (commit ""))
        (unless (stringp text) (error "nelisp-ime-ddskk: :insert requires text"))
        (while (< index (length text))
          (setq result (nelisp-ime-ddskk--feed id session
                                            (list :op :key :key (substring text index (1+ index)))))
          (setq commit (concat commit (or (plist-get result :commit) "")))
          (setq session (gethash id nelisp-ime-sessions) index (1+ index)))
        (setq result (or result (nelisp-ime--snapshot session)))
        (setq result (plist-put result :commit (unless (equal commit "") commit)))))
    (if command (nelisp-ime-ddskk--state id session result) result)))

(defun nelisp-ime-ddskk--close (id _session)
  "Release DDSKK state belonging to framework session ID."
  (when nelisp-ime-ddskk--loaded (nelisp-ime-ddskk-call id "CLOSE")))

(defun nelisp-ime-ddskk--reset (id _session)
  "Reset the genuine DDSKK session at the framework reset boundary."
  (when nelisp-ime-ddskk--loaded (nelisp-ime-ddskk-call id "RESET")))

;;;###autoload
(nelisp-ime-engine-register 'ddskk :feed #'nelisp-ime-ddskk--feed
                            :mode (lambda (session) (or (plist-get session :ddskk-mode) 'hiragana))
                            :reset #'nelisp-ime-ddskk--reset
                            :session-close #'nelisp-ime-ddskk--close)

(provide 'nelisp-ime-ddskk)
;;; nelisp-ime-ddskk.el ends here
