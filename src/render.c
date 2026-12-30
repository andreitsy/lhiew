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
#include "lhiew/clipboard.h"
#include "lhiew/color_markers.h"
#include "lhiew/crypt.h"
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
#include "lhiew/text_layout.h"
#include "lhiew/xlat.h"

#include <errno.h>
#include <locale.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

static void append_spaces(append_buffer *ab, size_t count) {
    static const char spaces[] = "                                                                ";
    while (count) {
        size_t len = count < sizeof(spaces) - 1 ? count : sizeof(spaces) - 1;
        append_to_buffer(ab, spaces, len);
        count -= len;
    }
}

static void append_clipped(append_buffer *ab, const char *text, size_t len,
                           size_t width, int mark_truncation) {
    size_t count = len < width ? len : width;
    for (size_t i = 0; i < count; ++i) {
        char byte = mark_truncation && len > width && i + 1 == width
            ? '~' : xlat_printable_byte((uint8_t)text[i]);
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
    size_t length = editor_format_gutter(text, sizeof(text), offset);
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

void draw_text_at(append_buffer *ab, size_t start, size_t length) {
    if (!global_cfg.xlat_table && !global_cfg.text_col_offset && !text_rows_vary()) {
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

    text_draw(ab, start, length);
}

void draw_row_text(size_t y, append_buffer *ab) {
    size_t start = 0;
    size_t len = displayed_row_length(y, &start);
    if (!len)
        return;
    /* Scrolled sideways, a row continues with the bytes after it. */
    size_t remaining = global_cfg.num_bytes - start - len;
    len += remaining < global_cfg.text_col_offset ? remaining : global_cfg.text_col_offset;
    draw_text_at(ab, start, len);
}

/* Rows of varying length start where the row before them ends. */
static void draw_varying_rows(append_buffer *ab) {
    size_t start = global_cfg.rowoff;
    int more = 1;
    for (size_t y = 0; y < global_cfg.screenrows; ++y) {
        append_to_buffer(ab, "\x1b[K", 3);
        if (more) {
            size_t next;
            more = text_next_row(start, &next);
            text_draw(ab, start, next - start);
            start = next;
        } else {
            append_to_buffer(ab, "~", 1);
        }
        append_to_buffer(ab, "\r\n", 2);
    }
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
            cell_len = xlat_format_cell(file_byte(start + j), cell);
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

/* Cells that a long comment leaves for the name of an operand. */
#define OPERAND_NAME_CELLS_MIN 16

/* Fewer cells than this do not show enough of a name. */
#define SHORT_NAME_CELLS_MIN 8

/* The cells of " <name>" in room, or zero if it has to be left out. */
static size_t name_cells(const char *name, size_t room) {
    size_t full = name ? strnlen(name, 255) + 3 : 0;
    if (full <= room)
        return full;
    return room < SHORT_NAME_CELLS_MIN ? 0 : room;
}

static size_t append_name(char *line, size_t length, const char *name, size_t cells) {
    if (!cells)
        return length;
    char text[256 + 4];
    snprintf(text, sizeof(text), " <%.255s>", name);
    if (cells < strlen(text))
        memcpy(text + cells - 2, "~>", 2);
    memcpy(line + length, text, cells);
    return length + cells;
}

/* Draw an instruction with its label, operand name, target, jump tag and comment, any of
   which can be missing. The tag is the key that follows the branch, so it always shows; a
   name, which can be very long, gives way to it and to the comment. */
static void append_instruction(append_buffer *ab, const disassemblerRow *row,
                               const char *label, const char *operand,
                               const char *target_name, const char *tag,
                               const char *comment, size_t available) {
    char line[NAMES_INPUT_MAX + DISASSEMBLED_BUFFER_SIZE + 32 + 2 * 260];
    char note[NAMES_INPUT_MAX + 8];
    size_t tag_length = strlen(tag);
    if (available <= tag_length + 1)
        tag_length = 0;
    size_t width = available - tag_length;
    int printed = comment ? snprintf(note, sizeof(note), " ; %.*s", NAMES_INPUT_MAX, comment) : 0;
    size_t note_length = printed > 0 ? (size_t)printed : 0;
    printed = snprintf(line, sizeof(line), "%.*s%s%.*s", NAMES_INPUT_MAX, label ? label : "",
                       label ? ": " : "", DISASSEMBLED_BUFFER_SIZE, row->diss_str);
    size_t length = printed > 0 ? (size_t)printed : 0;
    size_t left = width > length ? width - length : 0;
    char target[32];
    size_t target_length = 0;
    if (row->has_branch_target && row->branch_is_indirect) {
        printed = snprintf(target, sizeof(target), " -> 0x%" PRIx64, row->branch_target_addr);
        /* Part of an address would be a wrong one. */
        if (printed > 0 && (size_t)printed <= left)
            target_length = (size_t)printed;
    }
    left -= target_length;
    size_t room = left > note_length ? left - note_length : 0;
    if (target_length) {
        /* The address already says where the branch goes, so names get only what is left. */
        size_t target_cells = name_cells(target_name, room);
        length = append_name(line, length, operand, name_cells(operand, room - target_cells));
        memcpy(line + length, target, target_length);
        length = append_name(line, length + target_length, target_name, target_cells);
    } else {
        if (room < OPERAND_NAME_CELLS_MIN)
            room = OPERAND_NAME_CELLS_MIN;
        length = append_name(line, length, operand, name_cells(operand, room));
    }
    append_clipped(ab, line, length, width, 1);
    append_to_buffer(ab, tag, tag_length);
    if (note_length && length < width)
        append_clipped(ab, note, note_length, width - length, 1);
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
    /* A listing outside the viewer has no cursor, and shows no notes or jump keys. */
    int viewer = cursor != NO_CURSOR;
    char tag[5] = "";
    if (viewer && row->has_branch_target && row->jump_key)
        snprintf(tag, sizeof(tag), " [%c]", row->jump_key);
    append_instruction(ab, row, viewer ? names_get_symbol(row->start_byte) : NULL,
                       disassembler_operand_name(row),
                       disassembler_indirect_target_name(row), tag,
                       viewer ? names_get_comment(row->start_byte) : NULL, available);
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
    if (global_cfg.mode == TEXT_MODE && global_cfg.num_bytes && text_rows_vary()) {
        draw_varying_rows(ab);
        return;
    }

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

/* Draw a menu that editor_menu_choice() moves through. A star marks the current item. */
static void draw_choices(append_buffer *ab, const char *title, size_t count, size_t choice,
                         size_t current, const char *(*name)(size_t index)) {
    if (count && choice >= count)
        choice = count - 1;
    size_t visible = global_cfg.screenrows > 1 ? global_cfg.screenrows - 1 : 1;
    size_t first = choice / visible * visible;
    for (size_t y = 0; y < global_cfg.screenrows; ++y) {
        append_to_buffer(ab, "\x1b[K", 3);
        if (!y) {
            append_clipped(ab, title, strlen(title), global_cfg.screencols, 1);
        } else if (first + y - 1 < count) {
            size_t index = first + y - 1;
            const char *text = name(index);
            char prefix[] = "   ";
            prefix[0] = index == choice ? '>' : ' ';
            prefix[1] = index == current ? '*' : ' ';
            if (index == choice)
                append_to_buffer(ab, "\x1b[7m", 4);
            size_t prefix_width = global_cfg.screencols < 3 ? global_cfg.screencols : 3;
            append_clipped(ab, prefix, 3, prefix_width, 0);
            append_clipped(ab, text, strlen(text), global_cfg.screencols - prefix_width, 1);
            if (index == choice)
                append_to_buffer(ab, "\x1b[m", 3);
        }
        append_to_buffer(ab, "\r\n", 2);
    }
}

static const char *architecture_choice_name(size_t index) {
    return architecture_profile(index)->name;
}

static void draw_architecture_menu(append_buffer *ab) {
    size_t count = architecture_profile_count();
    size_t choice = global_cfg.architecture_choice;
    char title[160];
    snprintf(title, sizeof(title), "Architecture %zu/%zu%s%s",
             choice < count ? choice + 1 : count, count,
             global_cfg.screencols >= 64 ? " | " : "",
             global_cfg.screencols >= 64 ? architecture_detection_label() : "");
    draw_choices(ab, title, count, choice, architecture_current_profile(),
                 architecture_choice_name);
}

static const char *view_choice_name(size_t index) {
    static const char *const names[EDITOR_MODE_COUNT] = {
        [TEXT_MODE] = "1 Text", [HEX_MODE] = "2 Hex", [DISASSEMBLER_MODE] = "3 Assembly",
    };
    return names[index];
}

static void draw_view_menu(append_buffer *ab) {
    draw_choices(ab, "View", EDITOR_MODE_COUNT, global_cfg.view_choice,
                 (size_t)global_cfg.mode, view_choice_name);
}

static size_t prompt_utf8_columns(uint32_t cp) {
    static locale_t utf8_locale;
    static int locale_tried;
    if (cp < 0x80u)
        return 1;
    if (cp < 0xA0u || cp == 0xADu)
        return 0;
    if (!locale_tried) {
        utf8_locale = newlocale(LC_CTYPE_MASK, "C.UTF-8", (locale_t)0);
        locale_tried = 1;
    }
    if (!utf8_locale)
        return cp < 0x300u ? 1 : 0;
    locale_t previous = uselocale(utf8_locale);
    int cols = wcwidth((wchar_t)cp);
    uselocale(previous);
    return cols > 0 ? (size_t)cols : 0;
}

static size_t prompt_utf8_step(const char *input, size_t length, size_t offset,
                               size_t *columns, int *raw_utf8) {
    uint8_t byte = (uint8_t)input[offset];
    if (byte < 0x80u) {
        *columns = 1;
        *raw_utf8 = 0;
        return 1;
    }
    uint32_t cp = 0;
    size_t seq = 1;
    if (xlat_decode_utf8((const uint8_t *)input + offset, length - offset, &cp, &seq)) {
        size_t cols = prompt_utf8_columns(cp);
        if (cols > 0) {
            *columns = cols;
            *raw_utf8 = 1;
            return seq;
        }
    }
    *columns = 1;
    *raw_utf8 = 0;
    return 1;
}

static void prompt_utf8_visible(const char *input, size_t length, size_t room,
                                size_t *start_out, size_t *cols_out) {
    size_t total = 0;
    size_t i = 0;
    while (i < length) {
        size_t cols = 0;
        int raw = 0;
        i += prompt_utf8_step(input, length, i, &cols, &raw);
        total += cols;
    }
    size_t start = 0;
    size_t rem = total;
    while (start < length && rem > room) {
        size_t cols = 0;
        int raw = 0;
        start += prompt_utf8_step(input, length, start, &cols, &raw);
        rem -= cols;
    }
    *start_out = start;
    *cols_out = rem;
}

void editor_draw_prompt(append_buffer *ab, const char *title, const char *input,
                        size_t length, const char *help) {
    size_t width = global_cfg.screencols;
    size_t room = width > 3 ? width - 3 : 0;
    int utf8_input = global_cfg.search_prompt && global_cfg.search_ascii &&
                     !global_cfg.search_disasm;
    size_t start = 0;
    if (utf8_input) {
        size_t visible = 0;
        prompt_utf8_visible(input, length, room, &start, &visible);
    } else {
        start = length > room ? length - room : 0;
    }
    for (size_t y = 0; y < global_cfg.screenrows; ++y) {
        append_to_buffer(ab, "\x1b[K", 3);
        if (y == 1) {
            append_clipped(ab, start ? "< " : "> ", 2, width, 0);
            if (utf8_input) {
                size_t used = 0;
                size_t i = start;
                while (i < length) {
                    size_t cols = 0;
                    int raw = 0;
                    size_t step = prompt_utf8_step(input, length, i, &cols, &raw);
                    if (used + cols > room)
                        break;
                    if (raw) {
                        append_to_buffer(ab, input + i, step);
                    } else {
                        char c = xlat_printable_byte((uint8_t)input[i]);
                        append_to_buffer(ab, &c, 1);
                    }
                    used += cols;
                    i += step;
                }
            } else {
                append_clipped(ab, input + start, length - start, room, 0);
            }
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
    const char *save = global_cfg.edit_exit_prompt == 2
        ? "s Save and quit"
        : global_cfg.edit_exit_prompt == 3
            ? "s Save and leave (update timestamp)"
            : "s Save and leave (keep timestamp)";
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

static void next_utf8_glyph(const char *text, size_t len, size_t pos,
                            size_t *step_bytes, size_t *cols, int *raw_utf8) {
    uint8_t byte = (uint8_t)text[pos];
    if (byte < 0x80) {
        *step_bytes = 1;
        *cols = 1;
        *raw_utf8 = 0;
        return;
    }
    uint32_t cp = 0;
    size_t seq_len = 0;
    if (xlat_decode_utf8((const uint8_t *)text + pos, len - pos, &cp, &seq_len)) {
        size_t w = text_character_columns(cp);
        if (w > 0) {
            *step_bytes = seq_len;
            *cols = w;
            *raw_utf8 = 1;
            return;
        }
    }
    *step_bytes = seq_len ? seq_len : 1;
    *cols = 1;
    *raw_utf8 = 0;
}

static size_t append_utf8_clipped(append_buffer *ab, const char *text,
                                  size_t len, size_t max_cols) {
    if (!max_cols)
        return 0;
    size_t total_cols = 0;
    for (size_t pos = 0; pos < len;) {
        size_t step_bytes = 0, cols = 0;
        int raw_utf8 = 0;
        next_utf8_glyph(text, len, pos, &step_bytes, &cols, &raw_utf8);
        total_cols += cols;
        pos += step_bytes;
    }
    int truncate = total_cols > max_cols;
    size_t limit = truncate ? max_cols - 1 : max_cols;
    size_t used_cols = 0;
    for (size_t pos = 0; pos < len;) {
        size_t step_bytes = 0, cols = 0;
        int raw_utf8 = 0;
        next_utf8_glyph(text, len, pos, &step_bytes, &cols, &raw_utf8);
        if (used_cols + cols > limit)
            break;
        if (raw_utf8) {
            append_to_buffer(ab, text + pos, step_bytes);
        } else {
            char ch = (uint8_t)text[pos] < 0x80 ? xlat_printable_byte((uint8_t)text[pos]) : '?';
            append_to_buffer(ab, &ch, 1);
        }
        used_cols += cols;
        pos += step_bytes;
    }
    if (truncate) {
        append_to_buffer(ab, "~", 1);
        used_cols += 1;
    }
    return used_cols;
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
    append_to_buffer(ab, "\x1b[7m", 4);
    size_t used_cols = append_utf8_clipped(ab, filename, strlen(filename), filename_width);
    append_spaces(ab, width - used_cols - status_len);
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
    } else if ((info_panel_is_open() || screenshot_prompt_is_open()) && expired) {
        message = info_panel_or_screenshot_message();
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
    } else if (crypt_viewer_is_open() && expired) {
        message = crypt_viewer_message();
    } else if (global_cfg.device_write_prompt && expired) {
        message = device_write_prompt_message();
    } else if (global_cfg.device_menu && expired) {
        message = device_menu_message();
    } else if (global_cfg.refer_browser && expired) {
        message = analysis_refer_message();
    } else if (global_cfg.architecture_menu) {
        message = global_cfg.screencols < 64 ? "Enter apply | Esc cancel"
            : "Up/Down j/k | PgUp/PgDn | Enter apply | Esc cancel | Ctrl-Q quit";
    } else if (global_cfg.view_menu) {
        message = global_cfg.screencols < 48 ? "Enter | F4 next | Esc cancel"
            : "1-3 or Enter choose | F4 next view | Esc cancel";
    } else if (global_cfg.color_picker && expired) {
        message = color_picker_message();
    } else if (expired) {
        if (global_cfg.editing) {
            if (global_cfg.edit_from_disasm || global_cfg.mode == DISASSEMBLER_MODE) {
                message = global_cfg.screencols < 40 ? "F9 save Tab asm Esc/F10"
                    : global_cfg.screencols < 84
                        ? "F9 save | Tab asm | Esc keep time | F10 new time | ^Q quit"
                        : "F9 save | Tab assemble | F5 goto | F7 find | Esc keep time | F10 new time | ^Q quit";
            } else {
                message = global_cfg.screencols < 40 ? "F9 save Tab Esc/F10"
                    : global_cfg.screencols < 84
                        ? "F9 save | Tab HEX/ASCII | Esc keep time | F10 new time | ^Q quit"
                        : "F9 save | Tab HEX/ASCII | F5 goto | F7 find | Esc keep time | F10 new time | ^Q quit";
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

/* Move the first row as little as needed to show the cursor. */
static void scroll_varying_rows(void) {
    size_t rows = global_cfg.screenrows;
    size_t cursor = text_row_start(global_cfg.cur_byte);
    size_t top = text_row_start(global_cfg.rowoff);
    size_t row = top, distance = 0;
    while (row < cursor && distance < 2 * rows) {
        text_next_row(row, &row);
        distance++;
    }
    if (row < cursor || cursor < top) {
        /* Far away: put the cursor in the last row going down, or the first going up. */
        top = cursor;
        for (size_t y = 1; row < cursor && y < rows && top; ++y)
            top = text_row_start(top - 1);
    } else {
        for (; distance >= rows; --distance)
            text_next_row(top, &top);
    }
    global_cfg.rowoff = top;
}

void editor_scroll(void) {
    if (!global_cfg.screenrows || !global_cfg.cur_screencols)
        return;
    if (global_cfg.mode == TEXT_MODE && text_rows_vary()) {
        scroll_varying_rows();
        return;
    }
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
    } else if (info_panel_is_open()) {
        info_panel_draw(ab);
    } else if (screenshot_prompt_is_open()) {
        screenshot_prompt_draw(ab);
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
    } else if (crypt_viewer_is_open()) {
        crypt_viewer_draw(ab);
    } else if (global_cfg.device_write_prompt) {
        device_write_prompt_draw(ab);
    } else if (global_cfg.device_menu) {
        device_menu_draw(ab);
    } else if (global_cfg.refer_browser) {
        analysis_refer_draw(ab);
    } else if (global_cfg.architecture_menu) {
        draw_architecture_menu(ab);
    } else if (global_cfg.view_menu) {
        draw_view_menu(ab);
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
    } else if (screenshot_prompt_is_open() && !global_cfg.edit_exit_prompt) {
        screenshot_prompt_place_cursor(ab);
    } else if (info_panel_is_open() && !global_cfg.edit_exit_prompt) {
        append_position(ab, 1, 1);
    } else if (crypt_viewer_is_open() && !global_cfg.edit_exit_prompt) {
        crypt_viewer_place_cursor(ab);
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
        size_t column;
        if (global_cfg.search_prompt && global_cfg.search_ascii &&
            !global_cfg.search_disasm) {
            size_t room = global_cfg.screencols > 3 ? global_cfg.screencols - 3 : 0;
            size_t start = 0;
            size_t visible = 0;
            prompt_utf8_visible(global_cfg.search_input, global_cfg.search_input_length,
                                room, &start, &visible);
            column = visible + 3;
        } else {
            column = length + 3;
        }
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
    } else if (!global_cfg.architecture_menu && !global_cfg.view_menu && !global_cfg.color_picker &&
        !global_cfg.edit_exit_prompt &&
        global_cfg.mode == TEXT_MODE &&
        global_cfg.screenrows && global_cfg.screencols) {
        size_t start = text_row_start(global_cfg.cur_byte);
        size_t cursor_row = global_cfg.cy - global_cfg.rowoff;
        size_t cursor_col = text_column(start, global_cfg.cur_byte);
        if (text_rows_vary()) {
            cursor_row = 0;
            for (size_t row = global_cfg.rowoff; row < start; ++cursor_row)
                text_next_row(row, &row);
            /* A line ending after a full row has no column of its own. */
            if (!text_rows_scroll() && cursor_col >= global_cfg.screencols)
                cursor_col = global_cfg.screencols - 1;
        }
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
