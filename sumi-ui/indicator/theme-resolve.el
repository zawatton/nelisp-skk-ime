;; theme-resolve.el --- current theme/appearance/override resolution (NeLisp AOT).
;;
;; Glue between the pure theme logic (theme-logic.el) and the storage backend
;; (theme-store.el).  Everything here goes through the themestore_* functions;
;; there is no registry or Windows type in this file.  Used by the Sumi mode
;; pill (`skkui_theme_color_for') and by the settings UI (theme-window.el).
;;
;; Scratch cells are `data' blobs because object-mode defuns have no stack
;; aggregates; callers are on the single GTK main thread (see theme-store.el).
(seq
 (data-blob tr_k_theme "\x4d\x00\x6f\x00\x64\x00\x65\x00\x54\x00\x68\x00\x65\x00\x6d\x00\x65\x00\x00\x00\x00\x00\x00\x00" rodata) ; UTF-16
 (data-blob tr_k_appearance "\x4d\x00\x6f\x00\x64\x00\x65\x00\x41\x00\x70\x00\x70\x00\x65\x00\x61\x00\x72\x00\x61\x00\x6e\x00\x63\x00\x65\x00\x00\x00\x00\x00" rodata) ; UTF-16
 (data-blob tr_text "\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0" data) ; 136 bytes: 8-byte multiple keeps UTF-16 aligned
 (data-blob tr_name "\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0" data) ; 136 bytes: 8-byte multiple keeps UTF-16 aligned
 (data-blob tr_sel "\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0" data)
 (data-blob tr_value "\0\0\0\0\0\0\0\0" data)

 ;; void theme_load_selection(uint32_t out[3])
 ;; out[0] theme, out[1] appearance (0 auto, 1 light, 2 dark), out[2] 1 when a
 ;; stored selector was invalid or unreadable (the defaults ddskk/auto are
 ;; used for that selector).
 (defun theme_load_selection (out)
   (let ((st 0) (parsed 0) (text (data-addr tr_text)))
     (progn
       (ptr-write-u32 out 0 0)
       (ptr-write-u32 out 4 0)
       (ptr-write-u32 out 8 0)
       (setq st (extern-call themestore_read_sz (data-addr tr_k_theme) text 64))
       (if (= st 0)
           (progn
             (setq parsed (extern-call th_parse_theme text))
             (if (>= parsed 0) (ptr-write-u32 out 0 parsed) (ptr-write-u32 out 8 1)))
         (if (= st 2) (ptr-write-u32 out 8 1) 0))
       (setq st (extern-call themestore_read_sz (data-addr tr_k_appearance) text 64))
       (if (= st 0)
           (progn
             (setq parsed (extern-call th_parse_appearance text))
             (if (>= parsed 0) (ptr-write-u32 out 4 parsed) (ptr-write-u32 out 8 1)))
         (if (= st 2) (ptr-write-u32 out 8 1) 0))
       0)))

 ;; int64_t theme_current_dark(void): 1 when the selected appearance (or, for
 ;; "auto", the system preference) means the dark variant.
 (defun theme_current_dark ()
   (let ((sel (data-addr tr_sel)))
     (progn
       (theme_load_selection sel)
       (extern-call th_effective_dark (ptr-read-u32 sel 4)
                          (extern-call themestore_system_prefers_dark)))))

 ;; Color of one slot (theme-logic mode/component indices) under the current
 ;; selection: the stored override when valid, else the preset.  0x00BBGGRR.
 (defun theme_resolve_current (mode comp)
   (let ((sel (data-addr tr_sel)) (dark 0) (status 0) (preset 0) (value 0))
     (progn
       (theme_load_selection sel)
       (setq dark (extern-call th_effective_dark (ptr-read-u32 sel 4)
                                     (extern-call themestore_system_prefers_dark)))
       (extern-call th_value_name (data-addr tr_name) (ptr-read-u32 sel 0) dark (+ (* mode 3) comp))
       (setq status (extern-call themestore_read_dword (data-addr tr_name) (data-addr tr_value)))
       (progn
         (setq preset (extern-call th_default_color (ptr-read-u32 sel 0) dark mode comp))
         (setq value (ptr-read-u32 (data-addr tr_value) 0))
         (extern-call th_resolve_color preset status value)))))

 ;; Sumi mode pill color: MODE/PREVIOUS_BASE use mode-logic.el's encoding and
 ;; COMP is the theme component (0 text, 1 background, 2 border).  Replaces
 ;; the five legacy ModeColor* slots, which stay stored but are not consulted.
 (defun skkui_theme_color_for (mode previous_base comp)
   (theme_resolve_current (extern-call skkui_theme_mode_index mode previous_base) comp)))
