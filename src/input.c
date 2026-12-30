#include "lhiew/types.h"
#include "lhiew/input.h"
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
#include "lhiew/config.h"
#include "lhiew/crypt.h"
#include "lhiew/device.h"
#include "lhiew/disassembler.h"
#include "lhiew/editor.h"
#include "lhiew/executable_browser.h"
#include "lhiew/file_buffer.h"
#include "lhiew/help.h"
#include "lhiew/hex_edit.h"
#include "lhiew/macros.h"
#include "lhiew/names.h"
#include "lhiew/plugin.h"
#include "lhiew/render.h"
#include "lhiew/search.h"
#include "lhiew/strings.h"
#include "lhiew/terminal.h"
#include "lhiew/text_layout.h"
#include "lhiew/xlat.h"

#include <stdlib.h>
#include <string.h>

int editor_hex_digit(int key) {
    if (key >= '0' && key <= '9') return key - '0';
    if (key >= 'a' && key <= 'f') return key - 'a' + 10;
    if (key >= 'A' && key <= 'F') return key - 'A' + 10;
    return -1;
}

int editor_parse_hex(const char *text, size_t length, uint8_t *bytes,
                     size_t capacity, size_t *count) {
    int high = -1;
    size_t parsed = 0;
    *count = 0;
    for (size_t i = 0; i < length; ++i) {
        unsigned char c = (unsigned char)text[i];
        if (c == ' ' || c == '\t') {
            /* A separator may only fall between complete bytes. */
            if (high >= 0)
                return 0;
            continue;
        }
        int digit = editor_hex_digit(c);
        if (digit < 0)
            return 0;
        if (high < 0) {
            high = digit;
            continue;
        }
        if (parsed == capacity)
            return 0;
        bytes[parsed++] = (uint8_t)(high << 4 | digit);
        high = -1;
    }
    /* A trailing single digit is an incomplete byte, not a one-nibble value. */
    if (high >= 0)
        return 0;
    *count = parsed;
    return 1;
}

int editor_prompt_key(char *text, size_t *length, size_t capacity, int key) {
    if (!text || !length || !capacity)
        return 0;
    if (key == CTRL_KEY('u')) {
        *length = 0;
    } else if (key == 127 || key == CTRL_KEY('h')) {
        if (*length) --*length;
    } else if (key >= 32 && key < 127) {
        if (*length >= capacity - 1)
            return -1;
        text[(*length)++] = (char)key;
    } else {
        return 0;
    }
    text[*length] = '\0';
    return 1;
}

int editor_prompt_key_utf8(char *text, size_t *length, size_t capacity, int key) {
    if (!text || !length || !capacity)
        return 0;
    if (key == CTRL_KEY('u')) {
        *length = 0;
    } else if (key == 127 || key == CTRL_KEY('h')) {
        if (*length) {
            size_t pos = *length - 1;
            size_t cont = 0;
            while (pos > 0 && cont < 3 && (((unsigned char)text[pos]) & 0xC0) == 0x80) {
                pos--;
                cont++;
            }
            if (cont > 0 && ((unsigned char)text[pos]) >= 0xC0)
                *length = pos;
            else
                --*length;
        }
    } else if ((key >= 32 && key < 127) || (key >= 0x80 && key <= 0xff) ||
               (key >= -128 && key < 0)) {
        if (*length >= capacity - 1)
            return -1;
        text[(*length)++] = (char)(unsigned char)key;
    } else {
        return 0;
    }
    text[*length] = '\0';
    return 1;
}

size_t editor_menu_choice(size_t choice, size_t count, int key) {
    if (!count)
        return 0;
    if (choice >= count)
        choice = count - 1;
    size_t page = global_cfg.screenrows > 1 ? global_cfg.screenrows - 1 : 1;
    if (key == MOUSE_EVENT) {
        if (global_cfg.last_mouse_release)
            return choice;
        int base = global_cfg.last_mouse_button & ~28;
        if (base == 64)
            return choice ? choice - 1 : 0;
        if (base == 65)
            return choice + (choice < count - 1);
        if (base == 0 && global_cfg.last_mouse_row >= 2 &&
            global_cfg.last_mouse_row <= global_cfg.screenrows) {
            size_t first = (choice / page) * page;
            size_t clicked = first + (global_cfg.last_mouse_row - 2);
            if (clicked < count)
                return clicked;
        }
        return choice;
    }
    switch (key) {
        case ARROW_UP: case 'k':
            return choice ? choice - 1 : 0;
        case ARROW_DOWN: case 'j':
            return choice + (choice < count - 1);
        case PAGE_UP:
            return choice - (choice < page ? choice : page);
        case PAGE_DOWN:
            return choice + (count - choice - 1 < page ? count - choice - 1 : page);
        case HOME_KEY: case CTRL_HOME:
            return 0;
        case END_KEY: case CTRL_END:
            return count - 1;
        default:
            return choice;
    }
}

static size_t disassembler_cursor_row(size_t position) {
    if (global_cfg.disassembler_buffer) {
        for (size_t row = 0; row < global_cfg.screenrows; ++row) {
            const disassemblerRow *instruction = &global_cfg.disassembler_buffer[row];
            if (instruction->start_byte <= position && position < instruction->end_byte)
                return row;
        }
    }
    return global_cfg.screenrows;
}

static size_t disassembler_page_position(size_t position, int key) {
    size_t remaining = global_cfg.screenrows;
    size_t shift = 0;
    int preserve_shift = position < global_cfg.num_bytes;
    if (!remaining || !global_cfg.disassembler_buffer)
        return position;

    for (;;) {
        disassemble_block(position);
        size_t row = disassembler_cursor_row(position);
        if (row == global_cfg.screenrows) {
            if (key == PAGE_UP && remaining && position == global_cfg.num_bytes && position) {
                position--;
                remaining--;
                continue;
            }
            return position;
        }
        const disassemblerRow *current = &global_cfg.disassembler_buffer[row];
        if (preserve_shift) {
            shift = position - current->start_byte;
            preserve_shift = 0;
        }
        if (!remaining) {
            size_t length = current->end_byte - current->start_byte;
            return current->start_byte + (shift < length ? shift : length - 1);
        }

        /* Consume the rows already decoded before refreshing another viewport. */
        if (key == PAGE_UP) {
            size_t steps = row < remaining ? row : remaining;
            if (steps) {
                position = global_cfg.disassembler_buffer[row - steps].start_byte;
                remaining -= steps;
            } else if (current->start_byte) {
                position = current->start_byte - 1;
                remaining--;
            } else {
                return 0;
            }
        } else {
            size_t steps = 0;
            while (steps < remaining && row + steps + 1 < global_cfg.screenrows) {
                const disassemblerRow *next = &global_cfg.disassembler_buffer[row + steps + 1];
                if (next->start_byte >= next->end_byte)
                    break;
                steps++;
            }
            if (steps) {
                position = global_cfg.disassembler_buffer[row + steps].start_byte;
                remaining -= steps;
            } else {
                position = current->end_byte;
                remaining--;
            }
        }
    }
}

/* Move the cursor where rows vary in length. Up and Down keep its column. */
static size_t move_in_varying_rows(size_t position, int key) {
    size_t start = text_row_start(position), row = start;
    size_t steps = key == PAGE_UP || key == PAGE_DOWN ? global_cfg.screenrows : 1;
    switch (key) {
        case HOME_KEY:
            return start;
        case END_KEY:
            return text_offset_at(start, SIZE_MAX);
        case ARROW_UP:
        case 'k':
        case PAGE_UP:
            while (steps-- && row)
                row = text_row_start(row - 1);
            break;
        case ARROW_DOWN:
        case 'j':
        case PAGE_DOWN: {
            size_t next;
            while (steps-- && text_next_row(row, &next))
                row = next;
            if (row == start)
                return global_cfg.num_bytes;
            break;
        }
        default:
            return position;
    }
    return row == start ? position : text_offset_at(row, text_column(start, position));
}

void editor_move_cursor(int key) {
    if (global_cfg.window_too_small || !global_cfg.num_bytes)
        return;

    size_t position = global_cfg.cur_byte;
    size_t width = global_cfg.cur_screencols;
    global_cfg.edit_nibble = 0;
    if (key == ARROW_LEFT || key == 'h') {
        if (position) position--;
        if (global_cfg.mode == TEXT_MODE)
            position = text_character_start(position);
    } else if (key == ARROW_RIGHT || key == 'l') {
        size_t character = position;
        do {
            if (position < global_cfg.num_bytes) position++;
        } while (global_cfg.mode == TEXT_MODE && position < global_cfg.num_bytes &&
                 text_character_start(position) <= character);
    } else if (key == CTRL_HOME || key == CTRL_END) {
        position = key == CTRL_HOME ? 0 : global_cfg.num_bytes - 1;
    } else if (global_cfg.mode == DISASSEMBLER_MODE) {
        if (key == PAGE_UP || key == PAGE_DOWN) {
            global_cfg.cur_byte = disassembler_page_position(position, key);
            switch_mode();
            return;
        }
        disassemble_block(position);
        size_t row = disassembler_cursor_row(position);
        size_t start = row < global_cfg.screenrows
            ? global_cfg.disassembler_buffer[row].start_byte : position;
        size_t shift = position - start;
        switch (key) {
            case HOME_KEY:
                position = start;
                break;
            case END_KEY:
                if (row < global_cfg.screenrows)
                    position = global_cfg.disassembler_buffer[row].end_byte - 1;
                break;
            case ARROW_UP:
            case 'k':
                position = start ? start - 1 : 0;
                break;
            case ARROW_DOWN:
            case 'j':
                if (row < global_cfg.screenrows) {
                    size_t end = global_cfg.disassembler_buffer[row].end_byte;
                    position = end;
                    if (row + 1 < global_cfg.screenrows) {
                        disassemblerRow *next = &global_cfg.disassembler_buffer[row + 1];
                        if (next->end_byte > next->start_byte) {
                            size_t len = next->end_byte - next->start_byte;
                            position = next->start_byte + (shift < len ? shift : len - 1);
                        }
                    }
                }
                break;
        }
    } else if (global_cfg.mode == TEXT_MODE && text_rows_vary()) {
        position = move_in_varying_rows(position, key);
    } else {
        switch (key) {
            case HOME_KEY:
                position -= position % width;
                break;
            case END_KEY: {
                size_t remaining = global_cfg.num_bytes - position;
                size_t distance = width - position % width - 1;
                if (remaining)
                    position += distance < remaining ? distance : remaining - 1;
                break;
            }
            case ARROW_UP:
            case 'k':
                if (position >= width) position -= width;
                break;
            case ARROW_DOWN:
            case 'j':
                position += global_cfg.num_bytes - position < width
                    ? global_cfg.num_bytes - position : width;
                break;
            case PAGE_UP:
            case PAGE_DOWN: {
                size_t distance = global_cfg.screenrows > SIZE_MAX / width
                    ? SIZE_MAX : global_cfg.screenrows * width;
                if (key == PAGE_UP) {
                    position -= position < distance ? position : distance;
                } else {
                    size_t remaining = global_cfg.num_bytes - position;
                    position += remaining < distance ? remaining : distance;
                }
                break;
            }
        }
    }
    global_cfg.cur_byte = position;
    switch_mode();
}

void editor_change_mode(editorMode mode) {
    global_cfg.mode = mode;
    if (mode == DISASSEMBLER_MODE) {
        if (!global_cfg.cur_byte)
            architecture_jump_to_entry();
        /* Say again why an archive has no instructions to show. */
        architecture_report_archive();
    }
    switch_mode();
}

/* F2, F6 and Ctrl-F6, which work on blocks and references in the other views. */
static void text_view_keypress(int key) {
    char message[sizeof(global_cfg.statusmsg)];
    if (key == F2_KEY) {
        text_toggle_wrap();
        text_describe_wrap(message, sizeof(message));
    } else if (key == F6_KEY) {
        text_next_ending();
        text_describe_ending(message, sizeof(message));
    } else {
        text_toggle_tabs();
        text_describe_tabs(message, sizeof(message));
    }
    switch_mode();
    editor_set_status_message("%s", message);
}

static void architecture_menu_keypress(int key) {
    global_cfg.architecture_choice = editor_menu_choice(global_cfg.architecture_choice,
                                                       architecture_profile_count(), key);
    switch (key) {
        case '\x1b':
            global_cfg.architecture_menu = 0;
            return;
        case '\r':
        case '\n':
            architecture_select(global_cfg.architecture_choice);
            global_cfg.architecture_menu = 0;
            return;
    }
}

static void view_menu_apply(size_t mode) {
    global_cfg.view_menu = 0;
    /* Choosing the assembly view again must not jump to the entry point. */
    if (mode != (size_t)global_cfg.mode)
        editor_change_mode((editorMode)mode);
}

static void view_menu_keypress(int key) {
    global_cfg.view_choice = editor_menu_choice(global_cfg.view_choice, EDITOR_MODE_COUNT, key);
    switch (key) {
        case '\x1b':
            global_cfg.view_menu = 0;
            return;
        case '\r':
        case '\n':
            view_menu_apply(global_cfg.view_choice);
            return;
        case F4_KEY:
            view_menu_apply(((size_t)global_cfg.mode + 1) % EDITOR_MODE_COUNT);
            return;
        case '1':
        case '2':
        case '3':
            view_menu_apply((size_t)(key - '1'));
            return;
    }
}

/* Ctrl-Z returns to the shell; a resize while stopped is picked up on resume. */
static void suspend_editor(void) {
    terminal_suspend();
    editor_update_window_size();
}

static void quit_editor(void) {
    (void)terminal_write("\x1b[2J\x1b[H", 7);
    exit(0);
}

static void handle_view_mouse(void) {
    if (global_cfg.window_too_small || global_cfg.last_mouse_release)
        return;
    int base = global_cfg.last_mouse_button & ~28;
    if (base == 64) {
        editor_move_cursor(ARROW_UP);
        return;
    }
    if (base == 65) {
        editor_move_cursor(ARROW_DOWN);
        return;
    }
    if (base != 0 || !global_cfg.num_bytes)
        return;
    size_t row = global_cfg.last_mouse_row;
    size_t col = global_cfg.last_mouse_col;
    if (!row || !col || row > global_cfg.screenrows || col > global_cfg.screencols)
        return;
    size_t y = row - 1;
    size_t x = col - 1;

    if (global_cfg.mode == TEXT_MODE && text_rows_vary()) {
        size_t start = global_cfg.rowoff;
        while (y--)
            if (!text_next_row(start, &start))
                return;
        global_cfg.cur_byte = text_offset_at(start, x + global_cfg.text_col_offset);
        global_cfg.edit_nibble = 0;
        switch_mode();
        return;
    }

    if (global_cfg.mode == TEXT_MODE) {
        size_t columns = global_cfg.cur_screencols ? global_cfg.cur_screencols : 1;
        if (y > SIZE_MAX - global_cfg.rowoff)
            return;
        size_t file_row = global_cfg.rowoff + y;
        if (file_row > global_cfg.num_bytes / columns)
            return;
        size_t start = file_row * columns;
        size_t remaining = global_cfg.num_bytes - start;
        if (!remaining)
            return;
        size_t row_len = remaining < columns ? remaining : columns;
        size_t byte_col = x;
        if (global_cfg.text_col_offset && byte_col <= SIZE_MAX - global_cfg.text_col_offset)
            byte_col += global_cfg.text_col_offset;
        if (byte_col >= row_len)
            byte_col = row_len - 1;
        global_cfg.cur_byte = start + byte_col;
        global_cfg.edit_nibble = 0;
        switch_mode();
        return;
    }

    if (global_cfg.mode == HEX_MODE) {
        size_t offset_width = editor_offset_width();
        if (global_cfg.screencols < offset_width + 9)
            return;
        size_t columns = (global_cfg.screencols - offset_width - 5) / 4;
        if (columns > global_cfg.cur_screencols)
            columns = global_cfg.cur_screencols;
        if (!columns || y > SIZE_MAX - global_cfg.rowoff)
            return;
        size_t file_row = global_cfg.rowoff + y;
        if (file_row > global_cfg.num_bytes / columns)
            return;
        size_t start = file_row * columns;
        size_t remaining = global_cfg.num_bytes - start;
        if (!remaining)
            return;
        size_t row_len = remaining < columns ? remaining : columns;

        size_t hex_start = offset_width + 2;
        size_t hex_end = hex_start + 3 * columns;
        size_t ascii_start = hex_end + 2;
        size_t ascii_end = ascii_start + columns;
        size_t j = 0;
        int clicked_ascii = 0;
        int clicked_nibble = 0;

        if (x < hex_start) {
            j = 0;
        } else if (x < hex_end) {
            j = (x - hex_start) / 3;
            clicked_nibble = ((x - hex_start) % 3 == 1) ? 1 : 0;
        } else if (x >= ascii_start && x < ascii_end) {
            j = x - ascii_start;
            clicked_ascii = 1;
        } else {
            return;
        }
        if (j >= row_len)
            j = row_len - 1;
        global_cfg.cur_byte = start + j;
        if (global_cfg.editing) {
            global_cfg.edit_ascii = clicked_ascii;
            global_cfg.edit_nibble = clicked_ascii ? 0 : clicked_nibble;
        } else {
            global_cfg.edit_nibble = 0;
        }
        switch_mode();
        return;
    }

    if (global_cfg.mode == DISASSEMBLER_MODE) {
        if (!global_cfg.disassembler_buffer)
            return;
        if (global_cfg.disassembler_buffer[0].end_byte == 0 &&
            global_cfg.cur_byte < global_cfg.num_bytes)
            disassemble_block(global_cfg.cur_byte);
        const disassemblerRow *ins = &global_cfg.disassembler_buffer[y];
        if (ins->start_byte >= ins->end_byte || ins->start_byte >= global_cfg.num_bytes)
            return;
        size_t target = ins->start_byte;
        size_t offset_width = editor_offset_width();
        if (global_cfg.screencols > offset_width + 2) {
            size_t available = global_cfg.screencols - offset_width - 2;
            size_t raw_start = offset_width + 2;
            if (available >= 30 + 2 + 24 && x >= raw_start && x < raw_start + 30) {
                size_t byte_off = (x - raw_start) / 2;
                if (byte_off < ins->end_byte - ins->start_byte)
                    target = ins->start_byte + byte_off;
            }
        }
        global_cfg.cur_byte = target;
        global_cfg.edit_nibble = 0;
        switch_mode();
    }
}

static void leave_editor(int quit, int update_mtime) {
    global_cfg.goto_prompt = 0;
    global_cfg.rebase_prompt = 0;
    global_cfg.asm_prompt = 0;
    global_cfg.calc_prompt = 0;
    global_cfg.color_picker = 0;
    global_cfg.block_ops_prompt = 0;
    global_cfg.names_prompt = 0;
    global_cfg.device_write_prompt = 0;
    if (global_cfg.help_viewer)
        help_close();
    if (global_cfg.strings_browser)
        strings_browser_close();
    if (global_cfg.names_browser)
        names_browser_close();
    if (global_cfg.macro_manager)
        macros_manager_close();
    if (global_cfg.plugin_menu)
        plugin_menu_close();
    if (global_cfg.device_menu)
        device_menu_close();
    if (global_cfg.refer_browser)
        analysis_refer_close();
    if (global_cfg.editing && hex_edit_dirty_count()) {
        global_cfg.edit_exit_prompt = quit ? 2 : (update_mtime ? 3 : 1);
        return;
    }
    if (quit)
        quit_editor();
    if (global_cfg.editing) {
        if (!hex_edit_leave(update_mtime))
            return;
    }
}

static void edit_exit_keypress(int key) {
    int quit = global_cfg.edit_exit_prompt == 2;
    int update_mtime = global_cfg.edit_exit_prompt == 3;
    if (key == '\x1b') {
        global_cfg.edit_exit_prompt = 0;
        return;
    }
    if (key != 's' && key != 'S' && key != 'd' && key != 'D')
        return;
    /* Dismiss the prompt on an error so the failure message is visible. */
    global_cfg.edit_exit_prompt = 0;
    if ((key == 's' || key == 'S') && !hex_edit_save())
        return;
    if (quit)
        quit_editor();
    (void)hex_edit_leave(update_mtime);
}

static void open_goto_prompt(void) {
    global_cfg.goto_prompt = 1;
    global_cfg.goto_length = 0;
    global_cfg.goto_input[0] = '\0';
    global_cfg.goto_history_index = global_cfg.goto_history_count;
    global_cfg.edit_nibble = 0;
    global_cfg.statusmsg[0] = '\0';
}

static void open_rebase_prompt(void) {
    global_cfg.rebase_prompt = 1;
    global_cfg.goto_length = 0;
    global_cfg.goto_input[0] = '\0';
    global_cfg.edit_nibble = 0;
    global_cfg.statusmsg[0] = '\0';
}

static void load_goto_history(size_t index) {
    if (index >= global_cfg.goto_history_count) {
        global_cfg.goto_length = 0;
        global_cfg.goto_input[0] = '\0';
        return;
    }
    const char *entry = global_cfg.goto_history[index];
    size_t len = strlen(entry);
    if (len >= sizeof(global_cfg.goto_input))
        len = sizeof(global_cfg.goto_input) - 1;
    memcpy(global_cfg.goto_input, entry, len);
    global_cfg.goto_input[len] = '\0';
    global_cfg.goto_length = len;
}

int editor_goto(const char *text, size_t length) {
    size_t target = 0;
    char error[sizeof(global_cfg.statusmsg)] = {0};
    if (!addressing_parse_goto(text, length, &target, error, sizeof(error))) {
        editor_set_status_message("%s", error);
        return 0;
    }
    addressing_history_push(text, length);
    if (target != global_cfg.cur_byte)
        addressing_jump_push(global_cfg.cur_byte);
    global_cfg.cur_byte = target;
    switch_mode();
    return 1;
}

int editor_goto_entry(void) {
    size_t prev = global_cfg.cur_byte;
    if (architecture_jump_to_entry()) {
        if (global_cfg.cur_byte != prev)
            addressing_jump_push(prev);
        return 1;
    }
    editor_set_status_message("No entry point in this file");
    return 0;
}

static void goto_keypress(int key) {
    if (key == '\x1b') {
        global_cfg.goto_prompt = 0;
    } else if (key == '\r' || key == '\n') {
        if (!editor_goto(global_cfg.goto_input, global_cfg.goto_length))
            return;
        global_cfg.goto_prompt = 0;
        global_cfg.statusmsg[0] = '\0';
    } else if (key == ARROW_UP) {
        if (global_cfg.goto_history_index > 0) {
            global_cfg.goto_history_index--;
            load_goto_history(global_cfg.goto_history_index);
            global_cfg.statusmsg[0] = '\0';
        }
    } else if (key == ARROW_DOWN) {
        if (global_cfg.goto_history_index < global_cfg.goto_history_count) {
            global_cfg.goto_history_index++;
            load_goto_history(global_cfg.goto_history_index);
            global_cfg.statusmsg[0] = '\0';
        }
    } else if (key == PAGE_DOWN) {
        if (global_cfg.goto_history_count > 0) {
            if (global_cfg.goto_history_index == 0 ||
                global_cfg.goto_history_index >= global_cfg.goto_history_count)
                global_cfg.goto_history_index = global_cfg.goto_history_count - 1;
            else
                global_cfg.goto_history_index--;
            load_goto_history(global_cfg.goto_history_index);
            global_cfg.statusmsg[0] = '\0';
        }
    } else if ((key >= 32 && key < 127) ||
               key == 127 || key == CTRL_KEY('h') || key == CTRL_KEY('u')) {
        if (editor_prompt_key(global_cfg.goto_input, &global_cfg.goto_length,
                              sizeof(global_cfg.goto_input), key) < 0)
            editor_set_status_message("Offset too long; Backspace to correct");
        else
            global_cfg.statusmsg[0] = '\0';
    }
}

static void rebase_keypress(int key) {
    if (key == '\x1b') {
        global_cfg.rebase_prompt = 0;
    } else if (key == CTRL_F5) {
        if (addressing_rebase("*0", 2))
            global_cfg.rebase_prompt = 0;
    } else if (key == '\r' || key == '\n') {
        if (!addressing_rebase(global_cfg.goto_input, global_cfg.goto_length))
            return;
        global_cfg.rebase_prompt = 0;
    } else if ((key >= 32 && key < 127) ||
               key == 127 || key == CTRL_KEY('h') || key == CTRL_KEY('u')) {
        if (editor_prompt_key(global_cfg.goto_input, &global_cfg.goto_length,
                              sizeof(global_cfg.goto_input), key) < 0)
            editor_set_status_message("Base too long; Backspace to correct");
        else
            global_cfg.statusmsg[0] = '\0';
    }
}

static void edit_keypress(int key) {
    switch (key) {
        case '\x1b':
            leave_editor(0, 0);
            return;
        case F10_KEY:
            leave_editor(0, 1);
            return;
        case F9_KEY:
            if (hex_edit_save())
                global_cfg.edit_nibble = 0;
            return;
        case CTRL_F10:
            config_save_session(NULL);
            return;
        case CTRL_KEY('u'):
            hex_edit_undo();
            return;
        case CTRL_KEY('r'):
            hex_edit_redo();
            return;
        case F5_KEY:
            open_goto_prompt();
            return;
        case F6_KEY:
            analysis_refer_open();
            return;
        case CTRL_F6:
            analysis_refer_next();
            return;
        case F7_KEY:
            search_open_prompt();
            return;
        case SHIFT_F7:
            search_repeat(global_cfg.search_backward);
            return;
        case CTRL_F7:
            crypt_viewer_open();
            return;
        case ALT_F3:
            crypt_viewer_run_or_open();
            return;
        case ALT_S:
            search_yank_cursor(16);
            return;
        case SHIFT_ALT_S:
            search_yank_cursor(48);
            return;
        case F8_KEY:
            executable_browser_open();
            return;
        case F2_KEY:
            block_ops_open_put();
            return;
        case SHIFT_F4:
            block_ops_open_print();
            return;
        case CTRL_F2:
            block_ops_open_get();
            return;
        case ALT_F2:
            block_ops_open_fill();
            return;
        case ALT_F6:
            strings_browser_open();
            return;
        case ALT_F9:
            analysis_toggle_byte_step();
            return;
        case F11_KEY:
            plugin_menu_open();
            return;
        case F12_KEY:
            names_browser_open();
            return;
        case SHIFT_F12:
            names_open_symbol_prompt();
            return;
        case ALT_EQUALS:
            calc_open_prompt();
            return;
        case ALT_F1:
            editor_toggle_virtual_addresses();
            return;
        case F3_KEY:
            if (global_cfg.architecture == ARCH_X86 &&
                (global_cfg.edit_from_disasm || global_cfg.mode == DISASSEMBLER_MODE))
                assembler_open_prompt();
            return;
        case '\t':
            if (global_cfg.edit_from_disasm || global_cfg.mode == DISASSEMBLER_MODE) {
                assembler_open_prompt();
                return;
            }
            global_cfg.edit_ascii = !global_cfg.edit_ascii;
            global_cfg.edit_nibble = 0;
            global_cfg.statusmsg[0] = '\0';
            return;
        case 127:
        case CTRL_KEY('h'):
            editor_move_cursor(ARROW_LEFT);
            return;
        case HOME_KEY:
        case END_KEY:
        case CTRL_HOME:
        case CTRL_END:
        case PAGE_UP:
        case PAGE_DOWN:
        case ARROW_UP:
        case ARROW_DOWN:
        case ARROW_LEFT:
        case ARROW_RIGHT:
            editor_move_cursor(key);
            return;
        case MOUSE_EVENT:
            handle_view_mouse();
            return;
    }
    int digit = editor_hex_digit(key);
    if ((global_cfg.edit_ascii && (key < 32 || key >= 127)) ||
        (!global_cfg.edit_ascii && digit < 0))
        return;
    size_t offset = global_cfg.cur_byte;
    if (offset >= global_cfg.num_bytes) {
        editor_set_status_message("End of file: overwrite existing bytes only");
        return;
    }
    if (!hex_edit_check_file())
        return;
    uint8_t current = file_byte(offset);
    uint8_t typed = 0;
    if (global_cfg.edit_ascii) {
        /* The pane shows bytes through the character table, so type through it too. */
        typed = xlat_map_in((uint8_t)key);
        if (xlat_map_out(typed) != key) {
            editor_set_status_message("'%c' is not in the %s table", key, xlat_current_name());
            return;
        }
    }
    uint8_t byte = global_cfg.edit_ascii ? typed
        : global_cfg.edit_nibble
            ? (current & 0xf0) | (uint8_t)digit
            : (current & 0x0f) | (uint8_t)(digit << 4);
    if (!hex_edit_set_byte(offset, byte))
        return;
    global_cfg.statusmsg[0] = '\0';
    if (global_cfg.edit_ascii || global_cfg.edit_nibble) {
        global_cfg.cur_byte++;
        global_cfg.edit_nibble = 0;
        switch_mode();
    } else {
        global_cfg.edit_nibble = 1;
    }
}

static void dispatch_key_internal(int c, int from_macro) {
    if (global_cfg.edit_exit_prompt) {
        if (!from_macro && macros_is_recording() && c &&
            c != CTRL_KEY('q') && c != CTRL_KEY('c') && c != CTRL_KEY('z') &&
            c != CTRL_DOT && c != CTRL_MINUS)
            macros_record_key(c);
        edit_exit_keypress(c);
        return;
    }
    /* Ctrl-C quits like Ctrl-Q, so pending edits still reach the exit prompt. */
    if (c == CTRL_KEY('q') || c == CTRL_KEY('c')) {
        if (macros_is_playing())
            macros_stop();
        if (macros_is_recording())
            macros_record_stop();
        leave_editor(1, 1);
        return;
    }
    if (c == CTRL_KEY('z')) {
        suspend_editor();
        return;
    }
    if (editor_update_window_size())
        editor_refresh_screen();
    if (!c || global_cfg.window_too_small)
        return;
    if (global_cfg.help_viewer) {
        help_keypress(c);
        return;
    }
    if (info_panel_is_open()) {
        info_panel_keypress(c);
        return;
    }
    if (screenshot_prompt_is_open()) {
        screenshot_prompt_keypress(c);
        return;
    }
    if (c == F1_KEY) {
        help_open();
        return;
    }
    /* Ctrl-. toggles macro recording (never recorded itself; ignored in playback). */
    if (c == CTRL_DOT) {
        if (!from_macro) {
            if (global_cfg.macro_manager)
                macros_manager_close();
            macros_record_toggle();
        }
        return;
    }
    if (global_cfg.macro_manager) {
        macros_keypress(c);
        return;
    }
    if (c == CTRL_MINUS && !from_macro) {
        if (macros_is_recording())
            macros_record_stop();
        if (macros_is_playing())
            macros_stop();
        macros_manager_open();
        return;
    }
    if (c >= CTRL_0 && c <= CTRL_8) {
        size_t slot = (size_t)(c - CTRL_0);
        if (!from_macro && macros_is_recording()) {
            if (slot == 0) {
                editor_set_status_message("Cannot play Macro0 while recording");
                return;
            }
            macros_record_key(c);
        }
        macros_play(slot);
        return;
    }
    if (!from_macro && macros_is_recording() && c != MOUSE_EVENT)
        macros_record_key(c);
    if (global_cfg.goto_prompt) {
        goto_keypress(c);
        return;
    }
    if (global_cfg.rebase_prompt) {
        rebase_keypress(c);
        return;
    }
    if (c == ALT_F9 && global_cfg.search_prompt) {
        analysis_toggle_byte_step();
        return;
    }
    if (global_cfg.search_prompt) {
        search_keypress(c);
        return;
    }
    if (global_cfg.calc_prompt) {
        calc_keypress(c);
        return;
    }
    if (global_cfg.block_ops_prompt) {
        block_ops_keypress(c);
        return;
    }
    if (global_cfg.executable_browser) {
        executable_browser_keypress(c);
        return;
    }
    if (global_cfg.strings_browser) {
        strings_browser_keypress(c);
        return;
    }
    if (global_cfg.names_browser || global_cfg.names_prompt) {
        names_keypress(c);
        return;
    }
    if (global_cfg.plugin_menu) {
        plugin_menu_keypress(c);
        return;
    }
    if (global_cfg.device_write_prompt) {
        device_write_prompt_keypress(c);
        return;
    }
    if (global_cfg.device_menu) {
        device_menu_keypress(c);
        return;
    }
    if (global_cfg.refer_browser) {
        analysis_refer_keypress(c);
        return;
    }
    if (crypt_viewer_is_open()) {
        crypt_viewer_keypress(c);
        return;
    }
    if (global_cfg.asm_prompt) {
        assembler_keypress(c);
        return;
    }
    if (global_cfg.editing) {
        edit_keypress(c);
        return;
    }
    if (global_cfg.architecture_menu) {
        architecture_menu_keypress(c);
        return;
    }
    if (global_cfg.view_menu) {
        view_menu_keypress(c);
        return;
    }
    if (global_cfg.color_picker) {
        color_picker_keypress(c);
        return;
    }
    /* A label on screen comes before the other meaning of its letter. */
    if (global_cfg.mode == DISASSEMBLER_MODE && disassembler_jump_key(c))
        return;
    switch (c) {
        case F8_KEY:
        case 'b':
            executable_browser_open();
            break;
        case CTRL_F10:
            config_save_session(NULL);
            break;
        case F2_KEY:
            if (global_cfg.mode == TEXT_MODE)
                text_view_keypress(c);
            else
                block_ops_open_put();
            break;
        case SHIFT_F2:
            block_ops_open_delete();
            break;
        case SHIFT_F3:
            block_ops_open_insert();
            break;
        case SHIFT_F4:
            block_ops_open_print();
            break;
        case SHIFT_F5:
            block_ops_open_copy();
            break;
        case SHIFT_F6:
            block_ops_open_move();
            break;
        case INS_KEY:
            global_cfg.insert_mode = !global_cfg.insert_mode;
            editor_set_status_message(global_cfg.insert_mode
                                      ? "Insert mode (I)" : "Overwrite mode (O)");
            break;
        case CTRL_F2:
            block_ops_open_get();
            break;
        case ALT_F2:
            block_ops_open_fill();
            break;
        case ALT_F6:
            strings_browser_open();
            break;
        case F11_KEY:
            plugin_menu_open();
            break;
        case F12_KEY:
            names_browser_open();
            break;
        case SHIFT_F12:
        case ':':
            names_open_symbol_prompt();
            break;
        case ';':
            names_open_comment_prompt();
            break;
        case '$':
            clipboard_copy_current_offset();
            break;
        case ALT_I:
        case '?':
            info_panel_open();
            break;
        case ALT_P:
            screenshot_prompt_open();
            break;
        case ALT_B:
            editor_toggle_beep();
            break;
        case MOUSE_EVENT:
            handle_view_mouse();
            break;
        case ALT_F8:
            xlat_cycle();
            break;
        case CTRL_LEFT:
            if (global_cfg.mode == TEXT_MODE) {
                global_cfg.text_col_offset = global_cfg.text_col_offset > TEXT_HSCROLL_STEP
                    ? global_cfg.text_col_offset - TEXT_HSCROLL_STEP : 0;
            }
            break;
        case CTRL_RIGHT:
            if (global_cfg.mode == TEXT_MODE && !text_rows_scroll())
                editor_set_status_message("Rows already fit the screen");
            else if (global_cfg.mode == TEXT_MODE &&
                global_cfg.text_col_offset <= SIZE_MAX - TEXT_HSCROLL_STEP) {
                global_cfg.text_col_offset += TEXT_HSCROLL_STEP;
            }
            break;
        case ALT_F3:
            device_menu_open();
            break;
        case F3_KEY: {
            int from_disasm = (global_cfg.mode == DISASSEMBLER_MODE);
            if (global_cfg.is_block_device && !global_cfg.device_write_confirmed) {
                device_write_prompt_open(from_disasm);
                break;
            }
            if (hex_edit_begin()) {
                global_cfg.edit_ascii = 0;
                global_cfg.edit_nibble = 0;
                global_cfg.edit_from_disasm = from_disasm;
                if (global_cfg.cur_byte == global_cfg.num_bytes && global_cfg.num_bytes)
                    global_cfg.cur_byte--;
                editor_change_mode(HEX_MODE);
            }
            break;
        }
        case F5_KEY:
        case 'g':
            open_goto_prompt();
            break;
        case CTRL_F5:
            open_rebase_prompt();
            break;
        case F6_KEY:
            if (global_cfg.mode == TEXT_MODE)
                text_view_keypress(c);
            else
                analysis_refer_open();
            break;
        case CTRL_F6:
            if (global_cfg.mode == TEXT_MODE)
                text_view_keypress(c);
            else
                analysis_refer_next();
            break;
        case CTRL_KEY('g'):
            analysis_go_cursor();
            break;
        case 'G':
            if (global_cfg.mode == HEX_MODE || global_cfg.mode == DISASSEMBLER_MODE)
                analysis_go_cursor();
            break;
        case 127:
        case CTRL_KEY('h'):
            if (global_cfg.mode == DISASSEMBLER_MODE)
                disassembler_jump_back();
            else
                addressing_jump_pop();
            break;
        case F7_KEY:
        case 's':
            search_open_prompt();
            break;
        case ALT_EQUALS:
        case '=':
            calc_open_prompt();
            break;
        case SHIFT_F7:
            search_repeat(global_cfg.search_backward);
            break;
        case CTRL_F7:
            search_find_other_byte(global_cfg.search_backward);
            break;
        case ALT_S:
            search_yank_cursor(16);
            break;
        case SHIFT_ALT_S:
            search_yank_cursor(48);
            break;
        case 'i':
            if (global_cfg.mode == DISASSEMBLER_MODE)
                disassembler_toggle_syntax();
            break;
        case '/':
            if (global_cfg.mode == DISASSEMBLER_MODE)
                disassembler_force_resync(global_cfg.cur_byte);
            break;
        case ALT_F9:
            analysis_toggle_byte_step();
            break;
        case 'n':
            search_repeat(0);
            break;
        case 'N':
            search_repeat(1);
            break;
        case '+':
            bookmarks_push();
            break;
        case '-':
            bookmarks_restore_current();
            break;
        case ALT_MINUS:
            bookmarks_delete_current();
            break;
        case ALT_0:
            bookmarks_clear_mode();
            break;
        case ALT_1:
        case ALT_2:
        case ALT_3:
        case ALT_4:
        case ALT_5:
        case ALT_6:
        case ALT_7:
        case ALT_8:
            bookmarks_restore((size_t)(c - ALT_1 + 1));
            break;
        case CTRL_KEY('m'):
            editor_change_mode(global_cfg.mode == 0 ? DISASSEMBLER_MODE : global_cfg.mode - 1);
            break;
        case 'm':
            editor_change_mode((global_cfg.mode + 1) % EDITOR_MODE_COUNT);
            break;
        case F4_KEY:
            global_cfg.view_menu = 1;
            global_cfg.view_choice = (size_t)global_cfg.mode;
            break;
        case SHIFT_F1:
        case 'a':
            global_cfg.architecture_menu = 1;
            global_cfg.architecture_choice = architecture_current_profile();
            break;
        case ALT_F1:
            editor_toggle_virtual_addresses();
            break;
        case 'e':
            if (editor_goto_entry())
                editor_change_mode(DISASSEMBLER_MODE);
            break;
        case 'o': {
            if (global_cfg.architecture != ARCH_X86) {
                editor_set_status_message("Use a / Shift-F1 to select architecture");
                break;
            }
            disassemblerMode next = (global_cfg.disassembler_mode + 1) % 4;
            for (size_t index = 1; index < architecture_profile_count(); ++index) {
                const architectureProfile *profile = architecture_profile(index);
                if (profile->spec.id == ARCH_X86 && profile->spec.x86_mode == next) {
                    architecture_select(index);
                    break;
                }
            }
            break;
        }
        case '*':
            if (global_cfg.mode == HEX_MODE || global_cfg.mode == DISASSEMBLER_MODE)
                block_toggle_mark();
            break;
        case CTRL_STAR:
        case CTRL_KEY('a'):
            if (global_cfg.mode == HEX_MODE || global_cfg.mode == DISASSEMBLER_MODE)
                block_select_all();
            break;
        case ALT_STAR:
            if (global_cfg.mode == HEX_MODE || global_cfg.mode == DISASSEMBLER_MODE)
                block_resize_to_cursor();
            break;
        case ALT_M:
            if (global_cfg.mode == HEX_MODE || global_cfg.mode == DISASSEMBLER_MODE)
                color_markers_toggle_or_pick();
            break;
        case SHIFT_ALT_M:
            if (global_cfg.mode == HEX_MODE || global_cfg.mode == DISASSEMBLER_MODE)
                color_markers_assign_random();
            break;
        case ALT_N:
            if (global_cfg.mode == HEX_MODE || global_cfg.mode == DISASSEMBLER_MODE)
                color_markers_next();
            break;
        case SHIFT_ALT_N:
            if (global_cfg.mode == HEX_MODE || global_cfg.mode == DISASSEMBLER_MODE)
                color_markers_prev();
            break;
        case '[':
            if (global_cfg.mode == HEX_MODE || global_cfg.mode == DISASSEMBLER_MODE)
                block_goto_start();
            break;
        case ']':
            if (global_cfg.mode == HEX_MODE || global_cfg.mode == DISASSEMBLER_MODE)
                block_goto_end();
            break;
        case SHIFT_UP:
        case SHIFT_DOWN:
            if (global_cfg.mode == HEX_MODE) {
                size_t step = global_cfg.cur_screencols ? global_cfg.cur_screencols : 1;
                ptrdiff_t delta = step > (size_t)PTRDIFF_MAX ? PTRDIFF_MAX : (ptrdiff_t)step;
                block_shift(c == SHIFT_UP ? -delta : delta);
            }
            break;
        case HOME_KEY:
        case END_KEY:
        case CTRL_HOME:
        case CTRL_END:
        case PAGE_UP:
        case PAGE_DOWN:
        case ARROW_UP:
        case ARROW_DOWN:
        case ARROW_LEFT:
        case ARROW_RIGHT:
        case 'h':
        case 'l':
        case 'k':
        case 'j':
            editor_move_cursor(c);
            break;
        case 'A':
            if (global_cfg.mode == DISASSEMBLER_MODE)
                assembler_open_prompt();
            break;
    }
}

void editor_dispatch_key(int key) {
    dispatch_key_internal(key, 0);
}

void editor_dispatch_macro_key(int key) {
    dispatch_key_internal(key, 1);
    macros_finish_step();
}

void editor_process_keypress(void) {
    int c = editor_read_key();
    if (macros_consume_playback_flag()) {
        editor_dispatch_macro_key(c);
        return;
    }
    editor_dispatch_key(c);
}
