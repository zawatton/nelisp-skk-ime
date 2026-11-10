;;; nelisp-ime-emacs-caret-batch-test.el --- Caret batching tests -*- lexical-binding: t; -*-
;; SPDX-License-Identifier: GPL-3.0-or-later
(load (expand-file-name "nelisp-ime-emacs-inline-test.el"
                        (file-name-directory (or load-file-name buffer-file-name)))
      nil t)

(defun nelisp-ime-emacs-caret-test--insert (text)
  "Insert TEXT through genuine self insertion and the installed hooks."
  (nelisp-ime-emacs-inline-test--with-server
    (with-temp-buffer
      (switch-to-buffer (current-buffer))
      (let ((client (nelisp-ime-emacs-inline-test--client))
            (positions 0) (heights 0) (refreshes 0)
            (move (symbol-function 'nelisp-ime-emacs--inline-move)))
        (push client test-clients)
        (cl-letf (((symbol-function 'window-absolute-pixel-position)
                   (lambda (point _window) (cl-incf positions) (cons point 20)))
                  ((symbol-function 'line-pixel-height)
                   (lambda () (cl-incf heights) 18))
                  ((symbol-function 'nelisp-ime-emacs--inline-move)
                   (lambda () (cl-incf refreshes) (funcall move))))
          (nelisp-ime-emacs-inline-test--hello client)
          (nelisp-ime-emacs-inline-test--wait
           (lambda () (string-match-p "CARET 1 20 18\n" (process-get client 'received))))
          (setq positions 0 heights 0 refreshes 0)
          (let ((last-command-event (aref text 0))
                (unread-command-events (string-to-list (substring text 1)))
                (this-command 'self-insert-command) (this-original-command nil)
                (executing-kbd-macro nil) (defining-kbd-macro nil))
            (self-insert-command 1)
            (should (equal (buffer-string) text))
            (should-not unread-command-events)
            (let ((before positions))
              (run-hooks 'post-command-hook)
              (message "CARET-COUNT chars=%d before-command=%d after-command=%d refreshes=%d"
                       (length text) before positions refreshes)
              (should (= before 0))
              (should (= positions 1))
              (should (= heights 1))
              (should (>= refreshes (1+ (length text))))))
          (nelisp-ime-emacs-inline-test--wait
           (lambda () (string-suffix-p
                       (format "CARET %d 20 18\n" (point))
                       (process-get client 'received)))))))))

(ert-deftest nelisp-ime-emacs-caret-batch-single ()
  (nelisp-ime-emacs-caret-test--insert "字"))

(ert-deftest nelisp-ime-emacs-caret-batch-queued-seven ()
  (nelisp-ime-emacs-caret-test--insert "シーケンシャル"))

(ert-deftest nelisp-ime-emacs-caret-batch-live-hook-migration ()
  (nelisp-ime-emacs-inline-test--with-server
    (let ((server nelisp-ime-emacs--inline-server)
          (token nelisp-ime-emacs--inline-token)
          (client (nelisp-ime-emacs-inline-test--client)))
      (push client test-clients)
      (nelisp-ime-emacs-inline-test--hello client)
      (let ((connection nelisp-ime-emacs--inline-client))
      ;; Reproduce a listener whose hooks were installed by the previous source.
      (remove-hook 'post-self-insert-hook #'nelisp-ime-emacs--inline-refresh)
      (add-hook 'post-self-insert-hook #'nelisp-ime-emacs--inline-update)
      (nelisp-ime-emacs--inline-start)
      (nelisp-ime-emacs--inline-start)
      (should (eq server nelisp-ime-emacs--inline-server))
      (should (equal token nelisp-ime-emacs--inline-token))
      (should (eq connection nelisp-ime-emacs--inline-client))
      (should (process-live-p connection))
      (should (= 1 (cl-count #'nelisp-ime-emacs--inline-refresh post-self-insert-hook)))
      (should-not (memq #'nelisp-ime-emacs--inline-update post-self-insert-hook))
      (nelisp-ime-emacs-mode -1)
      (should-not (memq #'nelisp-ime-emacs--inline-refresh post-self-insert-hook))
      (should-not (memq #'nelisp-ime-emacs--inline-update post-self-insert-hook))
      (nelisp-ime-emacs-mode 1)
      (should (= 1 (cl-count #'nelisp-ime-emacs--inline-refresh post-self-insert-hook)))))))

(ert-deftest nelisp-ime-emacs-caret-batch-pair-before-command ()
  (nelisp-ime-emacs-inline-test--pair-buffer
    (process-send-string client "PAIR 1 ( )\n")
    (nelisp-ime-emacs-inline-test--sequence 1)
    (let ((last-command-event ?\() (this-command 'self-insert-command)
          (this-original-command nil) (positions 0))
      (cl-letf (((symbol-function 'window-absolute-pixel-position)
                 (lambda (&rest _) (cl-incf positions) '(10 . 20))))
        (self-insert-command 1)
        (should (equal (buffer-string) "()"))
        (should (= (point) 2))
        (should-not nelisp-ime-emacs--inline-pair)
        (should (= positions 0))
        (run-hooks 'post-command-hook)
        (should (= positions 1))))))

(ert-deftest nelisp-ime-emacs-caret-batch-migrate-with-local-hooks ()
  (nelisp-ime-emacs-inline-test--with-server
    (remove-hook 'post-self-insert-hook #'nelisp-ime-emacs--inline-refresh)
    (add-hook 'post-self-insert-hook #'nelisp-ime-emacs--inline-update)
    (let ((expected (mapcar (lambda (function)
                             (if (eq function #'nelisp-ime-emacs--inline-update)
                                 #'nelisp-ime-emacs--inline-refresh function))
                           (default-value 'post-self-insert-hook))))
      (with-temp-buffer
        (setq-local post-self-insert-hook '(ignore t))
        (nelisp-ime-emacs--inline-start)
        (should (equal post-self-insert-hook '(ignore t)))
        (should (equal (default-value 'post-self-insert-hook) expected))))))

(ert-deftest nelisp-ime-emacs-caret-batch-overlay-and-async ()
  (nelisp-ime-emacs-inline-test--pair-buffer
    (process-send-string client "PREEDIT 1 1 ▽かな\n")
    (nelisp-ime-emacs-inline-test--sequence 1)
    (let ((last-command-event ?a) (this-command 'self-insert-command)
          (this-original-command nil) (positions 0))
      (cl-letf (((symbol-function 'window-absolute-pixel-position)
                 (lambda (&rest _) (cl-incf positions) '(10 . 20))))
        (self-insert-command 1)
        (should (= (overlay-start nelisp-ime-emacs--inline-overlay) (point)))
        (should (= positions 0))
        ;; Asynchronous protocol messages retain immediate full updates.
        (process-send-string client "PREEDIT 2 1 ▼仮名\nCLEAR 3\n")
        (nelisp-ime-emacs-inline-test--sequence 3)
        (should (= positions 2))
        (should-not nelisp-ime-emacs--inline-overlay)))))

(ert-deftest nelisp-ime-emacs-caret-batch-cheap-errors-contained ()
  (cl-letf (((symbol-function 'nelisp-ime-emacs--inline-pair-apply)
             (lambda () (error "Injected pairing failure")))
            ((symbol-function 'window-absolute-pixel-position)
             (lambda (&rest _) (ert-fail "Geometry after refresh failure"))))
    (should-not (nelisp-ime-emacs--inline-refresh))
    (should-not (nelisp-ime-emacs--inline-update))))

(provide 'nelisp-ime-emacs-caret-batch-test)
;;; nelisp-ime-emacs-caret-batch-test.el ends here
