/* theme-settings.h -- popup color theme controls for the Display tab.
 *
 * UI-only helper (GTK4 + Win32 registry).  Palettes and registry value
 * names come from windows/src/mode_theme.h; nothing here duplicates them.
 * The AOT module settings-window.el calls the first three functions; they
 * take and return plain pointers/int64 so no cross-language struct is
 * shared and the fixed Settings/SettingsWindow ABI stays untouched.
 */

#pragma once

#include <glib.h>
#include <gtk/gtk.h>
#include <stdint.h>

/* Append the theme section to GRID starting at ROW; return the next free row.
 * Loads ModeTheme/ModeAppearance/ModeColor.* from the resolved settings key
 * and stores the working state on WINDOW (freed with the window). */
int64_t theme_settings_build(GtkWidget *window, GtkWidget *grid, int64_t row);

/* Keep the obsolete five color buttons alive but invisible, so the generated
 * Settings reader still finds initialized widgets.  Takes a reference. */
int64_t theme_settings_adopt_legacy(GtkWidget *window, GtkWidget *widget);

/* Apply: write theme, appearance and only the changed/removed override
 * values.  Returns 1 on success (or when no theme section exists), else 0.
 * Cancel/close never calls this, so nothing is written on cancel. */
int64_t theme_settings_apply(GtkWidget *window);

/* `--theme-self-test`: standalone GUI-flow oracle on never-shown windows.
 * Requires a private Software\NativeIME-Tests\* key.  Returns 0 on success. */
int theme_settings_selftest(void);

/* Helpers for `--settings-theme-window-selftest` (real settings window).
 * Seed writes sentinel/invalid/override values into the private key; the two
 * phases drive the real widgets of the Display tab.  Each returns the number
 * of failed checks.  APPLY is invoked to press the real Apply button path. */
gboolean theme_settings_selftest_seed(void);

/* Self-test diagnostics only: record and print (stderr, flushed) the current
 * stage so a stalled flow can be attributed.  The last stage is readable from
 * another thread (it always points at a string literal). */
void theme_settings_stage(const char *stage);
const char *theme_settings_last_stage(void);
int theme_settings_window_phase_edit(GtkWidget *window,
                                     void (*apply)(gpointer), gpointer ctx);
int theme_settings_window_phase_verify(GtkWidget *window,
                                       void (*apply)(gpointer), gpointer ctx);
