#pragma once

#include "lhiew/types.h"

#include <stddef.h>

/* Save the current cursor and scroll state into the next free slot (1..8) for
   the active view mode. Return the 1-based slot index, or 0 if all 8 are used. */
size_t bookmarks_push(void);

/* Restore 1-based slot (1..8) for the active view mode, clamping cur_byte to
   num_bytes and updating view coordinates via switch_mode(). Return 1 on
   success, 0 if the slot is invalid or empty. */
int bookmarks_restore(size_t slot);

/* Restore the active/most recent bookmark in the active view mode. Return 1 on
   success, 0 if no bookmark exists in the current mode. */
int bookmarks_restore_current(void);

/* Delete the active bookmark in the active view mode. Return 1 on success,
   0 if no bookmark exists in the current mode. */
int bookmarks_delete_current(void);

/* Clear all bookmarks for the active view mode. */
void bookmarks_clear_mode(void);

/* Clear all bookmarks across every view mode. */
void bookmarks_clear_all(void);

/* Move bookmarks in every mode with their bytes; drop those on deleted bytes. */
void bookmarks_remap(const offsetSpan *spans, size_t count);

/* Format the 8-slot status indicator for the active view mode (e.g. "12*-----")
   into out. Needs at least BOOKMARK_COUNT + 1 bytes. */
void bookmarks_format(char *out, size_t capacity);
