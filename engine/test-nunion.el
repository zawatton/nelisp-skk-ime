;;; test-nunion.el --- Candidate union parity and speed -*- lexical-binding: t; -*-
;; Run in a disposable process with a private user dictionary.
(load "engine/ddskk-engine.el" nil t)
;; DDSKK's original definition, kept as the oracle.
(defun nunion-reference (x y)
  "X と Y の和集合を作る。
等しいかどうかの比較は、`equal' で行われる。X に Y を破壊的に連接する。"
  (cond
   ((null x)
    y)
   ((null y)
    x)
   (t
    (save-match-data
      (let ((list2 y) list1 origlist1 e1 e2)
        (while list2
          (setq list1 (cons nil x)
                e2 (car list2)
                origlist1 list1)
          (catch 'found
            (while (setq e1 (cadr list1))
              (cond
               ((equal e1 e2)
                (throw 'found nil))
               ((and (stringp e1)
                     (stringp e2)
                     (string-match ";" e1))
                (setq e1 (substring e1 0 (match-beginning 0)))
                (when (or (equal e1 e2)
                          (and
                           (string-match ";" e2)
                           (equal (substring e2 0 (match-beginning 0))
                                  e1)))
                  (throw 'found nil))))
              (setq list1 (cdr list1)))
            (setcdr list1 (list e2))
            (setq x (cdr origlist1)))
          (setq list2 (cdr list2)))
        x)))))

(defvar nunion-seed 20261220)
(defun nunion-random (n)
  (setq nunion-seed (% (+ (* nunion-seed 1103515245) 12345) 2147483648))
  (% (/ nunion-seed 65536) n))
(defun nunion-element ()
  (let ((word (nth (nunion-random 5) '("あ" "亜" "b" "" "漢字")))
        (kind (nunion-random 8)))
    (cond ((= kind 0) (cons word "c"))
          ((< kind 4) (concat word ";" (nth (nunion-random 3) '("x" "y;z" ""))))
          (t (copy-sequence word)))))
(defun nunion-list ()
  (let (result)
    (dotimes (_ (nunion-random 7)) (push (nunion-element) result))
    result))
(dotimes (_ 2000)
  (let* ((a (nunion-list)) (b (nunion-list))
         (expected (nunion-reference (copy-sequence a) (copy-sequence b)))
         (actual (skk-nunion (copy-sequence a) (copy-sequence b))))
    (unless (equal actual expected)
      (error "Union parity: %S %S -> %S, expected %S" a b actual expected))))
;; The original needs over five seconds here; the host gives up after ten.
(let* ((large (mapcar (lambda (n) (format "候補%03d;注釈%d" n n)) (number-sequence 0 239)))
       (started (float-time))
       (merged (skk-nunion (list "候補000" "個人") large))
       (elapsed (- (float-time) started)))
  ;; An unannotated known word does not shadow an annotated one.
  (unless (= (length merged) 242) (error "Large union length: %d" (length merged)))
  (unless (< elapsed 2.0) (error "Large union took %.1f s" elapsed)))
(nelisp--write-stdout-bytes "Candidate union: 2000 parity cases and large merge PASS\n")
