#include "lhiew/types.h"
#include "lhiew/editor.h"
#include "lhiew/addressing.h"
#include "lhiew/analysis.h"
#include "lhiew/architecture.h"
#include "lhiew/color_markers.h"
#include "lhiew/crypt.h"
#include "lhiew/device.h"
#include "lhiew/disassembler.h"
#include "lhiew/executable.h"
#include "lhiew/macros.h"
#include "lhiew/names.h"
#include "lhiew/plugin.h"
#include "lhiew/render.h"
#include "lhiew/terminal.h"
#include "lhiew/text_layout.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

/* From this width a row of 16 bytes still fits beside a full offset below 1 TiB. */
#define OFFSET_64_GUTTER_MIN_COLS 80

static int virtual_addresses;

static int gutter_region_max_visit(const binaryRegion *region, void *ctx) {
    uint64_t *max_val = ctx;
    uint64_t start = region->address;
    uint64_t span = region->size ? (uint64_t)(region->size - 1) : 0;
    uint64_t end = region->address <= UINT64_MAX - span
        ? region->address + span : UINT64_MAX;
    if (global_cfg.has_rebase) {
        start += (uint64_t)global_cfg.rebase_delta;
        end += (uint64_t)global_cfg.rebase_delta;
    }
    if (start > *max_val)
        *max_val = start;
    if (end > *max_val)
        *max_val = end;
    return 1;
}

static uint64_t max_gutter_value(void) {
    if (!virtual_addresses)
        return (uint64_t)global_cfg.num_bytes;
    uint64_t max_val = 0;
    uint64_t addr = 0;
    if (addressing_offset_to_local(0, &addr) && addr > max_val)
        max_val = addr;
    size_t last = global_cfg.num_bytes ? global_cfg.num_bytes - 1 : 0;
    if (addressing_offset_to_local(last, &addr) && addr > max_val)
        max_val = addr;
    if (addressing_offset_to_local(global_cfg.num_bytes, &addr) && addr > max_val)
        max_val = addr;
    if (addressing_offset_to_local(global_cfg.cur_byte, &addr) && addr > max_val)
        max_val = addr;
    architecture_enum_regions(gutter_region_max_visit, &max_val);
    const binaryInfo *info = architecture_binary_info();
    if (info && info->image_base) {
        uint64_t base_end = info->image_base <= UINT64_MAX - (uint64_t)global_cfg.num_bytes
            ? info->image_base + (uint64_t)global_cfg.num_bytes : UINT64_MAX;
        if (global_cfg.has_rebase)
            base_end += (uint64_t)global_cfg.rebase_delta;
        if (base_end > max_val)
            max_val = base_end;
    }
    return max_val;
}

static size_t offset_high_digits(uint64_t value) {
    uint64_t high = value >> 32;
    size_t digits = 1;
    while (high >= 16) {
        high /= 16;
        digits++;
    }
    return digits;
}

int editor_virtual_addresses(void) {
    return virtual_addresses;
}

void editor_set_virtual_addresses(int enabled) {
    virtual_addresses = enabled != 0;
    switch_mode();
}

void editor_toggle_virtual_addresses(void) {
    virtual_addresses = !virtual_addresses;
    switch_mode();
    editor_set_status_message(virtual_addresses
                              ? "Gutter: virtual addresses"
                              : "Gutter: file offsets");
}

size_t editor_offset_width(void) {
    uint64_t max_val = max_gutter_value();
    if (max_val <= UINT32_MAX ||
        (!global_cfg.full_offsets && global_cfg.screencols < OFFSET_64_GUTTER_MIN_COLS))
        return 8;
    return offset_high_digits(max_val) + 9;
}

size_t editor_format_offset(char *buf, size_t buf_size, size_t offset, int full) {
    if (!buf || !buf_size)
        return 0;
    uint64_t value = (uint64_t)offset;
    int written;
    if ((uint64_t)global_cfg.num_bytes > UINT32_MAX) {
        if (full || global_cfg.full_offsets ||
            global_cfg.screencols >= OFFSET_64_GUTTER_MIN_COLS) {
            size_t high_width = offset_high_digits((uint64_t)global_cfg.num_bytes);
            uint32_t high = (uint32_t)(value >> 32);
            uint32_t low = (uint32_t)(value & UINT32_MAX);
            written = snprintf(buf, buf_size, "%0*" PRIx32 "'%08" PRIx32,
                               (int)high_width, high, low);
        } else {
            uint32_t low = (uint32_t)(value & UINT32_MAX);
            written = snprintf(buf, buf_size, "%08" PRIx32, low);
        }
    } else {
        written = snprintf(buf, buf_size, "%08zx", offset);
    }
    if (written < 0) {
        buf[0] = '\0';
        return 0;
    }
    return (size_t)written < buf_size ? (size_t)written : buf_size - 1;
}

size_t editor_format_gutter(char *buf, size_t buf_size, size_t offset) {
    if (!virtual_addresses)
        return editor_format_offset(buf, buf_size, offset, 0);
    if (!buf || !buf_size)
        return 0;
    uint64_t addr = (uint64_t)offset;
    (void)addressing_offset_to_local(offset, &addr);
    uint64_t max_val = max_gutter_value();
    int written;
    if (max_val > UINT32_MAX &&
        (global_cfg.full_offsets ||
         global_cfg.screencols >= OFFSET_64_GUTTER_MIN_COLS)) {
        size_t high_width = offset_high_digits(max_val);
        uint32_t high = (uint32_t)(addr >> 32);
        uint32_t low = (uint32_t)(addr & UINT32_MAX);
        written = snprintf(buf, buf_size, "%0*" PRIx32 "'%08" PRIx32,
                           (int)high_width, high, low);
    } else {
        uint32_t low = (uint32_t)(addr & UINT32_MAX);
        written = snprintf(buf, buf_size, "%08" PRIx32, low);
    }
    if (written < 0) {
        buf[0] = '\0';
        return 0;
    }
    return (size_t)written < buf_size ? (size_t)written : buf_size - 1;
}

/* Put the cursor in the middle row, as disassemble_block() does. Near the start of the
   file there are too few rows above it, and the screen shows the first one. */
static void center_cursor_row(void) {
    size_t above = global_cfg.screenrows / 2;
    if (global_cfg.mode == TEXT_MODE && text_rows_vary())
        global_cfg.rowoff = text_row_above(text_row_start(global_cfg.cur_byte), above);
    else
        global_cfg.rowoff = global_cfg.cy > above ? global_cfg.cy - above : 0;
}

void switch_mode(void) {
    size_t old_width = global_cfg.cur_screencols;
    size_t width = global_cfg.screencols;
    if (global_cfg.mode == HEX_MODE) {
        /* Offset, two spaces, hex triplets, " |", ASCII, and closing '|'. */
        size_t overhead = editor_offset_width() + 5;
        width = width > overhead ? (width - overhead) / 4 : 1;
        if (width >= 4)
            width -= width % 4;
    } else if (global_cfg.mode == TEXT_MODE && text_rows_vary()) {
        width = 1;                   /* Rows are then counted in bytes. */
    }
    global_cfg.cur_screencols = width ? width : 1;
    if (global_cfg.cur_byte > global_cfg.num_bytes)
        global_cfg.cur_byte = global_cfg.num_bytes;
    if (old_width && old_width != global_cfg.cur_screencols) {
        size_t first_byte = global_cfg.rowoff > global_cfg.num_bytes / old_width
            ? global_cfg.num_bytes : global_cfg.rowoff * old_width;
        global_cfg.rowoff = first_byte / global_cfg.cur_screencols;
    }
    global_cfg.cy = global_cfg.cur_byte / global_cfg.cur_screencols;
    global_cfg.cx = global_cfg.cur_byte % global_cfg.cur_screencols;
    size_t last_row = global_cfg.num_bytes / global_cfg.cur_screencols;
    global_cfg.numrows = global_cfg.num_bytes ? last_row + (last_row < SIZE_MAX) : 0;
    /* Rows of another view hold other bytes, so its first row says nothing here. */
    if (global_cfg.mode != global_cfg.rowoff_mode && global_cfg.screenrows) {
        center_cursor_row();
        global_cfg.rowoff_mode = global_cfg.mode;
    }
}

void editor_resize(size_t rows, size_t cols) {
    size_t content_rows = rows > 2 ? rows - 2 : 0;
    if (content_rows != global_cfg.screenrows ||
        (content_rows && !global_cfg.disassembler_buffer)) {
        if (content_rows) {
            size_t old_rows = global_cfg.disassembler_buffer ? global_cfg.screenrows : 0;
            disassemblerRow *buffer = realloc(global_cfg.disassembler_buffer,
                                              content_rows * sizeof(*buffer));
            if (!buffer)
                die_safely("resize disassembler buffer");
            if (content_rows > old_rows) {
                memset(buffer + old_rows, 0,
                       (content_rows - old_rows) * sizeof(*buffer));
            }
            global_cfg.disassembler_buffer = buffer;
        } else {
            free_disassembler_buffer();
            global_cfg.disassembler_buffer = NULL;
        }
    }
    global_cfg.terminal_rows = rows;
    global_cfg.screenrows = content_rows;
    global_cfg.screencols = cols;
    global_cfg.window_too_small = cols < SCREENCOLS_MIN || rows < SCREENROWS_MIN;
    switch_mode();
}

int editor_update_window_size(void) {
    /* Poll ioctl only: cursor-position queries can consume ordinary keypresses. */
    struct winsize ws;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == -1 &&
        ioctl(STDIN_FILENO, TIOCGWINSZ, &ws) == -1)
        return 0;
    if (ws.ws_row == global_cfg.terminal_rows && ws.ws_col == global_cfg.screencols)
        return 0;
    editor_resize(ws.ws_row, ws.ws_col);
    return 1;
}

void init_editor(size_t rows, size_t cols) {
    /* Raw mode was enabled before initialization; retain its restoration data. */
    global_cfg = (editorConfig){
        .disassembler_mode = MODE_LONG_COMPAT_32,
        .default_x86_mode = MODE_LONG_COMPAT_32,
        .architecture = ARCH_X86,
        .mode = TEXT_MODE,
        .executable_imports = 1,
        .strings_min_length = STRINGS_MIN_LENGTH_DEFAULT,
        .text_ending = TEXT_ENDING_AUTO,
        .text_unwrapped_rows = TEXT_ROWS_FIXED,
        .text_tab_size = TEXT_TAB_SIZE_DEFAULT,
        .cur_screencols = 1,
        .orig_termios = global_cfg.orig_termios,
    };
    virtual_addresses = 0;
    color_markers_clear();
    names_clear();
    macros_reset();
    crypt_viewer_reset();
    plugin_unload_all();
    device_menu_close();
    analysis_reset_file_state();
    executable_fixups_clear();
    editor_resize(rows, cols);
    atexit(free_disassembler_buffer);
}
