;;; host-policy-native-build.el --- Checked canonical policy extraction -*- lexical-binding: t; -*-
(require 'cl-lib)
(require 'json)

(defun host-policy-native--boolean (form)
  "Reject GNU truthiness that cannot be represented by raw AOT booleans."
  (cond
   ((eq form t) t)
   ((not (consp form)) (error "Unsupported policy truthiness: %S" form))
   ((memq (car form) '(= < > <= >=))
    (unless (= (length form) 3) (error "Unsupported comparison arity"))
    (mapc #'host-policy-native--bounds (cdr form)))
   ((memq (car form) '(and or))
    (unless (cdr form) (error "Empty boolean expression"))
    (mapc #'host-policy-native--boolean (cdr form)))
   (t (error "Unsupported boolean policy form: %S" form))))

(defun host-policy-native--bounds (form)
  "Validate the supported pure integer FORM and return its value interval."
  (let ((result
         (cond
          ((integerp form) (cons form form))
          ((memq form '(kind a b c)) (cons 0 262143))
          ((not (consp form)) (error "Unsupported policy atom: %S" form))
          ((memq (car form) '(if cond))
           (let ((branches
                  (if (eq (car form) 'if)
                      (progn
                        (unless (= (length form) 4) (error "Unsupported if"))
                        (host-policy-native--boolean (nth 1 form))
                        (mapcar #'host-policy-native--bounds (nthcdr 2 form)))
                    (unless (and (cdr form) (equal (car (last (cdr form))) '(t -1)))
                      (error "Policy cond requires the canonical invalid-kind fallback"))
                    (mapcar
                     (lambda (clause)
                       (unless (= (length clause) 2) (error "Unsupported cond clause"))
                       (host-policy-native--boolean (car clause))
                       (host-policy-native--bounds (cadr clause))) (cdr form)))))
             (unless branches (error "Empty policy branch"))
             (cons (apply #'min (mapcar #'car branches))
                   (apply #'max (mapcar #'cdr branches)))))
          ((memq (car form) '(+ - * min))
           (unless (= (length form) 3) (error "Unsupported operator arity"))
           (let* ((left (host-policy-native--bounds (nth 1 form)))
                  (right (host-policy-native--bounds (nth 2 form)))
                  (values (cl-loop for x in (list (car left) (cdr left)) append
                                   (cl-loop for y in (list (car right) (cdr right))
                                            collect (funcall (car form) x y)))))
             (cons (apply #'min values) (apply #'max values))))
          (t (error "Unsupported policy form: %S" (car form))))))
    (unless (and (>= (car result) (- (expt 2 63))) (< (cdr result) (expt 2 63)))
      (error "Policy arithmetic can overflow signed AOT integers"))
    result))

(defun host-policy-native--definition (path)
  "Read canonical PATH without evaluating its serving code."
  (let (definition)
    (with-temp-buffer
      (insert-file-contents path)
      (goto-char (point-min))
      ;; `forward-comment' distinguishes a clean EOF from a truncated form.
      (emacs-lisp-mode)
      (while (progn (forward-comment (point-max)) (not (eobp)))
        (let ((form (read (current-buffer))))
          (when (and (consp form) (eq (car form) 'defun)
                     (eq (cadr form) 'host-policy-decision))
            (when definition (error "Duplicate canonical policy"))
            (setq definition form)))))
    (unless (and definition (equal (nth 2 definition) '(kind a b c)))
      (error "Missing or changed canonical policy signature"))
    (when (stringp (nth 3 definition))
      (setcdr (nthcdr 2 definition) (nthcdr 4 definition)))
    (unless (= (length definition) 4) (error "Unsupported policy body"))
    (let ((bounds (host-policy-native--bounds (nth 3 definition))))
      (unless (and (>= (car bounds) -1) (<= (cdr bounds) 262143))
        (error "Policy result exceeds HP2 bounds")))
    definition))

(let* ((repository (file-name-directory (directory-file-name
                                        (file-name-directory load-file-name))))
       (nelisp (or (getenv "NELISP_ROOT") (expand-file-name "../nelisp" repository)))
       (output (or (getenv "HOST_POLICY_NATIVE_OUTPUT") (error "Output is required")))
       (source (or (getenv "HOST_POLICY_NATIVE_SOURCE")
                   (expand-file-name "engine/host-policy.el" repository)))
       (definition (host-policy-native--definition source))
       (server (with-temp-buffer
                 (insert-file-contents (expand-file-name "engine/host-policy-native.el" repository))
                 (read (current-buffer))))
       (program `(seq (defun min (a b) (if (< a b) a b)) ,definition
                      (defun policy_native_probe (kind a b c)
                        (host-policy-decision kind a b c)) ,@(cdr server))))
  (add-to-list 'load-path (expand-file-name "lisp" nelisp))
  (add-to-list 'load-path (expand-file-name "src" nelisp))
  (setq load-prefer-newer t)
  (load (expand-file-name "lisp/nelisp-aot-compiler.el" nelisp) nil t t)
  (make-directory output t)
  (with-temp-file (expand-file-name "program.sexp" output) (prin1 program (current-buffer)))
  (nelisp-aot-compile-to-object program (expand-file-name "host-policy-native.o" output) :format 'coff)
  (with-temp-file (expand-file-name "compiler-inputs.json" output)
    (insert (json-encode
             (vconcat (cl-loop for entry in load-history for path = (car entry)
                              when (and (stringp path) (file-exists-p path)
                                        (file-in-directory-p path nelisp)) collect path)))))
  (princ "HOST_POLICY_NATIVE_OBJECT_READY\n"))
