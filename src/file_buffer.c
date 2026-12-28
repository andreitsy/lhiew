#include "lhiew/types.h"
#include "lhiew/file_buffer.h"
#include "file_state.h"
#include "lhiew/addressing.h"
#include "lhiew/analysis.h"
#include "lhiew/architecture.h"
#include "lhiew/block.h"
#include "lhiew/bookmarks.h"
#include "lhiew/color_markers.h"
#include "lhiew/executable.h"
#include "lhiew/hex_edit.h"
#include "lhiew/names.h"
#include "lhiew/text_layout.h"
#include "lhiew/render.h"
#include "lhiew/terminal.h"
#include "byte_reader.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __linux__
#include <linux/fs.h>
#include <sys/ioctl.h>
#endif

/* The test build injects read failures. */
#ifndef FILE_PREAD
#define FILE_PREAD pread
#else
ssize_t FILE_PREAD(int fd, void *buffer, size_t size, off_t offset);
#endif

#define WINDOW_SIZE  (64 * 1024)
#define SECTOR_SIZE  4096
/* Several, because a header table and the code it describes are read in turn. */
#define WINDOW_COUNT 16

typedef struct fileWindow {
    size_t start;
    size_t length;               /* Zero while unused. */
    uint64_t used;               /* When it was last needed, to replace the oldest. */
    uint8_t bytes[WINDOW_SIZE];  /* As in the file, without pending edits. */
} fileWindow;

static fileWindow windows[WINDOW_COUNT];
static fileWindow *latest = windows;
static uint64_t reads;
/* The last sector that failed. Rows are read byte by byte, and retrying a bad disk
   for each one would take minutes. */
static size_t bad_sector = SIZE_MAX;
static int bad_sector_error;     /* Its errno. */
static int read_error;           /* errno of the first failed read, or zero. */
static size_t read_error_offset;

static int file_size(int fd, const struct stat *st, size_t *size, int *is_block) {
    if (S_ISREG(st->st_mode)) {
        if (st->st_size < 0 || (uintmax_t)st->st_size > SIZE_MAX) {
            errno = EOVERFLOW;
            return 0;
        }
        *size = (size_t)st->st_size;
        if (is_block)
            *is_block = 0;
        return 1;
    }
#if defined(__linux__) && defined(BLKGETSIZE64)
    if (S_ISBLK(st->st_mode)) {
        if (fd < 0) {
            errno = EBADF;
            return 0;
        }
        uint64_t bytes = 0;
        if (ioctl(fd, BLKGETSIZE64, &bytes) != 0)
            return 0;
        if (bytes > (uint64_t)SIZE_MAX) {
            errno = EOVERFLOW;
            return 0;
        }
        *size = (size_t)bytes;
        if (is_block)
            *is_block = 1;
        return 1;
    }
#else
    (void)fd;
#endif
    errno = EINVAL;
    return 0;
}

int file_fd_size(int fd, size_t *size, int *is_block) {
    struct stat st;
    if (fd < 0 || !size) {
        errno = fd < 0 ? EBADF : EINVAL;
        return 0;
    }
    return fstat(fd, &st) == 0 && file_size(fd, &st, size, is_block);
}

static int stream_size(FILE *stream, size_t *size, int *is_block) {
    if (!stream) {
        errno = EBADF;
        return 0;
    }
    return file_fd_size(fileno(stream), size, is_block);
}

void file_refresh(void) {
    for (size_t i = 0; i < WINDOW_COUNT; ++i)
        windows[i].length = 0;
    bad_sector = SIZE_MAX;
    read_error = 0;
}

int file_report_error(void) {
    if (!read_error)
        return 0;
    editor_set_status_message("Cannot read offset %zx: %s", read_error_offset,
                              read_error == ENODATA ? "the file ends before it"
                                                    : strerror(read_error));
    return 1;
}

/* Read up to length bytes and return how many there were before the end or an
   error, which leaves errno set. */
static size_t read_disk(size_t offset, uint8_t *bytes, size_t length) {
    size_t done = 0;
    if (!global_cfg.fp) {
        errno = EBADF;
        return 0;
    }
    while (done < length) {
        ssize_t count = FILE_PREAD(fileno(global_cfg.fp), bytes + done, length - done,
                                   (off_t)(offset + done));
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0) {
            if (!count)
                errno = ENODATA;
            break;
        }
        done += (size_t)count;
    }
    return done;
}

static int window_holds(const fileWindow *window, size_t offset) {
    return offset >= window->start && offset - window->start < window->length;
}

/* Keep the error of a byte in bad_sector, unless there was one before. */
static const fileWindow *unreadable(size_t offset) {
    if (!read_error) {
        read_error = bad_sector_error;
        read_error_offset = offset;
    }
    return NULL;
}

/* The window holding offset, read if necessary; NULL if that byte is unreadable. */
static const fileWindow *window_at(size_t offset) {
    if (window_holds(latest, offset))
        return latest;
    fileWindow *oldest = windows;
    for (size_t i = 0; i < WINDOW_COUNT; ++i) {
        if (window_holds(&windows[i], offset)) {
            latest = &windows[i];
            latest->used = ++reads;
            return latest;
        }
        if (windows[i].used < oldest->used)
            oldest = &windows[i];
    }
    if (offset / SECTOR_SIZE == bad_sector)
        return unreadable(offset);
    latest = oldest;
    latest->used = ++reads;
    /* An unreadable sector must not hide the rest of its window. */
    for (size_t align = WINDOW_SIZE; align >= SECTOR_SIZE; align /= WINDOW_SIZE / SECTOR_SIZE) {
        latest->start = offset - offset % align;
        size_t left = global_cfg.num_bytes - latest->start;
        latest->length = read_disk(latest->start, latest->bytes,
                                   left < WINDOW_SIZE ? left : WINDOW_SIZE);
        if (window_holds(latest, offset))
            return latest;
    }
    bad_sector_error = errno;
    bad_sector = offset / SECTOR_SIZE;
    return unreadable(offset);
}

int file_read_saved(size_t offset, void *bytes, size_t length) {
    uint8_t *to = bytes;
    int readable = byte_span(global_cfg.num_bytes, offset, length);
    /* Large spans, as searches read, need no copy in a window. */
    if (readable && length >= WINDOW_SIZE && read_disk(offset, to, length) == length)
        return 1;
    while (readable && length) {
        const fileWindow *window = window_at(offset);
        if (!window) {
            readable = 0;
            break;
        }
        size_t within = offset - window->start;
        size_t count = window->length - within < length ? window->length - within : length;
        memcpy(to, window->bytes + within, count);
        to += count;
        offset += count;
        length -= count;
    }
    if (!readable)
        memset(to, 0, length);
    return readable;
}

int file_read(size_t offset, void *bytes, size_t length) {
    int readable = file_read_saved(offset, bytes, length);
    hex_edit_apply(offset, bytes, length);
    return readable;
}

uint8_t file_byte(size_t offset) {
    uint8_t byte;
    file_read(offset, &byte, 1);
    return byte;
}

byteSource file_source(void) {
    return (byteSource){.size = global_cfg.num_bytes, .read = file_read};
}

static int file_read_optional(size_t offset, void *bytes, size_t length) {
    int error = read_error;
    size_t error_offset = read_error_offset;
    int readable = file_read(offset, bytes, length);
    read_error = error;
    read_error_offset = error_offset;
    return readable;
}

byteSource file_source_optional(void) {
    return (byteSource){.size = global_cfg.num_bytes, .read = file_read_optional};
}

int file_is_open_file(const char *path) {
    struct stat open_file_state, named;
    return global_cfg.fp && fstat(fileno(global_cfg.fp), &open_file_state) == 0 &&
           stat(path, &named) == 0 && file_same_inode(&open_file_state, &named);
}

int reload_file_in_editor(void) {
    size_t size;
    int is_block = 0;
    if (!stream_size(global_cfg.fp, &size, &is_block))
        return 0;
    global_cfg.num_bytes = size;
    global_cfg.is_block_device = is_block;
    global_cfg.binary_detected = 0;
    file_refresh();
    executable_fixups_refresh();
    executable_symbols_clear();
    return 1;
}

int open_file(const char *filename) {
    struct stat st;
    size_t size = 0;
    int is_block = 0;
    /* Opening a FIFO would wait for a writer, so refuse non-regular/non-block beforehand. */
    if (stat(filename, &st) != 0)
        return 0;
    if (!S_ISREG(st.st_mode)
#if defined(__linux__) && defined(BLKGETSIZE64)
        && !S_ISBLK(st.st_mode)
#endif
    ) {
        errno = EINVAL;
        return 0;
    }
    if (S_ISREG(st.st_mode) && !file_size(-1, &st, &size, &is_block))
        return 0;
    char *name = strdup(filename);
    FILE *stream = name ? fopen(filename, "rb") : NULL;
    if (!stream || !stream_size(stream, &size, &is_block)) {
        int error = errno;
        if (stream)
            fclose(stream);
        free(name);
        errno = error;
        return 0;
    }
    if (global_cfg.fp)
        fclose(global_cfg.fp);
    free(global_cfg.filename);
    global_cfg.filename = name;
    global_cfg.fp = stream;
    global_cfg.num_bytes = size;
    global_cfg.is_block_device = is_block;
    global_cfg.device_write_confirmed = 0;
    global_cfg.device_write_prompt = 0;
    global_cfg.prefer_mz_header = 0;
    global_cfg.disasm_sync_active = 0;
    global_cfg.jump_stack_count = 0;
    global_cfg.macho_slice = 0;
    global_cfg.macho_slice_selected = 0;
    block_clear();
    bookmarks_clear_all();
    color_markers_clear();
    names_clear();
    executable_symbols_clear();
    addressing_reset_file_state();
    analysis_reset_file_state();
    file_refresh();
    text_layout_detect_file();
    size_t width = global_cfg.cur_screencols ? global_cfg.cur_screencols : 1;
    global_cfg.numrows = size ? size / width + 1 : 0;
    architecture_detect_file();
    architecture_report_archive();
    executable_fixups_refresh();
    /* Names can use addresses, which need the detected format. */
    color_markers_load(NULL);
    names_load_file(NULL);
    return 1;
}

void open_file_to_view(const char *filename) {
    if (!open_file(filename))
        die_safely(errno == EINVAL ? "Not a regular file or block device" : filename);
}
