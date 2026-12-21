/* theme-native.c -- the only C the popup color theme UI needs.
 *
 * Copyright (C) 2026 nelisp-skk-ime contributors
 *
 * This program is free software: you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation, either version 3 of
 * the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be
 * useful, but WITHOUT ANY WARRANTY; without even the implied
 * warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 * PURPOSE.  See the GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 *
 * The theme product logic is NeLisp: theme-logic.el (palette and
 * resolution), theme-store.el (storage backend), theme-resolve.el and
 * theme-window.el (the Display-tab section).  This file holds the single
 * shim below.
 */

#include <stdint.h>

/* The NeLisp functions whose addresses GTK needs.  Only their addresses are
 * taken here; the parameter lists are irrelevant to the cast. */
extern void thui_on_color_changed(void);
extern void thui_on_preset_changed(void);
extern void thui_on_appearance_changed(void);
extern void thui_on_variant_changed(void);
extern void thui_on_reset_clicked(void);
extern void thui_draw_preview(void);
extern void thui_free(void);

/* C SHIM: theme_callback_address.
 *
 * Why it must be C: GTK signal handlers, the drawing-area draw function and
 * the object-data destroy notify are passed as function pointers, and the
 * AOT compiler has no way to take the address of one of its own defuns.
 * This is the same technique as skkui_callback_address in main.c, kept in its
 * own file so the theme code has no dependency on the application sources.
 * No logic lives here: it maps an index (see theme-window.el) to an address.
 *   0 notify::rgba   1 preset notify::selected   2 appearance notify::selected
 *   3 variant notify::selected   4 reset clicked   5 draw preview
 *   6 destroy notify for the state block */
void *theme_callback_address(int64_t index) {
  switch (index) {
    case 0: return (void *)thui_on_color_changed;
    case 1: return (void *)thui_on_preset_changed;
    case 2: return (void *)thui_on_appearance_changed;
    case 3: return (void *)thui_on_variant_changed;
    case 4: return (void *)thui_on_reset_clicked;
    case 5: return (void *)thui_draw_preview;
    case 6: return (void *)thui_free;
    default: return 0;
  }
}
