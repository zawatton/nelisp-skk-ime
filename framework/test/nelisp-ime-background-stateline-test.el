;;; nelisp-ime-background-stateline-test.el --- POLL/PUBLISH/DISCARD state line tests -*- lexical-binding: t; -*-

;; Copyright (C) 2026
;; SPDX-License-Identifier: GPL-3.0-or-later

;;; Commentary:

;; Run on the pinned NeLisp runtime (not Emacs):
;;
;;   NELISP_IME_SOURCE_ROOT=<nelisp-ime checkout> nelisp.exe --load THIS-FILE
;;
;; The OWNER core (packages/nelisp-ime and the lattice package under
;; NELISP_IME_SOURCE_ROOT) is the ABI under test; this sibling's own copy of
;; the core is never loaded.  The state line is this repository's
;; framework/src/nelisp-ime-stateline.el.
;;
;; MODEL-FREE: the three `nelisp-ime-meltype-zenz-async-{propose,publish,
;; discard}' controllers and `-status' are replaced by a deterministic fake
;; that mimics only the documented identity rules (one proposal, token must
;; match, base state must be unchanged).  The fake is NOT proof of any
;; full-dictionary or neural behavior; it proves the wire, scoping, read-only
;; STATUS and acknowledgement ordering of the state line against a REAL core
;; session.
;;
;; BINPUT_MUTANT=publish-unchecked|poll-mutates must make the run FAIL
;; (negative controls).  Exactly one line `BINPUT_RESULT stateline pass=N
;; fail=N' is printed; the exit status is 0 only when nothing failed and at
;; least one case ran.  Non-ASCII text is written as code points.

;;; Code:

(setq backtrace-on-error-noninteractive nil)

(defvar bs--dir (file-name-directory load-file-name))
(defvar bs--root (let ((v (getenv "NELISP_IME_SOURCE_ROOT")))
                   (and v (> (length v) 0) v)))
(unless bs--root
  (princ "BINPUT_RESULT stateline pass=0 fail=1\n")
  (princ "NELISP_IME_SOURCE_ROOT is required (owner IME core)\n")
  (kill-emacs 1))
(dolist (relative '("packages/nelisp-ime/src" "packages/nelisp-ime-lattice/src"
                    "packages/nelisp-json/src"))
  (let ((dir (expand-file-name relative bs--root)))
    (unless (member dir load-path) (setq load-path (cons dir load-path)))))

(load (expand-file-name "packages/nelisp-ime/src/nelisp-ime-input.el" bs--root))
(load (expand-file-name "packages/nelisp-ime/src/nelisp-ime.el" bs--root))
(load (expand-file-name "packages/nelisp-ime-lattice/src/nelisp-ime-lattice.el" bs--root))
(load (expand-file-name "../src/nelisp-ime-stateline.el" bs--dir))

(defvar bs--mutant (let ((m (getenv "BINPUT_MUTANT"))) (and m (> (length m) 0) m)))
(defvar bs--pass 0)
(defvar bs--fail 0)
(defvar bs--calls 0 "Number of fake propose calls.")
(defvar bs--seq 0)
(defvar bs--prop nil "The one retained fake proposal: (token sid base-snapshot text).")
(defvar bs--pending nil)
(defvar bs--background t)

(defun bs--assert (ok format-string &rest args)
  (unless ok (error "%s" (apply #'format format-string args))))

(defun bs--is (line prefix)
  (and (>= (length line) (length prefix))
       (equal (substring line 0 (length prefix)) prefix)))

(defun bs--d (line) (nelisp-ime-stateline-dispatch line))
(defun bs--s (id request) (bs--d (concat "SESSION " id " " request)))

(defun bs--fields (line) (split-string line " "))
(defun bs--text (line) (nth 4 (bs--fields line)))
(defun bs--kv (line key)
  (let ((hit nil))
    (dolist (field (bs--fields line))
      (when (bs--is field (concat key "=")) (setq hit (substring field (1+ (length key))))))
    hit))

(defun bs--hex (&rest codes) (nelisp-ime-stateline--hex (apply #'string codes)))

;; ---- model-free fake controllers ---------------------------------------
(defun bs--fake-status ()
  (list :enabled t :background bs--background))

(defun bs--fake-propose (sid)
  (setq bs--calls (1+ bs--calls))
  (let ((session (gethash sid nelisp-ime-sessions)))
    (when (equal bs--mutant "poll-mutates")
      (puthash sid (plist-put (copy-sequence session) :preedit (string #x6F22 #x5B57))
               nelisp-ime-sessions))
    (setq bs--seq (1+ bs--seq))
    (setq bs--prop (list bs--seq sid (nelisp-ime--snapshot session) (string #x6F22 #x5B57)))
    (list :token bs--seq
          :state (plist-put (nelisp-ime--snapshot session) :preedit (string #x6F22 #x5B57))
          :pending bs--pending)))

(defun bs--fake-publish (sid token)
  (let ((p bs--prop))
    (unless (and p (eql token (nth 0 p)) (equal sid (nth 1 p)))
      (error "unknown or stale proposal token %S" token))
    (let ((session (gethash sid nelisp-ime-sessions)))
      (unless (or (equal bs--mutant "publish-unchecked")
                  (and session (equal (nth 2 p) (nelisp-ime--snapshot session))))
        (setq bs--prop nil)
        (error "the proposal is no longer current"))
      (setq bs--prop nil)
      (puthash sid (plist-put (copy-sequence session) :preedit (nth 3 p)) nelisp-ime-sessions)
      (nelisp-ime--snapshot (gethash sid nelisp-ime-sessions)))))

(defun bs--fake-discard (sid token)
  (when (and bs--prop (eql token (nth 0 bs--prop)) (equal sid (nth 1 bs--prop)))
    (setq bs--prop nil)
    t))

(defun bs--install-fakes ()
  (fset 'nelisp-ime-meltype-zenz-async-status #'bs--fake-status)
  (fset 'nelisp-ime-meltype-zenz-async-propose #'bs--fake-propose)
  (fset 'nelisp-ime-meltype-zenz-async-publish #'bs--fake-publish)
  (fset 'nelisp-ime-meltype-zenz-async-discard #'bs--fake-discard))

(defun bs--reset-world ()
  (setq nelisp-ime-sessions (make-hash-table :test 'equal))
  (setq nelisp-ime-default-engine 'lattice)
  (setq bs--prop nil bs--pending nil bs--background t))

(defun bs--type (id text)
  (let ((last nil))
    (mapc (lambda (c) (setq last (bs--s id (concat "KEY " (number-to-string c))))) text)
    last))

;; ---- cases -------------------------------------------------------------
(defun bs-case-gate-off ()
  (bs--reset-world)
  (setenv "NELISP_IME_BACKGROUND_POLL" nil)
  (bs--assert (equal (bs--s "a" "POLL") "ERR REQUEST") "gate off POLL: %S" (bs--s "a" "POLL"))
  (bs--assert (equal (bs--s "a" "PUBLISH 1") "ERR REQUEST") "gate off PUBLISH")
  (bs--assert (equal (bs--s "a" "DISCARD 1") "ERR REQUEST") "gate off DISCARD")
  (setenv "NELISP_IME_BACKGROUND_POLL" "0")
  (bs--assert (equal (bs--s "a" "POLL") "ERR REQUEST") "gate 0 POLL")
  (setenv "NELISP_IME_BACKGROUND_POLL" "1"))

(defun bs-case-unscoped-and-unsupported ()
  (bs--reset-world)
  (setenv "NELISP_IME_BACKGROUND_POLL" "1")
  (bs--assert (equal (bs--d "POLL") "ERR SCOPE") "unscoped POLL: %S" (bs--d "POLL"))
  (bs--assert (equal (bs--d "PUBLISH 1") "ERR SCOPE") "unscoped PUBLISH")
  (bs--assert (equal (bs--d "DISCARD 1") "ERR SCOPE") "unscoped DISCARD")
  ;; No async adapter at all.
  (dolist (f '(nelisp-ime-meltype-zenz-async-status nelisp-ime-meltype-zenz-async-propose
               nelisp-ime-meltype-zenz-async-publish nelisp-ime-meltype-zenz-async-discard))
    (fmakunbound f))
  (bs--assert (equal (bs--s "a" "POLL") "ERR UNSUPPORTED") "no adapter POLL: %S" (bs--s "a" "POLL"))
  (bs--assert (equal (bs--s "a" "PUBLISH 1") "ERR UNSUPPORTED") "no adapter PUBLISH")
  (bs--install-fakes)
  (setq bs--background nil)
  (bs--assert (equal (bs--s "a" "POLL") "ERR UNSUPPORTED") "neural-only adapter POLL")
  (setq bs--background t))

(defun bs-case-wire-and-readonly ()
  (bs--reset-world)
  (let* ((before (bs--type "w" "ka"))
         (status1 (bs--s "w" "STATUS"))
         (calls bs--calls))
    (setq bs--pending t)
    (bs--assert (equal status1 before) "STATUS differs from last KEY state")
    (bs--assert (= bs--calls calls) "STATUS called propose")
    (let ((poll (bs--s "w" "POLL")))
      (bs--assert (bs--is poll "STATE ") "POLL not STATE: %S" poll)
      (bs--assert (= (length (bs--fields poll)) (+ 2 (length (bs--fields before)))) "POLL fields %d: %S" (length (bs--fields poll)) poll)
      (bs--assert (equal (bs--kv poll "proposal") "1") "proposal=%S" (bs--kv poll "proposal"))
      (bs--assert (equal (bs--kv poll "pending") "1") "pending=%S" (bs--kv poll "pending"))
      (bs--assert (equal (bs--text poll) (bs--hex #x6F22 #x5B57)) "proposal text %S" (bs--text poll))
      ;; The proposal is NOT displayed: visible state is unchanged.
      (bs--assert (equal (bs--s "w" "STATUS") status1) "POLL changed the visible session"))
    (bs--assert (= bs--calls (1+ calls)) "POLL propose count")
    (setq bs--pending nil)
    (let ((poll (bs--s "w" "POLL")))
      (bs--assert (equal (bs--kv poll "pending") "0") "pending=0 expected"))
    (bs--assert (equal (bs--s "w" "STATUS") status1) "second POLL changed the visible session")))

(defun bs-case-publish ()
  (bs--reset-world)
  (bs--type "p" "ka")
  (let* ((poll (bs--s "p" "POLL"))
         (token (bs--kv poll "proposal"))
         (published (bs--s "p" (concat "PUBLISH " token))))
    (bs--assert (bs--is published "STATE ") "PUBLISH reply %S" published)
    (bs--assert (equal (bs--text published) (bs--hex #x6F22 #x5B57)) "published text")
    (bs--assert (null (bs--kv published "proposal")) "PUBLISH carries no poll fields")
    (bs--assert (equal (bs--text (bs--s "p" "STATUS")) (bs--hex #x6F22 #x5B57)) "published not visible")
    (bs--assert (equal (bs--s "p" (concat "PUBLISH " token)) "ERR TOKEN") "double PUBLISH")))

(defun bs-case-discard ()
  (bs--reset-world)
  (let ((typed (bs--type "d" "ka")))
    (let* ((token (bs--kv (bs--s "d" "POLL") "proposal"))
           (reply (bs--s "d" (concat "DISCARD " token))))
      (bs--assert (equal reply typed) "DISCARD reply %S vs %S" reply typed)
      (bs--assert (equal (bs--s "d" "STATUS") typed) "DISCARD changed the session")
      (bs--assert (equal (bs--s "d" (concat "PUBLISH " token)) "ERR TOKEN") "PUBLISH after DISCARD")
      (bs--assert (equal (bs--s "d" (concat "DISCARD " token)) typed) "DISCARD is idempotent"))))

(defun bs-case-invalid-tokens ()
  (bs--reset-world)
  (bs--type "t" "ka")
  (let ((token (bs--kv (bs--s "t" "POLL") "proposal")))
  (dolist (bad '("0" "abc" "-1" "1.5" "1234567890123456789" "00000000000000000000" "1 2" "+1" "0x1"))
    (bs--assert (equal (bs--s "t" (concat "PUBLISH " bad)) "ERR TOKEN") "PUBLISH %S" bad)
    (bs--assert (equal (bs--s "t" (concat "DISCARD " bad)) "ERR TOKEN") "DISCARD %S" bad))
  (bs--assert (equal (bs--s "t" "PUBLISH 99") "ERR TOKEN") "unknown token")
  (bs--assert (equal (bs--s "t" "POLL x") "ERR REQUEST") "POLL with argument")
  (bs--assert (equal (bs--s "t" "PUBLISH") "ERR REQUEST") "PUBLISH without token")
  ;; The retained proposal survived every rejected request.
  (bs--assert (bs--is (bs--s "t" (concat "PUBLISH " token)) "STATE ") "valid proposal was lost")))

(defun bs-case-close-reopen ()
  (bs--reset-world)
  (bs--type "c" "ka")
  (let ((token (bs--kv (bs--s "c" "POLL") "proposal")))
    (bs--assert (equal (bs--s "c" "CLOSE") "OK CLOSED") "CLOSE")
    (let ((reopened (bs--s "c" "STATUS")))
      (bs--assert (equal (bs--text reopened) "-") "reopened session not empty: %S" reopened))
    (bs--assert (equal (bs--s "c" (concat "PUBLISH " token)) "ERR TOKEN") "stale token after reopen")
    (bs--assert (equal (bs--text (bs--s "c" "STATUS")) "-") "stale PUBLISH resurrected text")))

(defun bs-case-scope-isolation ()
  (bs--reset-world)
  (bs--type "one" "ka")
  (bs--type "two" "ki")
  (let ((token (bs--kv (bs--s "one" "POLL") "proposal"))
        (two (bs--s "two" "STATUS")))
    (bs--assert (equal (bs--s "two" (concat "PUBLISH " token)) "ERR TOKEN") "foreign scope PUBLISH")
    (bs--assert (equal (bs--s "two" "STATUS") two) "foreign PUBLISH changed scope two")
    (bs--assert (bs--is (bs--s "one" (concat "PUBLISH " token)) "STATE ") "owner scope PUBLISH")))

(defun bs-case-key-before-ack-commit-visible ()
  (bs--reset-world)
  (let ((typed (bs--type "k" "ka")))
    (let ((token (bs--kv (bs--s "k" "POLL") "proposal")))
      ;; The user commits before the proposal was acknowledged: the commit
      ;; carries the DISPLAYED text, never the unpublished proposal.
      (let ((commit (bs--s "k" "CONTROL COMMIT")))
        (bs--assert (equal (bs--text commit) (nth 4 (bs--fields typed)))
                    "commit adopted an unpublished proposal: %S" commit)
        (bs--assert (not (equal (bs--text commit) (bs--hex #x6F22 #x5B57))) "commit == proposal"))
      (bs--assert (equal (bs--s "k" (concat "PUBLISH " token)) "ERR TOKEN")
                  "late PUBLISH after commit was accepted")
      (bs--assert (equal (bs--text (bs--s "k" "STATUS")) "-") "late PUBLISH resurrected text"))))

(defun bs-case-legacy-wire-unchanged ()
  (bs--reset-world)
  (let ((line (bs--type "l" "ka")))
    (bs--assert (<= 8 (length (bs--fields line)) 9) "KEY STATE fields: %S" line)
    (bs--assert (null (bs--kv line "proposal")) "KEY carries poll fields"))
  (bs--assert (equal (bs--d "HELLO 1") "OK 1") "HELLO")
  (bs--assert (equal (bs--d "FOO") "ERR REQUEST") "unknown request")
  (bs--assert (equal (bs--d "SESSION l") "ERR SESSION") "bad scope")
  (bs--assert (equal (bs--s "l" "CLOSE") "OK CLOSED") "CLOSE")
  (setenv "NELISP_IME_BACKGROUND_POLL" nil)
  (let ((line (bs--type "l2" "ka")))
    (bs--assert (<= 8 (length (bs--fields line)) 9) "gate-off KEY STATE fields")
    (bs--assert (null (bs--kv line "proposal")) "gate-off KEY carries poll fields"))
  (setenv "NELISP_IME_BACKGROUND_POLL" "1"))

;; ---- CONTROL FEED-KEYS --------------------------------------------------
;; A tiny registered :feed engine under test control.  The real stateline
;; dispatcher and the real core session store run unmodified; only the engine
;; behind the session is a stub.  Key "!" commits the buffered text plus "!";
;; any other key extends the buffer as preedit.  Every event is logged.
(defvar bs--fk-buf (make-hash-table :test 'equal))
(defvar bs--fk-log nil "Events seen by the stub, newest first: (SID . EVENT).")

(defun bs--fk-feed (sid _session event)
  (setq bs--fk-log (cons (cons sid event) bs--fk-log))
  (let ((buf (or (gethash sid bs--fk-buf) "")))
    (if (and (eq (plist-get event :op) :key)
             (equal (plist-get event :key) "!"))
        (progn (puthash sid "" bs--fk-buf)
               (list :mode "hiragana" :cursor 0 :commit (concat buf "!")))
      (when (eq (plist-get event :op) :key)
        (setq buf (concat buf (plist-get event :key)))
        (puthash sid buf bs--fk-buf))
      (list :mode "hiragana" :cursor (length buf) :preedit buf))))

(defun bs--fk-reset-hook (sid _session)
  (setq bs--fk-log (cons (cons sid '(:op :reset)) bs--fk-log))
  (puthash sid "" bs--fk-buf))

(defun bs--fk-world ()
  (bs--reset-world)
  (setq bs--fk-buf (make-hash-table :test 'equal) bs--fk-log nil)
  (nelisp-ime-engine-register 'bs-fk :feed #'bs--fk-feed :reset #'bs--fk-reset-hook)
  (setq nelisp-ime-default-engine 'bs-fk))

(defun bs--fk-ops (sid)
  "Return SID's logged operations (key strings for :key), oldest first."
  (let ((out nil))
    (dolist (entry bs--fk-log)
      (when (equal (car entry) sid)
        (setq out (cons (if (eq (plist-get (cdr entry) :op) :key)
                            (plist-get (cdr entry) :key)
                          (plist-get (cdr entry) :op))
                        out))))
    out))

(defun bs-case-feed-keys-parity ()
  (bs--fk-world)
  ;; Non-committing keys: one FEED-KEYS equals the last of the same KEYs.
  (let ((expected (progn (bs--s "kp" "KEY 97") (bs--s "kp" "KEY 98") (bs--s "kp" "KEY 99")))
        (batched (bs--s "q" "CONTROL FEED-KEYS 97,98,99")))
    (bs--assert (bs--is batched "STATE ") "FEED-KEYS reply %S" batched)
    (bs--assert (equal batched expected) "FEED-KEYS %S vs sequential KEY %S" batched expected)
    (bs--assert (equal (bs--fk-ops "q") '("a" "b" "c")) "events %S" (bs--fk-ops "q"))
    (bs--assert (equal (bs--fk-ops "kp") (bs--fk-ops "q")) "event stream differs from KEY")
    ;; Single key, unscoped wrapper and the legacy single implicit session.
    (bs--assert (equal (bs--s "kp" "KEY 100") (bs--s "q" "CONTROL FEED-KEYS 100")) "single key")
    (bs--assert (bs--is (bs--d "CONTROL FEED-KEYS 97,98") "STATE ") "unscoped FEED-KEYS")
    ;; Other CONTROL verbs keep working beside it.
    (bs--assert (bs--is (bs--s "q" "CONTROL COMMIT") "STATE ") "CONTROL COMMIT")
    (bs--assert (equal (bs--s "q" "CONTROL NOPE") "ERR NOPE") "unknown CONTROL")
    (bs--assert (equal (bs--s "q" "CONTROL FEED-KEYSX 97") "ERR FEED-KEYSX 97") "prefix collision")))

(defun bs-case-feed-keys-append-no-reset ()
  (bs--fk-world)
  (let ((first (bs--s "ap" "CONTROL FEED-KEYS 97,98")))
    (bs--assert (equal (bs--text first) (bs--hex ?a ?b)) "first batch text %S" first)
    (let ((second (bs--s "ap" "CONTROL FEED-KEYS 99")))
      (bs--assert (equal (bs--text second) (bs--hex ?a ?b ?c))
                  "second batch did not append: %S" second)
      (bs--assert (equal (nth 1 (bs--fields second)) "hiragana") "mode kept")
      (bs--assert (equal (nth 2 (bs--fields second)) "3") "cursor %S" second))
    (bs--assert (equal (bs--fk-ops "ap") '("a" "b" "c"))
                "FEED-KEYS reset or converted: %S" (bs--fk-ops "ap"))))

(defun bs-case-feed-keys-unicode-scalar ()
  (bs--fk-world)
  (let* ((hira #x3042) (astral #x1F600) (top #x10FFFF)
         (line (bs--s "u" (format "CONTROL FEED-KEYS %d,%d,%d" hira astral top))))
    (bs--assert (equal (bs--text line) (bs--hex hira astral top)) "scalar text %S" line)
    (bs--assert (equal (bs--fk-ops "u") (list (string hira) (string astral) (string top)))
                "scalar events %S" (bs--fk-ops "u"))
    ;; Zero padding is still a scalar; the boundary values 1 and 0xd7ff/0xe000 pass.
    (bs--assert (bs--is (bs--s "u2" "CONTROL FEED-KEYS 0000097,1,55295,57344") "STATE ")
                "boundary scalars rejected")))

(defun bs-case-feed-keys-invalid-no-side-effect ()
  (bs--fk-world)
  (bs--s "n" "CONTROL FEED-KEYS 97,98")
  (let ((before (bs--s "n" "STATUS"))
        (logged (length bs--fk-log))
        (sessions (bs--d "DIAG SESSION-COUNT"))
        (long (let ((s "97") (i 1)) (while (< i 1025) (setq s (concat s ",97") i (1+ i))) s))
        (limit (let ((s "97") (i 1)) (while (< i 1024) (setq s (concat s ",97") i (1+ i))) s)))
    (dolist (bad (list "" "97,98," "97,,98" ",97" "97,abc" "97,-1" "97,+1" "97,1.5" "97, 98"
                       "97,0" "97,0000" "97,1114112" "97,55296" "97,57343" "97,99999999"
                       "98,97,0xff" " 97" "97 " long))
      (bs--assert (equal (bs--s "n" (concat "CONTROL FEED-KEYS " bad)) "ERR FEED-KEYS")
                  "bad batch %S accepted" (if (> (length bad) 40) "<long>" bad))
      (bs--assert (equal (bs--s "n" "STATUS") before) "bad batch %S mutated session" bad))
    (bs--assert (equal (bs--s "n" "CONTROL FEED-KEYS") "ERR FEED-KEYS") "no argument")
    (bs--assert (= (length bs--fk-log) logged) "invalid batch reached the engine")
    ;; A batch that is invalid only in its last item leaves a fresh scope unopened.
    (bs--assert (equal (bs--s "fresh" "CONTROL FEED-KEYS 97,98,xyz") "ERR FEED-KEYS") "malformed last")
    (bs--assert (equal (bs--d "DIAG SESSION-COUNT") sessions) "invalid batch opened a session")
    ;; Exactly the bound is fine.
    (bs--assert (bs--is (bs--s "n" (concat "CONTROL FEED-KEYS " limit)) "STATE ") "1024 rejected")))

(defun bs-case-feed-keys-ordered-commits ()
  (bs--fk-world)
  (let* ((line (bs--s "oc" "CONTROL FEED-KEYS 97,98,33,99,100,33,101"))
         (fields (bs--fields line)))
    ;; Commits "ab!" and "cd!" in order, then the live preedit "e".  The one
    ;; wire text field carries the ordered commits AND the live tail; cursor
    ;; and composition-start are shifted by the 6-char committed prefix.
    (bs--assert (equal (bs--text line)
                       (bs--hex ?a ?b ?! ?c ?d ?! ?e))
                "aggregated commit + live tail %S" line)
    (bs--assert (equal (nth 2 fields) "7") "cursor shifted past prefix %S" line)
    (bs--assert (equal (nth 3 fields) "6") "composition-start at tail %S" line)
    (bs--assert (equal (bs--fk-ops "oc") '("a" "b" "!" "c" "d" "!" "e")) "events")
    ;; The engine's own state is untouched: the next key extends "e" alone.
    (let ((next (bs--s "oc" "CONTROL FEED-KEYS 102")))
      (bs--assert (equal (bs--text next) (bs--hex ?e ?f)) "preedit continuity %S" next))
    ;; A single commit batch and a commit-only tail.
    (bs--assert (equal (bs--text (bs--s "oc" "CONTROL FEED-KEYS 33")) (bs--hex ?e ?f ?!))
                "tail commit")))

;; Segmented candidate tail.  Key "!" commits "!"; "x"/"y" produce a converted
;; two-segment candidate state "ABC" (segments "AB","C", active 1, start 0).
(defun bs--fk-seg-feed (_sid _session event)
  (let ((key (plist-get event :key)))
    (if (equal key "!")
        (list :mode "hiragana" :cursor 0 :commit "!")
      (list :mode "candidate" :cursor 3 :composition-start 0 :preedit "ABC"
            :candidates (vector "C" "D") :candidate-index 0 :active-segment 1
            :segments (vector (list :candidate "AB") (list :candidate "C"))))))

(defun bs-case-feed-keys-live-tail ()
  (bs--fk-world)
  ;; Multiple commit-only events keep their order and close the composition.
  (let ((line (bs--s "lt" "CONTROL FEED-KEYS 33,33")))
    (bs--assert (equal (bs--text line) (bs--hex ?! ?!)) "commit-only text %S" line)
    (bs--assert (equal (nth 2 (bs--fields line)) "0") "commit-only cursor %S" line)
    (bs--assert (equal (nth 3 (bs--fields line)) "-1") "commit-only start %S" line))
  (let ((line (bs--s "lt" "CONTROL FEED-KEYS 97,33,98,33")))
    (bs--assert (equal (bs--text line) (bs--hex ?a ?! ?b ?!)) "ordered commit-only %S" line)
    (bs--assert (equal (nth 3 (bs--fields line)) "-1") "commit-only start kept absent %S" line))
  ;; Segmented candidate tail: geometry shifts by the one-char prefix.
  (nelisp-ime-engine-register 'bs-fk-seg :feed #'bs--fk-seg-feed)
  (setq nelisp-ime-default-engine 'bs-fk-seg)
  (let* ((line (bs--s "seg" "CONTROL FEED-KEYS 33,120"))
         (fields (bs--fields line)))
    (bs--assert (equal (nth 1 fields) "candidate") "mode %S" line)
    (bs--assert (equal (bs--text line) (bs--hex ?! ?A ?B ?C)) "segmented text %S" line)
    (bs--assert (equal (nth 2 fields) "4") "active segment end cursor %S" line)
    (bs--assert (equal (nth 3 fields) "1") "composition-start shifted %S" line)
    (bs--assert (equal (nth 8 fields) "1:2,3:1;1") "shifted segments %S" line)
    ;; Without a preceding commit the same tail is unshifted.
    (let ((plain (bs--fields (bs--s "seg2" "CONTROL FEED-KEYS 120"))))
      (bs--assert (equal (nth 2 plain) "3") "plain cursor %S" plain)
      (bs--assert (equal (nth 3 plain) "0") "plain start %S" plain)
      (bs--assert (equal (nth 8 plain) "0:2,2:1;1") "plain segments %S" plain))))

(defun bs--run (name function)
  (condition-case err
      (progn (funcall function)
             (setq bs--pass (1+ bs--pass))
             (princ (format "ok   %s\n" name)))
    (error (setq bs--fail (1+ bs--fail))
           (princ (format "FAIL %s: %s\n" name (error-message-string err))))))

(nelisp-ime-dictionary-install
 (list (list (string #x304B) (string #x304B) (string #x84CB))))
(setenv "NELISP_IME_BACKGROUND_POLL" "1")

(bs--run "gate-off" #'bs-case-gate-off)
(bs--run "unscoped-and-unsupported" #'bs-case-unscoped-and-unsupported)
(bs--install-fakes)
(bs--run "wire-and-readonly" #'bs-case-wire-and-readonly)
(bs--run "publish" #'bs-case-publish)
(bs--run "discard" #'bs-case-discard)
(bs--run "invalid-tokens" #'bs-case-invalid-tokens)
(bs--run "close-reopen" #'bs-case-close-reopen)
(bs--run "scope-isolation" #'bs-case-scope-isolation)
(bs--run "key-before-ack-commit-visible" #'bs-case-key-before-ack-commit-visible)
(bs--run "legacy-wire-unchanged" #'bs-case-legacy-wire-unchanged)
(bs--run "feed-keys-parity" #'bs-case-feed-keys-parity)
(bs--run "feed-keys-append-no-reset" #'bs-case-feed-keys-append-no-reset)
(bs--run "feed-keys-unicode-scalar" #'bs-case-feed-keys-unicode-scalar)
(bs--run "feed-keys-invalid-no-side-effect" #'bs-case-feed-keys-invalid-no-side-effect)
(bs--run "feed-keys-ordered-commits" #'bs-case-feed-keys-ordered-commits)
(bs--run "feed-keys-live-tail" #'bs-case-feed-keys-live-tail)

(princ (format "BINPUT_RESULT stateline pass=%d fail=%d\n" bs--pass bs--fail))
(kill-emacs (if (and (= bs--fail 0) (> bs--pass 0)) 0 1))
;;; nelisp-ime-background-stateline-test.el ends here
