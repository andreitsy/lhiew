#pragma once

#include <stddef.h>
#include <stdint.h>

/* Editing overwrites existing bytes, held apart from the file until a save. Nonzero
   means success.
   Save failures retain pending edits, but writes already made are not rolled back.
   Cancel reloads the current disk contents; on reload failure editing stays open. */
int hex_edit_begin(void);
/* Begin with the same checks but no backup: edits can be staged, never saved. */
int hex_edit_preview(void);
/* Before reading file bytes, detect external replacement/truncation while
   editing. Returns one outside an edit session or when the file is unchanged. */
int hex_edit_check_file(void);
/* Put the pending edits into bytes read from the file at offset. */
void hex_edit_apply(size_t offset, uint8_t *bytes, size_t length);
int hex_edit_set_byte(size_t offset, uint8_t value);
typedef struct hexPatch {
    size_t offset;
    const uint8_t *bytes;
    size_t length;
} hexPatch;
/* Stage all spans or change nothing. Empty spans may have NULL bytes; an empty
   list may be NULL. Later overlapping spans take precedence. */
int hex_edit_patch(const hexPatch *patches, size_t count);
/* Make every edit until hex_edit_group_end() one undo step. With keep zero, take
   them back instead, for an operation that failed halfway. */
void hex_edit_group_begin(void);
int hex_edit_group_end(int keep);
int hex_edit_save(void);
/* Leave edit mode. When bytes were saved in this session on a regular file,
   update_mtime == 0 restores the original modification time after validating
   the file, and update_mtime != 0 sets it to the current time. Returns nonzero
   when edit mode is closed. */
int hex_edit_leave(int update_mtime);
void hex_edit_cancel(void);
size_t hex_edit_dirty_count(void);
/* Path of the most recent block-device rollback journal written by hex_edit_save(),
   or NULL if no journal was written in the current/last session. */
const char *hex_edit_last_journal_path(void);
/* Undo or redo the most recent staged byte edit or atomic hex_edit_patch group.
   Returns 1 on success, 0 when nothing to undo/redo or on error. */
int hex_edit_undo(void);
int hex_edit_redo(void);
size_t hex_edit_undo_count(void);
size_t hex_edit_redo_count(void);
