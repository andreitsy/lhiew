#include "lhiew/types.h"
#include "file_state.h"
#include "lhiew/hex_edit.h"
#include "lhiew/architecture.h"
#include "lhiew/device.h"
#include "lhiew/disassembler.h"
#include "lhiew/editor.h"
#include "lhiew/executable.h"
#include "lhiew/file_buffer.h"
#include "lhiew/file_backup.h"
#include "lhiew/render.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Test builds substitute calls after system declarations, preserving libc's
   _FILE_OFFSET_BITS redirection of the real pread/pwrite entry points. */
#ifndef HEX_PWRITE
#define HEX_PWRITE pwrite
#else
ssize_t HEX_PWRITE(int fd, const void *buffer, size_t size, off_t offset);
#endif
#ifndef HEX_PREAD
#define HEX_PREAD pread
#else
ssize_t HEX_PREAD(int fd, void *buffer, size_t size, off_t offset);
#endif
#ifndef HEX_FSYNC
#define HEX_FSYNC fsync
#else
int HEX_FSYNC(int fd);
#endif
#ifndef HEX_FUTIMENS
#define HEX_FUTIMENS futimens
#else
int HEX_FUTIMENS(int fd, const struct timespec times[2]);
#endif
#ifndef HEX_REALLOC
#define HEX_REALLOC realloc
#else
void *HEX_REALLOC(void *pointer, size_t size);
#endif

typedef struct byteChange {
    size_t offset;
    uint8_t before;
    uint8_t after;
    int written;
} byteChange;

typedef struct undoEntry {
    size_t offset;
    uint8_t old_byte;
    uint8_t new_byte;
    uint64_t group_id;
} undoEntry;

static byteChange *changes;
static size_t change_count;
static size_t change_capacity;
static undoEntry *undo_stack;
static size_t undo_count;
static size_t undo_pos;
static size_t undo_capacity;
static uint64_t next_group_id;
static uint64_t open_group;         /* Zero unless hex_edit_group_begin() was called. */
static size_t open_group_start;
static int edit_fd = -1;
static int preview_only;
static int edit_is_block;
static int edit_is_real_blk;
static size_t edit_blk_size;
static struct stat baseline;
static struct timespec orig_mtim;
static int saved_in_session;
static char last_journal_path[DEVICE_JOURNAL_PATH_MAX];

static int validate_file(void) {
    struct stat current, named;
    if (edit_fd < 0 || !global_cfg.filename ||
        fstat(edit_fd, &current) != 0 || stat(global_cfg.filename, &named) != 0) {
        editor_set_status_message("Cannot access edited file: %s", strerror(errno));
        return 0;
    }
    if (edit_is_real_blk) {
        size_t cur_size = 0;
        if (!file_same_block_device(&baseline, &current) ||
            !file_same_block_device(&current, &named) ||
            !file_fd_size(edit_fd, &cur_size, NULL) ||
            cur_size != edit_blk_size) {
            editor_set_status_message("Block device changed externally; discard edits and reopen");
            return 0;
        }
        return 1;
    }
    if (!file_same_version(&baseline, &current) || !file_same_extent(&current, &named)) {
        editor_set_status_message("File changed externally; discard edits and reopen");
        return 0;
    }
    return 1;
}

int hex_edit_check_file(void) {
    return !global_cfg.editing || validate_file();
}

static void refresh_metadata(void) {
    int manual = global_cfg.architecture_manual;
    architectureSpec spec = {global_cfg.architecture, global_cfg.disassembler_mode,
                             global_cfg.big_endian};
    architecture_detect_file();
    if (manual) {
        global_cfg.architecture = spec.id;
        global_cfg.disassembler_mode = spec.x86_mode;
        global_cfg.big_endian = spec.big_endian;
        global_cfg.architecture_manual = 1;
    }
    executable_symbols_clear();
    switch_mode();
}

static int begin_editing(int preview) {
    if (global_cfg.editing)
        return 1;
    if (!global_cfg.fp || !global_cfg.filename || !global_cfg.num_bytes) {
        editor_set_status_message("Open a non-empty regular file to edit");
        return 0;
    }
    struct stat viewed, opened;
    if (fstat(fileno(global_cfg.fp), &viewed) != 0) {
        editor_set_status_message("Cannot inspect file: %s", strerror(errno));
        return 0;
    }
    size_t viewed_size = 0;
    int viewed_is_blk = 0;
    if (!file_fd_size(fileno(global_cfg.fp), &viewed_size, &viewed_is_blk) ||
        viewed_size != global_cfg.num_bytes) {
        editor_set_status_message("File size changed; reopen before editing");
        return 0;
    }
    int is_blk = viewed_is_blk || global_cfg.is_block_device;
    /* Respect an explicitly read-only file even when run with elevated rights. */
    if (!(viewed.st_mode & (S_IWUSR | S_IWGRP | S_IWOTH))) {
        editor_set_status_message("File is read-only");
        return 0;
    }
    if (is_blk && !preview && !global_cfg.device_write_confirmed) {
        editor_set_status_message("Block device editing requires confirmation");
        return 0;
    }
    int fd = open(global_cfg.filename, O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        editor_set_status_message("Cannot edit file: %s", strerror(errno));
        return 0;
    }
    size_t opened_size = 0;
    int opened_is_blk = 0;
    if (fstat(fd, &opened) != 0 ||
        !file_fd_size(fd, &opened_size, &opened_is_blk) ||
        opened_is_blk != viewed_is_blk ||
        opened_size != viewed_size ||
        (viewed_is_blk ? !file_same_block_device(&viewed, &opened)
                       : !file_same_version(&viewed, &opened))) {
        close(fd);
        editor_set_status_message("File changed; reopen before editing");
        return 0;
    }
    if (!is_blk) {
        if (!preview && !file_backup_ensure(global_cfg.filename, fd)) {
            int saved_errno = errno;
            close(fd);
            editor_set_status_message("Cannot create safe .backup: %s; editing refused",
                                      strerror(saved_errno));
            return 0;
        }
        struct stat after_backup, named;
        if (fstat(fd, &after_backup) != 0 || stat(global_cfg.filename, &named) != 0 ||
            !file_same_version(&opened, &after_backup) ||
            !file_same_extent(&after_backup, &named)) {
            close(fd);
            editor_set_status_message("File changed during backup; reopen before editing");
            return 0;
        }
    } else {
        struct stat named;
        if (stat(global_cfg.filename, &named) != 0 ||
            (viewed_is_blk ? !file_same_block_device(&opened, &named)
                           : !file_same_extent(&opened, &named))) {
            close(fd);
            editor_set_status_message("Device changed; reopen before editing");
            return 0;
        }
    }
    /* Read again from here on, so that no byte is older than the baseline. */
    file_refresh();
    edit_fd = fd;
    preview_only = preview;
    edit_is_block = is_blk;
    edit_is_real_blk = viewed_is_blk;
    edit_blk_size = opened_size;
    baseline = opened;
    orig_mtim = opened.st_mtim;
    saved_in_session = 0;
    last_journal_path[0] = '\0';
    global_cfg.editing = 1;
    global_cfg.edit_ascii = 0;
    global_cfg.edit_nibble = 0;
    editor_set_status_message(is_blk
        ? "Device edit (journaled): Tab hex/text, F9 save, Esc exit"
        : "Edit: Tab hex/text, F9 save, Esc keep time, F10 new time");
    return 1;
}

int hex_edit_begin(void) {
    return begin_editing(0);
}

int hex_edit_preview(void) {
    return begin_editing(1);
}

static size_t find_change(size_t offset) {
    size_t first = 0, last = change_count;
    while (first < last) {
        size_t middle = first + (last - first) / 2;
        if (changes[middle].offset < offset)
            first = middle + 1;
        else
            last = middle;
    }
    return first;
}

static int reserve_changes(size_t needed) {
    if (needed <= change_capacity)
        return 1;
    size_t limit = SIZE_MAX / sizeof(*changes);
    if (needed > limit) {
        editor_set_status_message("Too many pending edits");
        return 0;
    }
    size_t capacity = change_capacity ? change_capacity : 64;
    while (capacity < needed)
        capacity = capacity > limit / 2 ? limit : capacity * 2;
    byteChange *replacement = HEX_REALLOC(changes, capacity * sizeof(*changes));
    if (!replacement) {
        editor_set_status_message("Not enough memory for pending edits");
        return 0;
    }
    changes = replacement;
    change_capacity = capacity;
    return 1;
}

static int reserve_undo(size_t needed) {
    if (needed <= undo_capacity)
        return 1;
    size_t limit = SIZE_MAX / sizeof(*undo_stack);
    if (needed > limit) {
        editor_set_status_message("Undo history limit reached");
        return 0;
    }
    size_t capacity = undo_capacity ? undo_capacity : 64;
    while (capacity < needed)
        capacity = capacity > limit / 2 ? limit : capacity * 2;
    undoEntry *replacement = HEX_REALLOC(undo_stack, capacity * sizeof(*undo_stack));
    if (!replacement) {
        editor_set_status_message("Not enough memory for undo history");
        return 0;
    }
    undo_stack = replacement;
    undo_capacity = capacity;
    return 1;
}

static void push_undo_entry(size_t offset, uint8_t old_byte, uint8_t new_byte,
                            uint64_t group_id) {
    undo_stack[undo_pos++] = (undoEntry){offset, old_byte, new_byte, group_id};
    undo_count = undo_pos;
}

/* The group for the next edit: a new one, unless a caller holds one open. */
static uint64_t edit_group(void) {
    return open_group ? open_group : ++next_group_id;
}

void hex_edit_apply(size_t offset, uint8_t *bytes, size_t length) {
    for (size_t i = find_change(offset);
         i < change_count && changes[i].offset - offset < length; ++i)
        bytes[changes[i].offset - offset] = changes[i].after;
}

/* Put entries, whose offsets ascend, into the change records in one pass. saved
   holds the file's byte for each. The caller has reserved count more records, so
   this cannot fail. */
static void stage_entries(const undoEntry *entries, const uint8_t *saved, size_t count,
                          int undo) {
    if (!count)
        return;
    /* Open a gap of count records, then merge over it. The write position never
       passes the read position, because each entry adds at most one record. */
    size_t to = find_change(entries[0].offset);
    size_t from = to + count, end = change_count + count;
    memmove(changes + from, changes + to, (change_count - to) * sizeof(*changes));
    for (size_t i = 0; i < count; ++i) {
        size_t offset = entries[i].offset;
        uint8_t value = undo ? entries[i].old_byte : entries[i].new_byte;
        while (from < end && changes[from].offset < offset)
            changes[to++] = changes[from++];
        if (from < end && changes[from].offset == offset) {
            byteChange change = changes[from++];
            change.after = value;
            if (value != change.before || change.written)
                changes[to++] = change;
        } else if (value != saved[i]) {
            changes[to++] = (byteChange){offset, saved[i], value, 0};
        }
    }
    memmove(changes + to, changes + from, (end - from) * sizeof(*changes));
    change_count = to + (end - from);
    /* The entries may rename an import or a symbol. */
    executable_symbols_clear();
    disassembler_bytes_changed(entries[0].offset);
}

int hex_edit_set_byte(size_t offset, uint8_t value) {
    if (!global_cfg.editing || edit_fd < 0) {
        editor_set_status_message("Enter hex editing first");
        return 0;
    }
    if (offset >= global_cfg.num_bytes) {
        editor_set_status_message("End of file: overwrite existing bytes only");
        return 0;
    }
    uint8_t saved;
    if (!validate_file()) return 0;
    if (!file_read_saved(offset, &saved, 1)) {
        file_report_error();
        return 0;
    }
    uint8_t old_byte = saved;
    hex_edit_apply(offset, &old_byte, 1);
    if (old_byte == value)
        return 1;
    if (!reserve_changes(change_count + 1) || !reserve_undo(undo_pos + 1))
        return 0;
    push_undo_entry(offset, old_byte, value, edit_group());
    stage_entries(&undo_stack[undo_pos - 1], &saved, 1, 0);
    return 1;
}

int hex_edit_patch(const hexPatch *patches, size_t count) {
    if (!global_cfg.editing || edit_fd < 0 || !validate_file()) return 0;
    if (count && !patches) {
        editor_set_status_message("Missing edit spans");
        return 0;
    }
    size_t reserve = change_count;
    for (size_t i = 0; i < count; ++i) {
        const hexPatch *patch = &patches[i];
        if ((!patch->bytes && patch->length) || patch->offset > global_cfg.num_bytes ||
            patch->length > global_cfg.num_bytes - patch->offset ||
            patch->length > SIZE_MAX - reserve) {
            editor_set_status_message("Invalid edit span");
            return 0;
        }
        reserve += patch->length;
    }
    size_t length = reserve - change_count;
    if (!length)
        return 1;
    if (length > SIZE_MAX - undo_pos ||
        !reserve_changes(reserve) || !reserve_undo(undo_pos + length))
        return 0;
    size_t longest = 0;
    for (size_t i = 0; i < count; ++i)
        if (patches[i].length > longest)
            longest = patches[i].length;
    uint8_t *saved = malloc(length);
    uint8_t *current = malloc(longest);
    if (!saved || !current) {
        free(saved);
        free(current);
        editor_set_status_message("Not enough memory for pending edits");
        return 0;
    }
    /* All bounds, allocations and reads precede mutation. stage_entries cannot
       allocate or fail once the worst-case number of records has been reserved. */
    uint8_t *next = saved;
    for (size_t i = 0; i < count; next += patches[i++].length) {
        if (!file_read_saved(patches[i].offset, next, patches[i].length)) {
            file_report_error();
            free(saved);
            free(current);
            return 0;
        }
    }
    uint64_t group = edit_group();
    next = saved;
    for (size_t i = 0; i < count; next += patches[i++].length) {
        const hexPatch *patch = &patches[i];
        if (!patch->length)
            continue;
        memcpy(current, next, patch->length);
        hex_edit_apply(patch->offset, current, patch->length);
        /* Keep the saved byte of each changed position, in step with its entry. */
        size_t first = undo_pos, changed = 0;
        for (size_t j = 0; j < patch->length; ++j) {
            if (current[j] == patch->bytes[j])
                continue;
            push_undo_entry(patch->offset + j, current[j], patch->bytes[j], group);
            next[changed++] = next[j];
        }
        stage_entries(&undo_stack[first], next, changed, 0);
    }
    free(saved);
    free(current);
    return 1;
}

static int write_device_rollback_journal(void) {
    /* Coalesce pending byte writes into contiguous original-byte spans. */
    const size_t max_run = 16u * 1024u * 1024u;
    size_t run_count = 0;
    for (size_t i = 0; i < change_count; ) {
        if (changes[i].before == changes[i].after) {
            i++;
            continue;
        }
        size_t j = i + 1;
        while (j < change_count &&
               changes[j].before != changes[j].after &&
               changes[j].offset == changes[j - 1].offset + 1 &&
               j - i < max_run) {
            j++;
        }
        run_count++;
        i = j;
    }
    if (!run_count)
        return 1;

    deviceRollbackJournal journal = {0};
    journal.device_size = (uint64_t)global_cfg.num_bytes;
    journal.rdev = edit_is_real_blk ? (uint64_t)baseline.st_rdev : 0;
    snprintf(journal.device_path, sizeof(journal.device_path), "%s",
             global_cfg.filename ? global_cfg.filename : "");
    journal.records = calloc(run_count, sizeof(*journal.records));
    if (!journal.records) {
        errno = ENOMEM;
        return 0;
    }

    size_t r = 0;
    for (size_t i = 0; i < change_count; ) {
        if (changes[i].before == changes[i].after) {
            i++;
            continue;
        }
        size_t j = i + 1;
        while (j < change_count &&
               changes[j].before != changes[j].after &&
               changes[j].offset == changes[j - 1].offset + 1 &&
               j - i < max_run) {
            j++;
        }
        size_t len = j - i;
        uint8_t *orig = malloc(len), *written = malloc(len);
        if (!orig || !written) {
            free(orig);
            free(written);
            device_journal_free(&journal);
            errno = ENOMEM;
            return 0;
        }
        for (size_t k = 0; k < len; ++k) {
            orig[k] = changes[i + k].before;
            written[k] = changes[i + k].after;
        }
        journal.records[r++] = (deviceRollbackRecord){
            .offset = (uint64_t)changes[i].offset,
            .length = (uint32_t)len,
            .original_bytes = orig,
            .written_bytes = written,
        };
        journal.record_count = r;
        i = j;
    }

    char jpath[DEVICE_JOURNAL_PATH_MAX];
    int ok = device_journal_default_path(global_cfg.filename, jpath, sizeof(jpath)) &&
             device_journal_write(jpath, &journal);
    int err = errno;
    device_journal_free(&journal);
    if (!ok) {
        errno = err;
        return 0;
    }
    snprintf(last_journal_path, sizeof(last_journal_path), "%s", jpath);
    return 1;
}

static int save_error(int error) {
    /* Keep each record, including successful writes, until fsync succeeds. Its
       before value now records the bytes our writes actually put on disk, so a
       retry can validate them. Reloading cannot roll back these disk writes. */
    struct stat current;
    if (fstat(edit_fd, &current) == 0 &&
        (edit_is_real_blk ? file_same_block_device(&baseline, &current)
                          : file_same_extent(&baseline, &current)))
        baseline = current;
    editor_set_status_message("Save failed: %s; disk may be partly written", strerror(error));
    return 0;
}

int hex_edit_save(void) {
    if (!global_cfg.editing || edit_fd < 0) {
        editor_set_status_message("Enter hex editing first");
        return 0;
    }
    if (preview_only) {
        editor_set_status_message("Preview only; changes cannot be saved");
        return 0;
    }
    if (!validate_file())
        return 0;
    if (!change_count) {
        editor_set_status_message("No pending changes");
        return 1;
    }
    /* Check all expected bytes before the first write. The timestamp check also
       detects unrelated changes; this is conflict detection, not file locking. */
    for (size_t i = 0; i < change_count; ++i) {
        uint8_t actual;
        ssize_t count;
        do {
            count = HEX_PREAD(edit_fd, &actual, 1, (off_t)changes[i].offset);
        } while (count < 0 && errno == EINTR);
        if (count != 1) {
            editor_set_status_message("Cannot verify edited bytes: %s",
                                      strerror(count < 0 ? errno : EIO));
            return 0;
        }
        if (actual != changes[i].before) {
            editor_set_status_message("File changed externally; discard edits and reopen");
            return 0;
        }
    }
    if (!validate_file())
        return 0;
    if (edit_is_block && !write_device_rollback_journal()) {
        editor_set_status_message("Cannot write rollback journal: %s; device unchanged",
                                  strerror(errno));
        return 0;
    }
    for (size_t i = 0; i < change_count; ++i) {
        byteChange *change = &changes[i];
        if (change->before == change->after)
            continue;
        ssize_t count;
        do {
            count = HEX_PWRITE(edit_fd, &change->after, 1, (off_t)change->offset);
        } while (count < 0 && errno == EINTR);
        if (count != 1)
            return save_error(count < 0 ? errno : EIO);
        change->before = change->after;
        change->written = 1;
    }
    int result;
    do {
        result = HEX_FSYNC(edit_fd);
    } while (result < 0 && errno == EINTR);
    if (result < 0)
        return save_error(errno);
    struct stat current;
    if (fstat(edit_fd, &current) != 0)
        return save_error(errno);
    if (edit_is_real_blk) {
        size_t cur_size = 0;
        if (!file_same_block_device(&baseline, &current) ||
            !file_fd_size(edit_fd, &cur_size, NULL) ||
            cur_size != edit_blk_size) {
            editor_set_status_message("Block device changed during save; pending edits retained");
            return 0;
        }
    } else if (!file_same_extent(&baseline, &current)) {
        editor_set_status_message("File changed during save; pending edits retained");
        return 0;
    }
    size_t saved_count = change_count;
    baseline = current;
    change_count = 0;
    if (saved_count > 0)
        saved_in_session = 1;
    if (!global_cfg.save_edit_undo) {
        undo_pos = 0;
        undo_count = 0;
    }
    file_refresh();
    refresh_metadata();
    if (edit_is_block) {
        editor_set_status_message("Saved %zu byte%s; original bytes in %s",
                                  saved_count, saved_count == 1 ? "" : "s",
                                  last_journal_path);
    } else {
        editor_set_status_message("Saved %zu byte%s",
                                  saved_count, saved_count == 1 ? "" : "s");
    }
    return 1;
}

int hex_edit_leave(int update_mtime) {
    if (!global_cfg.editing)
        return 1;
    if (!edit_is_block && !preview_only && saved_in_session) {
        if (!validate_file())
            return 0;
        const struct timespec ts[2] = {
            {0, UTIME_OMIT},
            update_mtime ? (struct timespec){0, UTIME_NOW} : orig_mtim,
        };
        if (HEX_FUTIMENS(edit_fd, ts) != 0) {
            editor_set_status_message("Cannot update file timestamp: %s", strerror(errno));
            return 0;
        }
        struct stat current;
        if (fstat(edit_fd, &current) == 0)
            baseline = current;
    }
    hex_edit_cancel();
    return !global_cfg.editing;
}

void hex_edit_cancel(void) {
    if (!global_cfg.editing)
        return;
    if (!reload_file_in_editor()) {
        editor_set_status_message("Cannot reload file: %s", strerror(errno));
        return;
    }
    close(edit_fd);
    edit_fd = -1;
    edit_is_block = 0;
    edit_is_real_blk = 0;
    edit_blk_size = 0;
    saved_in_session = 0;
    orig_mtim = (struct timespec){0};
    free(changes);
    changes = NULL;
    change_count = 0;
    change_capacity = 0;
    free(undo_stack);
    undo_stack = NULL;
    undo_count = 0;
    undo_pos = 0;
    undo_capacity = 0;
    next_group_id = 0;
    open_group = 0;
    global_cfg.editing = 0;
    global_cfg.edit_ascii = 0;
    global_cfg.edit_nibble = 0;
    global_cfg.edit_from_disasm = 0;
    global_cfg.asm_prompt = 0;
    global_cfg.device_write_confirmed = 0;
    refresh_metadata();
    editor_set_status_message("Edit closed; showing current file contents");
}

size_t hex_edit_dirty_count(void) {
    return change_count;
}

const char *hex_edit_last_journal_path(void) {
    return last_journal_path[0] ? last_journal_path : NULL;
}

static int apply_undo_range(size_t start, size_t end, int is_undo) {
    size_t len = end - start;
    if (len > SIZE_MAX - change_count || !reserve_changes(change_count + len))
        return 0;
    uint8_t single = 0;
    uint8_t *saved = len == 1 ? &single : malloc(len);
    if (!saved) {
        editor_set_status_message("Not enough memory for undo");
        return 0;
    }
    for (size_t i = 0; i < len; ++i) {
        if (!file_read_saved(undo_stack[start + i].offset, &saved[i], 1)) {
            file_report_error();
            if (len > 1)
                free(saved);
            return 0;
        }
    }
    /* Later edits in a group take precedence, so go through its ascending runs in
       order, backwards for an undo. */
    const undoEntry *entries = &undo_stack[start];
    if (is_undo) {
        for (size_t last = len; last;) {
            size_t first = last - 1;
            while (first && entries[first - 1].offset < entries[first].offset)
                first--;
            stage_entries(entries + first, saved + first, last - first, 1);
            last = first;
        }
        undo_pos = start;
        global_cfg.cur_byte = undo_stack[start].offset;
    } else {
        for (size_t first = 0; first < len;) {
            size_t last = first + 1;
            while (last < len && entries[last - 1].offset < entries[last].offset)
                last++;
            stage_entries(entries + first, saved + first, last - first, 0);
            first = last;
        }
        undo_pos = end;
        global_cfg.cur_byte = undo_stack[end - 1].offset;
    }
    if (len > 1)
        free(saved);
    global_cfg.edit_nibble = 0;
    switch_mode();
    editor_set_status_message("%s %zu byte%s", is_undo ? "Undid" : "Redid",
                              len, len == 1 ? "" : "s");
    return 1;
}

void hex_edit_group_begin(void) {
    open_group = ++next_group_id;
    open_group_start = undo_pos;
}

int hex_edit_group_end(int keep) {
    size_t first = open_group_start;
    open_group = 0;
    if (keep || undo_pos == first)
        return 1;
    size_t cursor = global_cfg.cur_byte;
    if (!apply_undo_range(first, undo_pos, 1))
        return 0;
    undo_count = undo_pos;
    global_cfg.cur_byte = cursor;
    switch_mode();
    return 1;
}

int hex_edit_undo(void) {
    if (!global_cfg.editing || edit_fd < 0) {
        editor_set_status_message("Enter hex editing first");
        return 0;
    }
    if (!undo_pos) {
        editor_set_status_message("Nothing to undo");
        return 0;
    }
    if (!validate_file())
        return 0;
    uint64_t group = undo_stack[undo_pos - 1].group_id;
    size_t start = undo_pos - 1;
    while (start > 0 && undo_stack[start - 1].group_id == group)
        start--;
    return apply_undo_range(start, undo_pos, 1);
}

int hex_edit_redo(void) {
    if (!global_cfg.editing || edit_fd < 0) {
        editor_set_status_message("Enter hex editing first");
        return 0;
    }
    if (undo_pos >= undo_count) {
        editor_set_status_message("Nothing to redo");
        return 0;
    }
    if (!validate_file())
        return 0;
    uint64_t group = undo_stack[undo_pos].group_id;
    size_t end = undo_pos + 1;
    while (end < undo_count && undo_stack[end].group_id == group)
        end++;
    return apply_undo_range(undo_pos, end, 0);
}

static size_t count_groups(size_t start, size_t end) {
    size_t groups = 0;
    uint64_t last = 0;
    for (size_t i = start; i < end; ++i) {
        if (i == start || undo_stack[i].group_id != last) {
            groups++;
            last = undo_stack[i].group_id;
        }
    }
    return groups;
}

size_t hex_edit_undo_count(void) {
    return count_groups(0, undo_pos);
}

size_t hex_edit_redo_count(void) {
    return count_groups(undo_pos, undo_count);
}
