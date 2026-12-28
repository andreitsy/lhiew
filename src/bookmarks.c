#include "lhiew/types.h"
#include "lhiew/bookmarks.h"
#include "lhiew/addressing.h"
#include "lhiew/editor.h"
#include "lhiew/render.h"

#include <string.h>

static modeBookmarks *current_mode_bookmarks(void) {
    unsigned int mode = (unsigned int)global_cfg.mode;
    if (mode >= BOOKMARK_MODE_COUNT)
        return NULL;
    return &global_cfg.bookmarks[mode];
}

static size_t find_active_slot(const modeBookmarks *table) {
    if (table->active >= 1 && table->active <= BOOKMARK_COUNT &&
        table->slots[table->active - 1].valid)
        return table->active;
    for (size_t slot = BOOKMARK_COUNT; slot >= 1; --slot) {
        if (table->slots[slot - 1].valid)
            return slot;
    }
    return 0;
}

size_t bookmarks_push(void) {
    modeBookmarks *table = current_mode_bookmarks();
    if (!table)
        return 0;
    for (size_t i = 0; i < BOOKMARK_COUNT; ++i) {
        if (!table->slots[i].valid) {
            table->slots[i].cur_byte = global_cfg.cur_byte;
            table->slots[i].rowoff = global_cfg.rowoff;
            table->slots[i].valid = 1;
            table->active = i + 1;
            editor_set_status_message("Bookmark %zu saved at %zx", i + 1, global_cfg.cur_byte);
            return i + 1;
        }
    }
    editor_set_status_message("Bookmarks full (%d/%d); Alt-- to delete or Alt-0 to clear",
                              BOOKMARK_COUNT, BOOKMARK_COUNT);
    return 0;
}

int bookmarks_restore(size_t slot) {
    modeBookmarks *table = current_mode_bookmarks();
    if (!table || slot < 1 || slot > BOOKMARK_COUNT || !table->slots[slot - 1].valid) {
        if (slot >= 1 && slot <= BOOKMARK_COUNT)
            editor_set_status_message("Bookmark %zu is empty", slot);
        return 0;
    }
    const editorBookmark *mark = &table->slots[slot - 1];
    size_t target = mark->cur_byte;
    if (target > global_cfg.num_bytes)
        target = global_cfg.num_bytes;
    global_cfg.cur_byte = target;
    global_cfg.rowoff = mark->rowoff;
    table->active = slot;
    switch_mode();
    editor_set_status_message("Bookmark %zu: offset %zx", slot, global_cfg.cur_byte);
    return 1;
}

int bookmarks_restore_current(void) {
    modeBookmarks *table = current_mode_bookmarks();
    if (!table)
        return 0;
    size_t slot = find_active_slot(table);
    if (!slot) {
        editor_set_status_message("No bookmarks in current mode");
        return 0;
    }
    return bookmarks_restore(slot);
}

int bookmarks_delete_current(void) {
    modeBookmarks *table = current_mode_bookmarks();
    if (!table)
        return 0;
    size_t slot = find_active_slot(table);
    if (!slot) {
        editor_set_status_message("No bookmarks in current mode");
        return 0;
    }
    table->slots[slot - 1] = (editorBookmark){0};
    size_t next_active = 0;
    for (size_t i = slot - 1; i >= 1; --i) {
        if (table->slots[i - 1].valid) {
            next_active = i;
            break;
        }
    }
    if (!next_active) {
        for (size_t i = slot + 1; i <= BOOKMARK_COUNT; ++i) {
            if (table->slots[i - 1].valid) {
                next_active = i;
                break;
            }
        }
    }
    table->active = next_active;
    editor_set_status_message("Bookmark %zu deleted", slot);
    return 1;
}

void bookmarks_clear_mode(void) {
    modeBookmarks *table = current_mode_bookmarks();
    if (!table)
        return;
    memset(table, 0, sizeof(*table));
    editor_set_status_message("Bookmarks cleared");
}

void bookmarks_clear_all(void) {
    memset(global_cfg.bookmarks, 0, sizeof(global_cfg.bookmarks));
}

void bookmarks_format(char *out, size_t capacity) {
    if (!out || !capacity)
        return;
    const modeBookmarks *table = current_mode_bookmarks();
    size_t len = capacity - 1 < BOOKMARK_COUNT ? capacity - 1 : BOOKMARK_COUNT;
    for (size_t i = 0; i < len; ++i) {
        if (!table || !table->slots[i].valid)
            out[i] = '-';
        else if (table->active == i + 1)
            out[i] = '*';
        else
            out[i] = (char)('1' + i);
    }
    out[len] = '\0';
}

void bookmarks_remap(const offsetSpan *spans, size_t count) {
    for (size_t mode = 0; mode < BOOKMARK_MODE_COUNT; ++mode) {
        for (size_t slot = 0; slot < BOOKMARK_COUNT; ++slot) {
            editorBookmark *mark = &global_cfg.bookmarks[mode].slots[slot];
            if (mark->valid && !addressing_remap(spans, count, &mark->cur_byte))
                *mark = (editorBookmark){0};
        }
    }
}
