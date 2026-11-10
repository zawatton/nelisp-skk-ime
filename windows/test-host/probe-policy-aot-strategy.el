;;; probe-policy-aot-strategy.el --- Compile the existing numeric policy -*- lexical-binding: t; -*-

;; This probe emits only a private object and GNU oracle output. It does not
;; implement HP2, supervise processes, or change the production policy runner.
(require 'json)
(let* ((repository (file-name-directory
                    (directory-file-name (file-name-directory
                                           (directory-file-name
                                            (file-name-directory load-file-name))))))
       (nelisp (expand-file-name "../nelisp" repository))
       (output (or (getenv "POLICY_AOT_PROBE_DIR")
                   (error "POLICY_AOT_PROBE_DIR is required")))
       (policy (expand-file-name "engine/host-policy.el" repository))
       definition)
  (add-to-list 'load-path (expand-file-name "lisp" nelisp))
  (add-to-list 'load-path (expand-file-name "src" nelisp))
  (setq load-prefer-newer t)
  (load (expand-file-name "lisp/nelisp-aot-compiler.el" nelisp) nil t t)
  (with-temp-buffer
    (insert-file-contents policy)
    (goto-char (point-min))
    (setq definition (read (current-buffer))))
  (unless (and (eq (car definition) 'defun)
               (eq (cadr definition) 'host-policy-decision))
    (error "Unexpected policy definition"))
  (make-directory output t)
  (let* ((raw-definition (copy-tree definition))
         ;; The low-level source grammar has no docstring expression.
         (_ (when (stringp (nth 3 raw-definition))
              (setcdr (nthcdr 2 raw-definition) (nthcdr 4 raw-definition))))
         (program `(seq
                    (defun min (a b) (if (< a b) a b))
                    ,raw-definition
                    (defun policy_probe (kind a b c)
                      (host-policy-decision kind a b c)))))
    (with-temp-file (expand-file-name "program.sexp" output)
      (prin1 program (current-buffer)))
    (nelisp-aot-compile-to-object
     program (expand-file-name "policy-probe.o" output) :format 'coff))
  (eval definition t)
  (let ((cases (json-read-file (expand-file-name "cases.json" output))))
    (with-temp-file (expand-file-name "gnu-expected.txt" output)
      (dolist (case (append cases nil))
        (insert (number-to-string
                 (apply #'host-policy-decision (append case nil))) "\n"))))
  (princ "POLICY_AOT_OBJECT_AND_GNU_ORACLE_READY\n"))
