#include "lhiew/types.h"
#include "lhiew/render.h"
#include "lhiew/addressing.h"
#include "lhiew/analysis.h"
#include "lhiew/architecture.h"
#include "lhiew/assembler.h"
#include "lhiew/block.h"
#include "lhiew/block_ops.h"
#include "lhiew/bookmarks.h"
#include "lhiew/calc.h"
#include "lhiew/color_markers.h"
#include "lhiew/device.h"
#include "lhiew/disassembler.h"
#include "lhiew/editor.h"
#include "lhiew/executable.h"
#include "lhiew/executable_browser.h"
#include "lhiew/file_buffer.h"
#include "lhiew/help.h"
#include "lhiew/hex_edit.h"
#include "lhiew/macros.h"
#include "lhiew/names.h"
#include "lhiew/plugin.h"
#include "lhiew/search.h"
#include "lhiew/strings.h"
#include "lhiew/terminal.h"
#include "lhiew/xlat.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static void append_spaces(append_buffer *ab, size_t count) {
    static const char spaces[] = "                                                                ";
    while (count) {
        size_t len = count < sizeof(spaces) - 1 ? count : sizeof(spaces) - 1;
        append_to_buffer(ab, spaces, len);
        count -= len;
    }
}

/* Render one terminal cell per byte, regardless of locale or file contents. */
static char printable_byte(uint8_t byte) {
    if (byte >= 32 && byte < 127)
        return (char)byte;
    if (byte < 32 || byte == 127)
        return byte <= 26 ? '.' : '@';
    return '?';
}

static void append_clipped(append_buffer *ab, const char *text, size_t len,
                           size_t width, int mark_truncation) {
    size_t count = len < width ? len : width;
    for (size_t i = 0; i < count; ++i) {
        char byte = mark_truncation && len > width && i + 1 == width
            ? '~' : printable_byte((uint8_t)text[i]);
        append_to_buffer(ab, &byte, 1);
    }
}

static void append_position(append_buffer *ab, size_t row, size_t col) {
    char position[64];
    int len = snprintf(position, sizeof(position), "\x1b[%zu;%zuH", row, col);
    append_to_buffer(ab, position, (size_t)len);
}

static int block_overlaps(size_t start, size_t end) {
    size_t bstart = 0, bend = 0;
    return start < end && block_bounds(&bstart, &bend) && start <= bend && bstart < end;
}

static void append_styled(append_buffer *ab, const char *text, size_t length,
                          int selected, int blocked, uint8_t color, int fixup) {
    int styled = 1;
    if (selected && blocked) {
        append_to_buffer(ab, "\x1b[1;7;36m", 9);
    } else if (selected) {
        append_to_buffer(ab, "\x1b[7m", 4);
    } else if (blocked) {
        append_to_buffer(ab, "\x1b[44;97m", 8);
    } else if (color) {
        char seq[24];
        size_t seq_len = color_markers_ansi(color, seq, sizeof(seq));
        if (seq_len)
            append_to_buffer(ab, seq, seq_len);
        else
            styled = 0;
    } else if (fixup) {
        append_to_buffer(ab, "\x1b[33m", 5);
    } else {
        styled = 0;
    }
    append_to_buffer(ab, text, length);
    if (styled)
        append_to_buffer(ab, "\x1b[m", 3);
}

static void append_hex_byte(append_buffer *ab, size_t position, size_t cursor) {
    static const char digits[] = "0123456789abcdef";
    uint8_t byte = file_byte(position);
    char hex[] = {digits[byte >> 4], digits[byte & 15]};
    int is_blocked = cursor != NO_CURSOR && block_contains(position);
    uint8_t color = cursor != NO_CURSOR ? color_markers_color_at((uint64_t)position) : 0;
    int is_fixup = cursor != NO_CURSOR && executable_is_fixup(position);
    append_styled(ab, hex, sizeof(hex), position == cursor, is_blocked, color, is_fixup);
}

static void append_offset(append_buffer *ab, size_t offset, int selected,
                          int blocked, uint8_t color) {
    char text[24];
    size_t length = editor_format_offset(text, sizeof(text), offset, 0);
    append_styled(ab, text, length, selected, blocked, color, 0);
    append_to_buffer(ab, "  ", 2);
}

static size_t displayed_row_length(size_t y, size_t *start) {
    size_t columns = global_cfg.cur_screencols;
    if (!columns || !global_cfg.fp || y > SIZE_MAX - global_cfg.rowoff)
        return 0;
    size_t row = y + global_cfg.rowoff;
    if (row > global_cfg.num_bytes / columns)
        return 0;
    *start = row * columns;
    size_t remaining = global_cfg.num_bytes - *start;
    return remaining < columns ? remaining : columns;
}

static size_t format_xlat_cell(uint8_t byte, char out[4]) {
    if (!global_cfg.xlat_table) {
        out[0] = printable_byte(byte);
        return 1;
    }
    uint32_t cp = xlat_to_unicode(byte);
    if (cp >= 32 && cp < 127) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp >= 0xA0) {
        size_t len = xlat_encode_utf8(cp, out);
        if (len)
            return len;
    }
    out[0] = printable_byte(cp < 256 ? (uint8_t)cp : 0xFF);
    return 1;
}

static void append_text_cell(append_buffer *ab, const char *cell, size_t cell_len,
                             size_t *col, size_t col_skip, size_t *emitted,
                             size_t max_cols) {
    if (*col >= col_skip && *emitted < max_cols) {
        append_to_buffer(ab, cell, cell_len);
        (*emitted)++;
    }
    (*col)++;
}

void draw_text_at(append_buffer *ab, size_t start, size_t length) {
    if (!global_cfg.xlat_table && !global_cfg.text_utf8 &&
        !global_cfg.text_col_offset && !global_cfg.text_wrap) {
        char text[256];
        if (length > global_cfg.screencols)
            length = global_cfg.screencols;
        while (length) {
            size_t count = length < sizeof(text) ? length : sizeof(text);
            file_read(start, text, count);
            append_clipped(ab, text, count, count, 0);
            start += count;
            length -= count;
        }
        return;
    }

    size_t max_cols = global_cfg.screencols;
    size_t col_skip = global_cfg.text_col_offset;
    size_t tab_size = global_cfg.text_tab_size ? global_cfg.text_tab_size : TEXT_TAB_SIZE_DEFAULT;
    size_t col = 0;
    size_t emitted = 0;

    uint8_t buf[256];
    size_t buf_pos = 0;
    size_t buf_len = 0;
    size_t remaining = length;

    while (emitted < max_cols && (buf_pos < buf_len || remaining > 0)) {
        if (buf_len - buf_pos < 4 && remaining > 0) {
            size_t unread = buf_len - buf_pos;
            if (unread && buf_pos)
                memmove(buf, buf + buf_pos, unread);
            buf_pos = 0;
            buf_len = unread;
            size_t space = sizeof(buf) - buf_len;
            size_t to_read = remaining < space ? remaining : space;
            file_read(start, buf + buf_len, to_read);
            start += to_read;
            remaining -= to_read;
            buf_len += to_read;
        }
        if (buf_pos >= buf_len)
            break;

        size_t avail = buf_len - buf_pos;
        if (global_cfg.text_utf8) {
            uint32_t cp = 0;
            size_t seq_len = 0;
            int valid = xlat_decode_utf8(buf + buf_pos, avail, &cp, &seq_len);
            if (!seq_len)
                break;
            if (valid && cp == '\t' && global_cfg.text_wrap) {
                size_t spaces = tab_size - (col % tab_size);
                for (size_t s = 0; s < spaces && emitted < max_cols; ++s)
                    append_text_cell(ab, " ", 1, &col, col_skip, &emitted, max_cols);
            } else if (valid && cp >= 0xA0) {
                append_text_cell(ab, (const char *)(buf + buf_pos), seq_len,
                                 &col, col_skip, &emitted, max_cols);
            } else if (valid && cp < 0x80) {
                char ch = printable_byte((uint8_t)cp);
                append_text_cell(ab, &ch, 1, &col, col_skip, &emitted, max_cols);
            } else {
                append_text_cell(ab, "?", 1, &col, col_skip, &emitted, max_cols);
            }
            buf_pos += seq_len;
        } else {
            uint8_t byte = buf[buf_pos++];
            if (byte == '\t' && global_cfg.text_wrap) {
                size_t spaces = tab_size - (col % tab_size);
                for (size_t s = 0; s < spaces && emitted < max_cols; ++s)
                    append_text_cell(ab, " ", 1, &col, col_skip, &emitted, max_cols);
            } else {
                char cell[4];
                size_t cell_len = format_xlat_cell(byte, cell);
                append_text_cell(ab, cell, cell_len, &col, col_skip, &emitted, max_cols);
            }
        }
    }
}

/* Column, before horizontal scrolling, where draw_text_at puts the byte at cursor in
   a row that begins at start. */
static size_t text_column(size_t start, size_t cursor) {
    if (!global_cfg.text_utf8 && !global_cfg.text_wrap)
        return cursor - start;
    size_t tab_size = global_cfg.text_tab_size ? global_cfg.text_tab_size : TEXT_TAB_SIZE_DEFAULT;
    size_t column = 0;
    while (start < cursor) {
        uint8_t bytes[4];
        size_t available = global_cfg.num_bytes - start;
        if (available > sizeof(bytes))
            available = sizeof(bytes);
        file_read(start, bytes, available);
        uint32_t character = bytes[0];
        size_t length = 1;
        if (global_cfg.text_utf8)
            xlat_decode_utf8(bytes, available, &character, &length);
        if (length > cursor - start)
            break;
        column += global_cfg.text_wrap && character == '\t' ? tab_size - column % tab_size : 1;
        start += length;
    }
    return column;
}

void draw_row_text(size_t y, append_buffer *ab) {
    size_t start = 0;
    size_t len = displayed_row_length(y, &start);
    if (!len)
        return;
    if (!global_cfg.xlat_table && !global_cfg.text_utf8 &&
        !global_cfg.text_col_offset && !global_cfg.text_wrap) {
        draw_text_at(ab, start, len);
        return;
    }
    size_t remaining = global_cfg.num_bytes - start;
    size_t max_bytes = global_cfg.screencols;
    if (max_bytes <= SIZE_MAX - global_cfg.text_col_offset)
        max_bytes += global_cfg.text_col_offset;
    else
        max_bytes = SIZE_MAX;
    if (global_cfg.text_utf8 && max_bytes <= SIZE_MAX / 4)
        max_bytes *= 4;
    if (remaining > max_bytes)
        remaining = max_bytes;
    draw_text_at(ab, start, remaining);
}

void draw_hex_at(append_buffer *ab, size_t start, size_t length, size_t cursor) {
    size_t offset_width = editor_offset_width();
    if (global_cfg.screencols < offset_width + 9)
        return;
    size_t columns = (global_cfg.screencols - offset_width - 5) / 4;
    if (columns > global_cfg.cur_screencols)
        columns = global_cfg.cur_screencols;
    if (length > columns)
        length = columns;
    append_offset(ab, start, 0, 0, 0);

    for (size_t j = 0; j < columns; ++j) {
        if (j < length) {
            append_hex_byte(ab, start + j, cursor);
            append_to_buffer(ab, " ", 1);
        } else {
            append_spaces(ab, 3);
        }
    }
    append_to_buffer(ab, " |", 2);
    for (size_t j = 0; j < columns; ++j) {
        char cell[4];
        size_t cell_len = 1;
        if (j < length) {
            cell_len = format_xlat_cell(file_byte(start + j), cell);
        } else {
            cell[0] = ' ';
        }
        int is_cursor = j < length && start + j == cursor;
        int is_blocked = j < length && cursor != NO_CURSOR && block_contains(start + j);
        uint8_t color = j < length && cursor != NO_CURSOR
            ? color_markers_color_at((uint64_t)(start + j)) : 0;
        int is_fixup = j < length && cursor != NO_CURSOR && executable_is_fixup(start + j);
        append_styled(ab, cell, cell_len, is_cursor, is_blocked, color, is_fixup);
    }
    append_to_buffer(ab, "|", 1);
}

void draw_row_hex(size_t y, append_buffer *ab) {
    size_t start = 0;
    size_t len = displayed_row_length(y, &start);
    if (len)
        draw_hex_at(ab, start, len, global_cfg.cur_byte);
    else if (global_cfg.screencols)
        append_to_buffer(ab, "~", 1);
}

void draw_instruction(append_buffer *ab, const disassemblerRow *row, size_t cursor) {
    size_t offset_width = editor_offset_width();
    if (global_cfg.screencols <= offset_width + 2)
        return;
    int selected = row->start_byte <= cursor && cursor < row->end_byte;
    int blocked = cursor != NO_CURSOR && block_overlaps(row->start_byte, row->end_byte);
    uint8_t color = cursor != NO_CURSOR
        ? color_markers_color_range((uint64_t)row->start_byte, (uint64_t)row->end_byte) : 0;
    append_offset(ab, row->start_byte, selected, blocked, color);
    size_t available = global_cfg.screencols - offset_width - 2;

    /* Keep at least 24 cells for the instruction before adding raw bytes. */
    if (available >= 30 + 2 + 24) {
        for (size_t j = 0; j < 15; ++j) {
            if (global_cfg.fp && j < row->end_byte - row->start_byte &&
                j < global_cfg.num_bytes - row->start_byte) {
                append_hex_byte(ab, row->start_byte + j, cursor);
            } else {
                append_spaces(ab, 2);
            }
        }
        append_to_buffer(ab, "  ", 2);
        available -= 32;
    }
    int has_fixup = cursor != NO_CURSOR && executable_range_has_fixup(row->start_byte, row->end_byte);
    int styled = 1;
    if (selected && blocked) {
        append_to_buffer(ab, "\x1b[1;7;36m", 9);
    } else if (selected) {
        append_to_buffer(ab, "\x1b[7m", 4);
    } else if (blocked) {
        append_to_buffer(ab, "\x1b[44;97m", 8);
    } else if (color) {
        char seq[24];
        size_t seq_len = color_markers_ansi(color, seq, sizeof(seq));
        if (seq_len)
            append_to_buffer(ab, seq, seq_len);
        else
            styled = 0;
    } else if (has_fixup) {
        append_to_buffer(ab, "\x1b[33m", 5);
    } else {
        styled = 0;
    }
    char tag[5] = {0};
    size_t tag_len = 0;
    if (cursor != NO_CURSOR && row->has_branch_target && row->jump_key) {
        tag[0] = ' ';
        tag[1] = '[';
        tag[2] = row->jump_key;
        tag[3] = ']';
        tag_len = 4;
    }
    const char *sym = cursor != NO_CURSOR ? names_get_symbol(row->start_byte) : NULL;
    const char *cmt = cursor != NO_CURSOR ? names_get_comment(row->start_byte) : NULL;
    if (sym || cmt) {
        char annotated[DISASSEMBLED_BUFFER_SIZE + NAMES_INPUT_MAX * 2 + 16];
        size_t pos = 0;
        if (sym) {
            int n = snprintf(annotated + pos, sizeof(annotated) - pos, "%s: ", sym);
            if (n > 0)
                pos += (size_t)n < sizeof(annotated) - pos ? (size_t)n : sizeof(annotated) - pos - 1;
        }
        size_t diss_len = strnlen(row->diss_str, sizeof(row->diss_str));
        if (pos < sizeof(annotated) - 1) {
            size_t copy = diss_len < sizeof(annotated) - 1 - pos ? diss_len : sizeof(annotated) - 1 - pos;
            memcpy(annotated + pos, row->diss_str, copy);
            pos += copy;
        }
        if (tag_len && pos + tag_len < sizeof(annotated)) {
            memcpy(annotated + pos, tag, tag_len);
            pos += tag_len;
        }
        if (cmt && pos < sizeof(annotated) - 1) {
            int n = snprintf(annotated + pos, sizeof(annotated) - pos, " ; %s", cmt);
            if (n > 0)
                pos += (size_t)n < sizeof(annotated) - pos ? (size_t)n : sizeof(annotated) - pos - 1;
        }
        annotated[pos] = '\0';
        append_clipped(ab, annotated, pos, available, 1);
    } else if (tag_len && available > tag_len + 1) {
        append_clipped(ab, row->diss_str, strnlen(row->diss_str, sizeof(row->diss_str)),
                       available - tag_len, 1);
        append_to_buffer(ab, tag, tag_len);
    } else {
        append_clipped(ab, row->diss_str, strnlen(row->diss_str, sizeof(row->diss_str)),
                       available, 1);
    }
    if (styled)
        append_to_buffer(ab, "\x1b[m", 3);
}

void draw_row_disassembler(size_t y, append_buffer *ab) {
    if (!global_cfg.disassembler_buffer || y >= global_cfg.screenrows)
        return;
    const disassemblerRow *row = &global_cfg.disassembler_buffer[y];
    if (row->start_byte < row->end_byte && row->start_byte < global_cfg.num_bytes)
        draw_instruction(ab, row, global_cfg.cur_byte);
    else if (global_cfg.screencols)
        append_to_buffer(ab, "~", 1);
}

void editor_draw_rows(append_buffer *ab) {
    if (global_cfg.mode == DISASSEMBLER_MODE && global_cfg.disassembler_buffer)
        disassemble_block(global_cfg.cur_byte);

    for (size_t y = 0; y < global_cfg.screenrows; ++y) {
        append_to_buffer(ab, "\x1b[K", 3);
        if (global_cfg.mode == TEXT_MODE) {
            if (y + global_cfg.rowoff >= global_cfg.numrows) {
                if (!global_cfg.num_bytes && y == global_cfg.screenrows / 3) {
                    const char welcome[] = "LHiew binary viewer " EDITOR_VERSION;
                    size_t len = sizeof(welcome) - 1;
                    if (len > global_cfg.screencols)
                        len = global_cfg.screencols;
                    append_spaces(ab, (global_cfg.screencols - len) / 2);
                    append_clipped(ab, welcome, sizeof(welcome) - 1, len, 1);
                } else if (global_cfg.screencols) {
                    append_to_buffer(ab, "~", 1);
                }
            } else {
                draw_row_text(y, ab);
            }
        } else if (global_cfg.mode == HEX_MODE) {
            draw_row_hex(y, ab);
        } else {
            draw_row_disassembler(y, ab);
        }
        append_to_buffer(ab, "\r\n", 2);
    }
}

static void draw_architecture_menu(append_buffer *ab) {
    size_t count = architecture_profile_count();
    size_t visible = global_cfg.screenrows > 1 ? global_cfg.screenrows - 1 : 1;
    size_t choice = global_cfg.architecture_choice;
    if (count && choice >= count)
        choice = count - 1;
    size_t first = choice / visible * visible;
    size_t current = architecture_current_profile();
    for (size_t y = 0; y < global_cfg.screenrows; ++y) {
        append_to_buffer(ab, "\x1b[K", 3);
        if (!y) {
            char title[160];
            snprintf(title, sizeof(title), "Architecture %zu/%zu%s%s", choice + 1, count,
                     global_cfg.screencols >= 64 ? " | " : "",
                     global_cfg.screencols >= 64 ? architecture_detection_label() : "");
            append_clipped(ab, title, strlen(title), global_cfg.screencols, 1);
        } else if (first + y - 1 < count) {
            size_t index = first + y - 1;
            const architectureProfile *profile = architecture_profile(index);
            char prefix[] = "   ";
            prefix[0] = index == choice ? '>' : ' ';
            prefix[1] = index == current ? '*' : ' ';
            if (index == choice)
                append_to_buffer(ab, "\x1b[7m", 4);
            size_t prefix_width = global_cfg.screencols < 3 ? global_cfg.screencols : 3;
            append_clipped(ab, prefix, 3, prefix_width, 0);
            append_clipped(ab, profile->name, strlen(profile->name),
                           global_cfg.screencols - prefix_width, 1);
            if (index == choice)
                append_to_buffer(ab, "\x1b[m", 3);
        }
        append_to_buffer(ab, "\r\n", 2);
    }
}

void editor_draw_prompt(append_buffer *ab, const char *title, const char *input,
                        size_t length, const char *help) {
    size_t width = global_cfg.screencols;
    size_t room = width > 3 ? width - 3 : 0;
    size_t start = length > room ? length - room : 0;
    for (size_t y = 0; y < global_cfg.screenrows; ++y) {
        append_to_buffer(ab, "\x1b[K", 3);
        if (y == 1) {
            append_clipped(ab, start ? "< " : "> ", 2, width, 0);
            append_clipped(ab, input + start, length - start, room, 0);
        } else {
            const char *line = !y ? title : y == 2 ? help : "";
            append_clipped(ab, line, strlen(line), width, 1);
        }
        append_to_buffer(ab, "\r\n", 2);
    }
}

static void draw_edit_prompt(append_buffer *ab) {
    if (global_cfg.goto_prompt && !global_cfg.edit_exit_prompt) {
        char help[160];
        const char *last = addressing_history_last();
        if (last)
            snprintf(help, sizeof(help), "Range: 0..%zx | .VA +/-rel Nt OEP END | Last: %s",
                     global_cfg.num_bytes, last);
        else
            snprintf(help, sizeof(help), "Range: 0..%zx | .VA +/-rel Nt OEP END",
                     global_cfg.num_bytes);
        editor_draw_prompt(ab, "Go to file offset / .VA", global_cfg.goto_input,
                           global_cfg.goto_length, help);
        return;
    }
    if (global_cfg.rebase_prompt && !global_cfg.edit_exit_prompt) {
        editor_draw_prompt(ab, "Rebase address (hex or *addr)", global_cfg.goto_input,
                           global_cfg.goto_length,
                           "Base at 0, *XX for cursor, Ctrl-F5 again for *0");
        return;
    }
    const char *save = global_cfg.edit_exit_prompt == 2 ? "s Save and quit" : "s Save and leave edit mode";
    for (size_t y = 0; y < global_cfg.screenrows; ++y) {
        const char *line = !y ? "Unsaved changes" : y == 1 ? save
            : y == 2 ? "d Discard unsaved changes" : "";
        append_to_buffer(ab, "\x1b[K", 3);
        append_clipped(ab, line, strlen(line), global_cfg.screencols, 1);
        append_to_buffer(ab, "\r\n", 2);
    }
}

static unsigned int status_file_percentage(size_t cur, size_t total) {
    if (!total)
        return 0;
    if (cur >= total)
        return 100;
    if (cur <= SIZE_MAX / 100)
        return (unsigned int)((cur * 100) / total);
    size_t step = total / 100;
    if (!step)
        return 100;
    size_t pct = cur / step;
    return pct > 100 ? 100u : (unsigned int)pct;
}

static const char *status_container_badge(void) {
    const binaryInfo *info = architecture_binary_info();
    if (!info || (info->status != BINARY_DETECTED && info->status != BINARY_UNSUPPORTED))
        return NULL;
    switch (info->format) {
        case BINARY_FORMAT_ELF:       return "ELF";
        case BINARY_FORMAT_PE:        return "PE";
        case BINARY_FORMAT_TE:        return "TE";
        case BINARY_FORMAT_MACHO:
        case BINARY_FORMAT_MACHO_FAT: return "Mach-O";
        case BINARY_FORMAT_MZ:        return "MZ";
        case BINARY_FORMAT_NE:        return "NE";
        case BINARY_FORMAT_LE:        return "LE";
        case BINARY_FORMAT_LX:        return "LX";
        case BINARY_FORMAT_NLM:       return "NLM";
        default:                      return NULL;
    }
}

void editor_draw_status_bar(append_buffer *ab) {
    size_t width = global_cfg.screencols;
    char mode[48], status[256];
    int compact = width < 64;
    if (global_cfg.editing) {
        const char *pane = global_cfg.mode == DISASSEMBLER_MODE ? "ASM"
            : global_cfg.edit_ascii ? "ASCII" : "HEX";
        snprintf(mode, sizeof(mode), "EDIT %s%s", pane,
                 hex_edit_dirty_count() ? "*" : "");
    } else if (global_cfg.mode == DISASSEMBLER_MODE && global_cfg.architecture != ARCH_X86) {
        snprintf(mode, sizeof(mode), "ASM %s", architecture_current_name());
    } else if (global_cfg.mode == DISASSEMBLER_MODE) {
        const char *bits = "32";
        if (global_cfg.disassembler_mode == REAL)
            bits = "16R";
        else if (global_cfg.disassembler_mode == MODE_LONG_COMPAT_16)
            bits = "16";
        else if (global_cfg.disassembler_mode == MODE_LONG_COMPAT_64)
            bits = "64";
        snprintf(mode, sizeof(mode), compact ? "ASM%s" : "Disassembler %s-bit", bits);
    } else {
        snprintf(mode, sizeof(mode), "%s", global_cfg.mode == HEX_MODE
                 ? (compact ? "HEX" : HEX_MODE_STR)
                 : (compact ? "TEXT" : TEXT_MODE_STR));
    }
    const char *selection = architecture_selection_label();
    if ((uint64_t)global_cfg.num_bytes > UINT32_MAX) {
        char cur_str[24], total_str[24];
        editor_format_offset(cur_str, sizeof(cur_str), global_cfg.cur_byte, 1);
        editor_format_offset(total_str, sizeof(total_str), global_cfg.num_bytes, 1);
        snprintf(status, sizeof(status), "%s %s:%s", mode, cur_str, total_str);
        if (global_cfg.mode == DISASSEMBLER_MODE && strlen(status) + strlen(selection) + 3 <= width)
            snprintf(status, sizeof(status), "%s [%s] %s:%s", mode, selection,
                     cur_str, total_str);
        if (strlen(status) > width)
            snprintf(status, sizeof(status), "%s @%s", mode, cur_str);
    } else {
        snprintf(status, sizeof(status), "%s %zu:%zu", mode,
                 global_cfg.cur_byte, global_cfg.num_bytes);
        if (global_cfg.mode == DISASSEMBLER_MODE && strlen(status) + strlen(selection) + 3 <= width)
            snprintf(status, sizeof(status), "%s [%s] %zu:%zu", mode, selection,
                     global_cfg.cur_byte, global_cfg.num_bytes);
        if (strlen(status) > width)
            snprintf(status, sizeof(status), "%s @%zx", mode, global_cfg.cur_byte);
    }
    size_t block_start = 0, block_end = 0;
    if (block_bounds(&block_start, &block_end)) {
        char blk[40];
        size_t block_size = block_end - block_start + 1;
        snprintf(blk, sizeof(blk), " BLK:%zu", block_size);
        size_t len = strlen(status);
        size_t blk_len = strlen(blk);
        if (len + blk_len <= width && len + blk_len < sizeof(status))
            memcpy(status + len, blk, blk_len + 1);
    }
    if (global_cfg.insert_mode) {
        size_t len = strlen(status);
        if (len + 4 <= width && len + 4 < sizeof(status))
            memcpy(status + len, " INS", 5);
    }
    if (global_cfg.mode == TEXT_MODE && global_cfg.text_col_offset) {
        char col_buf[32];
        snprintf(col_buf, sizeof(col_buf), " COL:%zu", global_cfg.text_col_offset);
        size_t len = strlen(status);
        size_t col_len = strlen(col_buf);
        if (len + col_len <= width && len + col_len < sizeof(status))
            memcpy(status + len, col_buf, col_len + 1);
    }
    if (global_cfg.xlat_table) {
        char xlat_buf[32];
        snprintf(xlat_buf, sizeof(xlat_buf), " XLT:%s", xlat_current_name());
        size_t len = strlen(status);
        size_t xlat_len = strlen(xlat_buf);
        if (len + xlat_len <= width && len + xlat_len < sizeof(status))
            memcpy(status + len, xlat_buf, xlat_len + 1);
    }
    if (global_cfg.is_block_device) {
        size_t len = strlen(status);
        if (len + 4 <= width && len + 4 < sizeof(status))
            memcpy(status + len, " DEV", 5);
    }
    size_t status_len = strlen(status);
    char macro_ind = macros_status_indicator();
    if (macro_ind && status_len + 4 + 4 <= width &&
        status_len + 4 < sizeof(status)) {
        memmove(status + 4, status, status_len + 1);
        status[0] = '[';
        status[1] = macro_ind;
        status[2] = ']';
        status[3] = ' ';
        status_len += 4;
    }
    char bmarks[BOOKMARK_COUNT + 1];
    bookmarks_format(bmarks, sizeof(bmarks));
    if (status_len + BOOKMARK_COUNT + 1 + 10 <= width &&
        status_len + BOOKMARK_COUNT + 1 < sizeof(status)) {
        memmove(status + BOOKMARK_COUNT + 1, status, status_len + 1);
        memcpy(status, bmarks, BOOKMARK_COUNT);
        status[BOOKMARK_COUNT] = ' ';
        status_len += BOOKMARK_COUNT + 1;
    }

    /* Enriched status bar fields when terminal width permits, preserving at
       least 16 columns for filename and spacing. */
    const size_t filename_reserve = 16;
    {
        char pct_buf[16];
        unsigned int pct = status_file_percentage(global_cfg.cur_byte, global_cfg.num_bytes);
        snprintf(pct_buf, sizeof(pct_buf), " %u%%", pct);
        size_t add_len = strlen(pct_buf);
        if (status_len + add_len + filename_reserve <= width &&
            status_len + add_len < sizeof(status)) {
            memcpy(status + status_len, pct_buf, add_len + 1);
            status_len += add_len;
        }
    }
    {
        char file_state = global_cfg.editing
            ? (hex_edit_dirty_count() ? 'U' : 'W') : 'R';
        char dir_flag = global_cfg.search_backward ? '<' : '>';
        char scope_flag = global_cfg.search_block_only ? 'B' : 'F';
        char flags_buf[16];
        snprintf(flags_buf, sizeof(flags_buf), " [%c %c%c]",
                 file_state, dir_flag, scope_flag);
        size_t add_len = strlen(flags_buf);
        if (status_len + add_len + filename_reserve <= width &&
            status_len + add_len < sizeof(status)) {
            memcpy(status + status_len, flags_buf, add_len + 1);
            status_len += add_len;
        }
    }
    const char *badge = status_container_badge();
    if (badge) {
        char badge_buf[24];
        snprintf(badge_buf, sizeof(badge_buf), " [%s]", badge);
        size_t add_len = strlen(badge_buf);
        if (status_len + add_len + filename_reserve <= width &&
            status_len + add_len < sizeof(status)) {
            memcpy(status + status_len, badge_buf, add_len + 1);
            status_len += add_len;
        }
    }
    if (status_len > width)
        status_len = width;

    const char *filename = global_cfg.filename ? global_cfg.filename : "[No file]";
    const char *basename = strrchr(filename, '/');
    if (basename)
        filename = basename + 1;
    size_t filename_width = width > status_len ? width - status_len - 1 : 0;
    size_t filename_len = strlen(filename);
    if (filename_len > filename_width)
        filename_len = filename_width;
    append_to_buffer(ab, "\x1b[7m", 4);
    append_clipped(ab, filename, strlen(filename), filename_len, 1);
    append_spaces(ab, width - filename_len - status_len);
    append_clipped(ab, status, strlen(status), status_len, 1);
    append_to_buffer(ab, "\x1b[m\r\n", 5);
}

void editor_draw_message_bar(append_buffer *ab) {
    append_to_buffer(ab, "\x1b[K", 3);
    const char *message = global_cfg.statusmsg;
    int expired = !message[0] || time(NULL) - global_cfg.statusmsg_time >= 5;
    if (global_cfg.edit_exit_prompt) {
        message = global_cfg.screencols < 40 ? "s save d discard Esc stay"
            : "s save | d discard | Esc continue editing";
    } else if (global_cfg.help_viewer && expired) {
        message = help_message();
    } else if (global_cfg.goto_prompt && expired) {
        message = global_cfg.screencols < 48 ? "Enter go | Up/PgDn hist | Esc cancel"
            : "Enter go | Up/Down/PgDn history | Esc cancel";
    } else if (global_cfg.rebase_prompt && expired) {
        message = global_cfg.screencols < 48 ? "Enter apply | ^F5 *0 | Esc cancel"
            : "Enter apply | Ctrl-F5 *0 at cursor | Esc cancel";
    } else if (global_cfg.search_prompt && expired) {
        message = search_prompt_message();
    } else if (global_cfg.asm_prompt && expired) {
        message = assembler_prompt_message();
    } else if (global_cfg.calc_prompt && expired) {
        message = calc_prompt_message();
    } else if (global_cfg.block_ops_prompt && expired) {
        message = block_ops_prompt_message();
    } else if (global_cfg.executable_browser && expired) {
        message = executable_browser_message();
    } else if (global_cfg.strings_browser && expired) {
        message = strings_browser_message();
    } else if ((global_cfg.names_browser || global_cfg.names_prompt) && expired) {
        message = names_message();
    } else if (global_cfg.macro_manager && expired) {
        message = macros_message();
    } else if (global_cfg.plugin_menu && expired) {
        message = plugin_menu_message();
    } else if (global_cfg.device_write_prompt && expired) {
        message = device_write_prompt_message();
    } else if (global_cfg.device_menu && expired) {
        message = device_menu_message();
    } else if (global_cfg.refer_browser && expired) {
        message = analysis_refer_message();
    } else if (global_cfg.architecture_menu) {
        message = global_cfg.screencols < 64 ? "Enter apply | Esc cancel"
            : "Up/Down j/k | PgUp/PgDn | Enter apply | Esc cancel | Ctrl-Q quit";
    } else if (global_cfg.color_picker && expired) {
        message = color_picker_message();
    } else if (expired) {
        if (global_cfg.editing) {
            if (global_cfg.edit_from_disasm || global_cfg.mode == DISASSEMBLER_MODE) {
                message = global_cfg.screencols < 40 ? "F9 save Tab asm Esc exit"
                    : "F9 save | Tab assemble | F5 goto | F7 find | Esc/F10 exit | ^Q quit";
            } else {
                message = global_cfg.screencols < 40 ? "F9 save Tab Esc exit"
                    : "F9 save | Tab HEX/ASCII | F5 goto | F7 find | Esc/F10 exit | ^Q quit";
            }
        } else if (global_cfg.screencols < 40) {
            message = "^Q quit m F3 edit g goto s find";
        } else if (global_cfg.screencols < 72) {
            message = "^Q quit | m mode | F3 edit | g goto | s find | a arch";
        } else if (global_cfg.screencols < 90) {
            message = "^Q quit | m mode | F3 edit | F5/g goto | F7/s find n/N next"
                " | F8/b imports | a arch | e entry";
        } else {
            message = "F1 help | ^Q quit | m mode | F3 edit | F5/g goto | F7/s find"
                " | F8/b exe | a arch | e entry";
        }
    }
    append_clipped(ab, message, strlen(message), global_cfg.screencols, 1);
}

void editor_scroll(void) {
    if (!global_cfg.screenrows || !global_cfg.cur_screencols)
        return;
    if (global_cfg.cy < global_cfg.rowoff)
        global_cfg.rowoff = global_cfg.cy;
    if (global_cfg.cy - global_cfg.rowoff >= global_cfg.screenrows)
        global_cfg.rowoff = global_cfg.cy - global_cfg.screenrows + 1;
}

static void draw_resize_message(append_buffer *ab) {
    append_to_buffer(ab, "\x1b[2J", 4);
    size_t rows = global_cfg.terminal_rows;
    size_t cols = global_cfg.screencols;
    if (!rows || !cols)
        return;
    char minimum[64];
    const char *lines[3];
    size_t line_count;
    if (rows == 1) {
        snprintf(minimum, sizeof(minimum), "Resize %dx%d | ^Q quit", SCREENCOLS_MIN, SCREENROWS_MIN);
        lines[0] = minimum;
        line_count = 1;
    } else if (rows == 2) {
        snprintf(minimum, sizeof(minimum), "Resize to %dx%d", SCREENCOLS_MIN, SCREENROWS_MIN);
        lines[0] = minimum;
        lines[1] = "Ctrl-Q quit";
        line_count = 2;
    } else {
        snprintf(minimum, sizeof(minimum), cols < SCREENCOLS_MIN
                 ? "Need %dx%d" : "Resize to at least %dx%d", SCREENCOLS_MIN, SCREENROWS_MIN);
        lines[0] = cols < SCREENCOLS_MIN ? "Too small" : "Window too small";
        lines[1] = minimum;
        lines[2] = cols < SCREENCOLS_MIN ? "Ctrl-Q quit" : "Ctrl-Q to quit";
        line_count = 3;
    }
    size_t first_row = (rows - line_count) / 2 + 1;
    for (size_t i = 0; i < line_count; ++i) {
        size_t len = strlen(lines[i]);
        if (len > cols)
            len = cols;
        append_position(ab, first_row + i, (cols - len) / 2 + 1);
        append_clipped(ab, lines[i], strlen(lines[i]), len, 0);
    }
}

void editor_draw_screen(append_buffer *ab) {
    append_to_buffer(ab, "\x1b[?25l\x1b[H", 9);
    if (global_cfg.window_too_small) {
        draw_resize_message(ab);
        if (global_cfg.edit_exit_prompt && global_cfg.terminal_rows && global_cfg.screencols) {
            append_position(ab, 1, 1);
            append_to_buffer(ab, "\x1b[K", 3);
            const char *message = "s save d discard Esc stay";
            append_clipped(ab, message, strlen(message), global_cfg.screencols, 1);
        }
        append_position(ab, 1, 1);
        return;
    }
    file_refresh();
    int edit_view_valid = 1;
    if (global_cfg.edit_exit_prompt) {
        draw_edit_prompt(ab);
    } else if (global_cfg.help_viewer) {
        help_draw(ab);
    } else if (global_cfg.goto_prompt || global_cfg.rebase_prompt) {
        draw_edit_prompt(ab);
    } else if (global_cfg.search_prompt) {
        search_draw_prompt(ab);
    } else if (global_cfg.asm_prompt) {
        assembler_draw_prompt(ab);
    } else if (global_cfg.calc_prompt) {
        calc_draw_prompt(ab);
    } else if (global_cfg.block_ops_prompt) {
        block_ops_draw_prompt(ab);
    } else if (global_cfg.executable_browser) {
        executable_browser_draw(ab);
    } else if (global_cfg.strings_browser) {
        strings_browser_draw(ab);
    } else if (global_cfg.names_browser || global_cfg.names_prompt) {
        names_draw(ab);
    } else if (global_cfg.macro_manager) {
        macros_draw(ab);
    } else if (global_cfg.plugin_menu) {
        plugin_menu_draw(ab);
    } else if (global_cfg.device_write_prompt) {
        device_write_prompt_draw(ab);
    } else if (global_cfg.device_menu) {
        device_menu_draw(ab);
    } else if (global_cfg.refer_browser) {
        analysis_refer_draw(ab);
    } else if (global_cfg.architecture_menu) {
        draw_architecture_menu(ab);
    } else if (global_cfg.color_picker) {
        color_picker_draw(ab);
    } else if (global_cfg.editing && !(edit_view_valid = hex_edit_check_file())) {
        /* Pending edits no longer match the file; show the error and the exit
           controls instead of mixing the two. */
        for (size_t y = 0; y < global_cfg.screenrows; ++y) {
            append_to_buffer(ab, "\x1b[K", 3);
            if (!y) {
                const char *message = "File changed; Esc to leave editing";
                append_clipped(ab, message, strlen(message), global_cfg.screencols, 1);
            }
            append_to_buffer(ab, "\r\n", 2);
        }
    } else {
        editor_scroll();
        editor_draw_rows(ab);
        file_report_error();
    }
    editor_draw_status_bar(ab);
    editor_draw_message_bar(ab);
    if (global_cfg.help_viewer && !global_cfg.edit_exit_prompt) {
        append_position(ab, 1, 1);
    } else if (!global_cfg.edit_exit_prompt && (global_cfg.goto_prompt || global_cfg.rebase_prompt ||
        global_cfg.search_prompt || global_cfg.asm_prompt || global_cfg.calc_prompt ||
        global_cfg.block_ops_prompt ||
        global_cfg.names_prompt ||
        (global_cfg.macro_manager && global_cfg.macro_prompt) ||
        (global_cfg.executable_browser && global_cfg.executable_prompt) ||
        (global_cfg.strings_browser && global_cfg.strings_prompt))) {
        size_t length = (global_cfg.goto_prompt || global_cfg.rebase_prompt)
            ? global_cfg.goto_length
            : global_cfg.search_prompt ? global_cfg.search_input_length
            : global_cfg.asm_prompt ? global_cfg.asm_input_length
            : global_cfg.calc_prompt ? global_cfg.calc_input_length
            : global_cfg.block_ops_prompt ? global_cfg.block_ops_input_length
            : global_cfg.names_prompt
                ? (global_cfg.names_prompt == 3 ? global_cfg.names_filter_length
                                                : global_cfg.names_input_length)
            : (global_cfg.macro_manager && global_cfg.macro_prompt) ? global_cfg.macro_input_length
            : global_cfg.strings_browser ? global_cfg.strings_filter_length
            : global_cfg.executable_input_length;
        size_t column = length + 3;
        if (column > global_cfg.screencols) column = global_cfg.screencols;
        append_position(ab, 2, column);
        append_to_buffer(ab, "\x1b[?25h", 6);
    } else if ((global_cfg.executable_browser || global_cfg.strings_browser ||
                global_cfg.names_browser || global_cfg.macro_manager ||
                global_cfg.plugin_menu || global_cfg.device_menu ||
                global_cfg.device_write_prompt || global_cfg.refer_browser) &&
               !global_cfg.edit_exit_prompt) {
        append_position(ab, 1, 1);
    } else if (global_cfg.editing && global_cfg.mode == HEX_MODE &&
               edit_view_valid && !global_cfg.edit_exit_prompt &&
               global_cfg.cur_byte < global_cfg.num_bytes) {
        size_t col = global_cfg.edit_ascii
            ? editor_offset_width() + 5 + 3 * global_cfg.cur_screencols + global_cfg.cx
            : editor_offset_width() + 3 + 3 * global_cfg.cx + (size_t)global_cfg.edit_nibble;
        append_position(ab, global_cfg.cy - global_cfg.rowoff + 1, col);
        append_to_buffer(ab, "\x1b[?25h", 6);
    } else if (!global_cfg.architecture_menu && !global_cfg.color_picker &&
        !global_cfg.edit_exit_prompt &&
        global_cfg.mode == TEXT_MODE &&
        global_cfg.screenrows && global_cfg.screencols) {
        size_t cursor_row = global_cfg.cy - global_cfg.rowoff;
        size_t cursor_col = text_column(global_cfg.cur_byte - global_cfg.cx, global_cfg.cur_byte);
        if (cursor_row >= global_cfg.screenrows)
            cursor_row = global_cfg.screenrows - 1;
        /* Leave the cursor hidden while its column is scrolled out of view. */
        if (cursor_col >= global_cfg.text_col_offset &&
            cursor_col - global_cfg.text_col_offset < global_cfg.screencols) {
            append_position(ab, cursor_row + 1, cursor_col - global_cfg.text_col_offset + 1);
            append_to_buffer(ab, "\x1b[?25h", 6);
        }
    } else {
        append_position(ab, 1, 1);
    }
}

void editor_refresh_screen(void) {
    editor_update_window_size();
    append_buffer ab = ABUF_INIT;
    editor_draw_screen(&ab);
    int written = terminal_write(ab.buffer, ab.len);
    int error = errno;
    free_append_buffer(&ab);
    if (!written) {
        errno = error;
        die_safely("write terminal");
    }
}

void editor_set_status_message(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(global_cfg.statusmsg, sizeof(global_cfg.statusmsg), fmt, ap);
    va_end(ap);
    global_cfg.statusmsg_time = time(NULL);
}
