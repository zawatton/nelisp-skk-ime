/* theme-settings.h -- popup color theme controls for the Display tab.
 *
 * The product logic is NeLisp (theme-logic.el, theme-store.el,
 * theme-resolve.el, theme-window.el); the first group below is implemented
 * there and merely declared for C callers.  The second group is test-only and
 * lives in theme-selftest.c.
 */

#pragma once

#include <glib.h>
#include <gtk/gtk.h>
#include <stdint.h>

/* --- implemented in NeLisp (theme-window.el) --- */

/* Append the theme section to GRID starting at ROW; return the next free row. */
int64_t theme_settings_build(GtkWidget *window, GtkWidget *grid, int64_t row);
/* Keep the obsolete five color buttons alive but invisible.  Takes a reference. */
int64_t theme_settings_adopt_legacy(GtkWidget *window, GtkWidget *widget);
/* Apply: write theme, appearance and only the changed/removed override values.
 * Returns 1 on success (or when no theme section exists), else 0. */
int64_t theme_settings_apply(GtkWidget *window);
/* Test-only accessor for the NeLisp-owned state block (see theme-abi.inc). */
void *theme_settings_ui(GtkWidget *window);

/* --- test-only drivers (theme-selftest.c) --- */

/* `--theme-self-test`: GUI-flow oracle on never-shown windows (private key). */
int theme_settings_selftest(void);
/* `--theme-dump`: prints every resolved preset value and key name as CSV. */
int theme_dump(void);
/* `--theme-pill-selftest`: the pill color resolution follows theme,
 * appearance and overrides (private key). */
int theme_pill_selftest(void);

/* Helpers for `--settings-theme-window-selftest` (real settings window). */
gboolean theme_settings_selftest_seed(void);
void theme_settings_stage(const char *stage);
const char *theme_settings_last_stage(void);
int theme_settings_window_phase_edit(GtkWidget *window, void (*apply)(gpointer), gpointer ctx);
int theme_settings_window_phase_verify(GtkWidget *window, void (*apply)(gpointer), gpointer ctx);
