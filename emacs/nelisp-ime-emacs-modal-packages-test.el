;;; nelisp-ime-emacs-modal-packages-test.el --- Genuine Evil and meow -*- lexical-binding: t; -*-
;; SPDX-License-Identifier: GPL-3.0-or-later

;; Run with real packages, from this directory:
;;   NELISP_IME_TEST_EVIL=/path/to/evil NELISP_IME_TEST_MEOW=/path/to/meow \
;;     emacs -Q --batch -L . -l nelisp-ime-emacs-modal-packages-test.el \
;;     -f ert-run-tests-batch-and-exit
;; Each test is skipped while its variable is unset.

(require 'ert)
(require 'cl-lib)
(require 'nelisp-ime-emacs)

(defvar evil-local-mode)
(defvar evil-state)
(defvar meow-mode)
(defvar meow--current-state)
(declare-function evil-local-mode "evil-core")
(declare-function evil-insert-state "evil-states")
(declare-function meow-mode "meow-core")
(declare-function meow--switch-state "meow-util")

(defun nelisp-ime-emacs-modal-packages-test--directory (variable)
  "Return the package directory named by VARIABLE, or nil."
  (let ((directory (getenv variable)))
    (and directory (not (equal directory "")) (file-directory-p directory)
         directory)))

(defun nelisp-ime-emacs-modal-packages-test--run (enter)
  "Call ENTER in a temp buffer, then check the escape round trip.
ENTER puts the buffer in its modal editor's text-entry state.  Return the
lines the fake context client received, oldest first."
  (let* ((nelisp-ime-emacs-mode nil)
         (nelisp-ime-emacs-inline-preedit nil)
         (nelisp-ime-emacs--timer nil)
         (nelisp-ime-emacs--warned t)
         (nelisp-ime-emacs--command-bit nil)
         (nelisp-ime-emacs--cursors (make-hash-table :test #'eq))
         (client (make-pipe-process :name "fake-modal-client" :noquery t))
         sent)
    (process-put client 'capabilities '("context"))
    (process-put client 'authenticated t)
    (unwind-protect
        (save-window-excursion
          (with-temp-buffer
            (set-window-buffer (selected-window) (current-buffer))
            (cl-letf (((symbol-function 'nelisp-ime-emacs--inline-authenticated-clients)
                       (lambda () (list client)))
                      ((symbol-function 'nelisp-ime-emacs--inline-send)
                       (lambda (_client text) (push text sent) t))
                      ((symbol-function 'nelisp-ime-emacs--focused-frame) #'ignore)
                      ((symbol-function 'frame-focus-state) (lambda (&rest _) t)))
              (nelisp-ime-emacs-mode 1)
              (funcall enter)
              ;; The package's own state hook published it, without a command.
              (should (eq (nelisp-ime-emacs--context) 'insert))
              (should (equal (car sent) "CONTEXT insert\n"))
              ;; The IME's ESCAPE becomes the user's own [escape] key.
              (let ((unread-command-events nil))
                (nelisp-ime-emacs--receive-escape)
                (should (equal unread-command-events '(escape)))
                (let ((events unread-command-events))
                  (setq unread-command-events nil)
                  (execute-kbd-macro (vconcat events))))
              (run-hooks 'post-command-hook)
              (should (eq (nelisp-ime-emacs--context) 'command))
              (should (equal (car sent) "CONTEXT command\n"))
              (should (equal (cadr sent) "CONTEXT insert\n"))
              ;; Outside insert, ESCAPE does nothing.
              (let ((unread-command-events nil))
                (nelisp-ime-emacs--receive-escape)
                (should-not unread-command-events))
              (nelisp-ime-emacs-mode -1)
              (reverse sent))))
      (nelisp-ime-emacs-mode -1)
      (when (process-live-p client) (delete-process client)))))

(ert-deftest nelisp-ime-emacs-modal-packages-evil-escape-leaves-insert ()
  (let ((directory (nelisp-ime-emacs-modal-packages-test--directory
                    "NELISP_IME_TEST_EVIL")))
    (skip-unless directory)
    (add-to-list 'load-path directory)
    (require 'evil)
    (should (nelisp-ime-emacs-modal-packages-test--run
             (lambda ()
               (evil-local-mode 1)
               (evil-insert-state))))))

(ert-deftest nelisp-ime-emacs-modal-packages-meow-escape-leaves-insert ()
  (let ((directory (nelisp-ime-emacs-modal-packages-test--directory
                    "NELISP_IME_TEST_MEOW")))
    (skip-unless directory)
    (add-to-list 'load-path directory)
    (require 'meow)
    (should (nelisp-ime-emacs-modal-packages-test--run
             (lambda ()
               (meow-mode 1)
               (meow--switch-state 'insert))))))

(provide 'nelisp-ime-emacs-modal-packages-test)
;;; nelisp-ime-emacs-modal-packages-test.el ends here
