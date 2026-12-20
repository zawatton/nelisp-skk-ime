;;; nelisp-ime-emacs-inline-test.el --- Inline protocol tests -*- lexical-binding: t; -*-
;; SPDX-License-Identifier: GPL-3.0-or-later

(require 'ert)
(require 'cl-lib)
(require 'nelisp-ime-emacs)
(defvar evil-local-mode nil)
(defvar evil-state 'normal)
(defvar meow-mode nil)
(defvar meow--current-state 'normal)
(defvar isearch-mode nil)

(defmacro nelisp-ime-emacs-inline-test--with-server (&rest body)
  (declare (indent 0) (debug t))
  `(let* ((directory (make-temp-file "nelisp-inline-test-" t))
          (process-environment (copy-sequence process-environment))
          (nelisp-ime-emacs-inline-directory directory)
          (nelisp-ime-emacs-inline-preedit t)
          (nelisp-ime-emacs--inline-test-pid 4242)
          (nelisp-ime-emacs--inline-server nil)
          (nelisp-ime-emacs--inline-client nil)
          (nelisp-ime-emacs--inline-connections nil)
          (nelisp-ime-emacs--inline-overlay nil)
          (nelisp-ime-emacs--inline-file nil)
          (nelisp-ime-emacs--inline-token nil)
          (nelisp-ime-emacs--inline-warned nil)
          (nelisp-ime-emacs--timer nil)
          (nelisp-ime-emacs--warned t)
          (nelisp-ime-emacs--cursors (make-hash-table :test #'eq))
          (nelisp-ime-emacs-mode nil)
          (test-clients nil))
     (setenv "NELISP_IME_INLINE_DIR" nil)
     (cl-letf (((symbol-function 'nelisp-ime-emacs--focused-frame) #'ignore))
       (unwind-protect
           (save-window-excursion
             (nelisp-ime-emacs-mode 1)
             (should (process-live-p nelisp-ime-emacs--inline-server))
             ,@body)
         (dolist (client test-clients) (delete-process client))
         (nelisp-ime-emacs-mode -1)
         (delete-directory directory t)))))

(defun nelisp-ime-emacs-inline-test--wait (predicate)
  "Pump events until PREDICATE holds, with a bounded polling budget.
Allow 300 attempts of up to 0.01 seconds each, as before, but do not
charge scheduling stalls or time spent in filters against that budget."
  (let ((attempts 300))
    (while (and (not (funcall predicate)) (> attempts 0))
      (setq attempts (1- attempts))
      (accept-process-output nil 0.01))
    (should (funcall predicate))))

(ert-deftest nelisp-ime-emacs-inline-wait-observes-state-without-wall-clock ()
  (let ((events 0))
    (cl-letf (((symbol-function 'float-time)
               (lambda (&rest _) (error "Wall clock must not govern event delivery")))
              ((symbol-function 'accept-process-output)
               (lambda (&rest _) (cl-incf events))))
      (nelisp-ime-emacs-inline-test--wait (lambda () (>= events 4)))
      ;; A missing state must still fail, rather than hang or pass silently.
      (should-error (nelisp-ime-emacs-inline-test--wait (lambda () nil))
                    :type 'ert-test-failed))))

(defun nelisp-ime-emacs-inline-test--client ()
  (make-network-process
   :name "fake-inline-core" :host "127.0.0.1" :family 'ipv4
   :service (process-contact nelisp-ime-emacs--inline-server :service)
   :coding 'utf-8-unix :noquery t
   :filter (lambda (client text)
             (process-put client 'received
                          (concat (process-get client 'received) text)))))

(defun nelisp-ime-emacs-inline-test--hello (client)
  (process-send-string client (format "HELLO 1 %s %d\n"
                                      nelisp-ime-emacs--inline-token
                                      (nelisp-ime-emacs--inline-pid)))
  (nelisp-ime-emacs-inline-test--wait
   (lambda () (string-prefix-p "OK 1 pair\n" (or (process-get client 'received) "")))))

(defun nelisp-ime-emacs-inline-test--sequence (sequence)
  (nelisp-ime-emacs-inline-test--wait
   (lambda () (and nelisp-ime-emacs--inline-client
                   (= sequence (process-get nelisp-ime-emacs--inline-client 'sequence))))))

(defun nelisp-ime-emacs-inline-test--display ()
  (overlay-get nelisp-ime-emacs--inline-overlay 'after-string))

(ert-deftest nelisp-ime-emacs-inline-s21-discovery-and-reenable ()
  (nelisp-ime-emacs-inline-test--with-server
    (let* ((file nelisp-ime-emacs--inline-file)
           (server nelisp-ime-emacs--inline-server)
           (token nelisp-ime-emacs--inline-token)
           (data (with-temp-buffer
                   (insert-file-contents file)
                   (json-parse-buffer :object-type 'alist))))
      (should (equal (file-name-nondirectory file) "4242.json"))
      (should (= (alist-get 'version data) 1))
      (should (= (alist-get 'port data) (process-contact server :service)))
      (should (equal (alist-get 'token data) token))
      (should (string-match-p "\\`[0-9a-f]\\{32\\}\\'" token))
      (should (equal (process-contact server :local)
                     (vector 127 0 0 1 (alist-get 'port data))))
      (unless (eq system-type 'windows-nt)
        (should (= (logand (file-modes file) #o777) #o600)))
      (nelisp-ime-emacs-mode -1)
      (should-not (process-live-p server))
      (should-not (file-exists-p file))
      (nelisp-ime-emacs-mode 1)
      (should-not (equal token nelisp-ime-emacs--inline-token))
      (should-not (eq server nelisp-ime-emacs--inline-server))
      (run-hooks 'kill-emacs-hook)
      (should-not (file-exists-p file))
      (should-not nelisp-ime-emacs--inline-server))))

(ert-deftest nelisp-ime-emacs-inline-s21-atomic-replacement ()
  (nelisp-ime-emacs-inline-test--with-server
    (let ((original-rename (symbol-function 'rename-file)) renamed)
      (cl-letf (((symbol-function 'rename-file)
                 (lambda (source target &optional replace)
                   (should (equal (file-name-directory source) (file-name-directory target)))
                   (should (file-exists-p target))
                   (should replace)
                   (let ((old (with-temp-buffer
                                (insert-file-contents target)
                                (json-parse-buffer :object-type 'alist)))
                         (new (with-temp-buffer
                                (insert-file-contents source)
                                (json-parse-buffer :object-type 'alist))))
                     (should-not (equal (alist-get 'token old) (alist-get 'token new))))
                   (setq renamed t)
                   (funcall original-rename source target replace))))
        (setq nelisp-ime-emacs--inline-token (nelisp-ime-emacs--inline-random-token))
        (nelisp-ime-emacs--inline-write-discovery directory))
      (should renamed)
      (should (equal (directory-files directory nil "^[^.]") '("4242.json")))
      (should-not (directory-files directory nil "\\`\\.inline-")))))

(ert-deftest nelisp-ime-emacs-inline-s21-opt-in-and-directory-precedence ()
  (let ((process-environment (copy-sequence process-environment))
        (system-type 'gnu/linux)
        (nelisp-ime-emacs-inline-directory nil))
    (setenv "NELISP_IME_INLINE_DIR" nil)
    (setenv "LOCALAPPDATA" "windows-local")
    (should-not (nelisp-ime-emacs--inline-directory))
    (nelisp-ime-emacs--inline-start)
    (should-not nelisp-ime-emacs--inline-server)
    (let ((system-type 'windows-nt))
      (should (equal (nelisp-ime-emacs--inline-directory)
                     (expand-file-name "DDSKK/emacs-inline" "windows-local"))))
    (setq nelisp-ime-emacs-inline-directory "custom-inline")
    (should (equal (nelisp-ime-emacs--inline-directory) "custom-inline"))
    (setenv "NELISP_IME_INLINE_DIR" "env-inline")
    (should (equal (nelisp-ime-emacs--inline-directory) "env-inline")))
  (nelisp-ime-emacs-inline-test--with-server
    (nelisp-ime-emacs-mode -1)
    (setq nelisp-ime-emacs-inline-preedit nil)
    (nelisp-ime-emacs-mode 1)
    (should-not nelisp-ime-emacs--inline-server)))

(ert-deftest nelisp-ime-emacs-inline-s21-handshake-rejections ()
  (nelisp-ime-emacs-inline-test--with-server
    (dolist (line (list (format "HELLO 1 %s 4242\n" (make-string 32 ?0))
                       (format "HELLO 2 %s 4242\n" nelisp-ime-emacs--inline-token)
                       (format "HELLO 1 %s 4243\n" nelisp-ime-emacs--inline-token)
                       (format "HELLO 1 %s 4242 extra\n" nelisp-ime-emacs--inline-token)
                       (format "HELLO 1 %s 4242\r\n" nelisp-ime-emacs--inline-token)
                       "PREEDIT 1 0 x\n" "HELLO\n"))
      (let ((client (nelisp-ime-emacs-inline-test--client)))
        (push client test-clients)
        (process-send-string client line)
        (nelisp-ime-emacs-inline-test--wait (lambda () (not (process-live-p client))))
        (should-not (process-get client 'received))
        (should-not nelisp-ime-emacs--inline-client)))))

(ert-deftest nelisp-ime-emacs-inline-context-lines-need-capability ()
  "EVIL and MODE-MIRROR reach only a client whose HELLO announced them.
A released DLL closes the socket on any line but MODE and CARET, so sending
them to a plain HELLO client dropped inline preedit as soon as Evil changed."
  (nelisp-ime-emacs-inline-test--with-server
    (let ((plain (nelisp-ime-emacs-inline-test--client))
          (capable (nelisp-ime-emacs-inline-test--client)))
      (push plain test-clients) (push capable test-clients)
      (nelisp-ime-emacs-inline-test--hello plain)
      (process-send-string capable (format "HELLO 1 %s %d evil mode-mirror\n"
                                           nelisp-ime-emacs--inline-token
                                           (nelisp-ime-emacs--inline-pid)))
      (nelisp-ime-emacs-inline-test--wait
       (lambda () (string-match-p "EVIL [01]\n" (or (process-get capable 'received) ""))))
      (let ((nelisp-ime-emacs--mode-hint "hiragana"))
        (nelisp-ime-emacs--send-mode-mirror))
      (nelisp-ime-emacs-inline-test--wait
       (lambda () (string-match-p "MODE-MIRROR hiragana\n"
                                  (or (process-get capable 'received) ""))))
      (should (process-live-p plain))
      (should-not (string-match-p "EVIL\\|MODE-MIRROR" (process-get plain 'received))))))

(ert-deftest nelisp-ime-emacs-inline-s21-customization-lifecycle ()
  (nelisp-ime-emacs-inline-test--with-server
    (let ((setter (get 'nelisp-ime-emacs-inline-preedit 'custom-set))
          (original (default-value 'nelisp-ime-emacs-inline-preedit))
          (file nelisp-ime-emacs--inline-file)
          (token nelisp-ime-emacs--inline-token))
      (unwind-protect
          (progn
            (funcall setter 'nelisp-ime-emacs-inline-preedit nil)
            (should-not nelisp-ime-emacs--inline-server)
            (should-not (file-exists-p file))
            (funcall setter 'nelisp-ime-emacs-inline-preedit t)
            (should (process-live-p nelisp-ime-emacs--inline-server))
            (should-not (equal token nelisp-ime-emacs--inline-token)))
        (set-default 'nelisp-ime-emacs-inline-preedit original)))))

(ert-deftest nelisp-ime-emacs-inline-s21-directory-customization ()
  (nelisp-ime-emacs-inline-test--with-server
    (let ((setter (get 'nelisp-ime-emacs-inline-directory 'custom-set))
          (original (default-value 'nelisp-ime-emacs-inline-directory))
          (file nelisp-ime-emacs--inline-file)
          (new-directory (expand-file-name "new" directory)))
      (unwind-protect
          (progn
            (funcall setter 'nelisp-ime-emacs-inline-directory new-directory)
            (should-not (file-exists-p file))
            (should (equal nelisp-ime-emacs--inline-file
                           (expand-file-name "4242.json" new-directory)))
            (should (file-exists-p nelisp-ime-emacs--inline-file)))
        (set-default 'nelisp-ime-emacs-inline-directory original)))))

(ert-deftest nelisp-ime-emacs-inline-s21-render-and-stale-sequences ()
  (nelisp-ime-emacs-inline-test--with-server
    (with-temp-buffer
      (switch-to-buffer (current-buffer))
      (buffer-enable-undo)
      (insert "unchanged buffer")
      (goto-char 4)
      (set-buffer-modified-p nil)
      (let ((buffer-read-only t) (undo buffer-undo-list) (tick (buffer-chars-modified-tick))
            (client (nelisp-ime-emacs-inline-test--client)))
        (push client test-clients)
        (nelisp-ime-emacs-inline-test--hello client)
        (process-send-string client "PREEDIT 1 2 ▽かな%20%25%0D%0A😀\n")
        (nelisp-ime-emacs-inline-test--sequence 1)
        (let ((display (nelisp-ime-emacs-inline-test--display)))
          (should (equal (substring-no-properties display) "▽かな %\r\n😀"))
          (should (eq (get-text-property 0 'face display) 'nelisp-ime-emacs-preedit))
          (should (eq (face-attribute 'nelisp-ime-emacs-preedit :inherit) 'underline))
          (should (eql (get-text-property 2 'cursor display) 1))
          (should-not (get-text-property 1 'cursor display)))
        (should (= (overlay-start nelisp-ime-emacs--inline-overlay) 4))
        (should (= (overlay-end nelisp-ime-emacs--inline-overlay) 4))
        (should (eq (overlay-get nelisp-ime-emacs--inline-overlay 'window) (selected-window)))
        (process-send-string client "PREEDIT 1 0 stale\nCLEAR 0\nPREEDIT 2 1 ▼漢字\n")
        (nelisp-ime-emacs-inline-test--sequence 2)
        (should (equal (substring-no-properties (nelisp-ime-emacs-inline-test--display)) "▼漢字"))
        (process-send-string client "PREEDIT 1 0 stale\nCLEAR 2\nPREEDIT 3 0 ▼漢字\n")
        (nelisp-ime-emacs-inline-test--sequence 3)
        (should (get-text-property 0 'cursor (nelisp-ime-emacs-inline-test--display)))
        (let ((overlay nelisp-ime-emacs--inline-overlay))
          (process-send-string client "CLEAR 4\n")
          (nelisp-ime-emacs-inline-test--sequence 4)
          (should-not (overlay-buffer overlay))
          (should-not nelisp-ime-emacs--inline-overlay))
        (should (equal (buffer-string) "unchanged buffer"))
        (should-not (buffer-modified-p))
        (should (eq undo buffer-undo-list))
        (should (= tick (buffer-chars-modified-tick)))))))

(ert-deftest nelisp-ime-emacs-inline-s21-cursor-endpoints-and-empty-text ()
  (nelisp-ime-emacs-inline-test--with-server
    (let ((client (nelisp-ime-emacs-inline-test--client)))
      (push client test-clients)
      (nelisp-ime-emacs-inline-test--hello client)
      (process-send-string client "PREEDIT 0 3 ▽かな\n")
      (nelisp-ime-emacs-inline-test--sequence 0)
      (let ((display (nelisp-ime-emacs-inline-test--display)))
        (should (equal (substring-no-properties display 0 3) "▽かな"))
        (should (eql (get-text-property 3 'cursor display) 1))
        (should (equal (get-text-property 3 'display display) '(space :width 0))))
      (process-send-string client "PREEDIT 1 0 \n")
      (nelisp-ime-emacs-inline-test--sequence 1)
      (should (eql (get-text-property 0 'cursor (nelisp-ime-emacs-inline-test--display)) 1))
      (process-send-string client "PREEDIT 2 1 ▽%0Aかな\n")
      (nelisp-ime-emacs-inline-test--sequence 2)
      (let ((display (nelisp-ime-emacs-inline-test--display)))
        (should (eql (get-text-property 1 'cursor display) 1))
        (should (equal (get-text-property 1 'display display) '(space :width (1))))
        (should (equal (concat (substring-no-properties display 0 1)
                              (substring-no-properties display 2)) "▽\nかな"))))))

(ert-deftest nelisp-ime-emacs-inline-s21-fragments-and-multiple-lines ()
  (nelisp-ime-emacs-inline-test--with-server
    (let ((client (nelisp-ime-emacs-inline-test--client)))
      (push client test-clients)
      (process-send-string client "HEL")
      (nelisp-ime-emacs-inline-test--wait
       (lambda () (and nelisp-ime-emacs--inline-connections
                       (equal "HEL" (process-get (car nelisp-ime-emacs--inline-connections) 'pending)))))
      (should-not nelisp-ime-emacs--inline-client)
      (process-send-string client (format "LO 1 %s 4242\nPREEDIT 1 1 ▽か" nelisp-ime-emacs--inline-token))
      (nelisp-ime-emacs-inline-test--wait
       (lambda () (and nelisp-ime-emacs--inline-client
                       (equal (process-get nelisp-ime-emacs--inline-client 'pending) "PREEDIT 1 1 ▽か"))))
      (should-not nelisp-ime-emacs--inline-overlay)
      (process-send-string client "な\nCLEAR 2\nPREEDIT 3 1 ▼漢字\n")
      (nelisp-ime-emacs-inline-test--sequence 3)
      (should (equal (substring-no-properties (nelisp-ime-emacs-inline-test--display)) "▼漢字"))
      ;; Split a UTF-8 code point across TCP writes, as well as line chunks.
      (set-process-coding-system client 'utf-8-unix 'binary)
      (let ((bytes (encode-coding-string "PREEDIT 4 1 ▽😀\n" 'utf-8-unix)))
        (process-send-string client (substring bytes 0 13))
        (nelisp-ime-emacs-inline-test--wait
         (lambda () (equal (process-get nelisp-ime-emacs--inline-client 'pending)
                           "PREEDIT 4 1 ")))
        (process-send-string client (substring bytes 13)))
      (nelisp-ime-emacs-inline-test--sequence 4)
      (should (equal (substring-no-properties (nelisp-ime-emacs-inline-test--display)) "▽😀")))))

(ert-deftest nelisp-ime-emacs-inline-s21-malformed-commands-close ()
  (nelisp-ime-emacs-inline-test--with-server
    (dolist (line '("PREEDIT 1 4 ▽かな\n" "PREEDIT -1 0 a\n" "PREEDIT 1 -1 a\n"
                    "PREEDIT 1 0 raw space\n" "PREEDIT 1 0 %2F\n" "PREEDIT 1 0 %\n"
                    "PREEDIT 1 0 %0a\n" "CLEAR 1 extra\n" "CLEAR 1\r\n" "OTHER\n"))
      (let ((client (nelisp-ime-emacs-inline-test--client)))
        (push client test-clients)
        (nelisp-ime-emacs-inline-test--hello client)
        (process-send-string client line)
        (nelisp-ime-emacs-inline-test--wait (lambda () (not (process-live-p client))))
        (should-not nelisp-ime-emacs--inline-overlay)))))

(ert-deftest nelisp-ime-emacs-inline-s21-invalid-utf8-closes ()
  (nelisp-ime-emacs-inline-test--with-server
    (let ((client (nelisp-ime-emacs-inline-test--client)))
      (push client test-clients)
      (nelisp-ime-emacs-inline-test--hello client)
      (set-process-coding-system client 'utf-8-unix 'binary)
      (process-send-string client (concat "PREEDIT 1 0 " (unibyte-string #xff) "\n"))
      (nelisp-ime-emacs-inline-test--wait (lambda () (not (process-live-p client)))))))

(ert-deftest nelisp-ime-emacs-inline-s21-client-replacement-and-disconnect ()
  (nelisp-ime-emacs-inline-test--with-server
    (let ((first (nelisp-ime-emacs-inline-test--client))
          (second (nelisp-ime-emacs-inline-test--client)))
      (setq test-clients (list first second))
      (nelisp-ime-emacs-inline-test--hello first)
      (process-send-string first "PREEDIT 9 0 old\n")
      (nelisp-ime-emacs-inline-test--sequence 9)
      (let ((old nelisp-ime-emacs--inline-client))
        ;; A second text service instance of the same process connects: the
        ;; first connection stays (no eviction loop), the newest is current.
        (nelisp-ime-emacs-inline-test--hello second)
        (should (process-live-p old))
        (should (process-get old 'authenticated))
        (should-not (eq old nelisp-ime-emacs--inline-client))
        (should-not nelisp-ime-emacs--inline-overlay)
        (process-send-string second "PREEDIT 0 0 new\n")
        (nelisp-ime-emacs-inline-test--sequence 0)
        (should (equal (substring-no-properties (nelisp-ime-emacs-inline-test--display)) "new"))
        ;; Drawing from the first instance makes it current again.
        (process-send-string first "PREEDIT 10 0 again\n")
        (nelisp-ime-emacs-inline-test--wait
         (lambda () (eq nelisp-ime-emacs--inline-client old)))
        (should (equal (substring-no-properties (nelisp-ime-emacs-inline-test--display)) "again"))
        ;; Losing the current connection falls back to the remaining one.
        (delete-process first)
        (nelisp-ime-emacs-inline-test--wait (lambda () (not nelisp-ime-emacs--inline-overlay)))
        (should (eq nelisp-ime-emacs--inline-client
                    (car (nelisp-ime-emacs--inline-authenticated-clients))))
        (should nelisp-ime-emacs--inline-client)))))

(ert-deftest nelisp-ime-emacs-inline-s21-unauthenticated-client-cannot-replace ()
  (nelisp-ime-emacs-inline-test--with-server
    (let ((first (nelisp-ime-emacs-inline-test--client))
          (second (nelisp-ime-emacs-inline-test--client)))
      (setq test-clients (list first second))
      (nelisp-ime-emacs-inline-test--hello first)
      (process-send-string first "PREEDIT 1 0 current\n")
      (nelisp-ime-emacs-inline-test--sequence 1)
      (let ((authenticated nelisp-ime-emacs--inline-client))
        (process-send-string second "HELLO 1 bad 4242\n")
        (nelisp-ime-emacs-inline-test--wait (lambda () (not (process-live-p second))))
        (should (eq authenticated nelisp-ime-emacs--inline-client))
        (should (equal (substring-no-properties (nelisp-ime-emacs-inline-test--display)) "current"))))))

(ert-deftest nelisp-ime-emacs-inline-s21-move-and-minibuffer ()
  (nelisp-ime-emacs-inline-test--with-server
    (with-temp-buffer
      (switch-to-buffer (current-buffer))
      (insert "abcdef")
      (goto-char 2)
      (let ((client (nelisp-ime-emacs-inline-test--client)))
        (push client test-clients)
        (nelisp-ime-emacs-inline-test--hello client)
        (process-send-string client "PREEDIT 1 1 ▽かな\n")
        (nelisp-ime-emacs-inline-test--sequence 1)
        (goto-char 5)
        (run-hooks 'post-command-hook)
        (should (= (overlay-start nelisp-ime-emacs--inline-overlay) 5))
        (let ((other (split-window)))
          (select-window other)
          (set-window-point other 3)
          (run-hook-with-args 'window-selection-change-functions (selected-frame))
          (should (eq (overlay-get nelisp-ime-emacs--inline-overlay 'window) other))
          (should (= (overlay-start nelisp-ime-emacs--inline-overlay) 3)))
        (select-window (minibuffer-window))
        (should (minibufferp (window-buffer)))
        (with-current-buffer (window-buffer)
          (let ((undo buffer-undo-list) (modified (buffer-modified-p))
                (buffer-read-only t))
            (run-hooks 'post-command-hook)
            (should (eq (overlay-buffer nelisp-ime-emacs--inline-overlay) (current-buffer)))
            (should (= (overlay-start nelisp-ime-emacs--inline-overlay) (window-point)))
            (should (eq undo buffer-undo-list))
            (should (eq modified (buffer-modified-p)))))))))

(ert-deftest nelisp-ime-emacs-inline-s21-disable-cleans-all-connections ()
  (nelisp-ime-emacs-inline-test--with-server
    (let ((authenticated (nelisp-ime-emacs-inline-test--client))
          (pending (nelisp-ime-emacs-inline-test--client))
          (file nelisp-ime-emacs--inline-file))
      (setq test-clients (list authenticated pending))
      (nelisp-ime-emacs-inline-test--hello authenticated)
      (process-send-string pending "HEL")
      (nelisp-ime-emacs-inline-test--wait
       (lambda () (= (length nelisp-ime-emacs--inline-connections) 2)))
      (let ((connections (copy-sequence nelisp-ime-emacs--inline-connections)))
        (nelisp-ime-emacs-mode -1)
        (should-not (cl-some #'process-live-p connections)))
      (should-not (file-exists-p file))
      (should-not (memq #'nelisp-ime-emacs--inline-update post-command-hook))
      (should-not (memq #'nelisp-ime-emacs--inline-stop kill-emacs-hook))
      (should-not nelisp-ime-emacs--inline-connections))))

(ert-deftest nelisp-ime-emacs-inline-s21-filter-errors-disconnect-silently ()
  (nelisp-ime-emacs-inline-test--with-server
    (let ((warnings 0))
      (cl-letf (((symbol-function 'display-warning) (lambda (&rest _) (cl-incf warnings)))
                ((symbol-function 'nelisp-ime-emacs--inline-render)
                 (lambda (&rest _) (error "Injected renderer failure"))))
        (dotimes (_ 2)
          (let ((client (nelisp-ime-emacs-inline-test--client)))
            (push client test-clients)
            (nelisp-ime-emacs-inline-test--hello client)
            (process-send-string client "PREEDIT 1 0 a\n")
            (nelisp-ime-emacs-inline-test--wait (lambda () (not (process-live-p client))))))
        (should (= warnings 0))))))

(ert-deftest nelisp-ime-emacs-inline-s21-startup-failure-cleans-discovery ()
  (nelisp-ime-emacs-inline-test--with-server
    (nelisp-ime-emacs-mode -1)
    (let ((rename (symbol-function 'rename-file)))
      (cl-letf (((symbol-function 'rename-file)
                 (lambda (&rest args) (apply rename args) (error "Injected publish failure"))))
        (nelisp-ime-emacs-mode 1)))
    (should-not nelisp-ime-emacs--inline-server)
    (should-not (directory-files directory nil "\\.json\\'"))
    (should-not (directory-files directory nil "\\`\\.inline-"))))

(ert-deftest nelisp-ime-emacs-inline-s22-caret-after-ok-and-on-change ()
  (nelisp-ime-emacs-inline-test--with-server
    (let ((position '(100 . 200)) (height 19)
          (client (nelisp-ime-emacs-inline-test--client)))
      (push client test-clients)
      (cl-letf (((symbol-function 'window-absolute-pixel-position)
                 (lambda (point window)
                   (should (eq window (selected-window)))
                   (should (= point (window-point window)))
                   position))
                ((symbol-function 'line-pixel-height) (lambda () height)))
        (nelisp-ime-emacs-inline-test--hello client)
        (nelisp-ime-emacs-inline-test--wait
         (lambda () (equal (process-get client 'received) "OK 1 pair\nCARET 100 200 19\n")))
        (run-hooks 'post-command-hook)
        (run-hook-with-args 'window-size-change-functions (selected-frame))
        (funcall after-focus-change-function)
        (setq position '(110 . 210))
        (run-hook-with-args 'window-selection-change-functions (selected-frame))
        (setq height 21)
        (run-hook-with-args 'window-size-change-functions (selected-frame))
        (setq position '(-20 . 30))
        (funcall after-focus-change-function)
        (nelisp-ime-emacs-inline-test--wait
         (lambda () (equal (process-get client 'received)
                            "OK 1 pair\nCARET 100 200 19\nCARET 110 210 19\nCARET 110 210 21\nCARET -20 30 21\n")))))))

(ert-deftest nelisp-ime-emacs-inline-s22-nil-position-and-replacement ()
  (nelisp-ime-emacs-inline-test--with-server
    (let ((position nil) (client (nelisp-ime-emacs-inline-test--client)))
      (push client test-clients)
      (cl-letf (((symbol-function 'window-absolute-pixel-position) (lambda (&rest _) position))
                ((symbol-function 'line-pixel-height) (lambda () 17)))
        (nelisp-ime-emacs-inline-test--hello client)
        (should (equal (process-get client 'received) "OK 1 pair\n"))
        (setq position '(1 . 2))
        (run-hooks 'post-command-hook)
        (nelisp-ime-emacs-inline-test--wait
         (lambda () (equal (process-get client 'received) "OK 1 pair\nCARET 1 2 17\n")))
        (setq position nil)
        (run-hooks 'post-command-hook)
        (setq position '(1 . 2))
        (run-hooks 'post-command-hook)
        (let ((replacement (nelisp-ime-emacs-inline-test--client)))
          (push replacement test-clients)
          (nelisp-ime-emacs-inline-test--hello replacement)
          (nelisp-ime-emacs-inline-test--wait
           (lambda () (equal (process-get replacement 'received) "OK 1 pair\nCARET 1 2 17\n"))))))))

(ert-deftest nelisp-ime-emacs-inline-s22-minibuffer-and-selected-window ()
  (nelisp-ime-emacs-inline-test--with-server
    (let ((client (nelisp-ime-emacs-inline-test--client)) calls)
      (push client test-clients)
      (cl-letf (((symbol-function 'window-absolute-pixel-position)
                 (lambda (point window)
                   (push (list point window (window-frame window)) calls)
                   (if (minibufferp (window-buffer window)) '(40 . 50) '(10 . 20))))
                ((symbol-function 'line-pixel-height) (lambda () 18)))
        (nelisp-ime-emacs-inline-test--hello client)
        (select-window (minibuffer-window))
        (run-hooks 'post-command-hook)
        (nelisp-ime-emacs-inline-test--wait
         (lambda () (equal (process-get client 'received) "OK 1 pair\nCARET 10 20 18\nCARET 40 50 18\n")))
        (should (eq (cadar calls) (minibuffer-window)))
        (should (eq (nth 2 (car calls)) (selected-frame)))))))

(ert-deftest nelisp-ime-emacs-inline-s22-hook-errors-contained-silently ()
  (nelisp-ime-emacs-inline-test--with-server
    (let ((client (nelisp-ime-emacs-inline-test--client)) (warnings 0))
      (push client test-clients)
      (nelisp-ime-emacs-inline-test--hello client)
      (cl-letf (((symbol-function 'display-warning) (lambda (&rest _) (cl-incf warnings)))
                ((symbol-function 'window-absolute-pixel-position)
                 (lambda (&rest _) (error "Injected display failure"))))
        (run-hooks 'post-command-hook)
        (run-hook-with-args 'window-selection-change-functions (selected-frame))
        (funcall after-focus-change-function)
        (should (= warnings 0))
        (should (process-live-p nelisp-ime-emacs--inline-client))))))

(ert-deftest nelisp-ime-emacs-inline-s22-caret-current-buffer-context ()
  (nelisp-ime-emacs-inline-test--with-server
    (let ((client (nelisp-ime-emacs-inline-test--client))
          (window (selected-window)))
      (push client test-clients)
      (with-temp-buffer
        (cl-letf (((symbol-function 'window-absolute-pixel-position)
                   (lambda (position target)
                     (should (eq target window))
                     (should (= position (window-point window)))
                     '(12 . 34)))
                  ((symbol-function 'line-pixel-height)
                   (lambda ()
                     (should (eq (current-buffer) (window-buffer window)))
                     (should (= (point) (window-point window)))
                     20)))
          (nelisp-ime-emacs-inline-test--hello client)
          (nelisp-ime-emacs-inline-test--wait
           (lambda () (equal (process-get client 'received) "OK 1 pair\nCARET 12 34 20\n"))))))))

(ert-deftest nelisp-ime-emacs-inline-s22-caret-after-display-change ()
  (nelisp-ime-emacs-inline-test--with-server
    (let ((client (nelisp-ime-emacs-inline-test--client)))
      (push client test-clients)
      (cl-letf (((symbol-function 'window-absolute-pixel-position)
                 (lambda (&rest _) (if nelisp-ime-emacs--inline-overlay '(40 . 50) '(10 . 20))))
                ((symbol-function 'line-pixel-height) (lambda () 18)))
        (nelisp-ime-emacs-inline-test--hello client)
        (process-send-string client "PREEDIT 1 1 ▽かな\nCLEAR 2\n")
        (nelisp-ime-emacs-inline-test--sequence 2)
        (nelisp-ime-emacs-inline-test--wait
         (lambda () (equal (process-get client 'received)
                            "OK 1 pair\nCARET 10 20 18\nCARET 40 50 18\nCARET 10 20 18\n")))))))

(defun nelisp-ime-emacs-inline-test--clocked (function clock)
  "Call pairing FUNCTION with CLOCK, keeping network wait time real."
  (lambda (&rest args)
    (cl-letf (((symbol-function 'float-time) (lambda (&rest _) (funcall clock))))
      (apply function args))))

(defmacro nelisp-ime-emacs-inline-test--pair-buffer (&rest body)
  (declare (indent 0))
  `(nelisp-ime-emacs-inline-test--with-server
     (with-temp-buffer
       (switch-to-buffer (current-buffer))
       (buffer-enable-undo)
       (let ((test-pair-time 1000.0))
         ;; Only product pairing functions use this clock. The TCP fixture's
         ;; three-second timeout must still expire if a message never arrives.
         (cl-letf (((symbol-function 'nelisp-ime-emacs--inline-after-change)
                    (nelisp-ime-emacs-inline-test--clocked
                     (symbol-function 'nelisp-ime-emacs--inline-after-change)
                     (lambda () test-pair-time)))
                   ((symbol-function 'nelisp-ime-emacs--inline-pair-receive)
                    (nelisp-ime-emacs-inline-test--clocked
                     (symbol-function 'nelisp-ime-emacs--inline-pair-receive)
                     (lambda () test-pair-time)))
                   ((symbol-function 'nelisp-ime-emacs--inline-pair-apply)
                    (nelisp-ime-emacs-inline-test--clocked
                     (symbol-function 'nelisp-ime-emacs--inline-pair-apply)
                     (lambda () test-pair-time))))
           (let ((client (nelisp-ime-emacs-inline-test--client)))
             (push client test-clients)
             (nelisp-ime-emacs-inline-test--hello client)
             ,@body))))))

(ert-deftest nelisp-ime-emacs-inline-pair-before-opener ()
  (nelisp-ime-emacs-inline-test--pair-buffer
    (process-send-string client "PAIR 1 ( )\n")
    (nelisp-ime-emacs-inline-test--sequence 1)
    (should (equal (buffer-string) ""))
    (insert "(")
    (run-hooks 'post-command-hook)
    (should (equal (buffer-string) "()"))
    (should (= (point) 2))
    (should-not nelisp-ime-emacs--inline-pair)))

(ert-deftest nelisp-ime-emacs-inline-pair-after-opener-and-undo ()
  (nelisp-ime-emacs-inline-test--pair-buffer
    (insert "prefix")
    (undo-boundary)
    (insert "(")
    (undo-boundary)
    (process-send-string client "PAIR 1 ( )\n")
    (nelisp-ime-emacs-inline-test--sequence 1)
    (should (equal (buffer-string) "prefix()"))
    (should (= (point) 8))
    (undo-boundary)
    (let ((inhibit-message t)) (undo 1))
    (should (equal (buffer-string) "prefix"))))

(ert-deftest nelisp-ime-emacs-inline-pair-before-opener-undo-and-hooks ()
  (nelisp-ime-emacs-inline-test--pair-buffer
    (let (changes)
      (add-hook 'after-change-functions
                (lambda (beg end old) (push (list beg end old) changes)) nil t)
      (process-send-string client "PAIR 1 ( )\n")
      (nelisp-ime-emacs-inline-test--sequence 1)
      (insert "(")
      (run-hooks 'post-command-hook)
      (should (equal (reverse changes) '((1 2 0) (2 3 0))))
      (undo-boundary)
      (let ((inhibit-message t)) (undo 1))
      (should (equal (buffer-string) "")))))

(ert-deftest nelisp-ime-emacs-inline-pair-expired-and-stale-sequence ()
  (nelisp-ime-emacs-inline-test--pair-buffer
    (process-send-string client "PAIR 2 ( )\nPAIR 1 { }\n")
    (nelisp-ime-emacs-inline-test--sequence 2)
    (cl-incf test-pair-time 2.001)
    (insert "(")
    (run-hooks 'post-command-hook)
    (should (equal (buffer-string) "("))
    (process-send-string client "PAIR 2 ( )\n")
    (accept-process-output nil 0.05)
    (should (equal (buffer-string) "("))
    (should-not nelisp-ime-emacs--inline-pair)))

(ert-deftest nelisp-ime-emacs-inline-pair-mismatched-opener ()
  (nelisp-ime-emacs-inline-test--pair-buffer
    (process-send-string client "PAIR 1 ( )\n")
    (nelisp-ime-emacs-inline-test--sequence 1)
    (insert "[")
    (run-hooks 'post-command-hook)
    (should-not nelisp-ime-emacs--inline-pair)
    (insert "(")
    (run-hooks 'post-command-hook)
    (should (equal (buffer-string) "[("))))

(ert-deftest nelisp-ime-emacs-inline-pair-read-only-and-hook-veto ()
  (nelisp-ime-emacs-inline-test--pair-buffer
    (insert "(")
    (let ((buffer-read-only t))
      (process-send-string client "PAIR 1 ( )\n")
      (nelisp-ime-emacs-inline-test--sequence 1)
      (should (equal (buffer-string) "(")))
    (add-hook 'before-change-functions (lambda (&rest _) (error "Veto")) nil t)
    (process-send-string client "PAIR 2 ( )\n")
    (nelisp-ime-emacs-inline-test--sequence 2)
    (should (equal (buffer-string) "("))
    (should (process-live-p nelisp-ime-emacs--inline-client))))

(ert-deftest nelisp-ime-emacs-inline-pair-minibuffer ()
  (nelisp-ime-emacs-inline-test--pair-buffer
    (select-window (minibuffer-window))
    (with-current-buffer (window-buffer)
      (let ((inhibit-read-only t)) (erase-buffer) (insert "("))
      (process-send-string client "PAIR 1 ( )\n")
      (nelisp-ime-emacs-inline-test--sequence 1)
      (should (equal (buffer-string) "("))
      ;; Model an active editable minibuffer, with normal modification hooks.
      (cl-letf (((symbol-function 'active-minibuffer-window) #'selected-window))
        (process-send-string client "PAIR 2 ( )\n")
        (nelisp-ime-emacs-inline-test--sequence 2)
        (should (equal (buffer-string) "()"))
        (should (= (point) 2)))
      (let ((inhibit-read-only t)) (erase-buffer)))))

(ert-deftest nelisp-ime-emacs-inline-pair-custom-encoded-and-buffer-switch ()
  (nelisp-ime-emacs-inline-test--pair-buffer
    (insert "begin %")
    (process-send-string client "PAIR 1 begin%20%25 end%20%25\n")
    (nelisp-ime-emacs-inline-test--sequence 1)
    (should (equal (buffer-string) "begin %end %"))
    (should (= (point) 8))
    (erase-buffer)
    (process-send-string client "PAIR 2 ( )\n")
    (nelisp-ime-emacs-inline-test--sequence 2)
    (with-temp-buffer
      (switch-to-buffer (current-buffer))
      (insert "(")
      (run-hooks 'post-command-hook)
      (should (equal (buffer-string) "(")))))

(ert-deftest nelisp-ime-emacs-inline-pair-disconnect-and-preexisting-opener ()
  (nelisp-ime-emacs-inline-test--pair-buffer
    (insert "(")
    (cl-incf test-pair-time 2.001)
    (process-send-string client "PAIR 1 ( )\n")
    (nelisp-ime-emacs-inline-test--sequence 1)
    (should (equal (buffer-string) "("))
    (process-send-string client "PAIR 2 ( )\n")
    (nelisp-ime-emacs-inline-test--sequence 2)
    (delete-process client)
    (nelisp-ime-emacs-inline-test--wait (lambda () (not nelisp-ime-emacs--inline-client)))
    (should-not nelisp-ime-emacs--inline-pair)))

(ert-deftest nelisp-ime-emacs-inline-pair-before-opener-with-existing-text-and-replacement ()
  (nelisp-ime-emacs-inline-test--pair-buffer
    (insert "[")
    (process-send-string client "PAIR 1 ( )\n")
    (nelisp-ime-emacs-inline-test--sequence 1)
    (should nelisp-ime-emacs--inline-pair)
    (insert "(")
    (run-hooks 'post-command-hook)
    (should (equal (buffer-string) "[()"))
    (erase-buffer)
    (process-send-string client "PAIR 2 ( )\n")
    (nelisp-ime-emacs-inline-test--sequence 2)
    (insert "x")
    (delete-char -1)
    (insert "(")
    (run-hooks 'post-command-hook)
    (should (equal (buffer-string) "("))))

(ert-deftest nelisp-ime-emacs-inline-pair-property-read-only-preserves-undo ()
  (nelisp-ime-emacs-inline-test--pair-buffer
    (insert "(")
    (put-text-property 1 2 'read-only t)
    (undo-boundary)
    (let ((undo buffer-undo-list))
      ;; Simulate a fresh IMM insertion ending at a read-only field.
      (setq nelisp-ime-emacs--inline-insertion
            (list 1 2 test-pair-time (buffer-chars-modified-tick)))
      (process-send-string client "PAIR 1 ( )\n")
      (nelisp-ime-emacs-inline-test--sequence 1)
      (should (equal (buffer-string) "("))
      (should (eq undo buffer-undo-list)))))

(ert-deftest nelisp-ime-emacs-inline-pair-with-undo-disabled ()
  (nelisp-ime-emacs-inline-test--pair-buffer
    (buffer-disable-undo)
    (insert "(")
    (process-send-string client "PAIR 1 ( )\n")
    (nelisp-ime-emacs-inline-test--sequence 1)
    (should (equal (buffer-string) "()"))
    (should (= (point) 2))
    (should (eq buffer-undo-list t))))

(ert-deftest nelisp-ime-emacs-inline-pair-custom-without-table-both-orders ()
  (dolist (arrival '(before after))
    (nelisp-ime-emacs-inline-test--pair-buffer
      (when (eq arrival 'after) (insert "<<"))
      (process-send-string client "PAIR 1 << >>\n")
      (nelisp-ime-emacs-inline-test--sequence 1)
      (when (eq arrival 'before)
        (insert "<<")
        (run-hooks 'post-command-hook))
      (should (equal (buffer-string) "<<>>"))
      (should (= (point) 3))
      (undo-boundary)
      (let ((inhibit-message t)) (undo 1))
      (should (equal (buffer-string) "")))))

(ert-deftest nelisp-ime-emacs-inline-pair-malformed-ignored ()
  (nelisp-ime-emacs-inline-test--pair-buffer
    (let ((warnings 0))
      (cl-letf (((symbol-function 'display-warning)
                 (lambda (&rest _) (cl-incf warnings))))
        ;; In particular the unreleased closer-only form is no longer valid.
        (dolist (line '("PAIR" "PAIR 1" "PAIR 1 )" "PAIR 1 ("
                        "PAIR 1  )" "PAIR 1 ( " "PAIR -1 ( )"
                        "PAIR x ( )" "PAIR 1 ( ) extra" "PAIR\t1 ( )"
                        "PAIR 1 %2F )" "PAIR 1 ( %2F" "PAIR 1 % )"
                        "PAIR 1 ( %" "PAIR 1 %0a )" "PAIR 1 ( %0a"))
          ;; Direct calls ensure malformed requests do not signal an error.
          (nelisp-ime-emacs--inline-line nelisp-ime-emacs--inline-client line)
          (should (process-live-p nelisp-ime-emacs--inline-client))
          (should (= (process-get nelisp-ime-emacs--inline-client 'sequence) -1))
          (should-not nelisp-ime-emacs--inline-pair)
          (should (equal (buffer-string) "")))
        ;; Network delivery must also preserve an existing valid request.
        (process-send-string client "PAIR 1 << >>\nPAIR 99 %2F >>\nPAIR 99 <<\nCLEAR 2\n")
        (nelisp-ime-emacs-inline-test--sequence 2)
        (should nelisp-ime-emacs--inline-pair)
        (insert "<<")
        (run-hooks 'post-command-hook)
        (should (equal (buffer-string) "<<>>"))
        (should (= (point) 3))
        (should (= warnings 0))))))

(ert-deftest nelisp-ime-emacs-inline-pair-request-two-second-boundary ()
  (dolist (age '(1.5 2.0 2.001))
    (nelisp-ime-emacs-inline-test--pair-buffer
      (process-send-string client "PAIR 1 ( )\n")
      (nelisp-ime-emacs-inline-test--sequence 1)
      (cl-incf test-pair-time age)
      (insert "(")
      (run-hooks 'post-command-hook)
      (should (equal (buffer-string) (if (<= age 2.0) "()" "(")))
      (should (= (point) 2))
      (should-not nelisp-ime-emacs--inline-pair))))

(ert-deftest nelisp-ime-emacs-inline-pair-insertion-two-second-boundary ()
  (dolist (age '(1.5 2.0 2.001))
    (nelisp-ime-emacs-inline-test--pair-buffer
      (insert "(")
      (cl-incf test-pair-time age)
      (process-send-string client "PAIR 1 ( )\n")
      (nelisp-ime-emacs-inline-test--sequence 1)
      (run-hooks 'post-command-hook)
      (should (equal (buffer-string) (if (<= age 2.0) "()" "(")))
      (should (= (point) 2)))))

(ert-deftest nelisp-ime-emacs-inline-pair-nested-at-point ()
  (dolist (pair '(("(" . ")") ("「" . "」") ("<<" . ">>")))
    (dolist (before '(t nil))
      (nelisp-ime-emacs-inline-test--pair-buffer
        (insert "prefixsuffix")
        (goto-char 7)
        (dotimes (i 2)
          (undo-boundary)
          (when before
            (process-send-string client (format "PAIR %d %s %s\n"
                                                (1+ i) (car pair) (cdr pair)))
            (nelisp-ime-emacs-inline-test--sequence (1+ i)))
          (insert-before-markers (car pair))
          (unless before
            ;; The process filter can run while another buffer is current.
            (with-temp-buffer
              (process-send-string client (format "PAIR %d %s %s\n"
                                                  (1+ i) (car pair) (cdr pair)))
              (nelisp-ime-emacs-inline-test--sequence (1+ i))))
          (run-hooks 'post-command-hook)
          (should (= (point) (+ 7 (* (1+ i) (length (car pair))))))
          (should (= (window-point) (point))))
        (should (equal (buffer-string)
                       (concat "prefix" (car pair) (car pair)
                               (cdr pair) (cdr pair) "suffix")))
        (undo-boundary)
        (let ((inhibit-message t)) (undo 1))
        (should (equal (buffer-string)
                       (concat "prefix" (car pair) (cdr pair) "suffix")))))))


(ert-deftest nelisp-ime-emacs-inline-closed-peer-write-and-reconnect ()
  (nelisp-ime-emacs-inline-test--with-server
    (let ((peer (nelisp-ime-emacs-inline-test--client)) (warnings 0))
      (push peer test-clients)
      (nelisp-ime-emacs-inline-test--hello peer)
      (process-send-string peer "PREEDIT 1 0 old\n")
      (nelisp-ime-emacs-inline-test--sequence 1)
      (let* ((client nelisp-ime-emacs--inline-client)
             (live-p (symbol-function 'process-live-p)))
        (nelisp-ime-emacs--inline-pair-receive "(" ")")
        (should nelisp-ime-emacs--inline-pair)
        ;; Delay the sentinel to reproduce a failed write before disconnect
        ;; notification.  The real TCP peer closes; the real send must fail.
        (set-process-sentinel client #'ignore)
        (delete-process peer)
        (nelisp-ime-emacs-inline-test--wait
         (lambda () (not (process-live-p client))))
        (cl-letf (((symbol-function 'display-warning)
                   (lambda (&rest _) (cl-incf warnings)))
                  ((symbol-function 'process-live-p)
                   (lambda (process) (or (eq process client) (funcall live-p process))))
                  ((symbol-function 'window-absolute-pixel-position)
                   (lambda (&rest _) '(23 . 45)))
                  ((symbol-function 'line-pixel-height) (lambda () 17)))
          (nelisp-ime-emacs--inline-update))
        (should (= warnings 0))
        (should-not nelisp-ime-emacs--inline-client)
        (should-not nelisp-ime-emacs--inline-overlay)
        (should-not nelisp-ime-emacs--inline-pair)
        (should-not (memq client nelisp-ime-emacs--inline-connections))
        (let ((replacement (nelisp-ime-emacs-inline-test--client)))
          (push replacement test-clients)
          (nelisp-ime-emacs-inline-test--hello replacement)
          (process-send-string replacement "PREEDIT 0 0 new\n")
          (nelisp-ime-emacs-inline-test--sequence 0)
          (let ((current nelisp-ime-emacs--inline-client))
            (cl-letf (((symbol-function 'display-warning)
                       (lambda (&rest _) (cl-incf warnings))))
              (should-not (nelisp-ime-emacs--inline-send client "CARET 0 0 1\n")))
            (should (= warnings 0))
            (should (eq current nelisp-ime-emacs--inline-client))
            (should (process-live-p current)))
          (should (equal (substring-no-properties
                          (nelisp-ime-emacs-inline-test--display)) "new")))))))

(ert-deftest nelisp-ime-emacs-inline-handshake-write-failure-disconnects ()
  (nelisp-ime-emacs-inline-test--with-server
    (let ((peer (nelisp-ime-emacs-inline-test--client))
          (send (symbol-function 'process-send-string)) (warnings 0) failed)
      (push peer test-clients)
      ;; Fail the server's first write after HELLO, using a real send to a
      ;; closed process and delaying its sentinel as in the caret race.
      (cl-letf (((symbol-function 'display-warning)
                 (lambda (&rest _) (cl-incf warnings)))
                ((symbol-function 'process-send-string)
                 (lambda (client text)
                   (when (equal text "OK 1 pair\n")
                     (setq failed client)
                     (set-process-sentinel client #'ignore)
                     (delete-process peer)
                     (delete-process client))
                   (funcall send client text))))
        (process-send-string peer
                             (format "HELLO 1 %s 4242\n" nelisp-ime-emacs--inline-token))
        (nelisp-ime-emacs-inline-test--wait (lambda () failed)))
      (should (= warnings 0))
      (should-not (process-live-p failed))
      (should-not nelisp-ime-emacs--inline-client)
      (should-not nelisp-ime-emacs--inline-connections))))

(ert-deftest nelisp-ime-emacs-inline-explicit-open-mode ()
  (nelisp-ime-emacs-inline-test--with-server
    (let ((client (nelisp-ime-emacs-inline-test--client))
          (nelisp-ime-emacs-open-mode-function (lambda () 'latin))
          (nelisp-ime-emacs--open-mode-context nil)
          (nelisp-ime-emacs--pending-open-mode 'latin))
      (push client test-clients)
      (nelisp-ime-emacs-inline-test--hello client)
      (nelisp-ime-emacs-inline-test--wait
       (lambda () (string-match-p "MODE latin\n" (process-get client 'received))))
      (should-not nelisp-ime-emacs--pending-open-mode)
      (process-send-string client "MODE-APPLIED latin\nPREEDIT 1 2 ▽か\n")
      (nelisp-ime-emacs-inline-test--sequence 1)
      (should (process-live-p nelisp-ime-emacs--inline-client))
      (should (overlayp nelisp-ime-emacs--inline-overlay)))))

;;; nelisp-ime-emacs-inline-test.el ends here

;;; Modal context protocol

(defmacro nelisp-ime-emacs-inline-test--with-modal (state &rest body)
  "Run BODY with a selected buffer in Evil STATE; the frame reports focus."
  (declare (indent 1) (debug t))
  `(with-temp-buffer
     (set-window-buffer (selected-window) (current-buffer))
     (setq-local evil-local-mode t evil-state ,state)
     (cl-letf (((symbol-function 'frame-focus-state) (lambda (&rest _) t)))
       ,@body)))

(defun nelisp-ime-emacs-inline-test--hello-caps (client caps)
  "Handshake CLIENT announcing the words CAPS; wait for the handshake line."
  (process-send-string client (format "HELLO 1 %s %d%s\n"
                                      nelisp-ime-emacs--inline-token
                                      (nelisp-ime-emacs--inline-pid) caps))
  (nelisp-ime-emacs-inline-test--wait
   (lambda () (string-prefix-p "OK 1 pair\n" (or (process-get client 'received) "")))))

(defun nelisp-ime-emacs-inline-test--received (client &optional expected)
  "Pump events briefly, then return CLIENT's received text.
With EXPECTED, wait until the text equals it first."
  (if expected
      (nelisp-ime-emacs-inline-test--wait
       (lambda () (equal (process-get client 'received) expected)))
    (dotimes (_ 5) (accept-process-output nil 0.01)))
  (or (process-get client 'received) ""))

(ert-deftest nelisp-ime-emacs-inline-context-capability-gating ()
  (nelisp-ime-emacs-inline-test--with-server
    (nelisp-ime-emacs-inline-test--with-modal 'normal
      (let ((plain (nelisp-ime-emacs-inline-test--client))
            (legacy (nelisp-ime-emacs-inline-test--client))
            (modern (nelisp-ime-emacs-inline-test--client))
            (both (nelisp-ime-emacs-inline-test--client)))
        (dolist (c (list plain legacy modern both)) (push c test-clients))
        (nelisp-ime-emacs-inline-test--hello-caps plain "")
        (nelisp-ime-emacs-inline-test--hello-caps legacy " evil")
        (nelisp-ime-emacs-inline-test--hello-caps modern " context")
        (nelisp-ime-emacs-inline-test--hello-caps both " evil context mode-mirror")
        (nelisp-ime-emacs-inline-test--received legacy "OK 1 pair\nEVIL 1\n")
        (nelisp-ime-emacs-inline-test--received modern "OK 1 pair\nCONTEXT command\n")
        (nelisp-ime-emacs-inline-test--received both "OK 1 pair\nCONTEXT command\n")
        (should (equal (nelisp-ime-emacs-inline-test--received plain) "OK 1 pair\n"))
        ;; Unchanged context: nothing is sent, however often it is checked.
        (dotimes (_ 3) (nelisp-ime-emacs--check-context))
        (setq-local evil-state 'insert)
        (nelisp-ime-emacs--check-context)
        (nelisp-ime-emacs--check-context)
        (nelisp-ime-emacs-inline-test--received
         modern "OK 1 pair\nCONTEXT command\nCONTEXT insert\n")
        (nelisp-ime-emacs-inline-test--received both "OK 1 pair\nCONTEXT command\nCONTEXT insert\n")
        (nelisp-ime-emacs-inline-test--received legacy "OK 1 pair\nEVIL 1\nEVIL 0\n")
        ;; insert -> text changes nothing for an `evil' client.
        (setq-local evil-state 'emacs)
        (nelisp-ime-emacs--check-context)
        (nelisp-ime-emacs-inline-test--received
         modern "OK 1 pair\nCONTEXT command\nCONTEXT insert\nCONTEXT text\n")
        (should (equal (nelisp-ime-emacs-inline-test--received legacy)
                       "OK 1 pair\nEVIL 1\nEVIL 0\n"))
        (should (equal (nelisp-ime-emacs-inline-test--received plain) "OK 1 pair\n"))
        ;; Release tells a context client `text' and a legacy client `EVIL 0'.
        (setq-local evil-state 'normal)
        (nelisp-ime-emacs--check-context)
        (nelisp-ime-emacs--release-context)
        (should (string-suffix-p "CONTEXT command\nCONTEXT text\n"
                                 (nelisp-ime-emacs-inline-test--received
                                  modern
                                  "OK 1 pair\nCONTEXT command\nCONTEXT insert\nCONTEXT text\nCONTEXT command\nCONTEXT text\n")))
        (should (equal (nelisp-ime-emacs-inline-test--received legacy)
                       "OK 1 pair\nEVIL 1\nEVIL 0\nEVIL 1\nEVIL 0\n"))))))

(ert-deftest nelisp-ime-emacs-inline-context-precedes-mode-at-handshake ()
  (nelisp-ime-emacs-inline-test--with-server
    (nelisp-ime-emacs-inline-test--with-modal 'insert
      (let ((client (nelisp-ime-emacs-inline-test--client))
            (nelisp-ime-emacs--pending-open-mode 'kana))
        (push client test-clients)
        (nelisp-ime-emacs-inline-test--hello-caps client " context")
        (nelisp-ime-emacs-inline-test--received
         client "OK 1 pair\nCONTEXT insert\nMODE kana\n")))))

(ert-deftest nelisp-ime-emacs-inline-context-published-at-recursive-edit-moments ()
  (nelisp-ime-emacs-inline-test--with-server
    (nelisp-ime-emacs-inline-test--with-modal 'normal
      (let ((client (nelisp-ime-emacs-inline-test--client)) (text "OK 1 pair\nCONTEXT command\n"))
        (push client test-clients)
        (nelisp-ime-emacs-inline-test--hello-caps client " context")
        (nelisp-ime-emacs-inline-test--received client text)
        (setq-local isearch-mode " Isearch")
        (run-hooks 'isearch-mode-hook)
        (setq text (concat text "CONTEXT text\n"))
        (nelisp-ime-emacs-inline-test--received client text)
        (setq-local isearch-mode nil)
        (run-hooks 'isearch-mode-end-hook)
        (setq text (concat text "CONTEXT command\n"))
        (nelisp-ime-emacs-inline-test--received client text)
        (setq-local evil-state 'insert)
        (run-hooks 'minibuffer-setup-hook)
        (nelisp-ime-emacs-inline-test--received
         client (concat text "CONTEXT insert\n"))))))

(ert-deftest nelisp-ime-emacs-inline-escape-only-in-insert ()
  (nelisp-ime-emacs-inline-test--with-server
    (nelisp-ime-emacs-inline-test--with-modal 'insert
      (let ((first (nelisp-ime-emacs-inline-test--client))
            (second (nelisp-ime-emacs-inline-test--client))
            (unread-command-events nil))
        (push first test-clients) (push second test-clients)
        (nelisp-ime-emacs-inline-test--hello-caps first " context")
        (nelisp-ime-emacs-inline-test--hello-caps second " context")
        (let ((drawing nelisp-ime-emacs--inline-client))
          ;; ESCAPE from the other client changes no drawing selection.
          (process-send-string first "ESCAPE\n")
          (nelisp-ime-emacs-inline-test--wait (lambda () unread-command-events))
          (should (equal unread-command-events '(escape)))
          (should (eq nelisp-ime-emacs--inline-client drawing))
          (should (process-live-p first))
          ;; Queued after an existing event, never in front of it.
          (setq unread-command-events (list ?a))
          (process-send-string first "ESCAPE\n")
          (nelisp-ime-emacs-inline-test--wait (lambda () (cdr unread-command-events)))
          (should (equal unread-command-events '(?a escape)))
          (setq unread-command-events nil)
          ;; Command, text, no modal editor, isearch, unfocused frame, option off.
          (let ((sequence 0))
            (cl-flet ((ignored ()
                        ;; CLEAR after ESCAPE proves ESCAPE was handled.
                        (setq sequence (1+ sequence))
                        (process-send-string first (format "ESCAPE\nCLEAR %d\n" sequence))
                        (nelisp-ime-emacs-inline-test--sequence sequence)
                        (should-not unread-command-events)
                        (should (process-live-p first))
                        (setq nelisp-ime-emacs--inline-client drawing)))
              (dolist (setup (list (lambda () (setq-local evil-state 'normal))
                                   (lambda () (setq-local evil-state 'emacs))
                                   (lambda () (setq-local evil-local-mode nil))
                                   (lambda () (setq-local evil-local-mode t evil-state 'insert
                                                          isearch-mode t))))
                (funcall setup)
                (ignored)
                (setq-local isearch-mode nil evil-local-mode t evil-state 'insert))
              (cl-letf (((symbol-function 'frame-focus-state) (lambda (&rest _) nil)))
                (ignored))
              (let ((nelisp-ime-emacs-escape-leaves-insert nil))
                (ignored)))))))))

(ert-deftest nelisp-ime-emacs-inline-latin-style-handshake ()
  (nelisp-ime-emacs-inline-test--with-server
    (let ((nelisp-ime-emacs-closed-style 'latin)
          (nelisp-ime-emacs--pending-open-mode nil))
      (nelisp-ime-emacs-inline-test--with-modal 'normal
        (let ((first (nelisp-ime-emacs-inline-test--client))
              (second (nelisp-ime-emacs-inline-test--client)))
          (push first test-clients) (push second test-clients)
          (nelisp-ime-emacs-inline-test--hello-caps first " context")
          (nelisp-ime-emacs-inline-test--received
           first "OK 1 pair\nCONTEXT command\nMODE latin\n")
          ;; A new instance gets latin alone; the first hears nothing more.
          (nelisp-ime-emacs-inline-test--hello-caps second " context")
          (nelisp-ime-emacs-inline-test--received
           second "OK 1 pair\nCONTEXT command\nMODE latin\n")
          (should (equal (nelisp-ime-emacs-inline-test--received first)
                         "OK 1 pair\nCONTEXT command\nMODE latin\n"))))
      ;; Pending request: sent once to everyone, not a second time.
      (nelisp-ime-emacs-inline-test--with-modal 'normal
        (let ((client (nelisp-ime-emacs-inline-test--client)))
          (push client test-clients)
          (setq nelisp-ime-emacs--pending-open-mode 'latin)
          (nelisp-ime-emacs-inline-test--hello-caps client " context")
          (nelisp-ime-emacs-inline-test--received
           client "OK 1 pair\nCONTEXT command\nMODE latin\n")))
      ;; Insert and text contexts: the user may have chosen kana by hand.
      (dolist (state '(insert emacs))
        (nelisp-ime-emacs-inline-test--with-modal state
          (let ((client (nelisp-ime-emacs-inline-test--client)))
            (push client test-clients)
            (nelisp-ime-emacs-inline-test--hello-caps client " context")
            (should (equal (nelisp-ime-emacs-inline-test--received client)
                           (format "OK 1 pair\nCONTEXT %s\n"
                                   (if (eq state 'insert) "insert" "text")))))))
      ;; The default style sends no MODE for a command context.
      (let ((nelisp-ime-emacs-closed-style 'close))
        (nelisp-ime-emacs-inline-test--with-modal 'normal
          (let ((client (nelisp-ime-emacs-inline-test--client)))
            (push client test-clients)
            (nelisp-ime-emacs-inline-test--hello-caps client " context")
            (should (equal (nelisp-ime-emacs-inline-test--received client)
                           "OK 1 pair\nCONTEXT command\n"))))))))
