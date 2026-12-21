;; theme-store.el --- Windows registry backend for the color theme (NeLisp AOT).
;;
;; BACKEND BOUNDARY.  The theme code (theme-logic.el, theme-resolve.el,
;; theme-window.el and the pill in main.c) reads and writes theme settings
;; only through the six functions below, addressed by value NAME inside the
;; currently selected settings key:
;;
;;   themestore_read_dword (name, out*)         -> 0 read, 1 absent, 2 error
;;   themestore_read_sz (name, out, cap_wchars) -> 0 read, 1 absent, 2 error
;;   themestore_write_dword (name, value)       -> 1 ok, 0 failed
;;   themestore_write_sz (name, text)           -> 1 ok, 0 failed
;;   themestore_delete (name)                   -> 1 ok or already absent, 0 failed
;;   themestore_system_prefers_dark ()          -> 1 when the OS prefers dark apps
;;
;; Names and string values are NUL-terminated UTF-16 pointers; a DWORD is a
;; plain 32-bit integer.  "Absent" means the value (or its key) does not exist;
;; "error" means it exists with the wrong type or could not be read.  This is
;; the ONLY theme module that may touch the Windows registry (HKCU, the key
;; chosen by settings_registry_path in settings.c, so NATIVEIME_REGISTRY_KEY
;; keeps confining tests).  Another OS can provide the same six functions
;; (for example over a settings file and the desktop's dark-mode setting)
;; without changing any other theme module.
;;
;; Scratch cells replace C stack locals (object-mode defuns have no stack
;; aggregates), so the functions are non-reentrant; sumi-ui is single
;; threaded (GTK main thread only), as in registry.el.
;;
;; Win32 constants: HKEY_CURRENT_USER #x80000001, RRF_RT_REG_SZ #x02,
;; RRF_RT_REG_DWORD #x10, REG_SZ 1, REG_DWORD 4, ERROR_FILE_NOT_FOUND 2,
;; ERROR_PATH_NOT_FOUND 3.
(seq
 (data-blob ts_personalize "\x53\x00\x6f\x00\x66\x00\x74\x00\x77\x00\x61\x00\x72\x00\x65\x00\x5c\x00\x4d\x00\x69\x00\x63\x00\x72\x00\x6f\x00\x73\x00\x6f\x00\x66\x00\x74\x00\x5c\x00\x57\x00\x69\x00\x6e\x00\x64\x00\x6f\x00\x77\x00\x73\x00\x5c\x00\x43\x00\x75\x00\x72\x00\x72\x00\x65\x00\x6e\x00\x74\x00\x56\x00\x65\x00\x72\x00\x73\x00\x69\x00\x6f\x00\x6e\x00\x5c\x00\x54\x00\x68\x00\x65\x00\x6d\x00\x65\x00\x73\x00\x5c\x00\x50\x00\x65\x00\x72\x00\x73\x00\x6f\x00\x6e\x00\x61\x00\x6c\x00\x69\x00\x7a\x00\x65\x00\x00\x00\x00\x00\x00\x00\x00\x00" rodata) ; UTF-16
 (data-blob ts_light_value "\x41\x00\x70\x00\x70\x00\x73\x00\x55\x00\x73\x00\x65\x00\x4c\x00\x69\x00\x67\x00\x68\x00\x74\x00\x54\x00\x68\x00\x65\x00\x6d\x00\x65\x00\x00\x00\x00\x00\x00\x00" rodata) ; UTF-16
 (data-blob ts_dword "\0\0\0\0\0\0\0\0" data)
 (data-blob ts_size "\0\0\0\0\0\0\0\0" data)
 ;; Selected settings key as UTF-16, 512 wide chars.
 (data-blob ts_key "\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0" data)

 ;; Resolves the selected key into the scratch buffer.  Returns its address.
 (defun ts_key_path ()
   (progn
     (extern-call settings_registry_path (data-addr ts_key) 512)
     (data-addr ts_key)))

 ;; Maps a Win32 status to the backend status: 0 ok, 1 absent, 2 error.
 (defun ts_status (status)
   (cond ((= status 0) 0)
         ((= status 2) 1)
         ((= status 3) 1)
         (t 2)))

 (defun themestore_read_dword (name out)
   (let ((status 0) (key (ts_key_path)))
     (progn
       (ptr-write-u32 (data-addr ts_size) 0 4)
       (setq status (extern-call RegGetValueW #x80000001 key name #x10 0
                                 (data-addr ts_dword) (data-addr ts_size)))
       (if (= status 0)
           (ptr-write-u32 out 0 (ptr-read-u32 (data-addr ts_dword) 0))
         0)
       (ts_status status))))

 (defun themestore_read_sz (name out cap)
   (let ((status 0) (key (ts_key_path)))
     (progn
       (ptr-write-u16 out 0 0)
       (ptr-write-u32 (data-addr ts_size) 0 (* cap 2))
       (setq status (extern-call RegGetValueW #x80000001 key name #x02 0
                                 out (data-addr ts_size)))
       (if (= status 0) 0 (ptr-write-u16 out 0 0))
       (ts_status status))))

 (defun themestore_write_dword (name value)
   (let ((key (ts_key_path)))
     (ptr-write-u32 (data-addr ts_dword) 0 value)
     (if (= (extern-call RegSetKeyValueW #x80000001 key name 4
                         (data-addr ts_dword) 4)
            0)
         1
       0)))

 (defun themestore_write_sz (name text)
   (let ((key (ts_key_path)) (bytes (* (+ (extern-call lstrlenW text) 1) 2)))
     (if (= (extern-call RegSetKeyValueW #x80000001 key name 1 text bytes) 0)
         1
       0)))

 ;; Deletes exactly one value; a missing value counts as success.
 (defun themestore_delete (name)
   (let ((key (ts_key_path)))
     (if (= (ts_status (extern-call RegDeleteKeyValueW #x80000001 key name)) 2) 0 1)))

 ;; Read-only: the Windows app light/dark preference, used only for the
 ;; "auto" appearance.  Never changes OS preferences.
 (defun themestore_system_prefers_dark ()
   (progn
     (ptr-write-u32 (data-addr ts_size) 0 4)
     (if (= (extern-call RegGetValueW #x80000001 (data-addr ts_personalize)
                         (data-addr ts_light_value) #x10 0
                         (data-addr ts_dword) (data-addr ts_size))
            0)
         (if (= (ptr-read-u32 (data-addr ts_dword) 0) 0) 1 0)
       0))))
