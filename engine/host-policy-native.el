;;; host-policy-native.el --- Raw AOT HP2 server -*- lexical-binding: t; -*-
;; Read as data, never evaluated by the build host.
(seq
 (data-blob hp_ready "HP2 READY\n" rodata)
 (data-blob hp_frame "                       " data)

 (defun hp_write_all (handle bytes size)
   (let ((offset 0) (count 0) (ok 1))
     (seq
      (while (and (= ok 1) (< offset size))
        (seq
         (setq count (extern-call hp_os_write handle (+ bytes offset) (- size offset)))
         (if (<= count 0) (setq ok 0) (setq offset (+ offset count)))))
      ok)))

 (defun hp_scalar (frame)
   (+ (* (- (ptr-read-u8 frame 19) 32) 4096)
      (* (- (ptr-read-u8 frame 20) 32) 64)
      (- (ptr-read-u8 frame 21) 32)))

 (defun hp_valid (frame)
   (let ((index 4) (valid 1))
     (seq
      (if (and (= (ptr-read-u8 frame 0) 72) (= (ptr-read-u8 frame 1) 80)
               (= (ptr-read-u8 frame 2) 50) (= (ptr-read-u8 frame 3) 81)
               (= (ptr-read-u8 frame 22) 10)
               (<= (ptr-read-u8 frame 4) 47)
               (>= (ptr-read-u8 frame 15) 33) (<= (ptr-read-u8 frame 15) 44))
          0 (setq valid 0))
      (while (< index 22)
        (seq
         (if (and (>= (ptr-read-u8 frame index) 32)
                  (<= (ptr-read-u8 frame index) 95))
             0 (setq valid 0))
         (setq index (+ index 1))))
      (setq index 16)
      (while (< index 19)
        (seq
         (if (> (ptr-read-u8 frame index) 34) (setq valid 0) 0)
         (setq index (+ index 1))))
      valid)))

 (defun hp_reply (frame)
   (let ((kind (- (ptr-read-u8 frame 15) 32))
         (a (- (ptr-read-u8 frame 16) 32))
         (b (- (ptr-read-u8 frame 17) 32))
         (c (- (ptr-read-u8 frame 18) 32)) (decision 0))
     (seq
      (if (or (= kind 3) (= kind 8)) (setq a (hp_scalar frame)) 0)
      (if (= kind 4) (setq b (hp_scalar frame)) 0)
      (setq decision (host-policy-decision kind a b c))
      (if (or (< decision 0) (> decision 262143)) 0
        (seq
         (ptr-write-u8 frame 3 82)
         (ptr-write-u8 frame 15 (+ 32 (/ decision 4096)))
         (ptr-write-u8 frame 16 (+ 32 (- (/ decision 64) (* (/ decision 4096) 64))))
         (ptr-write-u8 frame 17 (+ 32 (- decision (* (/ decision 64) 64))))
         (ptr-write-u8 frame 18 10)
         1)))))

 (defun policy_native_main ()
   (let ((input (extern-call GetStdHandle -10))
         (output (extern-call GetStdHandle -11))
         (frame (data-addr hp_frame)) (used 0) (count 0) (running 1) (status 0))
     (seq
      (if (= (hp_write_all output (data-addr hp_ready) 10) 0)
          (seq (setq status 4) (setq running 0)) 0)
      (while (= running 1)
        (seq
         (setq count (extern-call hp_os_read input (+ frame used) (- 23 used)))
         (if (< count 0) (seq (setq status 4) (setq running 0))
           (if (= count 0)
               (seq (if (> used 0) (setq status 2) 0) (setq running 0))
             (seq
              (setq used (+ used count))
              (if (= used 23)
                  (if (= (hp_valid frame) 0)
                      (seq (setq status 3) (setq running 0))
                    (if (= (hp_reply frame) 0)
                        (seq (setq status 3) (setq running 0))
                      (if (= (hp_write_all output frame 19) 0)
                          (seq (setq status 4) (setq running 0))
                        (setq used 0)))) 0))))))
      status))))
