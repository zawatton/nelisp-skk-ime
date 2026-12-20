;;; nelisp-ime-emacs.el --- Modal-editor aware inline Windows NeLisp IME integration -*- lexical-binding: t; -*-

;; Copyright (C) 2026 nelisp-skk-ime contributors
;; SPDX-License-Identifier: GPL-3.0-or-later

;;; Commentary:
;; Native Windows TSF integration; no Emacs input method.  Evil and meow are
;; supported without a dependency on either (see README.org).
;; Configure Apps\emacs.exe once as described in README.org.

;;; Code:
(require 'cl-lib)
(require 'json)
(defgroup nelisp-ime-emacs nil "Windows NeLisp IME integration." :group 'environment)
(defcustom nelisp-ime-emacs-open-states '(insert replace)
  "Modal-editor states whose entry opens the IME in the selected buffer."
  :type '(repeat symbol))
(defcustom nelisp-ime-emacs-command-states
  '(normal visual motion operator keypad beacon)
  "Modal-editor states in which keys are commands, never text.
The native IME passes every key through in these states."
  :type '(repeat symbol))
(defcustom nelisp-ime-emacs-escape-leaves-insert t
  "Non-nil: an ESC the IME consumed is replayed to leave an open state.
The context of a state in `nelisp-ime-emacs-open-states' is then `insert'.
Nil makes such states plain `text', so the IME never reports ESC."
  :type 'boolean)
(defcustom nelisp-ime-emacs-closed-style 'close
  "What to do where this package would close the IME.
`close' closes it.  `latin' keeps it open and requests SKK latin mode."
  :type '(choice (const :tag "Close the IME" close)
                 (const :tag "Keep open in SKK latin mode" latin)))
(defcustom nelisp-ime-emacs-modal-state-functions
  '(nelisp-ime-emacs-evil-state nelisp-ime-emacs-meow-state)
  "Functions returning the modal-editor state of the current buffer.
Each is called in the buffer and returns a state symbol, or nil when its
editor is not active there.  The first non-nil value wins."
  :type '(repeat function))
(defvar evil-state)
(defvar evil-local-mode)
(defvar meow-mode)
(defvar meow--current-state)
(defvar meow-switch-state-hook)
(defvar isearch-mode)

(defun nelisp-ime-emacs-evil-state ()
  "Return the Evil state of the current buffer, or nil when Evil is off."
  (and (bound-and-true-p evil-local-mode) (bound-and-true-p evil-state)))

(defun nelisp-ime-emacs-meow-state ()
  "Return the meow state of the current buffer, or nil when meow is off."
  (and (bound-and-true-p meow-mode) (boundp 'meow--current-state)
       meow--current-state))

(defun nelisp-ime-emacs--modal-state ()
  "Return the first non-nil state from the modal state functions, or nil."
  (cl-some (lambda (function) (and (functionp function) (funcall function)))
           nelisp-ime-emacs-modal-state-functions))
(defcustom nelisp-ime-emacs-open-mode-function nil
  "Function selecting SKK mode for an opening or a changed editing context.
Return `latin' for ASCII with the IME open, `kana' for hiragana, or nil to
preserve its mode. Called in the selected window's buffer. Requires inline
preedit and a core supporting MODE requests. An unchanged return value never
reasserts a mode during typing: C-j remains free to switch latin to kana."
  :type '(choice (const nil) function))
(defvar nelisp-ime-emacs--open-mode-context nil)
(defvar nelisp-ime-emacs--pending-open-mode nil)
(defvar nelisp-ime-emacs--mode-hint nil
  "Latest accepted native display base (a string) or nil.
Display-only information mirrored to native clients; never a mode command.")
(defvar nelisp-ime-emacs--command-bit nil
  "Last observed command-context bit (0 or 1), or nil before the first check.")
(defvar nelisp-ime-emacs--label)
(defvar nelisp-ime-emacs-mode)
(defvar nelisp-ime-emacs--latin-context nil
  "The (FRAME BUFFER) for which `latin' closed style last requested latin.")

(defun nelisp-ime-emacs--send-open-mode ()
  ;; Every authenticated connection gets the request: one Emacs process can
  ;; host several text service instances (one per TSF thread), and only the
  ;; instance that handles the next key knows it.
  (when nelisp-ime-emacs--pending-open-mode
    (let* ((target (symbol-name nelisp-ime-emacs--pending-open-mode))
           (line (format "MODE %s\n" target))
           sent)
      (dolist (client (nelisp-ime-emacs--inline-authenticated-clients))
        (when (nelisp-ime-emacs--send-mode-line client target line) (setq sent t)))
      (when sent (setq nelisp-ime-emacs--pending-open-mode nil)))))

(defun nelisp-ime-emacs--send-mode-line (client target line)
  "Send MODE LINE for TARGET (a string) to CLIENT; return non-nil on success."
  ;; Barrier: until this peer acknowledges the request, a MODE-STATE it
  ;; sends may predate the request and is ignored.  Set before the write;
  ;; a failed write disconnects the peer, which discards the property.
  (process-put client 'mode-waiting target)
  (nelisp-ime-emacs--inline-send client line))

(defun nelisp-ime-emacs--request-open-mode (open &optional force)
  "Request the selected context's mode once; FORCE marks a new opening."
  (when open
    ;; An opening supersedes a latin request of the `latin' closed style,
    ;; sent or still pending, and the next insert entry asks for its mode.
    (when nelisp-ime-emacs--latin-context
      (setq nelisp-ime-emacs--latin-context nil
            nelisp-ime-emacs--open-mode-context nil
            nelisp-ime-emacs--pending-open-mode nil)))
  (if (not open)
      (progn
        (setq nelisp-ime-emacs--open-mode-context nil)
        ;; A latin request that has not reached a client stays pending.
        (unless nelisp-ime-emacs--latin-context
          (setq nelisp-ime-emacs--pending-open-mode nil)))
    (when nelisp-ime-emacs-open-mode-function
      (with-current-buffer (window-buffer (selected-window))
        (let* ((mode (funcall nelisp-ime-emacs-open-mode-function))
               (context (list (selected-frame) (current-buffer) mode)))
          (unless (memq mode '(nil kana latin))
            (error "IME open mode must be nil, kana or latin: %S" mode))
          (when (or force (not (equal context nelisp-ime-emacs--open-mode-context)))
            ;; A new explicit request (forced opening, or an actual MODE to
            ;; send) invalidates the accepted display hint.  A context change
            ;; that requests no mode leaves the native display untouched.
            (when (or force mode) (nelisp-ime-emacs--clear-mode-hint))
            (setq nelisp-ime-emacs--open-mode-context context
                  nelisp-ime-emacs--pending-open-mode mode)
            (nelisp-ime-emacs--send-open-mode)))))))

(defun nelisp-ime-emacs--request-latin ()
  "Keep the IME open and request SKK latin mode for the selected context.
An unsent request stays pending until the next handshake."
  (setq nelisp-ime-emacs--open-mode-context nil
        nelisp-ime-emacs--pending-open-mode 'latin
        nelisp-ime-emacs--latin-context
        (list (selected-frame) (window-buffer (selected-window))))
  (nelisp-ime-emacs--clear-mode-hint)
  (nelisp-ime-emacs--send-open-mode))

(defun nelisp-ime-emacs--apply-open (open &optional force)
  "Apply the desired OPEN status and its mode request; FORCE marks an opening.
Where OPEN is nil, `nelisp-ime-emacs-closed-style' decides between closing
the IME and keeping it open in latin mode."
  (if (or open (not (eq nelisp-ime-emacs-closed-style 'latin)))
      (progn
        (when (fboundp 'w32-set-ime-open-status)
          (w32-set-ime-open-status (and open t)))
        (nelisp-ime-emacs--request-open-mode open force)
        (unless open
          (setq nelisp-ime-emacs--label "")
          (nelisp-ime-emacs--restore (selected-frame))))
    (when (fboundp 'w32-set-ime-open-status) (w32-set-ime-open-status t))
    (nelisp-ime-emacs--request-latin)))

(defun nelisp-ime-emacs--check-open-mode ()
  "Detect a context transition without overriding IME mode keys."
  (when (and nelisp-ime-emacs-mode nelisp-ime-emacs-open-mode-function
             (not (minibufferp)))
    (nelisp-ime-emacs--request-open-mode
     (if (nelisp-ime-emacs--modal-state)
         (nelisp-ime-emacs--desired-open)
       (and (fboundp 'w32-get-ime-open-status) (w32-get-ime-open-status))))))

(defcustom nelisp-ime-emacs-poll-interval 0.1
  "Seconds between focused-frame registry polls."
  :type 'number)
(defcustom nelisp-ime-emacs-registry-key
  (or (getenv "NATIVEIME_REGISTRY_KEY") "Software\\NativeIME")
  "HKCU settings key shared with the DLL."
  :type 'string)
(defcustom nelisp-ime-emacs-dark-colors
  '(("hiragana" . "pink") ("katakana" . "spring green")
    ("jisx0201" . "thistle") ("wide-latin" . "gold")
    ("latin" . "gray") ("abbrev" . "orange"))
  "Cursor colors on dark frames."
  :type '(alist :key-type string :value-type color))
(defcustom nelisp-ime-emacs-light-colors
  '(("hiragana" . "coral4") ("katakana" . "forest green")
    ("jisx0201" . "blueviolet") ("wide-latin" . "gold")
    ("latin" . "ivory4") ("abbrev" . "dark orange"))
  "Cursor colors on light frames."
  :type '(alist :key-type string :value-type color))
(defcustom nelisp-ime-emacs-mode-line t
  "Display a mode label in the global mode line."
  :type 'boolean)
(defcustom nelisp-ime-emacs-coalesce-commit t
  "Insert pending non-ASCII IME commit characters in one command."
  :type 'boolean)
(defcustom nelisp-ime-emacs-inline-preedit t
  "Render the IME's preedit inline while `nelisp-ime-emacs-mode' is on.
On Windows this is enabled by default.  Elsewhere, explicitly set
`nelisp-ime-emacs-inline-directory' or NELISP_IME_INLINE_DIR to opt in."
  :type 'boolean
  :set (lambda (symbol value)
         (set-default symbol value)
         (when (and (bound-and-true-p nelisp-ime-emacs-mode)
                    (fboundp 'nelisp-ime-emacs--inline-start))
           (if value (nelisp-ime-emacs--inline-start)
             (nelisp-ime-emacs--inline-stop)))))
(defcustom nelisp-ime-emacs-inline-directory nil
  "Local discovery directory, or nil for the Windows default.
NELISP_IME_INLINE_DIR takes precedence.  The Windows default is
DDSKK/emacs-inline under LOCALAPPDATA.  Setting a directory also opts
into inline preedit on other systems."
  :type '(choice (const nil) directory)
  :set (lambda (symbol value)
         (set-default symbol value)
         (when (and (bound-and-true-p nelisp-ime-emacs-mode)
                    (fboundp 'nelisp-ime-emacs--inline-start))
           (nelisp-ime-emacs--inline-stop)
           (nelisp-ime-emacs--inline-start))))
(defface nelisp-ime-emacs-preedit '((t (:inherit underline)))
  "Face for inline IME composition text.")
(defvar nelisp-ime-emacs-before-open-hook nil
  "Predicates called before opening. Any nil return vetoes opening.
For example, add `nelisp-ime-emacs-outside-org-src-p'.")
(defvar nelisp-ime-emacs--timer nil)
(defvar nelisp-ime-emacs--reconcile-timer nil)
(defvar nelisp-ime-emacs--selection nil)
(defvar nelisp-ime-emacs--label "")
(defvar nelisp-ime-emacs--base-mode "hiragana")
(defvar nelisp-ime-emacs--cursors (make-hash-table :test #'eq))
(defvar nelisp-ime-emacs--ime-colors (make-hash-table :test #'eq)
  "Active IME cursor color per frame, independent of transient labels.")
(defvar nelisp-ime-emacs--closing-frames (make-hash-table :test #'eq)
  "Frames with one confirmed closed snapshot; require a second to restore.")
(defvar nelisp-ime-emacs--warned nil)
(defvar nelisp-ime-emacs-mode nil)
(defvar nelisp-ime-emacs--draining-commit nil)
(defvar nelisp-ime-emacs--inline-server nil)
(defvar nelisp-ime-emacs--inline-client nil)
(defvar nelisp-ime-emacs--inline-connections nil)
(defvar nelisp-ime-emacs--inline-token nil)
(defvar nelisp-ime-emacs--inline-file nil)
(defvar nelisp-ime-emacs--inline-overlay nil)
(defvar nelisp-ime-emacs--inline-warned nil)
(defvar nelisp-ime-emacs--inline-test-pid nil
  "Override the discovery PID and HELLO PID in tests only.")
(declare-function w32-read-registry "w32fns.c" (root key name))
(declare-function w32-set-ime-open-status "w32fns.c" (status))
(declare-function w32-get-ime-open-status "w32fns.c" ())
(declare-function evil-refresh-cursor "evil-core")

(defun nelisp-ime-emacs-outside-org-src-p ()
  "Permit opening only outside Org source blocks."
  (not (and (derived-mode-p 'org-mode)
            (fboundp 'org-in-src-block-p) (org-in-src-block-p))))

(defun nelisp-ime-emacs--state ()
  (or (nelisp-ime-emacs--modal-state) 'insert))

(defun nelisp-ime-emacs--focused-frame ()
  (cl-find-if (lambda (frame) (eq (frame-focus-state frame) t)) (frame-list)))

(defun nelisp-ime-emacs--restore (frame)
  (remhash frame nelisp-ime-emacs--closing-frames)
  (remhash frame nelisp-ime-emacs--ime-colors)
  (when (frame-live-p frame)
    (with-selected-frame frame
      (let ((color (gethash frame nelisp-ime-emacs--cursors)))
        (when (and color (not (equal color (frame-parameter frame 'cursor-color))))
          (set-cursor-color color))
        (remhash frame nelisp-ime-emacs--cursors)
        (when (and color (bound-and-true-p evil-local-mode)
                   (fboundp 'evil-refresh-cursor))
          (evil-refresh-cursor))))))

(defun nelisp-ime-emacs--cursor-color (frame)
  "Resolve the current script's DDSKK override or background palette."
  (let ((variable (cdr (assoc nelisp-ime-emacs--base-mode
                              '(("hiragana" . skk-cursor-hiragana-color)
                                ("katakana" . skk-cursor-katakana-color)
                                ("jisx0201" . skk-cursor-jisx0201-color)
                                ("wide-latin" . skk-cursor-jisx0208-latin-color)
                                ("latin" . skk-cursor-latin-color)
                                ("abbrev" . skk-cursor-abbrev-color))))))
    (if (and variable (boundp variable)) (symbol-value variable)
      (cdr (assoc nelisp-ime-emacs--base-mode
                  (if (eq (or frame-background-mode
                              (frame-parameter frame 'background-mode)) 'dark)
                      nelisp-ime-emacs-dark-colors nelisp-ime-emacs-light-colors))))))

(defun nelisp-ime-emacs-current-cursor-color (&optional frame)
  "Return FRAME's cached managed IME color, or nil when unmanaged.
Use the frame's selected window, independently of the current buffer.
This accessor performs no native reads or palette recomputation."
  (let ((frame (or frame (selected-frame))))
    (and nelisp-ime-emacs-mode (frame-live-p frame)
         (with-current-buffer (window-buffer (frame-selected-window frame))
           (memq (nelisp-ime-emacs--state) nelisp-ime-emacs-open-states))
         (gethash frame nelisp-ime-emacs--ime-colors))))

(defun nelisp-ime-emacs--evil-set-cursor-color (function color)
  "Keep Evil's shape updates without resetting an active IME color."
  (let ((ime-color (nelisp-ime-emacs-current-cursor-color)))
    (if ime-color
        (unless (equal ime-color (frame-parameter nil 'cursor-color))
          (funcall function ime-color))
      (funcall function color))))

(defun nelisp-ime-emacs--state-entry ()
  "Follow a modal state entry only in the selected window's buffer."
  (let ((state (nelisp-ime-emacs--modal-state)))
    (when (and nelisp-ime-emacs-mode state
               (eq (current-buffer) (window-buffer (selected-window))))
      ;; Context before any MODE request this entry produces.
      (nelisp-ime-emacs--check-context t)
      (nelisp-ime-emacs--apply-open
       (and (memq state nelisp-ime-emacs-open-states)
            (run-hook-with-args-until-failure
             'nelisp-ime-emacs-before-open-hook)
            t)
       t))))

(defun nelisp-ime-emacs-state-changed (&rest _)
  "Follow a state change of the current buffer's modal editor.
Put this on the state-change hook of any modal package; arguments are ignored."
  (nelisp-ime-emacs--state-entry))

(defun nelisp-ime-emacs--read (key name)
  (when (fboundp 'w32-read-registry)
    (condition-case nil (w32-read-registry 'HKCU key name) (error nil))))

(defun nelisp-ime-emacs--selected-context ()
  "Return the real selected window and its buffer, independent of current buffer."
  (let ((window (selected-window)))
    (cons window (window-buffer window))))

(defun nelisp-ime-emacs--desired-open ()
  "Compute the selected buffer's requested IME status at its window point."
  (let ((window (selected-window)))
    (with-current-buffer (window-buffer window)
      (save-excursion
        (goto-char (window-point window))
        (let ((state (nelisp-ime-emacs--modal-state)))
          (and state
               (memq state nelisp-ime-emacs-open-states)
               (run-hook-with-args-until-failure
                'nelisp-ime-emacs-before-open-hook)
               t))))))

(defun nelisp-ime-emacs--reconcile ()
  "Reconcile a coalesced selection or focus event with the actual IME status."
  (setq nelisp-ime-emacs--reconcile-timer nil)
  (when nelisp-ime-emacs-mode
    (setq nelisp-ime-emacs--selection (nelisp-ime-emacs--selected-context))
    (nelisp-ime-emacs--check-context)
    ;; Minibuffer entry/exit retains its existing behavior.
    (unless (minibufferp (cdr nelisp-ime-emacs--selection))
      (when (and (fboundp 'w32-get-ime-open-status)
                 (fboundp 'w32-set-ime-open-status))
        (let ((open (nelisp-ime-emacs--desired-open))
              (actual (and (w32-get-ime-open-status) t)))
          (unless (if (eq nelisp-ime-emacs-closed-style 'latin)
                      ;; The IME stays open: compare with the last latin
                      ;; request instead, so nothing is resent unchanged.
                      (if open
                          (and actual (not nelisp-ime-emacs--latin-context))
                        (and actual
                             (equal nelisp-ime-emacs--latin-context
                                    (list (selected-frame)
                                          (cdr nelisp-ime-emacs--selection)))))
                    (eq open actual))
            (nelisp-ime-emacs--apply-open open t)))))))

(defun nelisp-ime-emacs--schedule-reconcile ()
  (unless nelisp-ime-emacs--reconcile-timer
    (setq nelisp-ime-emacs--reconcile-timer
          (run-at-time 0 nil #'nelisp-ime-emacs--reconcile))))

(defun nelisp-ime-emacs--selection-change (frame)
  "Handle global window hooks for FRAME, ignoring unchanged selections."
  (when (and nelisp-ime-emacs-mode (eq frame (selected-frame))
             (not (equal nelisp-ime-emacs--selection
                         (nelisp-ime-emacs--selected-context))))
    (nelisp-ime-emacs--schedule-reconcile)))

(defun nelisp-ime-emacs--focus-change ()
  "Reconcile when the selected frame gains focus."
  (when (and nelisp-ime-emacs-mode
             (eq (frame-focus-state (selected-frame)) t))
    (nelisp-ime-emacs--schedule-reconcile)))

;;;###autoload
(defun nelisp-ime-emacs-describe ()
  "Show the selected buffer's modal state and desired/actual IME status."
  (interactive)
  (let* ((buffer (window-buffer (selected-window)))
         (state (with-current-buffer buffer
                  (nelisp-ime-emacs--modal-state)))
         (desired (nelisp-ime-emacs--desired-open))
         (actual (if (fboundp 'w32-get-ime-open-status)
                     (if (w32-get-ime-open-status) "open" "closed")
                   "unavailable"))
         (mode (nelisp-ime-emacs--read
                (format "%s\\Clients\\%d" nelisp-ime-emacs-registry-key (emacs-pid))
                "mode")))
    (message "Buffer: %s; Modal state: %s; desired IME: %s; actual IME: %s; published mode: %s"
             (buffer-name buffer) state (if desired "open" "closed") actual
             (or mode "unavailable"))))

(defun nelisp-ime-emacs--check-settings ()
  (when (and (fboundp 'w32-read-registry) (not nelisp-ime-emacs--warned)
             (not (equal 1 (nelisp-ime-emacs--read
                            (concat nelisp-ime-emacs-registry-key "\\Apps\\emacs.exe")
                            "PublishState"))))
    (setq nelisp-ime-emacs--warned t)
    (display-warning 'nelisp-ime-emacs
                     "Apps\\emacs.exe\\PublishState is off; set DWORD 1 (see README.org).")))

(defun nelisp-ime-emacs--poll ()
  "Read a consistent state only while a frame has focus."
  (when-let* ((frame (and nelisp-ime-emacs-mode
                         (nelisp-ime-emacs--focused-frame))))
    (with-selected-frame frame
      (nelisp-ime-emacs--check-settings)
      (let* ((key (format "%s\\Clients\\%d" nelisp-ime-emacs-registry-key (emacs-pid)))
             (revision (nelisp-ime-emacs--read key "revision"))
             (sequence (nelisp-ime-emacs--read key "sequence"))
             (mode (nelisp-ime-emacs--read key "mode"))
             (open (nelisp-ime-emacs--read key "open")))
        (when (and sequence (integerp revision) (zerop (% revision 2))
                   (equal revision (nelisp-ime-emacs--read key "revision"))
                   (equal sequence (nelisp-ime-emacs--read key "sequence")))
          ;; Every side effect below forces a frame or mode-line redisplay,
          ;; which costs 10-30 ms in large buffers; at 10 Hz that is a
          ;; sizable share of a core, so apply only actual changes.
          (let* ((old-label nelisp-ime-emacs--label)
                 (closed (and (equal open 0)
                              ;; Native status may lag a focus/composition
                              ;; publication.  Require agreement, then two
                              ;; polls so a one-poll close cannot flash.
                              (or (not (display-graphic-p frame))
                                  (not (fboundp 'w32-get-ime-open-status))
                                  (not (w32-get-ime-open-status)))))
                 (confirmed (and closed (gethash frame nelisp-ime-emacs--closing-frames))))
            (if closed (puthash frame t nelisp-ime-emacs--closing-frames)
              (remhash frame nelisp-ime-emacs--closing-frames))
            (cond
             ((or (not (memq (nelisp-ime-emacs--state) nelisp-ime-emacs-open-states))
                  confirmed)
                (unless (equal old-label "")
                  (setq nelisp-ime-emacs--label "")
                  (nelisp-ime-emacs--restore frame)))
             ((equal open 1)
              ;; Preedit/candidate/registration are engine states, not scripts.
              ;; Retain the last input script for their cursor and label.
              (when (member mode '("hiragana" "katakana" "jisx0201" "wide-latin" "latin" "abbrev"))
                (setq nelisp-ime-emacs--base-mode mode))
              (unless (gethash frame nelisp-ime-emacs--cursors)
                (puthash frame (frame-parameter frame 'cursor-color) nelisp-ime-emacs--cursors))
              (let ((color (nelisp-ime-emacs--cursor-color frame)))
                (unless (equal color (gethash frame nelisp-ime-emacs--ime-colors))
                  (puthash frame color nelisp-ime-emacs--ime-colors))
                (when (and color (not (equal color (frame-parameter frame 'cursor-color))))
                  (set-cursor-color color)))
              (setq nelisp-ime-emacs--label
                    (or (cdr (assoc nelisp-ime-emacs--base-mode
                                    '(("hiragana" . "[あ]") ("katakana" . "[ア]")
                                      ("jisx0201" . "[ｱ]") ("wide-latin" . "[Ａ]")
                                      ("latin" . "[A]") ("abbrev" . "[aA]")))) ""))))
            (unless (equal old-label nelisp-ime-emacs--label)
              (force-mode-line-update t))))))))

(defun nelisp-ime-emacs--install-evil-hooks ()
  (advice-add 'evil-set-cursor-color :around #'nelisp-ime-emacs--evil-set-cursor-color)
  (dolist (state '(normal insert replace visual motion operator emacs))
    (add-hook (intern (format "evil-%s-state-entry-hook" state))
              #'nelisp-ime-emacs-state-changed)))

(defun nelisp-ime-emacs--install-meow-hooks ()
  ;; The hook runs with the new STATE after it is set; add-hook is safe
  ;; before meow is loaded, because meow's defvar keeps a bound value.
  (add-hook 'meow-switch-state-hook #'nelisp-ime-emacs-state-changed))

(defconst nelisp-ime-emacs--context-hooks
  '(minibuffer-setup-hook isearch-mode-hook isearch-mode-end-hook)
  "Hooks on which the context is published; post-command does not run there.")

(with-eval-after-load 'evil
  (when nelisp-ime-emacs-mode (nelisp-ime-emacs--install-evil-hooks)))

(defun nelisp-ime-emacs--inline-directory ()
  (or (let ((directory (getenv "NELISP_IME_INLINE_DIR")))
        (and directory (not (equal directory "")) directory))
      nelisp-ime-emacs-inline-directory
      (and (eq system-type 'windows-nt) (getenv "LOCALAPPDATA")
           (expand-file-name "DDSKK/emacs-inline" (getenv "LOCALAPPDATA")))))

(defun nelisp-ime-emacs--inline-pid ()
  (or nelisp-ime-emacs--inline-test-pid (emacs-pid)))

(defun nelisp-ime-emacs--inline-random-token ()
  "Return 128 bits of OS-backed entropy as 32 hexadecimal characters."
  (require 'gnutls)
  (let ((bytes
         (if (memq 'digests (gnutls-available-p))
             ;; iv-auto uses GnuTLS's cryptographic random generator.
             (gnutls-hash-digest 'SHA256 '(iv-auto 16))
           (with-temp-buffer
             (set-buffer-multibyte nil)
             (insert-file-contents-literally "/dev/urandom" nil 0 16)
             (buffer-string)))))
    (unless (and (stringp bytes) (>= (length bytes) 16))
      (error "No cryptographic random source for inline preedit"))
    (mapconcat (lambda (byte) (format "%02x" byte)) (substring bytes 0 16) "")))

(defun nelisp-ime-emacs--inline-warn (error-data)
  (unless nelisp-ime-emacs--inline-warned
    (setq nelisp-ime-emacs--inline-warned t)
    (condition-case nil
        (display-warning 'nelisp-ime-emacs
                         (concat "Inline preedit: " (error-message-string error-data)))
      (error nil))))

(defun nelisp-ime-emacs--inline-clear ()
  (when (overlayp nelisp-ime-emacs--inline-overlay)
    (delete-overlay nelisp-ime-emacs--inline-overlay))
  (setq nelisp-ime-emacs--inline-overlay nil))

(defun nelisp-ime-emacs--inline-move ()
  (when nelisp-ime-emacs--inline-overlay
    (let* ((window (selected-window)) (buffer (window-buffer window))
           (position (window-point window)))
      (move-overlay nelisp-ime-emacs--inline-overlay position position buffer)
      (overlay-put nelisp-ime-emacs--inline-overlay 'window window))))

(defun nelisp-ime-emacs--inline-render (text cursor)
  ;; The cursor needs a glyph, including at end of text and before a
  ;; newline.  The newline carrier needs a drawable pixel to produce a glyph;
  ;; the endpoint carrier can have zero width.  Integer 1 also overrides
  ;; the visible buffer cursor.
  (let ((display (if (or (= cursor (length text)) (= (aref text cursor) ?\n))
                     (concat (substring text 0 cursor)
                             (propertize " " 'display
                                         `(space :width ,(if (= cursor (length text)) 0 '(1))))
                             (substring text cursor))
                   (copy-sequence text))))
    (put-text-property 0 (length display) 'face 'nelisp-ime-emacs-preedit display)
    (put-text-property cursor (1+ cursor) 'cursor 1 display)
    (unless (and (overlayp nelisp-ime-emacs--inline-overlay)
                 (overlay-buffer nelisp-ime-emacs--inline-overlay))
      (setq nelisp-ime-emacs--inline-overlay
            (make-overlay (window-point) (window-point)
                          (window-buffer (selected-window)))))
    (overlay-put nelisp-ime-emacs--inline-overlay 'after-string display)
    (nelisp-ime-emacs--inline-move)))

;;; Pair requests are scoped to the selected buffer and expire after two seconds.
(defconst nelisp-ime-emacs--inline-pair-window 2.0
  "Maximum pairing request and insertion age in seconds.")
(defvar nelisp-ime-emacs--inline-pair nil)
(defvar-local nelisp-ime-emacs--inline-insertion nil)

(defun nelisp-ime-emacs--inline-pair-clear ()
  (when nelisp-ime-emacs--inline-pair
    (set-marker (nth 1 nelisp-ime-emacs--inline-pair) nil))
  (setq nelisp-ime-emacs--inline-pair nil))

(defun nelisp-ime-emacs--inline-after-change (beg end old)
  ;; Record real buffer insertion, never an overlay or replacement.  Defer
  ;; the closer until hooks are enabled again so modification hooks see it.
  (when (and (> old 0) nelisp-ime-emacs--inline-pair
             (eq (current-buffer) (marker-buffer (nth 1 nelisp-ime-emacs--inline-pair))))
    (nelisp-ime-emacs--inline-pair-clear))
  (setq nelisp-ime-emacs--inline-insertion
        (and (= old 0) (< beg end)
             (list beg end (float-time) (buffer-chars-modified-tick)))))

(defun nelisp-ime-emacs--inline-pair-apply ()
  (when nelisp-ime-emacs--inline-pair
    (pcase-let* ((`(,closer ,marker ,deadline ,opener) nelisp-ime-emacs--inline-pair)
                 (buffer (marker-buffer marker))
                 (window (selected-window)))
      (if (or (> (float-time) deadline) (not (buffer-live-p buffer))
              (not (eq buffer (window-buffer window))))
          (nelisp-ime-emacs--inline-pair-clear)
        (with-current-buffer buffer
          (let* ((position (window-point window))
                 (recent nelisp-ime-emacs--inline-insertion)
                 (size (and opener (length opener))))
            (cond
             ((or buffer-read-only
                  (and (minibufferp) (not (eq window (active-minibuffer-window)))))
              (nelisp-ime-emacs--inline-pair-clear))
             ((and recent (> (- (float-time) (nth 2 recent))
                             nelisp-ime-emacs--inline-pair-window))
              (nelisp-ime-emacs--inline-pair-clear))
             ((and recent (= (nth 3 recent) (buffer-chars-modified-tick)))
              ;; A request received before insertion anchors at its beginning;
              ;; one received after insertion anchors at its end.
              (when (and size (= position (nth 1 recent))
                         (= size (- position (car recent)))
                         (memq (marker-position marker) (list (car recent) position))
                         (equal opener (buffer-substring-no-properties (car recent) position)))
                (nelisp-ime-emacs--inline-pair-clear)
                (let ((undo-before buffer-undo-list))
                  (condition-case nil
                    (save-excursion
                      (goto-char position)
                      ;; Drop only the immediately preceding opener's boundary.
                      (let ((entry (and (listp buffer-undo-list)
                                        (if (null (car-safe buffer-undo-list))
                                            (cadr buffer-undo-list)
                                          (car-safe buffer-undo-list)))))
                        (when (and (consp entry) (equal entry (cons (car recent) position))
                                   (null (car-safe buffer-undo-list)))
                          (setq buffer-undo-list (cdr buffer-undo-list))))
                      (atomic-change-group (insert closer)))
                    ((error quit) (setq buffer-undo-list undo-before))))
                (set-window-point window position))
              ;; Consume mismatched insertions too, never a later matching key.
              (when (and nelisp-ime-emacs--inline-pair
                         (or (>= (car recent) (marker-position marker))
                             (= (nth 1 recent) (marker-position marker))))
                (nelisp-ime-emacs--inline-pair-clear))))))))))

(defun nelisp-ime-emacs--inline-pair-receive (opener closer)
  "Queue the core's OPENER and CLOSER for up to two seconds.
An opener already inserted at point may also be up to two seconds old."
  (nelisp-ime-emacs--inline-pair-clear)
  (let ((window (selected-window)))
    (with-current-buffer (window-buffer window)
      ;; Prior typing is not the insertion awaited by a new request. Keep
      ;; it only if it could be the opener that raced ahead of PAIR.
      (let ((recent nelisp-ime-emacs--inline-insertion))
        (unless (and recent
                     (<= (- (float-time) (nth 2 recent))
                         nelisp-ime-emacs--inline-pair-window)
                     (= (nth 1 recent) (window-point window))
                     (= (nth 3 recent) (buffer-chars-modified-tick))
                     (equal opener (buffer-substring-no-properties
                                    (car recent) (nth 1 recent))))
          (setq nelisp-ime-emacs--inline-insertion nil)))
      (setq nelisp-ime-emacs--inline-pair
            (list closer (copy-marker (window-point window))
                  (+ (float-time) nelisp-ime-emacs--inline-pair-window) opener)))
    (nelisp-ime-emacs--inline-pair-apply)))


(defun nelisp-ime-emacs--inline-authenticated-clients ()
  "Return the live authenticated inline connections, the current one first."
  (cl-remove-if-not
   (lambda (client)
     (and client (process-live-p client) (process-get client 'authenticated)))
   (cl-remove-duplicates
    (cons nelisp-ime-emacs--inline-client
          (copy-sequence nelisp-ime-emacs--inline-connections))
    :test #'eq :from-end t)))

(defun nelisp-ime-emacs--inline-forget-client (client)
  "Clear CLIENT's connection state without disturbing other connections."
  (setq nelisp-ime-emacs--inline-connections
        (delq client nelisp-ime-emacs--inline-connections))
  (when (eq client nelisp-ime-emacs--inline-client)
    (nelisp-ime-emacs--inline-pair-clear)
    ;; Another text service instance of this process may still be connected.
    (setq nelisp-ime-emacs--inline-client nil)
    (setq nelisp-ime-emacs--inline-client
          (car (nelisp-ime-emacs--inline-authenticated-clients)))
    (nelisp-ime-emacs--inline-clear))
  ;; With no authenticated peer left the hint has no display to describe.
  (unless (nelisp-ime-emacs--inline-authenticated-clients)
    (nelisp-ime-emacs--clear-mode-hint)))

(defun nelisp-ime-emacs--inline-disconnect (client)
  "Close CLIENT silently, including when its disconnect sentinel is delayed."
  (when (processp client)
    (condition-case nil (delete-process client) (error nil))
    (nelisp-ime-emacs--inline-forget-client client)))

(defun nelisp-ime-emacs--inline-send (client text)
  "Send TEXT to CLIENT; treat a write failure as its disconnect."
  (condition-case nil
      (progn (process-send-string client text) t)
    (error (nelisp-ime-emacs--inline-disconnect client) nil)))

(defun nelisp-ime-emacs--context ()
  "Return the selected window's editing context: `command', `insert' or `text'.
`text' applies without a modal state, during isearch (the user types a
search string there), and for a state in neither state list."
  (with-current-buffer (window-buffer (selected-window))
    (let ((state (nelisp-ime-emacs--modal-state)))
      (cond
       ((or (null state) (bound-and-true-p isearch-mode)) 'text)
       ((memq state nelisp-ime-emacs-command-states) 'command)
       ((and nelisp-ime-emacs-escape-leaves-insert
             (memq state nelisp-ime-emacs-open-states))
        'insert)
       (t 'text)))))

(defun nelisp-ime-emacs--command-context-p ()
  "Return t when the selected window's buffer reads keys as commands."
  (eq (nelisp-ime-emacs--context) 'command))

(defconst nelisp-ime-emacs--mode-bases
  '("hiragana" "katakana" "jisx0201" "latin" "wide-latin" "abbrev")
  "Display bases a native client may report with MODE-STATE.")

(defvar nelisp-ime-emacs--diagnostic-count 0
  "Number of context diagnostics emitted since the inline server started.")
(defconst nelisp-ime-emacs--diagnostic-limit 5
  "Maximum context diagnostics emitted per inline server lifetime.")

(defun nelisp-ime-emacs--diagnose (where error-data)
  "Report a contained error from WHERE with a bounded message and count."
  (when (< nelisp-ime-emacs--diagnostic-count nelisp-ime-emacs--diagnostic-limit)
    (setq nelisp-ime-emacs--diagnostic-count
          (1+ nelisp-ime-emacs--diagnostic-count))
    (condition-case nil
        (message "nelisp-ime-emacs: %s failed: %s" where
                 (truncate-string-to-width (error-message-string error-data) 120))
      (error nil))))

(defun nelisp-ime-emacs--clear-mode-hint ()
  "Forget the accepted display hint so no peer is mirrored a stale base."
  (setq nelisp-ime-emacs--mode-hint nil)
  (dolist (client nelisp-ime-emacs--inline-connections)
    (when (processp client) (process-put client 'mode-mirror nil))))

(defun nelisp-ime-emacs--note-context ()
  "Return the selected context; a change of command-ness invalidates the hint.
A change between `insert' and `text' does not.  The first observation only
records the command bit."
  (let* ((context (nelisp-ime-emacs--context))
         (bit (if (eq context 'command) 1 0)))
    (when (and nelisp-ime-emacs--command-bit
               (not (eql bit nelisp-ime-emacs--command-bit)))
      (nelisp-ime-emacs--clear-mode-hint))
    (setq nelisp-ime-emacs--command-bit bit)
    context))

(defun nelisp-ime-emacs--inline-capable-p (client capability)
  "Return non-nil when CLIENT announced CAPABILITY (a string) in its HELLO.
Released DLLs announce nothing and drop the connection on an unknown line,
so CONTEXT, EVIL and MODE-MIRROR go only to clients that announced them."
  (and (member capability (process-get client 'capabilities)) t))

(defun nelisp-ime-emacs--send-mode-mirror ()
  "Send the accepted display hint to each authenticated peer once.
MODE-MIRROR is display-only: it never opens the IME, sets a mode or touches
a pending MODE request.  A failing peer is dropped without affecting others."
  (when nelisp-ime-emacs--mode-hint
    (let ((line (format "MODE-MIRROR %s\n" nelisp-ime-emacs--mode-hint)))
      (dolist (client (nelisp-ime-emacs--inline-authenticated-clients))
        (unless (or (not (nelisp-ime-emacs--inline-capable-p client "mode-mirror"))
                    (equal (process-get client 'mode-mirror)
                           nelisp-ime-emacs--mode-hint))
          (when (nelisp-ime-emacs--inline-send client line)
            (process-put client 'mode-mirror nelisp-ime-emacs--mode-hint)))))))

(defun nelisp-ime-emacs--receive-mode-state (base)
  "Accept BASE from a native client and mirror it, unless a command
context is selected, where the advisory report is dropped."
  (condition-case error-data
      (when (and (not (eq (nelisp-ime-emacs--note-context) 'command))
                 (member base nelisp-ime-emacs--mode-bases))
        (setq nelisp-ime-emacs--mode-hint base)
        (nelisp-ime-emacs--send-mode-mirror))
    (error (nelisp-ime-emacs--diagnose "MODE-STATE" error-data))))

(defun nelisp-ime-emacs--send-context ()
  "Send the selected context to every live authenticated client.
A client that announced `context' gets `CONTEXT <word>', one that announced
only `evil' gets `EVIL 1' for command and `EVIL 0' otherwise.  The line is
context information, not a mode command: it never opens the IME, reasserts a
mode or touches a pending MODE request.  Each connection receives only
changes (and its first value), so ordinary typing sends nothing."
  (let* ((context (nelisp-ime-emacs--note-context))
         (bit (if (eq context 'command) 1 0)))
    (dolist (client (nelisp-ime-emacs--inline-authenticated-clients))
      (cond
       ((nelisp-ime-emacs--inline-capable-p client "context")
        (unless (eq (process-get client 'context) context)
          (when (nelisp-ime-emacs--inline-send
                 client (format "CONTEXT %s\n" context))
            (process-put client 'context context))))
       ((nelisp-ime-emacs--inline-capable-p client "evil")
        (unless (eql (process-get client 'evil-context) bit)
          (when (nelisp-ime-emacs--inline-send client (format "EVIL %d\n" bit))
            (process-put client 'evil-context bit))))))))

(defun nelisp-ime-emacs--check-context (&optional state-entry)
  "Publish a changed context after a command or state change; contain errors.
Returning to a command context without a state entry (from a minibuffer or
isearch, where the user may have chosen kana) asks for latin again in the
`latin' closed style.  STATE-ENTRY means the caller requests the mode itself."
  (condition-case error-data
      (let ((previous nelisp-ime-emacs--command-bit))
        (nelisp-ime-emacs--send-context)
        (when (and (not state-entry) (eql previous 0)
                   (eql nelisp-ime-emacs--command-bit 1)
                   (eq nelisp-ime-emacs-closed-style 'latin))
          (nelisp-ime-emacs--request-latin)))
    (error (nelisp-ime-emacs--diagnose "check-context" error-data))))

(defun nelisp-ime-emacs--release-context ()
  "Tell every live authenticated client that no modal context applies."
  (dolist (client (nelisp-ime-emacs--inline-authenticated-clients))
    (cond
     ((nelisp-ime-emacs--inline-capable-p client "context")
      (unless (eq (process-get client 'context) 'text)
        (when (nelisp-ime-emacs--inline-send client "CONTEXT text\n")
          (process-put client 'context 'text))))
     ((nelisp-ime-emacs--inline-capable-p client "evil")
      (unless (eql (process-get client 'evil-context) 0)
        (when (nelisp-ime-emacs--inline-send client "EVIL 0\n")
          (process-put client 'evil-context 0)))))))

(defun nelisp-ime-emacs--receive-escape ()
  "Replay ESC as the user's own [escape] binding when the context is `insert'.
Ignored otherwise, and when the selected frame reports that it lacks focus.
Never signals."
  (condition-case error-data
      (when (and (eq (nelisp-ime-emacs--context) 'insert)
                 (not (null (frame-focus-state (selected-frame)))))
        (setq unread-command-events
              (append unread-command-events (list 'escape))))
    (error (nelisp-ime-emacs--diagnose "ESCAPE" error-data))))

(defun nelisp-ime-emacs--inline-refresh (&rest _)
  "Refresh pairing and the overlay without querying caret geometry.
Return non-nil on success and contain hook errors."
  (condition-case nil
      (progn
        (nelisp-ime-emacs--inline-pair-apply)
        (nelisp-ime-emacs--inline-move)
        t)
    (error nil)))

(defun nelisp-ime-emacs--inline-update (&rest _)
  "Refresh inline state and publish a changed caret; contain hook errors."
  (condition-case nil
      (when (nelisp-ime-emacs--inline-refresh)
        (when (process-live-p nelisp-ime-emacs--inline-client)
          (let* ((client nelisp-ime-emacs--inline-client)
                 (window (selected-window))
                 (position (window-absolute-pixel-position (window-point window) window)))
            (when position
              (let ((caret (list (car position) (cdr position)
                                 (with-current-buffer (window-buffer window)
                                   (save-excursion
                                     (goto-char (window-point window))
                                     (line-pixel-height))))))
                (unless (equal caret (process-get client 'caret))
                  (when (nelisp-ime-emacs--inline-send
                         client (apply #'format "CARET %d %d %d\n" caret))
                    (process-put client 'caret caret))))))))
    (error nil)))

(defun nelisp-ime-emacs--inline-decode (text)
  "Decode precisely the four Protocol v1 percent escapes in TEXT."
  (replace-regexp-in-string
   "%..\\|%" (lambda (escape)
                (or (cdr (assoc escape '(("%25" . "%") ("%20" . " ")
                                         ("%0D" . "\r") ("%0A" . "\n"))))
                    (error "Invalid inline preedit escape")))
   text t t))

(defun nelisp-ime-emacs--inline-line (client line)
  (let ((case-fold-search nil))
    (when (cl-some (lambda (char) (> char #x10ffff)) line)
      (error "Invalid UTF-8 in inline preedit"))
    (if (not (process-get client 'authenticated))
        (if (and (string-match "\\`HELLO 1 \\([0-9a-f]\\{32\\}\\) \\([0-9]+\\)\\(\\(?: \\(?:evil\\|mode-mirror\\|context\\)\\)*\\)\\'" line)
                 (equal (match-string 1 line) nelisp-ime-emacs--inline-token)
                 (= (string-to-number (match-string 2 line)) (nelisp-ime-emacs--inline-pid)))
            (progn
              ;; Keep earlier connections: one Emacs process can host several
              ;; text service instances (one per TSF thread), each with its own
              ;; connection.  Closing the older one made the instances evict
              ;; each other in a reconnect loop, and during every gap the IME
              ;; fell back to drawing its own composition over Emacs.
              (setq nelisp-ime-emacs--inline-client client)
              ;; Optional words after the pid name protocol extensions the
              ;; native client understands.  A client that names none only
              ;; accepts MODE and CARET and closes the socket on anything else.
              (process-put client 'capabilities
                           (split-string (match-string 3 line) " " t))
              (process-put client 'authenticated t)
              (nelisp-ime-emacs--inline-clear)
              (nelisp-ime-emacs--inline-pair-clear)
              (process-put client 'evil-context nil)
              (process-put client 'context nil)
              (process-put client 'mode-mirror nil)
              (process-put client 'mode-waiting nil)
              (when (nelisp-ime-emacs--inline-send client "OK 1 pair\n")
                ;; Context first, so a MODE request never meets a stale bit.
                (nelisp-ime-emacs--send-context)
                (let ((pending nelisp-ime-emacs--pending-open-mode))
                  (nelisp-ime-emacs--send-open-mode)
                  ;; A new text service instance starts in kana: with nothing
                  ;; pending, tell this client alone to be latin in a command
                  ;; context.  Not in insert/text, where the user may have
                  ;; chosen kana by hand.
                  (when (and (null pending)
                             (eq nelisp-ime-emacs-closed-style 'latin)
                             (eq (nelisp-ime-emacs--context) 'command))
                    (nelisp-ime-emacs--send-mode-line
                     client "latin" "MODE latin\n")))
                ;; Replay the accepted display only; it never reasserts a mode.
                (nelisp-ime-emacs--send-mode-mirror)
                (nelisp-ime-emacs--inline-update)))
          (error "Invalid inline preedit handshake"))
      (unless (or (member line '("MODE-APPLIED latin" "MODE-APPLIED kana"
                                 "ESCAPE"))
                  (string-match-p "\\`MODE-STATE\\(?:[ \t\r]\\|\\'\\)" line))
        ;; The instance that draws is the one handling keys.
        (setq nelisp-ime-emacs--inline-client client))
      (cond
       ((equal line "ESCAPE")
        ;; Advisory, and never a drawing selection or a disconnect.
        (nelisp-ime-emacs--receive-escape))
       ((member line '("MODE-APPLIED latin" "MODE-APPLIED kana"))
        ;; An acknowledgement only: it ends this peer's barrier when it names
        ;; the awaited target, and is never mirrored or a drawing selection.
        (when (equal (process-get client 'mode-waiting)
                     (substring line (length "MODE-APPLIED ")))
          (process-put client 'mode-waiting nil)))
       ((string-match-p "\\`MODE-STATE\\(?:[ \t\r]\\|\\'\\)" line)
        ;; MODE-STATE is advisory display information.  A malformed report is
        ;; ignored: no disconnect, no drawing-client change, no state write.
        ;; While this peer owes an acknowledgement of a newer MODE request the
        ;; report may predate it, so it is ignored as well.
        (when (and (not (process-get client 'mode-waiting))
                   (string-match
                    "\\`MODE-STATE \\(hiragana\\|katakana\\|jisx0201\\|latin\\|wide-latin\\|abbrev\\)\\'"
                    line))
          (nelisp-ime-emacs--receive-mode-state (match-string 1 line))))
       ((string-match-p "\\`PAIR\\(?:[ \t\r]\\|\\'\\)" line)
        ;; PAIR is advisory. A malformed request must not disconnect the
        ;; listener, advance the sequence, or erase a valid pending pair.
        (condition-case nil
            (when (string-match "\\`PAIR \\([0-9]+\\) \\([^ \r\n]+\\) \\([^ \r\n]+\\)\\'" line)
              (let* ((sequence (string-to-number (match-string 1 line)))
                     (opener-field (match-string 2 line))
                     (closer-field (match-string 3 line))
                     (opener (nelisp-ime-emacs--inline-decode opener-field))
                     (closer (nelisp-ime-emacs--inline-decode closer-field)))
                (when (> sequence (process-get client 'sequence))
                  (process-put client 'sequence sequence)
                  (nelisp-ime-emacs--inline-pair-receive opener closer))))
          (error nil)))
       ((string-match "\\`PREEDIT \\([0-9]+\\) \\([0-9]+\\) \\([^ \r\n]*\\)\\'" line)
        (let* ((sequence (string-to-number (match-string 1 line)))
               (cursor (string-to-number (match-string 2 line)))
               (text (nelisp-ime-emacs--inline-decode (match-string 3 line))))
          (when (> cursor (length text)) (error "Inline preedit cursor out of range"))
          (when (> sequence (process-get client 'sequence))
            (nelisp-ime-emacs--inline-pair-clear)
            (nelisp-ime-emacs--inline-render text cursor)
            (process-put client 'sequence sequence)
            (nelisp-ime-emacs--inline-update))))
       ((string-match "\\`CLEAR \\([0-9]+\\)\\'" line)
        (let ((sequence (string-to-number (match-string 1 line))))
          (when (> sequence (process-get client 'sequence))
            (nelisp-ime-emacs--inline-clear)
            (process-put client 'sequence sequence)
            (nelisp-ime-emacs--inline-update))))
       (t (error "Invalid inline preedit command"))))))

(defun nelisp-ime-emacs--inline-filter (client chunk)
  (condition-case nil
      (let ((pending (concat (process-get client 'pending) chunk)) end)
        (while (and (process-live-p client) (setq end (string-match "\n" pending)))
          (let ((line (substring pending 0 end)))
            (setq pending (substring pending (1+ end)))
            (nelisp-ime-emacs--inline-line client line)))
        (process-put client 'pending pending))
    (error (nelisp-ime-emacs--inline-disconnect client))))

(defun nelisp-ime-emacs--inline-sentinel (client _event)
  (unless (process-live-p client)
    (nelisp-ime-emacs--inline-forget-client client)))

(defun nelisp-ime-emacs--inline-accept (_server client _message)
  (process-put client 'pending "")
  (process-put client 'sequence -1)
  (process-put client 'authenticated nil)
  (process-put client 'caret nil)
  (process-put client 'evil-context nil)
  (process-put client 'context nil)
  (process-put client 'mode-mirror nil)
  (process-put client 'mode-waiting nil)
  (push client nelisp-ime-emacs--inline-connections))

(defun nelisp-ime-emacs--inline-write-discovery (directory)
  (let ((temporary (make-temp-file (expand-file-name ".inline-" directory)))
        (coding-system-for-write 'utf-8-unix))
    (unwind-protect
        (progn
          (write-region
           (json-serialize `((version . 1)
                             (port . ,(process-contact nelisp-ime-emacs--inline-server :service))
                             (token . ,nelisp-ime-emacs--inline-token)))
           nil temporary nil 'silent)
          (rename-file temporary nelisp-ime-emacs--inline-file t))
      (when (file-exists-p temporary) (delete-file temporary)))))

(defun nelisp-ime-emacs--inline-stop ()
  "Close all inline connections and remove this instance's discovery."
  ;; Release the suppression while the connections are still open.
  (condition-case error-data (nelisp-ime-emacs--release-context)
    (error (nelisp-ime-emacs--diagnose "release-context" error-data)))
  (nelisp-ime-emacs--clear-mode-hint)
  (setq nelisp-ime-emacs--command-bit nil
        nelisp-ime-emacs--diagnostic-count 0)
  (nelisp-ime-emacs--inline-pair-clear)
  (remove-hook 'after-change-functions #'nelisp-ime-emacs--inline-after-change)
  (remove-hook 'post-self-insert-hook #'nelisp-ime-emacs--inline-update)
  (remove-hook 'post-self-insert-hook #'nelisp-ime-emacs--inline-refresh)
  (remove-hook 'post-command-hook #'nelisp-ime-emacs--inline-update)
  (remove-hook 'window-selection-change-functions #'nelisp-ime-emacs--inline-update)
  (remove-hook 'window-size-change-functions #'nelisp-ime-emacs--inline-update)
  (remove-hook 'window-buffer-change-functions #'nelisp-ime-emacs--inline-update)
  (remove-function after-focus-change-function #'nelisp-ime-emacs--inline-update)
  (remove-hook 'kill-emacs-hook #'nelisp-ime-emacs--inline-stop)
  (dolist (client nelisp-ime-emacs--inline-connections)
    (nelisp-ime-emacs--inline-disconnect client))
  (when (processp nelisp-ime-emacs--inline-server)
    (condition-case error-data (delete-process nelisp-ime-emacs--inline-server)
      (error (nelisp-ime-emacs--inline-warn error-data))))
  (setq nelisp-ime-emacs--inline-server nil nelisp-ime-emacs--inline-client nil
        nelisp-ime-emacs--inline-connections nil nelisp-ime-emacs--inline-token nil)
  (nelisp-ime-emacs--inline-clear)
  (when nelisp-ime-emacs--inline-file
    (condition-case error-data
        (when (file-exists-p nelisp-ime-emacs--inline-file)
          (delete-file nelisp-ime-emacs--inline-file))
      (error (nelisp-ime-emacs--inline-warn error-data))))
  (setq nelisp-ime-emacs--inline-file nil))

(defun nelisp-ime-emacs--inline-start ()
  (when (and nelisp-ime-emacs-inline-preedit (nelisp-ime-emacs--inline-directory)
             (not (process-live-p nelisp-ime-emacs--inline-server)))
    (setq nelisp-ime-emacs--inline-warned nil)
    (condition-case error-data
        (let ((directory (expand-file-name (nelisp-ime-emacs--inline-directory))))
          (when (file-remote-p directory) (error "Inline discovery must be local"))
          (unless (file-directory-p directory)
            (make-directory directory t)
            (set-file-modes directory #o700))
          (setq nelisp-ime-emacs--inline-token (nelisp-ime-emacs--inline-random-token)
                nelisp-ime-emacs--inline-file
                (expand-file-name (format "%d.json" (nelisp-ime-emacs--inline-pid)) directory)
                nelisp-ime-emacs--inline-server
                (make-network-process
                 :name "nelisp-ime-inline" :server t :host "127.0.0.1" :family 'ipv4
                 :service t :coding 'utf-8-unix :noquery t :nodelay t
                 :filter #'nelisp-ime-emacs--inline-filter
                 :sentinel #'nelisp-ime-emacs--inline-sentinel
                 :log #'nelisp-ime-emacs--inline-accept))
          (nelisp-ime-emacs--inline-write-discovery directory)
          (add-hook 'kill-emacs-hook #'nelisp-ime-emacs--inline-stop)
          (add-hook 'after-change-functions #'nelisp-ime-emacs--inline-after-change)
          (add-hook 'post-self-insert-hook #'nelisp-ime-emacs--inline-refresh)
          (add-hook 'post-command-hook #'nelisp-ime-emacs--inline-update)
          (add-hook 'window-selection-change-functions #'nelisp-ime-emacs--inline-update)
          (add-hook 'window-size-change-functions #'nelisp-ime-emacs--inline-update)
          (add-hook 'window-buffer-change-functions #'nelisp-ime-emacs--inline-update)
          (add-function :after after-focus-change-function #'nelisp-ime-emacs--inline-update))
      (error
       (nelisp-ime-emacs--inline-warn error-data)
       (nelisp-ime-emacs--inline-stop))))
  ;; Migrate an existing listener after reloading these definitions.
  (when (and nelisp-ime-emacs-inline-preedit
             (process-live-p nelisp-ime-emacs--inline-server))
    (let ((hooks (default-value 'post-self-insert-hook)))
      (if (memq #'nelisp-ime-emacs--inline-update hooks)
          (set-default 'post-self-insert-hook
                       (mapcar (lambda (function)
                                 (if (eq function #'nelisp-ime-emacs--inline-update)
                                     #'nelisp-ime-emacs--inline-refresh
                                   function))
                               (remq #'nelisp-ime-emacs--inline-refresh hooks)))
        (add-hook 'post-self-insert-hook #'nelisp-ime-emacs--inline-refresh)))))

(defun nelisp-ime-emacs--coalesce-commit ()
  "Drain a pending IME commit through the current insertion command."
  (when (and nelisp-ime-emacs-mode nelisp-ime-emacs-coalesce-commit
             (characterp last-command-event) (> last-command-event 127)
             (or (memq this-command '(self-insert-command org-self-insert-command))
                 (memq this-original-command
                       '(self-insert-command org-self-insert-command)))
             (not executing-kbd-macro) (not defining-kbd-macro)
             (not nelisp-ime-emacs--draining-commit) (not buffer-read-only))
    (let ((nelisp-ime-emacs--draining-commit t)
          (command this-command)
          (handle (prepare-change-group)))
      (unwind-protect
          (catch 'done
            (dotimes (_ 256)
              (unless (input-pending-p) (throw 'done nil))
              ;; Windows Emacs 31.1 can return nil at zero timeout for queued IME chars.
              (let ((event (or (read-event nil nil 0)
                               (read-event nil nil 0.05))))
                (unless event (throw 'done nil))
                (if (and (characterp event) (> event 127)
                         (null (event-modifiers event)))
                    (condition-case nil
                        ;; Roll back a partial insertion before returning its event.
                        (atomic-change-group
                          (let ((last-command-event event))
                            (funcall command 1)))
                      (error
                       (push event unread-command-events)
                       (throw 'done nil)))
                  (push event unread-command-events)
                  (throw 'done nil)))))
        (undo-amalgamate-change-group handle)))))

;;;###autoload
(define-minor-mode nelisp-ime-emacs-mode
  "Follow Evil and show the Windows NeLisp IME's mode and inline preedit."
  :global t :group 'nelisp-ime-emacs
  (if nelisp-ime-emacs-mode
      (progn
        (nelisp-ime-emacs--install-evil-hooks)
        (nelisp-ime-emacs--install-meow-hooks)
        (dolist (hook nelisp-ime-emacs--context-hooks)
          (add-hook hook #'nelisp-ime-emacs--check-context))
        (setq nelisp-ime-emacs--selection (nelisp-ime-emacs--selected-context))
        (add-hook 'window-selection-change-functions #'nelisp-ime-emacs--selection-change)
        (add-hook 'window-buffer-change-functions #'nelisp-ime-emacs--selection-change)
        (add-function :after after-focus-change-function #'nelisp-ime-emacs--focus-change)
        (add-to-list 'global-mode-string
                     '(nelisp-ime-emacs-mode (:eval (when nelisp-ime-emacs-mode-line nelisp-ime-emacs--label))))
        (unless nelisp-ime-emacs--timer
          (setq nelisp-ime-emacs--timer
                (run-at-time nil nelisp-ime-emacs-poll-interval #'nelisp-ime-emacs--poll)))
        (nelisp-ime-emacs--check-settings)
        (nelisp-ime-emacs--inline-start)
        (add-hook 'post-command-hook #'nelisp-ime-emacs--check-context -50)
        (add-hook 'post-command-hook #'nelisp-ime-emacs--check-open-mode)
        (add-hook 'post-self-insert-hook #'nelisp-ime-emacs--coalesce-commit))
    (nelisp-ime-emacs--inline-stop)
    (remove-hook 'post-command-hook #'nelisp-ime-emacs--check-context)
    (dolist (hook nelisp-ime-emacs--context-hooks)
      (remove-hook hook #'nelisp-ime-emacs--check-context))
    (remove-hook 'meow-switch-state-hook #'nelisp-ime-emacs-state-changed)
    (remove-hook 'post-command-hook #'nelisp-ime-emacs--check-open-mode)
    (remove-hook 'post-self-insert-hook #'nelisp-ime-emacs--coalesce-commit)
    (setq nelisp-ime-emacs--open-mode-context nil nelisp-ime-emacs--pending-open-mode nil
          nelisp-ime-emacs--latin-context nil)
    (advice-remove 'evil-set-cursor-color #'nelisp-ime-emacs--evil-set-cursor-color)
    (remove-hook 'window-selection-change-functions #'nelisp-ime-emacs--selection-change)
    (remove-hook 'window-buffer-change-functions #'nelisp-ime-emacs--selection-change)
    (remove-function after-focus-change-function #'nelisp-ime-emacs--focus-change)
    (when (timerp nelisp-ime-emacs--reconcile-timer)
      (cancel-timer nelisp-ime-emacs--reconcile-timer))
    (setq nelisp-ime-emacs--reconcile-timer nil nelisp-ime-emacs--selection nil)
    (when (timerp nelisp-ime-emacs--timer) (cancel-timer nelisp-ime-emacs--timer))
    (setq nelisp-ime-emacs--timer nil nelisp-ime-emacs--label "")
    (dolist (state '(normal insert replace visual motion operator emacs))
      (remove-hook (intern (format "evil-%s-state-entry-hook" state))
                   #'nelisp-ime-emacs-state-changed))
    (maphash (lambda (frame _) (nelisp-ime-emacs--restore frame)) nelisp-ime-emacs--cursors)
    (clrhash nelisp-ime-emacs--cursors)
    (clrhash nelisp-ime-emacs--closing-frames))
  (force-mode-line-update t))

(provide 'nelisp-ime-emacs)
;;; nelisp-ime-emacs.el ends here
