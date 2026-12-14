;;; nelisp-ime-emacs-evil-hook-test.el --- Selected-context user hook regressions -*- lexical-binding: t; -*-
(require 'ert)
(require 'cl-lib)
(require 'org)
(add-to-list 'load-path (expand-file-name ".emacs.d/external-packages/evil" (getenv "APPDATA")))
(require 'evil)
(load (getenv "NELISP_EVIL_NORMAL_HOOK_SLICE") nil t)
(evil-mode 1)
(dolist (feature '(evil evil-core evil-states evil-common))
  (let ((file (locate-library (symbol-name feature))))
    (with-temp-buffer
      (set-buffer-multibyte nil)
      (insert-file-contents-literally file)
      (princ (format "GENUINE-PROVIDER %s %s %s\n" feature file (secure-hash 'sha256 (current-buffer)))))))

(defmacro evil-hook-test--context (&rest body)
  (declare (indent 0))
  `(let ((buffer-list-update-hook nil) (window-selection-change-functions nil)
         (my-skk-origin-buffer nil) (my-skk-skip-normal-count 0)
         (my-skip-next-evil-normal nil) (post-command-hook nil)
         (first (generate-new-buffer " *evil-hook-selected*"))
         (other (generate-new-buffer " *evil-hook-background*")))
     (unwind-protect
         (save-window-excursion
           (delete-other-windows)
           (dolist (buffer (list first other))
             (with-current-buffer buffer (evil-local-mode 1) (evil-insert-state)))
           (switch-to-buffer first)
           (setq my-last-buffer-for-normal first
                 my-last-selected-context-for-normal (cons (selected-window) first))
           ,@body)
       (let ((buffer-list-update-hook nil) (window-selection-change-functions nil))
         (kill-buffer first) (kill-buffer other)))))

(ert-deftest evil-hook-background-buffer-list-keeps-insert ()
  (evil-hook-test--context
    (with-current-buffer other (my-normal-on-buffer-list-update))
    (should (eq (buffer-local-value 'evil-state first) 'insert))
    (my-normal-on-buffer-list-update)
    (should (eq evil-state 'insert))))

(ert-deftest evil-hook-unchanged-window-notification-keeps-insert ()
  (evil-hook-test--context
    (my-normal-on-window-selection-change)
    (my-normal-on-window-selection-change)
    (should (eq evil-state 'insert))))

(ert-deftest evil-hook-real-selected-buffer-transition-enters-normal ()
  (evil-hook-test--context
    (set-window-buffer (selected-window) other)
    (with-current-buffer first (my-normal-on-buffer-list-update))
    (should (eq (buffer-local-value 'evil-state other) 'normal))
    (should (eq (buffer-local-value 'evil-state first) 'insert))))

(ert-deftest evil-hook-real-window-transition-enters-normal ()
  (evil-hook-test--context
    (let ((window (split-window-right)))
      (set-window-buffer window other)
      (select-window window)
      (my-normal-on-window-selection-change)
      (should (eq evil-state 'normal)))))

(ert-deftest evil-hook-reentrant-notification-is-bounded ()
  (evil-hook-test--context
    (set-window-buffer (selected-window) other)
    (let ((original (symbol-function 'my-force-normal-state-if-needed)) (calls 0))
      (cl-letf (((symbol-function 'my-force-normal-state-if-needed)
                 (lambda (&optional window)
                   (setq calls (1+ calls))
                   (when (> calls 3) (error "Reentrant ownership was not recorded"))
                   (my-normal-on-buffer-list-update)
                   (funcall original window))))
        (with-current-buffer first (my-normal-on-buffer-list-update)))
      (should (= calls 1)))))

(ert-deftest evil-hook-skk-skip-not-consumed-by-duplicate-notification ()
  (evil-hook-test--context
    (setq my-skk-origin-buffer other)
    (set-window-buffer (selected-window) other)
    (my-normal-on-window-selection-change)
    (should (eq (buffer-local-value 'evil-state other) 'insert))
    (should (= my-skk-skip-normal-count 1))
    (my-normal-on-window-selection-change)
    (should (= my-skk-skip-normal-count 1))))

(ert-deftest evil-hook-org-source-guard-remains-active ()
  (evil-hook-test--context
    (with-current-buffer other
      (org-mode) (insert "#+begin_src emacs-lisp\n(+ 1 2)\n#+end_src\n")
      (goto-char (point-min)) (forward-line 1) (evil-insert-state))
    (set-window-buffer (selected-window) other)
    (set-window-point (selected-window) (with-current-buffer other (point)))
    (my-normal-on-window-selection-change)
    (should (eq (buffer-local-value 'evil-state other) 'insert))))

(ert-deftest evil-hook-intentional-disable-and-emacs-state-preserved ()
  (evil-hook-test--context
    (evil-emacs-state)
    (my-normal-on-buffer-list-update)
    (should (eq evil-state 'emacs))
    (evil-local-mode -1)
    (my-normal-on-window-selection-change)
    (should-not evil-local-mode)))

(ert-deftest evil-hook-genuine-autosave-keeps-selected-insert ()
  (evil-hook-test--context
    (let ((directory (make-temp-file "evil-hook-autosave-" t))
          (auto-save-visited-mode nil) (auto-save--timer nil)
          (auto-save-visited-interval 3000) (make-backup-files nil))
      (unwind-protect
          (progn
            (dolist (buffer (list first other))
              (with-current-buffer buffer
                (set-visited-file-name (expand-file-name (if (eq buffer first) "selected.txt" "background.txt") directory))
                (insert "owned autosave data\n")
                (set-buffer-modified-p t)
                ;; Visiting a file can initialize Evil's major-mode state.
                (evil-insert-state)))
            (should (eq (buffer-local-value 'evil-state first) 'insert))
            (setq my-last-buffer-for-normal first
                  my-last-selected-context-for-normal (cons (selected-window) first))
            (let ((buffer-list-update-hook (list #'my-normal-on-buffer-list-update)))
              (auto-save-visited-mode 1)
              ;; Execute the installed GNU idle timer's real callback/args.
              (apply (timer--function auto-save--timer) (timer--args auto-save--timer)))
            (should (file-exists-p (expand-file-name "selected.txt" directory)))
            (should (file-exists-p (expand-file-name "background.txt" directory)))
            (should (eq (buffer-local-value 'evil-state first) 'insert)))
        (auto-save-visited-mode -1)
        (dolist (buffer (list first other)) (with-current-buffer buffer (set-buffer-modified-p nil)))
        (delete-directory directory t)))))

(ert-deftest evil-hook-genuine-save-some-buffers-keeps-selected-insert ()
  (evil-hook-test--context
    (let ((directory (make-temp-file "evil-hook-save-" t)) (make-backup-files nil))
      (unwind-protect
          (progn
            (with-current-buffer other
              (set-visited-file-name (expand-file-name "background.txt" directory))
              (insert "owned background change\n")
              (evil-insert-state))
            (setq my-last-buffer-for-normal first
                  my-last-selected-context-for-normal (cons (selected-window) first))
            (let ((buffer-list-update-hook (list #'my-normal-on-buffer-list-update)))
              (save-some-buffers t (lambda () (eq (current-buffer) other))))
            (should (file-exists-p (expand-file-name "background.txt" directory)))
            (should (eq (buffer-local-value 'evil-state first) 'insert)))
        (with-current-buffer other (set-buffer-modified-p nil))
        (delete-directory directory t)))))
