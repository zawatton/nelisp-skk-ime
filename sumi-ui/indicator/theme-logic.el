;; theme-logic.el --- popup color theme palette and resolution (NeLisp AOT).
;;
;; Single source of truth for the Sumi/NativeIME mode-pill color themes.
;; This module is pure logic: no Windows header, no Windows types, no
;; registry, no GTK.  Colors are plain integers in the 0x00BBGGRR layout the
;; stored settings use (the byte order is a storage contract, not a Win32
;; dependency).  Storage is reached only through theme-store.el.
;;
;; Settings contract (selected NativeIME settings key):
;;   ModeTheme       string  "ddskk" (default) | "corvus"
;;   ModeAppearance  string  "auto" (default)  | "light" | "dark"
;;   ModeColor.<ddskk|corvus>.<light|dark>.<hiragana|katakana|jisx0201|latin|
;;              wide-latin|abbrev|closed>.<text|background|border>
;;                   DWORD  0x00BBGGRR override (high byte must be zero)
;;
;; DDSKK values are the exact X11 RGB values of the DDSKK mode-line faces.
;; Corvus LIGHT follows CorvusSKK (white text, black border, saturated
;; backgrounds); the Abbrev background #4169E1 is a documented extension
;; because upstream has no independent Abbrev colour.  Corvus DARK reuses the
;; DDSKK DARK foregrounds with dark mode-specific backgrounds; its Abbrev
;; foreground is the intentional derivation #8FAFFF because royal blue
;; (#4169E1) has too little contrast on the near-black #121A36 background.
;; DDSKK keeps the exact requested #4169E1 on #2F4F4F.
;;
;; Tokens: theme 0 ddskk, 1 corvus; dark 0 light, 1 dark; mode 0 hiragana,
;; 1 katakana, 2 jisx0201, 3 latin, 4 wide-latin, 5 abbrev, 6 closed;
;; component 0 text, 1 background, 2 border; appearance 0 auto, 1 light,
;; 2 dark.  Out-of-range arguments fall back safely: unknown theme -> DDSKK,
;; non-zero dark -> dark, unknown mode -> latin.
;;
;; Exact values are checked by sumi-ui/verify/theme-golden.csv (derived from
;; the former windows/src/mode_theme.h at commit 514abee) through
;; `sumi-skk-ui.exe --theme-dump' in verify-themes.ps1.
;;
;; Object-mode AOT rules apply as in the other modules: strings are explicit
;; data-blob forms padded to 8 bytes; scratch state would live in `data'
;; blobs (none is needed here, every function is pure or writes only to the
;; caller's buffer).
(seq
 (data-blob th_s_modecolor "\x4d\x6f\x64\x65\x43\x6f\x6c\x6f\x72\x2e\x00\x00\x00\x00\x00\x00" rodata)
 (data-blob th_s_dot "\x2e\x00\x00\x00\x00\x00\x00\x00" rodata)
 (data-blob th_t_themes "\x64\x64\x73\x6b\x6b\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x63\x6f\x72\x76\x75\x73\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00" rodata) ; narrow theme tokens, stride 16
 (data-blob th_t_variants "\x6c\x69\x67\x68\x74\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x64\x61\x72\x6b\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00" rodata) ; narrow variant tokens, stride 16
 (data-blob th_t_modes "\x68\x69\x72\x61\x67\x61\x6e\x61\x00\x00\x00\x00\x00\x00\x00\x00\x6b\x61\x74\x61\x6b\x61\x6e\x61\x00\x00\x00\x00\x00\x00\x00\x00\x6a\x69\x73\x78\x30\x32\x30\x31\x00\x00\x00\x00\x00\x00\x00\x00\x6c\x61\x74\x69\x6e\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x77\x69\x64\x65\x2d\x6c\x61\x74\x69\x6e\x00\x00\x00\x00\x00\x00\x61\x62\x62\x72\x65\x76\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x63\x6c\x6f\x73\x65\x64\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00" rodata) ; narrow mode tokens, stride 16
 (data-blob th_t_comps "\x74\x65\x78\x74\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x62\x61\x63\x6b\x67\x72\x6f\x75\x6e\x64\x00\x00\x00\x00\x00\x00\x62\x6f\x72\x64\x65\x72\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00" rodata) ; narrow component tokens, stride 16
 (data-blob th_w_themes "\x64\x00\x64\x00\x73\x00\x6b\x00\x6b\x00\x00\x00\x00\x00\x00\x00\x63\x00\x6f\x00\x72\x00\x76\x00\x75\x00\x73\x00\x00\x00\x00\x00" rodata) ; UTF-16 theme tokens, stride 16
 (data-blob th_w_appearances "\x61\x00\x75\x00\x74\x00\x6f\x00\x00\x00\x00\x00\x00\x00\x00\x00\x6c\x00\x69\x00\x67\x00\x68\x00\x74\x00\x00\x00\x00\x00\x00\x00\x64\x00\x61\x00\x72\x00\x6b\x00\x00\x00\x00\x00\x00\x00\x00\x00" rodata) ; UTF-16 appearance tokens, stride 16

 ;; 0xRRGGBB -> 0x00BBGGRR.
 (defun th_bgr (hex)
   (+ (+ (* (logand hex 255) 65536) (* (logand (/ hex 256) 255) 256))
      (logand (/ hex 65536) 255)))

 (defun th_mode_clamp (mode)
   (if (or (< mode 0) (>= mode 7)) 3 mode))

 ;; Narrow NUL-terminated token pointers (stride 16 tables).
 (defun th_theme_name (theme)
   (+ (data-addr th_t_themes) (* (if (= theme 1) 1 0) 16)))
 (defun th_variant_name (dark)
   (+ (data-addr th_t_variants) (* (if (/= dark 0) 1 0) 16)))
 (defun th_mode_name (mode)
   (+ (data-addr th_t_modes) (* (th_mode_clamp mode) 16)))
 (defun th_component_name (comp)
   (+ (data-addr th_t_comps) (* comp 16)))

 ;; UTF-16 tokens as stored in ModeTheme / ModeAppearance (stride 16).
 (defun th_theme_token_w (theme)
   (+ (data-addr th_w_themes) (* (if (= theme 1) 1 0) 16)))
 (defun th_appearance_token_w (appearance)
   (+ (data-addr th_w_appearances)
      (* (if (or (< appearance 0) (> appearance 2)) 0 appearance) 16)))

 ;; 1 when the NUL-terminated UTF-16 strings A and B are equal.
 (defun th_wstr_eq (a b)
   (let ((i 0) (same 1))
     (progn
       (while (and (= same 1) (< i 64))
         (progn
           (if (= (ptr-read-u16 a (* i 2)) (ptr-read-u16 b (* i 2)))
               (if (= (ptr-read-u16 a (* i 2)) 0) (setq i 64) (setq i (+ i 1)))
             (setq same 0))))
       same)))

 ;; Stored token -> index, or -1 when the text is not a known token.
 (defun th_parse_theme (w)
   (cond
    ((= (th_wstr_eq w (th_theme_token_w 0)) 1) 0)
    ((= (th_wstr_eq w (th_theme_token_w 1)) 1) 1)
    (t -1)))
 (defun th_parse_appearance (w)
   (cond
    ((= (th_wstr_eq w (th_appearance_token_w 0)) 1) 0)
    ((= (th_wstr_eq w (th_appearance_token_w 1)) 1) 1)
    ((= (th_wstr_eq w (th_appearance_token_w 2)) 1) 2)
    (t -1)))

 ;; DDSKK mode foregrounds as 0xRRGGBB.
 (defun th_ddskk_text_light (mode)
   (cond
    ((= mode 0) #x8B3E2F) ((= mode 1) #x228B22) ((= mode 2) #x8A2BE2)
    ((= mode 3) #x8B8B83) ((= mode 4) #xFFD700) ((= mode 5) #x4169E1)
    (t #x8B8B83)))
 (defun th_ddskk_text_dark (mode)
   (cond
    ((= mode 0) #xFFC0CB) ((= mode 1) #x00FF00) ((= mode 2) #xD8BFD8)
    ((= mode 3) #xBEBEBE) ((= mode 4) #xFFD700) ((= mode 5) #x4169E1)
    (t #xBEBEBE)))
 (defun th_corvus_light_bg (mode)
   (cond
    ((= mode 0) #xC00000) ((= mode 1) #x00C000) ((= mode 2) #x8000C0)
    ((= mode 3) #x0080C0) ((= mode 4) #x0000C0) ((= mode 5) #x4169E1)
    (t #x808080)))
 (defun th_corvus_dark_bg (mode)
   (cond
    ((= mode 0) #x4A202A) ((= mode 1) #x103810) ((= mode 2) #x342042)
    ((= mode 3) #x163042) ((= mode 4) #x19284A) ((= mode 5) #x121A36)
    (t #x262626)))

 ;; Preset color of one slot as 0x00BBGGRR.
 (defun th_default_color (theme dark mode comp)
   (let ((m (th_mode_clamp mode)) (d (if (/= dark 0) 1 0)) (hex 0))
     (progn
       (if (= theme 1)
           (if (= d 0)
               (setq hex (cond ((= comp 0) #xFFFFFF)
                               ((= comp 1) (th_corvus_light_bg m))
                               (t #x000000)))
             (setq hex (cond ((= comp 0) (if (= m 5) #x8FAFFF (th_ddskk_text_dark m)))
                             ((= comp 1) (th_corvus_dark_bg m))
                             (t #x606060))))
         (setq hex (cond ((= comp 0) (if (= d 1) (th_ddskk_text_dark m) (th_ddskk_text_light m)))
                         ((= comp 1) (if (= d 1) #x2F4F4F #xBEBEBE))
                         (t (if (= d 1) #xBEBEBE #x808080)))))
       (th_bgr hex))))

 ;; Appends NUL-terminated narrow text SRC to the UTF-16 buffer OUT at wide
 ;; index LEN; returns the new length.
 (defun th_put (out len src)
   (let ((i 0))
     (progn
       (while (/= (ptr-read-u8 src i) 0)
         (progn
           (ptr-write-u16 out (* (+ len i) 2) (ptr-read-u8 src i))
           (setq i (+ i 1))))
       (ptr-write-u16 out (* (+ len i) 2) 0)
       (+ len i))))

 ;; Writes "ModeColor.<theme>.<light|dark>.<mode>.<component>" to the UTF-16
 ;; buffer OUT (capacity >= 64 wide chars; the longest name is 40).  SLOT is
 ;; mode * 3 + component (kept to 4 parameters: NeLisp-to-NeLisp calls with a
 ;; fifth stack argument are not reliable).  Returns 1, or writes "" and
 ;; returns 0 for an out-of-range slot so a caller can never address a
 ;; neighbouring value by accident.
 (defun th_value_name (out theme dark slot)
   (let ((len 0) (mode (/ slot 3)) (comp (mod slot 3)))
     (progn
       (ptr-write-u16 out 0 0)
       (if (or (< slot 0) (>= slot 21))
           0
         (progn
           (setq len (th_put out 0 (data-addr th_s_modecolor)))
           (setq len (th_put out len (th_theme_name theme)))
           (setq len (th_put out len (data-addr th_s_dot)))
           (setq len (th_put out len (th_variant_name dark)))
           (setq len (th_put out len (data-addr th_s_dot)))
           (setq len (th_put out len (th_mode_name mode)))
           (setq len (th_put out len (data-addr th_s_dot)))
           (th_put out len (th_component_name comp))
           1)))))

 ;; A stored override is valid only when it is a 0x00BBGGRR value.
 (defun th_color_valid (value)
   (if (= (logand value #xFF000000) 0) 1 0))

 ;; Appearance token (0 auto, 1 light, 2 dark) plus the system preference ->
 ;; 1 for the dark variant, 0 for light.
 (defun th_effective_dark (appearance system_dark)
   (cond
    ((= appearance 2) 1)
    ((= appearance 1) 0)
    (t (if (/= system_dark 0) 1 0))))

 ;; Override-or-preset (kept at 3 parameters: only 4 GP argument registers are
 ;; known-good across modules): PRESET is the preset color, STATUS is the backend read status (0 = a DWORD was
 ;; read into VALUE); a missing, wrong-typed or out-of-range value falls back
 ;; to the preset.
 (defun th_resolve_color (preset status value)
   (if (and (= status 0) (= (th_color_valid value) 1))
       value
     preset)))
