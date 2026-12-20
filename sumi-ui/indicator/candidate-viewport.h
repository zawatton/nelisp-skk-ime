/* candidate-viewport.h -- pure geometry for the observer-only candidate list.
 *
 * No GTK, Win32 or engine access: everything here is plain integer math so
 * main.c's real-widget renderer and its --candidate-paging-selftest can share
 * (and independently check) one model.  Header-only on purpose; no build
 * linkage.  The viewport only decides what to DISPLAY.  The engine owns the
 * real selection; this never navigates, selects or synthesizes input.
 *
 * Model: candidates are shown CAPACITY (1..9) rows per page.  The visible page
 * is the one containing the global selected index, so the highlighted row is
 * always on screen.  Row numbers are page relative (1..CAPACITY).
 */
#pragma once
#include <stddef.h>
#include <stdio.h>

#define CANDIDATE_VIEWPORT_MAX_ROWS 9u

typedef struct {
  int left, top, right, bottom;
} CandidateViewportRect;

typedef struct {
  unsigned total;     /* candidates in the list */
  unsigned capacity;  /* effective rows per page, 1..9 */
  unsigned pages;     /* 0 when the list is empty */
  unsigned page;      /* zero-based page containing the selection */
  unsigned first;     /* global index of the first visible row */
  unsigned shown;     /* visible candidate rows on this page */
  unsigned clamped;   /* selection clamped into [0, total-1] (display only) */
  int selected_row;   /* row to highlight within the page; -1 for none */
} CandidateViewport;

/* SELECTED < 0 means "no selection": page 0, nothing highlighted.
 * SELECTED >= TOTAL clamps to the last candidate.  Never reads outside the
 * list and never changes the caller's selection. */
static inline void candidate_viewport_compute(CandidateViewport *view,
    unsigned total, int selected, unsigned capacity) {
  if (capacity < 1) capacity = 1;
  if (capacity > CANDIDATE_VIEWPORT_MAX_ROWS) capacity = CANDIDATE_VIEWPORT_MAX_ROWS;
  view->total = total;
  view->capacity = capacity;
  view->selected_row = -1;
  if (total == 0) {
    view->pages = view->page = view->first = view->shown = view->clamped = 0;
    return;
  }
  unsigned clamped = selected < 0 ? 0u : (unsigned)selected;
  if (clamped >= total) clamped = total - 1;
  view->clamped = clamped;
  view->pages = (total + capacity - 1) / capacity;
  view->page = clamped / capacity;
  view->first = view->page * capacity;
  view->shown = total - view->first < capacity ? total - view->first : capacity;
  if (selected >= 0) view->selected_row = (int)(clamped - view->first);
}

/* Rows that fit in WORK_HEIGHT, decided BEFORE paging/layout.
 * ROW_HEIGHT is one candidate row including margins, FIXED_HEIGHT everything
 * else always present (registration line, padding) and INDICATOR_HEIGHT the
 * page/range row, which only exists when the list needs more than one page.
 * Returns 0 for an empty list, otherwise 1..9 (never 0: the selected row must
 * stay reachable even when nothing fits; the placer then clamps to the work
 * area).  Unknown geometry (<= 0) means unconstrained. */
static inline unsigned candidate_viewport_capacity(unsigned total,
    int work_height, int row_height, int fixed_height, int indicator_height) {
  if (total == 0) return 0;
  const unsigned limit = total < CANDIDATE_VIEWPORT_MAX_ROWS
      ? total : CANDIDATE_VIEWPORT_MAX_ROWS;
  if (work_height <= 0 || row_height <= 0) return limit;
  if (fixed_height < 0) fixed_height = 0;
  if (indicator_height < 0) indicator_height = 0;
  const int available = work_height - fixed_height;
  /* A short list that fits whole needs no indicator row at all. */
  if (total <= CANDIDATE_VIEWPORT_MAX_ROWS && available >= (int)total * row_height)
    return total;
  const int paged = available - indicator_height;
  if (paged < row_height) return 1;
  const unsigned rows = (unsigned)(paged / row_height);
  return rows < limit ? rows : limit;
}

/* "… 10-18 / 23  (2/3)": range of the visible page, list length, page n/N. */
static inline int candidate_viewport_indicator(const CandidateViewport *view,
    char *out, size_t size) {
  return snprintf(out, size, "\xe2\x80\xa6 %u-%u / %u  (%u/%u)",
                  view->first + 1, view->first + view->shown, view->total,
                  view->page + 1, view->pages);
}

/* Place a WIDTH x HEIGHT popup near the caret (ANCHOR_X, ANCHOR_Y = caret
 * bottom) strictly inside WORK: below the caret when it fits, otherwise
 * above it, then clamped on every edge.  WIDTH/HEIGHT are first limited to
 * the work area (and to >= 1). */
static inline void candidate_viewport_place(const CandidateViewportRect *work,
    int anchor_x, int anchor_y, int *width, int *height, int *out_x, int *out_y) {
  const int work_width = work->right - work->left > 1 ? work->right - work->left : 1;
  const int work_height = work->bottom - work->top > 1 ? work->bottom - work->top : 1;
  if (*width < 1) *width = 1;
  if (*height < 1) *height = 1;
  if (*width > work_width) *width = work_width;
  if (*height > work_height) *height = work_height;
  int x = anchor_x;
  int y = anchor_y + 4;
  if (x + *width > work->right) x = work->right - *width;
  if (y + *height > work->bottom) y = anchor_y - *height - 4;
  if (x < work->left) x = work->left;
  /* The anchor may lie beyond the work area (nearest-monitor lookup). */
  if (y + *height > work->bottom) y = work->bottom - *height;
  if (y < work->top) y = work->top;
  *out_x = x;
  *out_y = y;
}
