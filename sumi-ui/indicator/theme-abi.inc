/* theme-abi.inc -- C mirror of theme-window.el's state block (test-only).
 *
 * theme-selftest.c reads the NeLisp-owned state to drive and inspect the real
 * widgets.  The offsets below are the contract documented at the top of
 * theme-window.el; the asserts stop the build when the two drift apart. */

typedef struct {
  uint32_t color;
  uint32_t flags;      /* 1 override set, 2 stored value valid, 4 stored value invalid */
  uint32_t reg_value;
  uint32_t pad;
} ThemeSlotMirror;

typedef struct {
  uint64_t ui;
  uint32_t mode;
  uint32_t comp;
} ThemeCellMirror;

typedef struct {
  uint32_t built, refreshing, theme, appearance, load_invalid, edit_dark, legacy_count, pad0;
  GtkWidget *preset_dd, *appearance_dd, *variant_dd, *reset_button, *status;
  GtkWidget *buttons[7][3];
  GtkWidget *previews[7];
  ThemeCellMirror cells[7][3];
  GtkWidget *legacy[8];
  ThemeSlotMirror slots[2][2][7][3];
} ThemeUi;

_Static_assert(offsetof(ThemeUi, built) == 0, "AOT ThemeUi.built");
_Static_assert(offsetof(ThemeUi, theme) == 8, "AOT ThemeUi.theme");
_Static_assert(offsetof(ThemeUi, appearance) == 12, "AOT ThemeUi.appearance");
_Static_assert(offsetof(ThemeUi, load_invalid) == 16, "AOT ThemeUi.load_invalid");
_Static_assert(offsetof(ThemeUi, edit_dark) == 20, "AOT ThemeUi.edit_dark");
_Static_assert(offsetof(ThemeUi, legacy_count) == 24, "AOT ThemeUi.legacy_count");
_Static_assert(offsetof(ThemeUi, preset_dd) == 32, "AOT ThemeUi.preset_dd");
_Static_assert(offsetof(ThemeUi, appearance_dd) == 40, "AOT ThemeUi.appearance_dd");
_Static_assert(offsetof(ThemeUi, variant_dd) == 48, "AOT ThemeUi.variant_dd");
_Static_assert(offsetof(ThemeUi, reset_button) == 56, "AOT ThemeUi.reset_button");
_Static_assert(offsetof(ThemeUi, status) == 64, "AOT ThemeUi.status");
_Static_assert(offsetof(ThemeUi, buttons) == 72, "AOT ThemeUi.buttons");
_Static_assert(offsetof(ThemeUi, previews) == 240, "AOT ThemeUi.previews");
_Static_assert(offsetof(ThemeUi, cells) == 296, "AOT ThemeUi.cells");
_Static_assert(offsetof(ThemeUi, legacy) == 632, "AOT ThemeUi.legacy");
_Static_assert(offsetof(ThemeUi, slots) == 696, "AOT ThemeUi.slots");
_Static_assert(sizeof(ThemeSlotMirror) == 16, "AOT sizeof ThemeSlot");
_Static_assert(sizeof(ThemeUi) == 2040, "AOT sizeof ThemeUi");
