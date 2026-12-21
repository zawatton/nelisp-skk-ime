;; theme-window.el --- popup color theme section of the Display tab (NeLisp AOT).
;;
;; GTK4 port of the former theme-settings.c.  All product logic lives here;
;; palette and key names come from theme-logic.el and every read/write goes
;; through theme-store.el's backend functions (no registry access in this
;; file).  The public C ABI is unchanged:
;;   theme_settings_build (window, grid, row) -> next free row
;;   theme_settings_adopt_legacy (window, widget) -> 1 / 0
;;   theme_settings_apply (window) -> 1 / 0
;; plus `theme_settings_ui' (window) -> state pointer, used only by the
;; test-only C self tests (theme-selftest.c mirrors the layout below and
;; theme-abi.inc checks it).
;;
;; Working model: every (theme, light/dark, mode, component) slot keeps its
;; own color plus flags.  Editing a control sets the override flag; resetting
;; the edited variant clears it.  Switching preset or variant only changes
;; which slots the controls display, so unsaved edits are retained.  Apply
;; writes overrides and deletes cleared ones, per value name.  Cancel just
;; destroys the window and never reaches the write paths below.
;;
;; State block (g_malloc0, freed with the window), ThemeUi:
;;     0 built u32      4 refreshing u32   8 theme u32       12 appearance u32
;;    16 load_invalid   20 edit_dark       24 legacy_count   (u32 each)
;;    32 preset_dd  40 appearance_dd  48 variant_dd  56 reset_button  64 status
;;    72 buttons[7][3] u64 (to 240)       240 previews[7] u64 (to 296)
;;   296 cells[7][3] {ui u64, mode u32, comp u32} (16 bytes each, to 632)
;;   632 legacy[8] u64 (to 696)
;;   696 slots[2][2][7][3] {color u32, flags u32, reg_value u32, pad} (16 each)
;;  2040 total.  Slot flags: 1 override set (Apply stores color), 2 a valid
;;  value is stored (reg_value), 4 the stored value is invalid (clean on Apply).
;;
;; Colors cross into GTK as text: "#rrggbb" -> gdk_rgba_parse for setting and
;; gdk_rgba_to_string "rgb(r,g,b)" -> sscanf for reading, so no floating-point
;; arithmetic is needed (the AOT compiler only supports flat f64 binops).
;; Callbacks are handed to GTK through theme_callback_address (theme-native.c),
;; the same technique as skkui_callback_address in main.c.
(seq
 (data-blob tw_k_ui "\x74\x68\x65\x6d\x65\x2d\x75\x69\x00\x00\x00\x00\x00\x00\x00\x00" rodata)
 (data-blob tw_fmt_hex "\x23\x25\x30\x32\x78\x25\x30\x32\x78\x25\x30\x32\x78\x00\x00\x00" rodata)
 (data-blob tw_fmt_rgb "\x72\x67\x62\x28\x25\x64\x2c\x25\x64\x2c\x25\x64\x29\x00\x00\x00" rodata)
 (data-blob tw_fmt_title "\x25\x73\x20\xe3\x81\xae\x25\x73\x00\x00\x00\x00\x00\x00\x00\x00" rodata) ; title: <mode label> の<component title>
 (data-blob tw_font "\x53\x61\x6e\x73\x20\x42\x6f\x6c\x64\x20\x31\x32\x00\x00\x00\x00" rodata)
 (data-blob tw_s_rgba "\x6e\x6f\x74\x69\x66\x79\x3a\x3a\x72\x67\x62\x61\x00\x00\x00\x00" rodata)
 (data-blob tw_s_selected "\x6e\x6f\x74\x69\x66\x79\x3a\x3a\x73\x65\x6c\x65\x63\x74\x65\x64\x00\x00\x00\x00\x00\x00\x00\x00" rodata)
 (data-blob tw_s_clicked "\x63\x6c\x69\x63\x6b\x65\x64\x00" rodata)
 (data-blob tw_k_theme "\x4d\x00\x6f\x00\x64\x00\x65\x00\x54\x00\x68\x00\x65\x00\x6d\x00\x65\x00\x00\x00\x00\x00\x00\x00" rodata) ; UTF-16
 (data-blob tw_k_appearance "\x4d\x00\x6f\x00\x64\x00\x65\x00\x41\x00\x70\x00\x70\x00\x65\x00\x61\x00\x72\x00\x61\x00\x6e\x00\x63\x00\x65\x00\x00\x00\x00\x00" rodata) ; UTF-16
 (data-blob tw_t_modes "\xe3\x81\xb2\xe3\x82\x89\xe3\x81\x8c\xe3\x81\xaa\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\xe3\x82\xab\xe3\x82\xbf\xe3\x82\xab\xe3\x83\x8a\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\xe5\x8d\x8a\xe8\xa7\x92\xe3\x82\xab\xe3\x83\x8a\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\xe8\x8b\xb1\xe6\x95\xb0\xef\xbc\x88\x4c\x61\x74\x69\x6e\xef\xbc\x89\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\xe5\x85\xa8\xe8\xa7\x92\xe8\x8b\xb1\xe6\x95\xb0\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x41\x62\x62\x72\x65\x76\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x49\x4d\x45\x20\xe3\x82\xaa\xe3\x83\x95\xef\xbc\x88\xe9\x96\x89\xef\xbc\x89\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00" rodata) ; mode labels, stride 32
 (data-blob tw_t_glyphs "\xe3\x81\x82\x00\x00\x00\x00\x00\xe3\x82\xa2\x00\x00\x00\x00\x00\xef\xbd\xb1\x00\x00\x00\x00\x00\x41\x00\x00\x00\x00\x00\x00\x00\xef\xbc\xa1\x00\x00\x00\x00\x00\x41\x62\x00\x00\x00\x00\x00\x00\xe2\x80\x95\xe2\x80\x95\x00\x00" rodata) ; mode glyphs, stride 8
 (data-blob tw_t_comps "\xe6\x96\x87\xe5\xad\x97\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\xe8\x83\x8c\xe6\x99\xaf\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\xe6\x9e\xa0\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00" rodata) ; component labels, stride 16
 (data-blob tw_t_titles "\xe6\x96\x87\xe5\xad\x97\xe8\x89\xb2\x00\x00\x00\x00\x00\x00\x00\xe8\x83\x8c\xe6\x99\xaf\xe8\x89\xb2\x00\x00\x00\x00\x00\x00\x00\xe6\x9e\xa0\xe7\xb7\x9a\xe8\x89\xb2\x00\x00\x00\x00\x00\x00\x00" rodata) ; component dialog titles, stride 16
 (data-blob tw_t_presets "\x44\x44\x53\x4b\x4b\xef\xbc\x88\xe6\x97\xa2\xe5\xae\x9a\xef\xbc\x89\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x43\x6f\x72\x76\x75\x73\x53\x4b\x4b\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00" rodata) ; preset labels, stride 32
 (data-blob tw_t_appearances "\xe8\x87\xaa\xe5\x8b\x95\xef\xbc\x88\x57\x69\x6e\x64\x6f\x77\x73\x20\xe3\x81\xae\xe8\xa8\xad\xe5\xae\x9a\xe3\x81\xab\xe5\xbe\x93\xe3\x81\x86\xef\xbc\x89\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\xe3\x83\xa9\xe3\x82\xa4\xe3\x83\x88\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\xe3\x83\x80\xe3\x83\xbc\xe3\x82\xaf\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00" rodata) ; appearance labels, stride 64
 (data-blob tw_t_variants "\xe3\x83\xa9\xe3\x82\xa4\xe3\x83\x88\x00\x00\x00\x00\x00\x00\x00\xe3\x83\x80\xe3\x83\xbc\xe3\x82\xaf\x00\x00\x00\x00\x00\x00\x00" rodata) ; variant labels, stride 16
 (data-blob tw_h_preset "\xe3\x83\x9d\xe3\x83\x83\xe3\x83\x97\xe3\x82\xa2\xe3\x83\x83\xe3\x83\x97\xe9\x85\x8d\xe8\x89\xb2\x00\x00\x00\x00\x00\x00\x00\x00" rodata) ; ポップアップ配色
 (data-blob tw_h_appearance "\xe5\xa4\x96\xe8\xa6\xb3\x00\x00" rodata) ; 外観
 (data-blob tw_h_variant "\xe7\xb7\xa8\xe9\x9b\x86\xe3\x81\x99\xe3\x82\x8b\xe9\x85\x8d\xe8\x89\xb2\x00\x00\x00\x00\x00\x00" rodata) ; 編集する配色
 (data-blob tw_h_mode "\xe3\x83\xa2\xe3\x83\xbc\xe3\x83\x89\x00\x00\x00\x00\x00\x00\x00" rodata) ; モード
 (data-blob tw_h_sample "\xe8\xa6\x8b\xe6\x9c\xac\x00\x00" rodata) ; 見本
 (data-blob tw_h_reset "\xe9\x81\xb8\xe6\x8a\x9e\xe4\xb8\xad\xe3\x81\xae\xe9\x85\x8d\xe8\x89\xb2\xef\xbc\x88\xe3\x83\x97\xe3\x83\xaa\xe3\x82\xbb\xe3\x83\x83\xe3\x83\x88\xe3\x83\xbb\xe3\x83\xa9\xe3\x82\xa4\xe3\x83\x88\x2f\xe3\x83\x80\xe3\x83\xbc\xe3\x82\xaf\xef\xbc\x89\xe3\x82\x92\xe6\x97\xa2\xe5\xae\x9a\xe3\x81\xab\xe6\x88\xbb\xe3\x81\x99\x00" rodata) ; 選択中の配色（プリセット・ライト/ダーク）を既定
 (data-blob tw_h_note "\xe3\x83\x97\xe3\x83\xaa\xe3\x82\xbb\xe3\x83\x83\xe3\x83\x88\xe3\x81\xa8\xe3\x83\xa9\xe3\x82\xa4\xe3\x83\x88\x2f\xe3\x83\x80\xe3\x83\xbc\xe3\x82\xaf\xe3\x81\x94\xe3\x81\xa8\xe3\x81\xab\xe3\x80\x81\xe3\x83\xa2\xe3\x83\xbc\xe3\x83\x89\xe5\x88\xa5\xe3\x81\xae\xe6\x96\x87\xe5\xad\x97\xe3\x83\xbb\xe8\x83\x8c\xe6\x99\xaf\xe3\x83\xbb\xe6\x9e\xa0\xe3\x81\xae\xe8\x89\xb2\xe3\x82\x92\xe5\x80\x8b\xe5\x88\xa5\xe3\x81\xab\xe8\xa8\xad\xe5\xae\x9a\xe3\x81\xa7\xe3\x81\x8d\xe3\x81\xbe\xe3\x81\x99\xe3\x80\x82\x43\x6f\x72\x76\x75\x73\x53\x4b\x4b\x20\xe3\x81\xae\xe3\x83\xa9\xe3\x82\xa4\xe3\x83\x88\xe3\x81\xaf\xe6\x9c\xac\xe5\xae\xb6\xe3\x81\xab\xe5\x90\x88\xe3\x82\x8f\xe3\x81\x9b\xe3\x81\xa6\xe3\x81\x84\xe3\x81\xbe\xe3\x81\x99\xe3\x80\x82\x43\x6f\x72\x76\x75\x73\x53\x4b\x4b\x20\xe3\x81\xae\xe3\x83\x80\xe3\x83\xbc\xe3\x82\xaf\xe3\x81\xaf\x20\x44\x44\x53\x4b\x4b\x20\xe3\x81\xae\xe3\x83\x80\xe3\x83\xbc\xe3\x82\xaf\xe3\x82\x92\xe5\x9f\xba\xe3\x81\xab\xe3\x81\x97\xe3\x81\x9f\xe6\x9c\xac\xe3\x83\x97\xe3\x83\xad\xe3\x82\xb8\xe3\x82\xa7\xe3\x82\xaf\xe3\x83\x88\xe7\x8b\xac\xe8\x87\xaa\xe3\x81\xae\xe9\x85\x8d\xe8\x89\xb2\xe3\x81\xa7\xe3\x80\x81\x43\x6f\x72\x76\x75\x73\x53\x4b\x4b\x20\xe6\x9c\xac\xe5\xae\xb6\xe3\x81\xae\xe6\xa8\x99\xe6\xba\x96\xe3\x81\xa7\xe3\x81\xaf\xe3\x81\x82\xe3\x82\x8a\xe3\x81\xbe\xe3\x81\x9b\xe3\x82\x93\xe3\x80\x82\xe5\xa4\x89\xe6\x9b\xb4\xe3\x81\xaf\xe3\x80\x8c\xe9\x81\xa9\xe7\x94\xa8\xe3\x80\x8d\xe3\x81\xa7\xe4\xbf\x9d\xe5\xad\x98\xe3\x81\x95\xe3\x82\x8c\xe3\x80\x81\xe3\x80\x8c\xe9\x96\x89\xe3\x81\x98\xe3\x82\x8b\xe3\x80\x8d\xe3\x81\xa7\xe3\x81\xaf\xe4\xbf\x9d\xe5\xad\x98\xe3\x81\x95\xe3\x82\x8c\xe3\x81\xbe\xe3\x81\x9b\xe3\x82\x93\xe3\x80\x82\x00\x00\x00\x00\x00\x00\x00\x00" rodata) ; プリセットとライト/ダークごとに、モード別の文字
 (data-blob tw_m_invalid "\xe7\x84\xa1\xe5\x8a\xb9\xe3\x81\xaa\xe4\xbf\x9d\xe5\xad\x98\xe5\x80\xa4\xe3\x82\x92\xe6\x97\xa2\xe5\xae\x9a\xe5\x80\xa4\xe3\x81\xab\xe7\xbd\xae\xe3\x81\x8d\xe6\x8f\x9b\xe3\x81\x88\xe3\x81\xa6\xe8\xa1\xa8\xe7\xa4\xba\xe3\x81\x97\xe3\x81\xa6\xe3\x81\x84\xe3\x81\xbe\xe3\x81\x99\xe3\x80\x82\xe9\x81\xa9\xe7\x94\xa8\xe3\x81\x99\xe3\x82\x8b\xe3\x81\xa8\xe4\xbf\xae\xe6\xad\xa3\xe3\x81\x95\xe3\x82\x8c\xe3\x81\xbe\xe3\x81\x99\xe3\x80\x82\x00\x00\x00\x00" rodata) ; 無効な保存値を既定値に置き換えて表示しています。
 (data-blob tw_m_reset "\xe9\x81\xb8\xe6\x8a\x9e\xe4\xb8\xad\xe3\x81\xae\xe9\x85\x8d\xe8\x89\xb2\xe3\x82\x92\xe6\x97\xa2\xe5\xae\x9a\xe5\x80\xa4\xe3\x81\xab\xe6\x88\xbb\xe3\x81\x97\xe3\x81\xbe\xe3\x81\x97\xe3\x81\x9f\xe3\x80\x82\xe9\x81\xa9\xe7\x94\xa8\xe3\x81\x99\xe3\x82\x8b\xe3\x81\xa8\xe4\xbf\x9d\xe5\xad\x98\xe3\x81\x95\xe3\x82\x8c\xe3\x81\xbe\xe3\x81\x99\xe3\x80\x82\x00" rodata) ; 選択中の配色を既定値に戻しました。適用すると保存
 (data-blob tw_m_saved "\xe9\x85\x8d\xe8\x89\xb2\xe3\x82\x92\xe4\xbf\x9d\xe5\xad\x98\xe3\x81\x97\xe3\x81\xbe\xe3\x81\x97\xe3\x81\x9f\xe3\x80\x82\x00\x00" rodata) ; 配色を保存しました。
 (data-blob tw_m_failed "\xe9\x85\x8d\xe8\x89\xb2\xe3\x81\xae\xe4\xbf\x9d\xe5\xad\x98\xe3\x81\xab\xe5\xa4\xb1\xe6\x95\x97\xe3\x81\x97\xe3\x81\xbe\xe3\x81\x97\xe3\x81\x9f\xe3\x80\x82\x00" rodata) ; 配色の保存に失敗しました。
 (data-blob tw_m_empty "\x00\x00\x00\x00\x00\x00\x00\x00" rodata)

 ;; ---- state access ------------------------------------------------------

 (defun thui_slot (ui theme_dark mode comp)
   (+ (+ ui 696)
      (* (+ (* (+ (* theme_dark 7) mode) 3) comp) 16)))

 (defun thui_button (ui mode comp)
   (ptr-read-u64 ui (+ 72 (* (+ (* mode 3) comp) 8))))

 (defun thui_cell (ui mode comp)
   (+ (+ ui 296) (* (+ (* mode 3) comp) 16)))

 (defun thui_for_window (window create)
   (let ((ui (extern-call g_object_get_data window (data-addr tw_k_ui))))
     (progn
       (if (and (= ui 0) (/= create 0))
           (progn
             (setq ui (extern-call g_malloc0 2040))
             (extern-call g_object_set_data_full window (data-addr tw_k_ui) ui
                          (extern-call theme_callback_address 6)))
         0)
       ui)))

 ;; Test-only accessor: the state block of WINDOW, or 0.
 (defun theme_settings_ui (window)
   (thui_for_window window 0))

 (defun thui_free (ui)
   (let ((i 0))
     (progn
       (while (< i (ptr-read-u32 ui 24))
         (progn
           (extern-call g_object_unref (ptr-read-u64 ui (+ 632 (* i 8))))
           (setq i (+ i 1))))
       (extern-call g_free ui)
       0)))

 ;; ---- color conversion (0x00BBGGRR <-> GdkRGBA, integers only) -----------

 ;; Parses COLOR as "#rrggbb" into the 16-byte GdkRGBA at RGBA.
 (defun thui_rgba_set (rgba color)
   (let ((text (extern-call g_malloc0 16)))
     (progn
       (extern-call snprintf text 16 (data-addr tw_fmt_hex)
                    (logand color 255) (logand (/ color 256) 255)
                    (logand (/ color 65536) 255) (:varargs))
       (extern-call gdk_rgba_parse rgba text)
       (extern-call g_free text)
       0)))

 (defun thui_button_set (button color)
   (let ((rgba (extern-call g_malloc0 16)))
     (progn
       (thui_rgba_set rgba color)
       (extern-call gtk_color_dialog_button_set_rgba button rgba)
       (extern-call g_free rgba)
       0)))

 ;; The button's color as 0x00BBGGRR.  gdk_rgba_to_string yields
 ;; "rgb(r,g,b)" with the same 0.5-rounded 8-bit channels as before.
 (defun thui_button_color (button)
   (let ((text (extern-call gdk_rgba_to_string
                            (extern-call gtk_color_dialog_button_get_rgba button)))
         (cells (extern-call g_malloc0 16))
         (color 0))
     (progn
       (extern-call sscanf text (data-addr tw_fmt_rgb) cells (+ cells 4) (+ cells 8) (:varargs))
       (setq color (+ (+ (ptr-read-u32 cells 0) (* (ptr-read-u32 cells 4) 256))
                      (* (ptr-read-u32 cells 8) 65536)))
       (extern-call g_free text)
       (extern-call g_free cells)
       color)))

 (defun thui_cairo_source (cr color)
   (let ((rgba (extern-call g_malloc0 16)))
     (progn
       (thui_rgba_set rgba color)
       (extern-call gdk_cairo_set_source_rgba cr rgba)
       (extern-call g_free rgba)
       0)))

 ;; ---- loading -----------------------------------------------------------

 ;; Invalid stored values fall back to defaults for that one slot (or to
 ;; ddskk/auto for the two selectors) and are reported visibly.
 (defun thui_load (ui)
   (let ((idx 0) (tm 0) (v 0) (m 0) (c 0) (slot 0) (status 0)
         (name (extern-call g_malloc0 256)) (cell (extern-call g_malloc0 8)))
     (progn
       (extern-call theme_load_selection (+ ui 8))
       (while (< idx 84)
         (progn
           (setq c (mod idx 3))
           (setq m (mod (/ idx 3) 7))
           (setq v (mod (/ idx 21) 2))
           (setq tm (/ idx 42))
           (setq slot (thui_slot ui (+ (* tm 2) v) m c))
           (ptr-write-u32 slot 0 (extern-call th_default_color tm v m c))
           (ptr-write-u32 slot 4 0)
           (ptr-write-u32 slot 8 0)
           (extern-call th_value_name name tm v (+ (* m 3) c))
           (setq status (extern-call themestore_read_dword name cell))
           (cond
            ((= status 0)
             (if (= (extern-call th_color_valid (ptr-read-u32 cell 0)) 1)
                 (progn
                   (ptr-write-u32 slot 0 (ptr-read-u32 cell 0))
                   (ptr-write-u32 slot 4 3)
                   (ptr-write-u32 slot 8 (ptr-read-u32 cell 0)))
               (progn (ptr-write-u32 slot 4 4) (ptr-write-u32 ui 16 1))))
            ((= status 1) 0)
            (t (progn (ptr-write-u32 slot 4 4) (ptr-write-u32 ui 16 1))))
           (setq idx (+ idx 1))))
       (extern-call g_free name)
       (extern-call g_free cell)
       0)))

 ;; ---- widget synchronization and callbacks -------------------------------

 (defun thui_status_set (ui text)
   (if (/= (ptr-read-u64 ui 64) 0)
       (extern-call gtk_label_set_text (ptr-read-u64 ui 64) text)
     0))

 ;; Shows the slots of the selected preset/variant in the controls.
 (defun thui_refresh (ui)
   (let ((was (ptr-read-u32 ui 4)) (m 0) (c 0))
     (progn
       (ptr-write-u32 ui 4 1)
       (while (< m 7)
         (progn
           (setq c 0)
           (while (< c 3)
             (progn
               (if (/= (thui_button ui m c) 0)
                   (thui_button_set (thui_button ui m c)
                                    (ptr-read-u32 (thui_slot ui (+ (* (ptr-read-u32 ui 8) 2) (ptr-read-u32 ui 20)) m c) 0))
                 0)
               (setq c (+ c 1))))
           (if (/= (ptr-read-u64 ui (+ 240 (* m 8))) 0)
               (extern-call gtk_widget_queue_draw (ptr-read-u64 ui (+ 240 (* m 8))))
             0)
           (setq m (+ m 1))))
       (ptr-write-u32 ui 4 was)
       0)))

 (defun thui_on_color_changed (button pspec data)
   (let ((ui (ptr-read-u64 data 0)) (slot 0) (mode (ptr-read-u32 data 8)))
     (if (/= (ptr-read-u32 ui 4) 0)
         0
       (progn
         (setq slot (thui_slot ui (+ (* (ptr-read-u32 ui 8) 2) (ptr-read-u32 ui 20)) mode (ptr-read-u32 data 12)))
         (ptr-write-u32 slot 0 (thui_button_color button))
         (ptr-write-u32 slot 4 (logior (ptr-read-u32 slot 4) 1))
         (if (/= (ptr-read-u64 ui (+ 240 (* mode 8))) 0)
             (extern-call gtk_widget_queue_draw (ptr-read-u64 ui (+ 240 (* mode 8))))
           0)
         0))))

 (defun thui_on_preset_changed (dropdown pspec ui)
   (let ((selected (logand (extern-call gtk_drop_down_get_selected dropdown) 4294967295)))
     (if (or (/= (ptr-read-u32 ui 4) 0) (>= selected 2))
         0
       (progn
         (ptr-write-u32 ui 8 selected)
         (thui_refresh ui)
         0))))

 ;; The editing variant is chosen independently of the appearance selector.
 (defun thui_on_appearance_changed (dropdown pspec ui)
   (let ((selected (logand (extern-call gtk_drop_down_get_selected dropdown) 4294967295)))
     (if (or (/= (ptr-read-u32 ui 4) 0) (> selected 2))
         0
       (progn (ptr-write-u32 ui 12 selected) 0))))

 (defun thui_on_variant_changed (dropdown pspec ui)
   (let ((selected (logand (extern-call gtk_drop_down_get_selected dropdown) 4294967295)))
     (if (or (/= (ptr-read-u32 ui 4) 0) (>= selected 2))
         0
       (progn
         (ptr-write-u32 ui 20 selected)
         (thui_refresh ui)
         0))))

 ;; Resets only the selected preset's selected variant; other variants,
 ;; presets and unrelated settings keep their working state.
 (defun thui_on_reset_clicked (button ui)
   (let ((m 0) (c 0) (slot 0))
     (progn
       (while (< m 7)
         (progn
           (setq c 0)
           (while (< c 3)
             (progn
               (setq slot (thui_slot ui (+ (* (ptr-read-u32 ui 8) 2) (ptr-read-u32 ui 20)) m c))
               (ptr-write-u32 slot 0 (extern-call th_default_color (ptr-read-u32 ui 8) (ptr-read-u32 ui 20) m c))
               (ptr-write-u32 slot 4 (logand (ptr-read-u32 slot 4) 4294967294))
               (setq c (+ c 1))))
           (setq m (+ m 1))))
       (thui_refresh ui)
       (thui_status_set ui (data-addr tw_m_reset))
       0)))

 (defun thui_draw_preview (area cr width_in height_in data)
   (let ((width (logand width_in 4294967295)) (height (logand height_in 4294967295))
         (ui (ptr-read-u64 data 0)) (mode (ptr-read-u32 data 8))
         (layout 0) (font 0) (size (extern-call g_malloc0 8)) (theme 0) (dark 0))
     (progn
       (setq theme (ptr-read-u32 ui 8))
       (setq dark (ptr-read-u32 ui 20))
       (thui_cairo_source cr (ptr-read-u32 (thui_slot ui (+ (* theme 2) dark) mode 1) 0))
       (extern-call cairo_paint cr)
       (thui_cairo_source cr (ptr-read-u32 (thui_slot ui (+ (* theme 2) dark) mode 2) 0))
       (extern-call cairo_set_line_width cr (:f64 2.0))
       (extern-call cairo_rectangle cr (:f64 1.0) (:f64 1.0)
                    (:f64 (i64-to-f64 (- width 2))) (:f64 (i64-to-f64 (- height 2))))
       (extern-call cairo_stroke cr)
       (setq layout (extern-call pango_cairo_create_layout cr))
       (setq font (extern-call pango_font_description_from_string (data-addr tw_font)))
       (extern-call pango_layout_set_font_description layout font)
       (extern-call pango_layout_set_text layout (+ (data-addr tw_t_glyphs) (* mode 8)) -1)
       (extern-call pango_layout_get_pixel_size layout size (+ size 4))
       (thui_cairo_source cr (ptr-read-u32 (thui_slot ui (+ (* theme 2) dark) mode 0) 0))
       (extern-call cairo_move_to cr
                    (:f64 (i64-to-f64 (/ (- width (ptr-read-u32 size 0)) 2)))
                    (:f64 (i64-to-f64 (/ (- height (ptr-read-u32 size 4)) 2))))
       (extern-call pango_cairo_show_layout cr layout)
       (extern-call pango_font_description_free font)
       (extern-call g_object_unref layout)
       (extern-call g_free size)
       0)))

 ;; ---- construction -------------------------------------------------------

 (defun thui_make_label (text)
   (let ((label (extern-call gtk_label_new text)))
     (progn
       (extern-call gtk_label_set_xalign label (:f32 0.0))
       label)))

 (defun thui_add_row (grid row text control)
   (progn
     (extern-call gtk_widget_set_hexpand control 1)
     (extern-call gtk_grid_attach grid (thui_make_label text) 0 row 1 1)
     (extern-call gtk_grid_attach grid control 1 row 1 1)
     0))

 ;; NULL-terminated char* array over a fixed-stride string table (caller frees).
 (defun thui_strv (base stride count)
   (let ((v (extern-call g_malloc0 (* (+ count 1) 8))) (i 0))
     (progn
       (while (< i count)
         (progn
           (ptr-write-u64 v (* i 8) (+ base (* i stride)))
           (setq i (+ i 1))))
       v)))

 (defun thui_make_dropdown (base stride count selected)
   (let ((strv (thui_strv base stride count)) (dd 0))
     (progn
       (setq dd (extern-call gtk_drop_down_new_from_strings strv))
       (extern-call g_free strv)
       (extern-call gtk_drop_down_set_selected dd selected)
       dd)))

 (defun thui_make_color_button (ui mode comp)
   (let ((dialog (extern-call gtk_color_dialog_new))
         (title (extern-call g_malloc0 128)) (button 0) (cell (thui_cell ui mode comp)))
     (progn
       (extern-call snprintf title 128 (data-addr tw_fmt_title)
                    (+ (data-addr tw_t_modes) (* mode 32))
                    (+ (data-addr tw_t_titles) (* comp 16)) (:varargs))
       (extern-call gtk_color_dialog_set_title dialog title)
       (extern-call gtk_color_dialog_set_with_alpha dialog 0)
       (extern-call g_free title)
       (setq button (extern-call gtk_color_dialog_button_new dialog))
       (ptr-write-u64 cell 0 ui)
       (ptr-write-u32 cell 8 mode)
       (ptr-write-u32 cell 12 comp)
       (ptr-write-u64 ui (+ 72 (* (+ (* mode 3) comp) 8)) button)
       button)))

 ;; Keeps the obsolete five color buttons alive but invisible, so the generated
 ;; Settings reader still finds initialized widgets.  Takes a reference.
 (defun theme_settings_adopt_legacy (window widget)
   (let ((ui (thui_for_window window 1)))
     (if (or (= widget 0) (>= (ptr-read-u32 ui 24) 8))
         0
       (progn
         (extern-call g_object_ref_sink widget)
         (ptr-write-u64 ui (+ 632 (* (ptr-read-u32 ui 24) 8)) widget)
         (ptr-write-u32 ui 24 (+ (ptr-read-u32 ui 24) 1))
         1))))

 ;; Seven modes x (text, background, border) + preview.
 (defun thui_build_table (ui)
   (let ((table (extern-call gtk_grid_new)) (m 0) (c 0) (preview 0))
     (progn
       (extern-call gtk_grid_set_row_spacing table 4)
       (extern-call gtk_grid_set_column_spacing table 8)
       (extern-call gtk_grid_attach table (thui_make_label (data-addr tw_h_mode)) 0 0 1 1)
       (while (< c 3)
         (progn
           (extern-call gtk_grid_attach table
                        (thui_make_label (+ (data-addr tw_t_comps) (* c 16))) (+ c 1) 0 1 1)
           (setq c (+ c 1))))
       (extern-call gtk_grid_attach table (thui_make_label (data-addr tw_h_sample)) 4 0 1 1)
       (while (< m 7)
         (progn
           (extern-call gtk_grid_attach table
                        (thui_make_label (+ (data-addr tw_t_modes) (* m 32))) 0 (+ m 1) 1 1)
           (setq c 0)
           (while (< c 3)
             (progn
               (extern-call gtk_grid_attach table (thui_make_color_button ui m c) (+ c 1) (+ m 1) 1 1)
               (setq c (+ c 1))))
           (setq preview (extern-call gtk_drawing_area_new))
           (extern-call gtk_drawing_area_set_content_width preview 52)
           (extern-call gtk_drawing_area_set_content_height preview 28)
           (extern-call gtk_drawing_area_set_draw_func preview (extern-call theme_callback_address 5)
                        (thui_cell ui m 0) 0)
           (ptr-write-u64 ui (+ 240 (* m 8)) preview)
           (extern-call gtk_grid_attach table preview 4 (+ m 1) 1 1)
           (setq m (+ m 1))))
       table)))

 (defun theme_settings_build (window grid row_in)
   (let ((ui (thui_for_window window 1)) (row row_in) (table 0) (scroll 0) (note 0)
         (m 0) (c 0))
     (if (/= (ptr-read-u32 ui 0) 0)
         row
       (progn
         (thui_load ui)
         (ptr-write-u32 ui 20 (extern-call th_effective_dark (ptr-read-u32 ui 12)
                                           (extern-call themestore_system_prefers_dark)))
         (ptr-write-u64 ui 32 (thui_make_dropdown (data-addr tw_t_presets) 32 2 (ptr-read-u32 ui 8)))
         (thui_add_row grid row (data-addr tw_h_preset) (ptr-read-u64 ui 32))
         (setq row (+ row 1))
         (ptr-write-u64 ui 40 (thui_make_dropdown (data-addr tw_t_appearances) 64 3 (ptr-read-u32 ui 12)))
         (thui_add_row grid row (data-addr tw_h_appearance) (ptr-read-u64 ui 40))
         (setq row (+ row 1))
         (ptr-write-u64 ui 48 (thui_make_dropdown (data-addr tw_t_variants) 16 2 (ptr-read-u32 ui 20)))
         (thui_add_row grid row (data-addr tw_h_variant) (ptr-read-u64 ui 48))
         (setq row (+ row 1))
         (setq table (thui_build_table ui))
         (thui_refresh ui)
         ;; Connect only after the initial state is in place.
         (while (< m 7)
           (progn
             (setq c 0)
             (while (< c 3)
               (progn
                 (extern-call g_signal_connect_data (thui_button ui m c) (data-addr tw_s_rgba)
                              (extern-call theme_callback_address 0) (thui_cell ui m c) 0 0)
                 (setq c (+ c 1))))
             (setq m (+ m 1))))
         (extern-call g_signal_connect_data (ptr-read-u64 ui 32) (data-addr tw_s_selected)
                      (extern-call theme_callback_address 1) ui 0 0)
         (extern-call g_signal_connect_data (ptr-read-u64 ui 40) (data-addr tw_s_selected)
                      (extern-call theme_callback_address 2) ui 0 0)
         (extern-call g_signal_connect_data (ptr-read-u64 ui 48) (data-addr tw_s_selected)
                      (extern-call theme_callback_address 3) ui 0 0)
         (setq scroll (extern-call gtk_scrolled_window_new))
         (extern-call gtk_scrolled_window_set_policy scroll 1 1)
         (extern-call gtk_scrolled_window_set_min_content_height scroll 240)
         (extern-call gtk_scrolled_window_set_child scroll table)
         (extern-call gtk_widget_set_hexpand scroll 1)
         (extern-call gtk_widget_set_vexpand scroll 1)
         (extern-call gtk_grid_attach grid scroll 0 row 2 1)
         (setq row (+ row 1))
         (ptr-write-u64 ui 56 (extern-call gtk_button_new_with_label (data-addr tw_h_reset)))
         (extern-call g_signal_connect_data (ptr-read-u64 ui 56) (data-addr tw_s_clicked)
                      (extern-call theme_callback_address 4) ui 0 0)
         (extern-call gtk_grid_attach grid (ptr-read-u64 ui 56) 0 row 2 1)
         (setq row (+ row 1))
         (setq note (extern-call gtk_label_new (data-addr tw_h_note)))
         (extern-call gtk_label_set_wrap note 1)
         (extern-call gtk_label_set_xalign note (:f32 0.0))
         (extern-call gtk_grid_attach grid note 0 row 2 1)
         (setq row (+ row 1))
         (ptr-write-u64 ui 64 (extern-call gtk_label_new
                                          (if (/= (ptr-read-u32 ui 16) 0)
                                              (data-addr tw_m_invalid)
                                            (data-addr tw_m_empty))))
         (extern-call gtk_label_set_wrap (ptr-read-u64 ui 64) 1)
         (extern-call gtk_label_set_xalign (ptr-read-u64 ui 64) (:f32 0.0))
         (extern-call gtk_grid_attach grid (ptr-read-u64 ui 64) 0 row 2 1)
         (setq row (+ row 1))
         (ptr-write-u32 ui 0 1)
         row))))

 ;; ---- apply ---------------------------------------------------------------

 ;; Writes the selectors and only the changed/removed slot values; returns 1 on
 ;; success (or when the section was never built), else 0.  Close/cancel never
 ;; calls this, so nothing is written on cancel.
 (defun theme_settings_apply (window)
   (let ((ui (thui_for_window window 0)) (ok 1) (idx 0) (tm 0) (v 0) (m 0) (c 0)
         (slot 0) (flags 0) (name 0))
     (if (or (= ui 0) (= (ptr-read-u32 ui 0) 0))
         1
       (progn
         (setq name (extern-call g_malloc0 256))
         (setq ok (and (extern-call themestore_write_sz (data-addr tw_k_theme)
                                    (extern-call th_theme_token_w (ptr-read-u32 ui 8)))
                       ok))
         (setq ok (and (extern-call themestore_write_sz (data-addr tw_k_appearance)
                                    (extern-call th_appearance_token_w (ptr-read-u32 ui 12)))
                       ok))
         (while (< idx 84)
           (progn
             (setq c (mod idx 3))
             (setq m (mod (/ idx 3) 7))
             (setq v (mod (/ idx 21) 2))
             (setq tm (/ idx 42))
             (setq slot (thui_slot ui (+ (* tm 2) v) m c))
             (setq flags (ptr-read-u32 slot 4))
             (extern-call th_value_name name tm v (+ (* m 3) c))
             (if (/= (logand flags 1) 0)
                 ;; Override: store when new or changed.
                 (if (or (= (logand flags 2) 0) (/= (ptr-read-u32 slot 8) (ptr-read-u32 slot 0)))
                     (if (= (extern-call themestore_write_dword name (ptr-read-u32 slot 0)) 1)
                         (progn
                           (ptr-write-u32 slot 8 (ptr-read-u32 slot 0))
                           (ptr-write-u32 slot 4 (logand (logior flags 2) 4294967291)))
                       (setq ok 0))
                   0)
               ;; No override: remove only this slot's stored value (reset or
               ;; bad stored data).
               (if (/= (logand flags 6) 0)
                   (if (= (extern-call themestore_delete name) 1)
                       (ptr-write-u32 slot 4 (logand flags 4294967289))
                     (setq ok 0))
                 0))
             (setq idx (+ idx 1))))
         (extern-call g_free name)
         (thui_status_set ui (if (= ok 1) (data-addr tw_m_saved) (data-addr tw_m_failed)))
         ok)))))
