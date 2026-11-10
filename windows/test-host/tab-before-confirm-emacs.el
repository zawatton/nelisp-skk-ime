;;; tab-before-confirm-emacs.el --- Private application Tab delivery -*- lexical-binding: t; -*-
(require 'cl-lib)
(defvar tab-before-confirm--seen 0)
(defvar tab-before-confirm--imported "")
(defun tab-before-confirm--observe ()
  "Deliver genuinely declined TSF Tab events to the private Emacs buffer."
  (when (get-buffer "*inline-integrated-probe*")
    (let ((text (mapconcat
                 (lambda (file)
                   (with-temp-buffer
                     (let ((coding-system-for-read 'utf-8)) (insert-file-contents file))
                     (buffer-string)))
                 (file-expand-wildcards
                  (expand-file-name "harness-*/tsf.stdout.log"
                                    (getenv "INLINE_TEST_ARTIFACTS"))) ""))
          (offset 0) (index 0))
      ;; CTX2 is only the index warm-up document. It is not this Emacs buffer.
      (setq text (if (string-match "^AFTER CTX1 " text)
                     (substring text (match-beginning 0)) ""))
      ;; Batch Emacs has no IMM result queue. Import only actual native
      ;; document commits, independently of the inline display transport.
      (while (string-match "^AFTER [^\n]* BUF=\\[\\([^]\n]*\\)\\] SEL=[0-9]+,[0-9]+ COMP=-" text offset)
        (setq offset (match-end 0))
        (let ((committed (match-string 1 text)))
          (when (and (string-prefix-p tab-before-confirm--imported committed)
                     (> (length committed) (length tab-before-confirm--imported)))
            (with-current-buffer "*inline-integrated-probe*"
              (insert-before-markers (substring committed (length tab-before-confirm--imported)))
              (run-hooks 'post-command-hook))
            (setq tab-before-confirm--imported committed))))
      (setq offset 0)
      (while (string-match "^KEYLAT token=TAB .*claimed=\\([01]\\) direct=[01]" text offset)
        (setq offset (match-end 0) index (1+ index))
        (when (> index tab-before-confirm--seen)
          (setq tab-before-confirm--seen index)
          (let* ((claimed (equal (match-string 1 text) "1"))
                 (record
                  (with-current-buffer "*inline-integrated-probe*"
                    (let ((before (buffer-string))
                          (preedit (and (overlayp nelisp-ime-emacs--inline-overlay)
                                        (overlay-get nelisp-ime-emacs--inline-overlay 'after-string)))
                          (command (key-binding (kbd "TAB"))))
                      (unless claimed
                        (call-interactively command)
                        (run-hooks 'post-command-hook))
                      (format "TAB_APPLICATION index=%d claimed=%S command=%S preedit=%S before=%S after=%S\n"
                              index claimed command preedit before (buffer-string))))))
            (with-temp-buffer
              (insert record)
              (let ((coding-system-for-write 'utf-8-unix))
                (write-region (point-min) (point-max) (getenv "INLINE_TEST_LOG") t 'silent)))))))))
(let ((timer (run-at-time 0.02 0.02 #'tab-before-confirm--observe)))
  (unwind-protect
      (load (expand-file-name "inline-emacs-subscriber.el"
                              (file-name-directory load-file-name)) nil t)
    (cancel-timer timer)))
