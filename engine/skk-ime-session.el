;;; skk-ime-session.el --- Stateful DDSKK API for native IME hosts -*- lexical-binding: t; -*-

;; Copyright (C) 2026 SKK Development Team

;; This file is part of Daredevil SKK.

;;; Commentary:

;; A native IME cannot depend on Emacs's command loop.  This module gives each
;; native input context its own hidden buffer and drives the existing DDSKK
;; commands with explicit key events.  It intentionally contains no kana or
;; conversion logic of its own.

;;; Code:

(require 'cl-lib)
(require 'skk)

(cl-defstruct (skk-ime-session
               (:constructor skk-ime-session--make))
  buffer
  (last-command nil))

;; CorvusSKK-style registration temporarily reuses the same DDSKK session.
;; These are the buffer-local variables which must be checkpointed together
;; with its text before that temporary reset, then restored on completion or
;; cancellation.  Reusing one session is important on NeLisp Phase 7+B,
;; whose buffer-local table is still process-wide rather than per-buffer.
(defconst skk-ime-session--native-state-symbols
  '(skk-mode skk-latin-mode skk-j-mode skk-katakana
    skk-jisx0208-latin-mode skk-abbrev-mode skk-okurigana
    skk-henkan-mode skk-kakutei-flag skk-kakutei-henkan-flag
    skk-exit-show-candidates skk-insert-keysequence skk-current-rule-tree
    skk-okuri-ari-min skk-okuri-ari-max skk-okuri-nasi-min
    skk-previous-point skk-prefix skk-henkan-start-point
    skk-henkan-end-point skk-kana-start-point skk-okurigana-start-point
    skk-henkan-key skk-okuri-char skk-henkan-okurigana
    skk-last-kakutei-henkan-key skk-henkan-list skk-henkan-count
    skk-self-insert-non-undo-count skk-current-search-prog-list
    skk-last-henkan-data skk-undo-kakutei-flag
    skk-undo-kakutei-prev-state skk-undo-kakutei-previous-point
    skk-undo-kakutei-previous-length skk-henkan-in-minibuff-flag
    skk-okuri-index-min skk-okuri-index-max skk-after-prefix
    skk-jisx0201-roman skk-jisx0201-mode skk-num-list skk-echo))

(defmacro skk-ime-session--define-capture-native-state ()
  "Expand fixed checkpoint getters once, preserving optional variables."
  `(defun skk-ime-session--capture-native-state ()
     ;; This is interpreted Lisp, not native compilation. Direct variable
     ;; reads avoid the per-symbol traversal and symbol-value calls. Keep
     ;; boundp and tagged marker positions exactly as in the reference loop.
     (let ((missing nil))
       (let ((state
              (list
               ,@(mapcar
                  (lambda (symbol)
                    `(if (boundp ',symbol)
                         (let ((value ,symbol))
                           (cons ',symbol
                                 (if (markerp value)
                                     (cons 'skk-ime-session--marker
                                           (marker-position value))
                                   value)))
                       (progn (setq missing t) nil)))
                  skk-ime-session--native-state-symbols))))
         (if missing (delq nil state) state)))))

(skk-ime-session--define-capture-native-state)
(defun skk-ime-session--restore-native-state (state)
  (dolist (entry state)
    (let ((value (cdr entry)))
      (set (car entry)
           (if (and (consp value)
                    (eq (car value) 'skk-ime-session--marker))
               (copy-marker (cdr value))
             value)))))

(defun skk-ime-session--initialize-buffer ()
  "Initialize the current buffer for the available runtime."
  (if (fboundp 'skk-ime-session--initialize-native-buffer)
      (skk-ime-session--initialize-native-buffer)
    (setq-local skk-show-mode-enable nil)
    (setq-local skk-show-tooltip nil)
    (setq-local skk-status-indicator 'minor-mode)
    (skk-mode 1))
  ;; Candidate presentation belongs to Sumi.  Never enter DDSKK's Emacs
  ;; minibuffer selector after the fourth/fifth Space press; keep cycling
  ;; the ordinary candidate list which is already on the wire.
  (setq-local skk-show-candidates-nth-henkan-char 1000000))

(defun skk-ime-session-create ()
  "Create and initialize an isolated DDSKK input session."
  (let ((buffer (generate-new-buffer " *ddskk-ime-session*")))
    (with-current-buffer buffer
      (skk-ime-session--initialize-buffer)
      (skk-ime-session--make :buffer buffer))))

(defun skk-ime-session-live-p (session)
  "Return non-nil when SESSION still owns a live buffer."
  (and (skk-ime-session-p session)
       (buffer-live-p (skk-ime-session-buffer session))))

(defun skk-ime-session-destroy (session)
  "Destroy SESSION and release its hidden buffer."
  (when (skk-ime-session-live-p session)
    (kill-buffer (skk-ime-session-buffer session))
    (setf (skk-ime-session-buffer session) nil))
  nil)

(defmacro skk-ime-session--with-buffer (session &rest body)
  "Evaluate BODY in SESSION's buffer, rejecting a destroyed SESSION."
  (declare (indent 1) (debug t))
  `(progn
     (unless (skk-ime-session-live-p ,session)
       (error "DDSKK IME session is not live"))
     (with-current-buffer (skk-ime-session-buffer ,session)
       ,@body)))

(defun skk-ime-session-checkpoint (session)
  "Return a restorable snapshot of SESSION for modal registration."
  (skk-ime-session--with-buffer session
    (list :text (buffer-string)
          :point (point)
          :last-command (skk-ime-session-last-command session)
          :native-state (skk-ime-session--capture-native-state))))

(defun skk-ime-session-restore (session checkpoint)
  "Restore SESSION from CHECKPOINT and return its state snapshot."
  (skk-ime-session--with-buffer session
    (erase-buffer)
    (insert (plist-get checkpoint :text))
    (goto-char (plist-get checkpoint :point))
    (setf (skk-ime-session-last-command session)
          (plist-get checkpoint :last-command))
    (skk-ime-session--restore-native-state
     (plist-get checkpoint :native-state))
    (skk-ime-session-snapshot session)))

(defun skk-ime-session-reset (session &optional omit-snapshot)
  "Clear SESSION and return it to hiragana direct-input mode."
  (skk-ime-session--with-buffer session
    (erase-buffer)
    (if (fboundp 'skk-ime-session--initialize-native-buffer)
        (skk-ime-session--initialize-native-buffer)
      (skk-kakutei-initialize)
      (skk-j-mode-on nil))
    (setf (skk-ime-session-last-command session) nil)
    (unless omit-snapshot (skk-ime-session-snapshot session))))

(defun skk-ime-session--active-keymap ()
  "Return the DDSKK minor-mode keymap that is active in this buffer.
Mirrors the `minor-mode-map-alist' precedence Emacs would apply: abbrev
mode shadows wide-latin, which shadows latin, and `skk-j-mode-map' is the
fallback kana map.  Every variable is `boundp'-guarded because a session
buffer can be read mid-initialization, before DDSKK has set its
mode-tracking variables or built its maps."
  (cond
   ((and (boundp 'skk-abbrev-mode) skk-abbrev-mode
         (boundp 'skk-abbrev-mode-map)) skk-abbrev-mode-map)
   ((and (boundp 'skk-jisx0208-latin-mode) skk-jisx0208-latin-mode
         (boundp 'skk-jisx0208-latin-mode-map)) skk-jisx0208-latin-mode-map)
   ((and (boundp 'skk-latin-mode) skk-latin-mode
         (boundp 'skk-latin-mode-map)) skk-latin-mode-map)
   ((boundp 'skk-j-mode-map) skk-j-mode-map)
   (t nil)))

(defun skk-ime-session--call-command (command)
  "Run COMMAND the way the Emacs command loop would for a self-inserting key.

Most DDSKK insert commands (`skk-insert', `skk-abbrev-insert',
`skk-jisx0208-latin-insert', ...) take a numeric repeat-count prefix and
behave correctly when given 1, matching an unprefixed key press.  A few
commands take an argument that is not a repeat count, so passing 1 would
be semantically wrong rather than merely an arity mismatch:

- `skk-kakutei' takes an optional WORD to confirm with, not a count; an
  unprefixed key press should confirm with the current candidate, i.e.
  call it with no arguments at all.
- `skk-backward-and-set-henkan-point' treats a non-nil ARG as an explicit
  \\[universal-argument] count and takes the simple `backward-char' path;
  an unprefixed key press must pass nil so it takes the char-type-aware
  boundary scan instead.
- `skk-try-completion' treats a non-nil ARG as \"force first candidate\";
  an unprefixed key press must pass nil so it keeps auto-detecting
  first-vs-continue from `last-command' (repeated presses cycle
  candidates instead of restarting the search every time).
- `skk-toggle-katakana' takes a JIS X 0201 selector, not a count; an
  unprefixed key press must pass the raw prefix nil, not 1.

`skk-toggle-characters' has a mandatory but unused ARG parameter, so it is
deliberately left out of this `cond': the default branch below already
calls it with 1, which is both arity-correct and semantically harmless."
  (cond
   ((eq command 'skk-kakutei) (skk-kakutei))
   ((eq command 'skk-backward-and-set-henkan-point)
    (skk-backward-and-set-henkan-point nil))
   ((eq command 'skk-try-completion) (skk-try-completion nil))
   ;; `skk-toggle-katakana' (Ctrl+Q in this engine's keymap) takes an
   ;; optional ARG that is a JIS X 0201 selector, not a repeat count: a
   ;; non-nil ARG reaches `skk-jisx0201-region' with the wrong arity.  Pass
   ;; the raw interactive prefix of an unprefixed key press, i.e. nil (not
   ;; an optional repeat argument).
   ((eq command 'skk-toggle-katakana) (skk-toggle-katakana nil))
   (t
    ;; Most DDSKK insert commands take a numeric prefix argument; a few take
    ;; none.  Try the prefix form first and fall back on an arity error.
    (condition-case nil
        (funcall command 1)
      (wrong-number-of-arguments (funcall command))))))

(defun skk-ime-session-feed-key (session key &optional preserve-point omit-snapshot)
  "Feed character KEY to DDSKK in SESSION and return a state snapshot.

KEY is a character integer.  The key is dispatched through the DDSKK
minor-mode keymap that is active in this buffer, exactly as the Emacs
command loop would: a key the active map does not bind falls through to
`self-insert-command', which is what makes `skk-latin-mode' type ASCII
instead of kana."
  (unless (characterp key)
    (signal 'wrong-type-argument (list 'characterp key)))
  (skk-ime-session--with-buffer session
    (skk-ime-session--feed-key-in-buffer session key preserve-point)
    (unless omit-snapshot (skk-ime-session-snapshot session))))

;; Rule-bound commands that only report something (the code of the char at
;; point) and insert nothing, so Shift+4 must still insert "$" literally.
(defconst skk-ime-session--literal-rule-commands
  '(skk-display-code-for-char-at-point))

(defun skk-ime-session--rule-command-p (key)
  "Return non-nil when KEY is bound by a DDSKK kana rule to a real command.
For example \"@\" runs `skk-today'.  Such a key must go through DDSKK
instead of being inserted literally."
  (let ((tree (and (fboundp 'ddskk-engine--rule-tree) (ddskk-engine--rule-tree)))
        (node nil))
    (dolist (child (and tree (skk-get-branch-list tree)))
      (when (eq (car child) key) (setq node child)))
    (let ((out (and node (skk-get-kana node))))
      (and out (symbolp out) (fboundp out)
           (not (memq out skk-ime-session--literal-rule-commands))))))

(defun skk-ime-session--delete-previous-candidate-p ()
  "Return non-nil when Backspace in the active (▼) state shows the previous candidate.
Mirrors the first arm of stock `skk-delete-backward-char': with
`skk-delete-implies-kakutei' nil, point at the end of the candidate
text selects the previous candidate instead of deleting a character."
  (and (eq skk-henkan-mode 'active)
       (not skk-delete-implies-kakutei)
       (integerp (if (markerp skk-henkan-end-point)
                     (marker-position skk-henkan-end-point)
                   skk-henkan-end-point))
       (= (+ (if (markerp skk-henkan-end-point)
                 (marker-position skk-henkan-end-point)
               skk-henkan-end-point)
             (length skk-henkan-okurigana))
          (point))))

(defun skk-ime-session--feed-key-in-buffer (session key preserve-point)
  "Dispatch KEY with SESSION's buffer already selected by the caller."
  ;; Any preedit key can complete a configurable automatic-conversion
  ;; keyword, including ordinary lowercase romaji. Save before that key,
  ;; not after the vendor has partly entered candidate mode. Idle and
  ;; candidate navigation do not pay for this recovery checkpoint.
  (let ((provider-checkpoint
         (and (eq skk-henkan-mode 'on) (skk-ime-session-checkpoint session))))
    (condition-case err
        (progn
    ;; Point-at-end invariant -- see the comment above `skk-ime-session-
    ;; control' for the full explanation.  Normalizing here, before KEY is
    ;; interpreted at all, is what actually closes the bug: the previous
    ;; request (any KEY or CONTROL) may have left point stale mid-buffer,
    ;; and this is the earliest point in THIS request where correcting it
    ;; cannot disturb DDSKK's own point sequencing for the key about to be
    ;; dispatched.
    (unless preserve-point (goto-char (point-max)))
    (let ((previous (skk-ime-session-last-command session)))
      (cond
       ;; The native okuri shadow retains Backspace in its replay history.
       ;; Replay the same control semantics, rather than inserting DEL.
       ((= key 127)
        (cond
         ((not (equal skk-prefix ""))
          (setq skk-prefix "" skk-current-rule-tree nil))
         ((skk-ime-session--delete-previous-candidate-p)
          (skk-previous-candidate))
         ((> (point) (point-min))
          (delete-region (1- (point)) (point)))))
       ((and (equal skk-prefix "")
               (not (and (fboundp 'skk-input-rules-prefix-p)
                         (skk-input-rules-prefix-p key)))
               (or (and (>= key ?0) (<= key ?9))
              ;; Symbols produced by Shift+digits on Japanese and US
              ;; layouts, plus + _ | ~ which DDSKK's kana keymap also consumes
              ;; without inserting anything. Treat them as literal text, not
              ;; DDSKK commands.
              (and (memq key '(33 34 35 36 37 38 39 40 41 42 43 64 94 95 124 126))
                   (not (skk-ime-session--rule-command-p key)))))
          (progn
            ;; DDSKK's kana keymap consumes ASCII digits/Shift+digit symbols
            ;; without inserting them.  Finish a pending syllable/candidate,
            ;; then insert the character literally in kana mode.
            (when (skk-get-prefix skk-current-rule-tree)
              (skk-kana-cleanup 'force))
            (when (eq skk-henkan-mode 'active) (skk-kakutei))
            (setq last-command previous
                  last-command-event key
                  this-command 'self-insert-command)
            (insert (string key))))
       ;; x (skk-previous-candidate-keys) in the active (▼) state.  Stock
       ;; DDSKK binds it in the active state via `skk-setup-j-mode-map-options', which this
       ;; engine's rule-driven keymap never reaches; "x" would otherwise go
       ;; to `skk-insert' and start a romaji prefix.
       ((and (eq skk-henkan-mode 'active)
             (equal skk-prefix "")
             (member (string key) skk-previous-candidate-keys))
        (setq last-command previous
              last-command-event key
              this-command 'skk-previous-candidate)
        (skk-previous-candidate))
       (t (let* ((map (skk-ime-session--active-keymap))
               (command (and map (lookup-key map (string key)))))
          (unless (or (and (symbolp command) (fboundp command))
                      (functionp command))
            (setq command 'self-insert-command))
          (setq last-command previous
                last-command-event key
                this-command command)
          (skk-ime-session--call-command command))))
      (setf (skk-ime-session-last-command session) this-command)))
      (error
       (when (and provider-checkpoint
                  (equal err '(error "DDSKK provider reply exceeds byte limit")))
         (skk-ime-session-restore session provider-checkpoint))
       (signal (car err) (cdr err))))))

(defun skk-ime-session-feed-string (session string)
  "Feed every character in STRING to SESSION and return the final snapshot."
  (unless (stringp string)
    (signal 'wrong-type-argument (list 'stringp string)))
  ;; Intermediate snapshots are discarded by this API. Dispatch every key
  ;; normally (including automatic okuri conversion), then observe once.
  (skk-ime-session--with-buffer session
    (dolist (key (string-to-list string))
      (skk-ime-session--feed-key-in-buffer session key nil))
    (skk-ime-session-snapshot session)))

(defun skk-ime-session-control (session control &optional argument omit-snapshot)
  "Apply native CONTROL to SESSION and return its state snapshot.

CONTROL is one of `backspace', `convert', `previous', `commit', `cancel',
`quit', `to-hiragana', or `to-katakana'.

When OMIT-SNAPSHOT is non-nil, apply the same vendor control and update
the last command, returning nil instead of copying the complete candidate
list. The caller must inspect native state and publish its final snapshot.

Point-at-end invariant: this client never moves the caret inside a
composition -- the TSF layer claims no arrow keys and the wire protocol
has no in-composition cursor command -- so point at the START of every
dispatched request (this function and `skk-ime-session-feed-key', the
two entry points that hand a request off to DDSKK) may always be
normalized to `point-max' before the request is interpreted.  This is
not optional bookkeeping: this runtime's markers
(`nelisp-set-marker' in `dev/nelisp/src/nelisp-buffer.el') store STATIC
positions with no Emacs-style automatic adjustment on insert/delete, so
point and marker-derived positions go stale after any length-changing
buffer edit earlier than them -- and a length-changing edit is exactly
what an okuri-ari henkan replacement is (e.g. かな, 2 characters,
replaced by 悲, 1 character).  Concretely, without this: after typing
the reading for 悲しみ and its okurigana kana, DDSKK's own auto-convert
leaves the session at mode=candidate, text=\"▼悲し\", but point stuck at
its PRE-replacement offset -- between 悲 and し, not at the end.  The
NEXT key (completing み) then inserts at that stale point, producing
\"悲みし\" instead of \"悲しみ\".  Normalizing point to `point-max' at
the entry of the request that follows is what fixes it: by the time
DDSKK itself decides where to search from, point already reflects
reality again.  This is deliberately entry-only -- it must never run a
second time in the middle of a single dispatch, since kakutei/insert
sequencing WITHIN one key or CONTROL relies on point exactly as DDSKK
itself leaves it while that one request is still being processed."
  (skk-ime-session--with-buffer session
    (goto-char (point-max))
    (pcase control
      ('backspace
       (cond
        ((not (equal skk-prefix ""))
         (setq skk-prefix "" skk-current-rule-tree nil))
        ((skk-ime-session--delete-previous-candidate-p)
         (skk-previous-candidate))
        ;; Mirror `skk-delete-backward-char': an empty reading in the
        ;; marker (▽) state ends henkan mode instead of deleting the marker
        ;; character alone, which would leave `skk-henkan-mode' on.
        ((and (eq skk-henkan-mode 'on)
              (or (integerp skk-henkan-start-point)
                  (markerp skk-henkan-start-point))
              (>= skk-henkan-start-point (point)))
         (setq skk-henkan-count 0)
         (skk-kakutei))
        ((> (point) (point-min))
         (delete-region (1- (point)) (point)))))
      ('commit
       (when skk-henkan-mode (skk-kakutei)))
      ('convert
       (when skk-henkan-mode (skk-start-henkan 1)))
      ('previous
       (when (eq skk-henkan-mode 'active) (skk-previous-candidate 1)))
      ((or 'register 'register-and-commit)
       ;; A native IME has no Emacs minibuffer.  The companion UI collects
       ;; the new word, then this branch records it under DDSKK's current
       ;; midasi and immediately reruns the normal candidate search.  Thus
       ;; the registered word follows the same display/commit/learning path
       ;; as every ordinary candidate.
       (unless (and (eq skk-henkan-mode 'active)
                    (stringp argument) (> (length argument) 0)
                    (stringp skk-henkan-key))
         (error "DDSKK registration is not active"))
       (ddskk-user-jisyo--update argument)
       (if (eq control 'register-and-commit)
           ;; The native registration panel confirms immediately.  Replace
           ;; the exhausted ▼ region directly: NeLisp markers are static, so
           ;; the usual inactivate/reconvert sequence can duplicate the
           ;; reading after a modal checkpoint restore.
           (let ((start (and (or (numberp skk-henkan-start-point)
                                (markerp skk-henkan-start-point))
                             (max (point-min)
                                  (1- (marker-position
                                       skk-henkan-start-point))))))
             (unless start (error "DDSKK registration marker is missing"))
             (delete-region start (point-max))
             (goto-char start)
             (insert argument)
             (skk-kakutei-initialize))
         ;; Legacy non-committing REGISTER keeps exposing the new candidate.
         (let ((skk-search-prog-list
                (cons (list 'list argument) skk-search-prog-list)))
           (skk-henkan-inactivate)
           (skk-start-henkan 1))))
      ((or 'to-hiragana 'to-katakana)
       ;; DDSKK has one conversion region, unlike lattice's selectable
       ;; segments.  Restore its reading first when a candidate is shown,
       ;; then force that region to the requested kana class.  These helpers
       ;; preserve the ▽ marker and keep the composition open for further
       ;; conversion or confirmation.
       (when (eq skk-henkan-mode 'active) (skk-henkan-inactivate))
       (when (eq skk-henkan-mode 'on)
         (let ((start (marker-position skk-henkan-start-point)))
           (pcase control
             ('to-hiragana (skk-hiragana-region start (point-max)))
             ('to-katakana (skk-katakana-region start (point-max)))))))
      ('cancel
       (when skk-henkan-mode
         (let ((start (and (markerp skk-henkan-start-point)
                           (marker-position skk-henkan-start-point))))
           (when start (delete-region start (point-max)))
           ;; `skk-henkan-start-point' is immediately after the visible ▽.
           (when (and start (> start (point-min)))
             (delete-region (1- start) (point-max)))
           (skk-kakutei-initialize)))
       (setq skk-prefix "" skk-current-rule-tree nil)
       ;; The native host sends `cancel' for Ctrl+J when returning to kana
       ;; input.  In DDSKK the C-j binding exists in every mode map and ends
       ;; up specifically in hiragana; do not preserve `skk-katakana' here.
       ;; Preserving it made Ctrl+J a no-op in direct katakana mode.
       (when (fboundp 'skk-j-mode-on)
         (skk-j-mode-on nil)))
      ('quit
       ;; DDSKK's own keyboard-quit semantics (skk.el:5176-5197, the
       ;; `keyboard-quit' advice), also cross-checked against CorvusSKK
       ;; (KeyHandlerControl.cpp:609-671) -- graduated, mode-dependent
       ;; dismissal, unlike `cancel' above (Ctrl+J's unconditional "back to
       ;; plain kana", which the mode indicator also relies on and which
       ;; this branch must not touch):
       ;;   - ▼ (`active'): `skk-henkan-inactivate' (skk.el:5149-5157) drops
       ;;     back to ▽ with the READING intact, via `skk-previous-
       ;;     candidate' at candidate-index 0 (its `(0 ...)' cl-case arm
       ;;     reverts the ▼ display to the plain reading and calls
       ;;     `skk-change-marker-to-white').  It honors `skk-delete-okuri-
       ;;     when-quit' (the BehaviorDeleteOkuriOnCancel toggle in
       ;;     `ddskk-engine.el'): nil (default) keeps the okurigana merged
       ;;     into the restored reading -- skk-vars.el:1420-1428's own
       ;;     docstring example is exactly this: "▽な*く -> ▼泣く ->
       ;;     [keyboard-quit] -> ▽なく" -- non-nil deletes it instead
       ;;     ("-> ▽な").
       ;;   - ▽ (`on'): `skk-henkan-off-by-quit' (skk.el:5159-5173)
       ;;     unconditionally discards the reading back to plain kana --
       ;;     contrast `skk-henkan-inactivate' above, which never discards.
       ;;   - Otherwise, an incomplete romaji prefix (the same
       ;;     `(skk-get-prefix skk-current-rule-tree)' test the vendored
       ;;     advice itself uses) is cleared via `(skk-erase-prefix
       ;;     'clean)', mirroring `cancel''s own use of the same primitive.
       ;;   - Idle (no mode, no prefix): a deliberate no-op, matching
       ;;     CorvusSKK's behaviour when Escape/quit has nothing to do.
       (cond
        ((eq skk-henkan-mode 'active) (skk-henkan-inactivate))
        ((eq skk-henkan-mode 'on) (skk-henkan-off-by-quit))
        ((skk-get-prefix skk-current-rule-tree) (skk-erase-prefix 'clean))
        (t nil)))
      (_ (error "Unknown DDSKK IME control: %S" control)))
    (setf (skk-ime-session-last-command session) control)
    (unless omit-snapshot (skk-ime-session-snapshot session))))

(defun skk-ime-session-snapshot (session)
  "Return a platform-neutral snapshot of SESSION.

`:text' is the complete session buffer.  `:composition-start' is a zero-based
offset into that string, or nil outside ▽/▼ mode.  `:pending-romaji' contains
an incomplete DDSKK rule-tree prefix such as the letter n."
  (skk-ime-session--with-buffer session
    (let* ((composition-p (memq skk-henkan-mode '(on active)))
           ;; `skk-set-marker' is overridden in ddskk-engine.el to store a
           ;; plain position rather than a marker -- markers cannot be
           ;; compared with `<' on this runtime without making that
           ;; primitive 1.3-1.4x slower for everything.  So accept either.
           (start (and composition-p
                       (or (numberp skk-henkan-start-point)
                           (markerp skk-henkan-start-point))
                       (marker-position skk-henkan-start-point))))
      (list :mode (cond
                   ((eq skk-henkan-mode 'active) 'candidate)
                   ((eq skk-henkan-mode 'on) 'preedit)
                   (skk-abbrev-mode 'abbrev)
                   (skk-jisx0208-latin-mode 'wide-latin)
                   (skk-latin-mode 'latin)
                   (skk-katakana 'katakana)
                   (t 'hiragana))
            :text (buffer-substring-no-properties (point-min) (point-max))
            :cursor (1- (point))
            :composition-start (and start (1- start))
            :pending-romaji (or skk-prefix "")
            :candidate-index (if (eq skk-henkan-mode 'active)
                                 skk-henkan-count -1)
            :candidates (if (eq skk-henkan-mode 'active)
                            (mapcar (lambda (candidate)
                                      (if (consp candidate)
                                          (car candidate) candidate))
                                    skk-henkan-list)
                          nil)))))

(provide 'skk-ime-session)

;;; skk-ime-session.el ends here
