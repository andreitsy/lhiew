#include "lhiew/types.h"
#include "lhiew/addressing.h"
#include "lhiew/architecture.h"
#include "lhiew/binary.h"
#include "lhiew/clipboard.h"
#include "lhiew/editor.h"
#include "lhiew/file_buffer.h"
#include "lhiew/input.h"
#include "lhiew/render.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

static int ascii_is_space(unsigned char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static void trim_span(const char **text, size_t *length) {
    const char *p = *text;
    size_t len = *length;
    while (len && ascii_is_space((unsigned char)*p)) {
        p++;
        len--;
    }
    while (len && ascii_is_space((unsigned char)p[len - 1]))
        len--;
    *text = p;
    *length = len;
}

static int iequals(const char *text, size_t length, const char *literal) {
    size_t lit_len = strlen(literal);
    if (length != lit_len)
        return 0;
    for (size_t i = 0; i < length; ++i) {
        if (tolower((unsigned char)text[i]) != tolower((unsigned char)literal[i]))
            return 0;
    }
    return 1;
}

static int parse_u64_hex(const char *text, size_t length, uint64_t *value) {
    char clean[65];
    size_t clean_len = clipboard_sanitize_hex_number(text, length, clean, sizeof(clean));
    if (!clean_len)
        return 0;
    uint64_t result = 0;
    for (size_t i = 0; i < clean_len; ++i) {
        int digit = editor_hex_digit((unsigned char)clean[i]);
        if (digit < 0 || result > (UINT64_MAX - (uint64_t)digit) / 16)
            return 0;
        result = result * 16 + (uint64_t)digit;
    }
    *value = result;
    return 1;
}

static int parse_u64_dec(const char *text, size_t length, uint64_t *value) {
    if (!length)
        return 0;
    uint64_t result = 0;
    for (size_t i = 0; i < length; ++i) {
        unsigned char c = (unsigned char)text[i];
        if (c < '0' || c > '9')
            return 0;
        uint64_t digit = (uint64_t)(c - '0');
        if (result > (UINT64_MAX - digit) / 10)
            return 0;
        result = result * 10 + digit;
    }
    *value = result;
    return 1;
}

static int parse_u64_number(const char *text, size_t length, uint64_t *value) {
    if (!length)
        return 0;
    int has_0x = length > 1 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X');
    if (!has_0x && (text[length - 1] == 't' || text[length - 1] == 'T'))
        return parse_u64_dec(text, length - 1, value);
    return parse_u64_hex(text, length, value);
}

static uint64_t unrebased_address_at(size_t offset) {
    binaryRegion region;
    if (architecture_region(offset, &region))
        return region.address + (uint64_t)(offset - region.offset);
    return (uint64_t)offset;
}

static int container_active(const binaryInfo *info) {
    return info &&
        (info->status == BINARY_DETECTED ||
         (info->status == BINARY_UNSUPPORTED && global_cfg.architecture_manual)) &&
        info->format != BINARY_FORMAT_RAW;
}

/* What a manual base adds to the addresses that the file itself holds. */
static uint64_t stored_address_delta(void) {
    return global_cfg.has_rebase && container_active(architecture_binary_info())
        ? (uint64_t)global_cfg.rebase_delta : 0;
}

uint64_t addressing_stored_to_local(uint64_t stored) {
    return stored + stored_address_delta();
}

uint64_t addressing_local_to_stored(uint64_t local) {
    return local - stored_address_delta();
}

int addressing_offset_to_local(size_t offset, uint64_t *local) {
    if (!local || offset > global_cfg.num_bytes)
        return 0;
    uint64_t addr = unrebased_address_at(offset);
    if (global_cfg.has_rebase)
        addr += (uint64_t)global_cfg.rebase_delta;
    *local = addr;
    return 1;
}

int addressing_local_to_offset(uint64_t local, size_t *offset) {
    if (!offset)
        return 0;
    uint64_t target = global_cfg.has_rebase
        ? local - (uint64_t)global_cfg.rebase_delta : local;

    const binaryInfo *info = architecture_binary_info();
    if (container_active(info)) {
        byteSource file = file_source();
        if (info->format == BINARY_FORMAT_PE || info->format == BINARY_FORMAT_TE) {
            uint64_t section_align = info->section_alignment ? info->section_alignment : 0x1000;
            if (target < section_align) {
                binaryRegion current;
                if (architecture_region(global_cfg.cur_byte, &current)) {
                    if (target < current.size) {
                        *offset = current.offset + (size_t)target;
                        return 1;
                    }
                    return 0;
                }
            }
            if (binary_address_to_offset(&file, info, target, offset))
                return 1;
            if (info->image_base && target < info->image_base &&
                target <= UINT64_MAX - info->image_base &&
                binary_address_to_offset(&file, info, info->image_base + target, offset))
                return 1;
            return 0;
        }
        if (info->format == BINARY_FORMAT_NE) {
            /* Hiew NE local addressing: .SSSSOOOO selects segment SSSS (1-based)
               at offset OOOO; .OOOO (high word 0) addresses the current segment. */
            if (target <= 0xFFFFu) {
                binaryRegion current;
                if (!architecture_region(global_cfg.cur_byte, &current))
                    return 0;
                uint64_t seg_addr = (current.address & ~UINT64_C(0xFFFF)) | target;
                return binary_address_to_offset(&file, info, seg_addr, offset);
            }
            return binary_address_to_offset(&file, info, target, offset);
        }
        return architecture_address_to_offset_near(target, global_cfg.cur_byte, offset) ||
               binary_address_to_offset(&file, info, target, offset);
    }

    if (target <= (uint64_t)global_cfg.num_bytes) {
        *offset = (size_t)target;
        return 1;
    }
    return 0;
}

static void set_invalid_offset_error(char *error, size_t error_size) {
    if (error && error_size)
        snprintf(error, error_size, "Invalid offset; enter hex from 0 to %zx",
                 global_cfg.num_bytes);
}

int addressing_parse_goto(const char *text, size_t length, size_t *target,
                          char *error, size_t error_size) {
    if (!text || !target) {
        set_invalid_offset_error(error, error_size);
        return 0;
    }
    trim_span(&text, &length);
    if (!length) {
        set_invalid_offset_error(error, error_size);
        return 0;
    }

    /* Special tokens (case-insensitive): OEP / entry, END. */
    if (iequals(text, length, "oep") || iequals(text, length, "entry")) {
        const binaryInfo *info = architecture_binary_info();
        if (info && info->has_entry && info->entry_offset < global_cfg.num_bytes) {
            *target = info->entry_offset;
            return 1;
        }
        if (error && error_size)
            snprintf(error, error_size, "No entry point in this file");
        return 0;
    }
    if (iequals(text, length, "end")) {
        *target = global_cfg.num_bytes ? global_cfg.num_bytes - 1 : 0;
        return 1;
    }

    /* Local/VA offset prefixed with '.'. */
    if (text[0] == '.') {
        const char *num = text + 1;
        size_t num_len = length - 1;
        trim_span(&num, &num_len);
        uint64_t local_addr = 0;
        if (!parse_u64_number(num, num_len, &local_addr)) {
            set_invalid_offset_error(error, error_size);
            return 0;
        }
        if (!addressing_local_to_offset(local_addr, target)) {
            if (error && error_size)
                snprintf(error, error_size, "Incorrect jump calculation");
            return 0;
        }
        return 1;
    }

    /* Relative offset prefixed with '+' or '-'. */
    if (text[0] == '+' || text[0] == '-') {
        int negative = text[0] == '-';
        uint64_t delta = 0;
        if (!parse_u64_number(text + 1, length - 1, &delta)) {
            set_invalid_offset_error(error, error_size);
            return 0;
        }
        if (negative) {
            *target = delta >= (uint64_t)global_cfg.cur_byte
                ? 0 : global_cfg.cur_byte - (size_t)delta;
        } else {
            size_t remaining = global_cfg.num_bytes - global_cfg.cur_byte;
            *target = delta >= (uint64_t)remaining
                ? global_cfg.num_bytes : global_cfg.cur_byte + (size_t)delta;
        }
        return 1;
    }

    /* Absolute offset: hex (with optional 0x) or decimal with 't' suffix. */
    uint64_t offset = 0;
    if (!parse_u64_number(text, length, &offset) || offset > (uint64_t)global_cfg.num_bytes) {
        set_invalid_offset_error(error, error_size);
        return 0;
    }
    *target = (size_t)offset;
    return 1;
}

static void clear_disassembler_cache(void) {
    if (global_cfg.disassembler_buffer && global_cfg.screenrows) {
        memset(global_cfg.disassembler_buffer, 0,
               global_cfg.screenrows * sizeof(disassemblerRow));
    }
}

int addressing_rebase(const char *text, size_t length) {
    if (!text)
        length = 0;
    else
        trim_span(&text, &length);

    int relative_to_cursor = 0;
    uint64_t target_addr = 0;
    if (!length) {
        relative_to_cursor = 1;
        target_addr = 0;
    } else if (text[0] == '*') {
        relative_to_cursor = 1;
        const char *num = text + 1;
        size_t num_len = length - 1;
        trim_span(&num, &num_len);
        if (!num_len) {
            target_addr = 0;
        } else if (!parse_u64_number(num, num_len, &target_addr)) {
            editor_set_status_message("Invalid base address; enter hex or *hex");
            return 0;
        }
    } else {
        if (!parse_u64_number(text, length, &target_addr)) {
            editor_set_status_message("Invalid base address; enter hex or *hex");
            return 0;
        }
    }

    size_t anchor_offset = relative_to_cursor ? global_cfg.cur_byte : 0;
    uint64_t anchor_base = unrebased_address_at(anchor_offset);
    /* No section covers the headers of a PE file, so offset 0 has no address. */
    const binaryInfo *info = architecture_binary_info();
    if (!relative_to_cursor && info &&
        (info->format == BINARY_FORMAT_PE || info->format == BINARY_FORMAT_TE))
        anchor_base = info->image_base;
    uint64_t udelta = target_addr - anchor_base;
    global_cfg.rebase_delta = (int64_t)udelta;
    global_cfg.has_rebase = (udelta != 0);
    clear_disassembler_cache();

    if (!global_cfg.has_rebase) {
        editor_set_status_message("Rebase cleared");
    } else if (relative_to_cursor) {
        editor_set_status_message("Rebased: 0x%zx -> 0x%" PRIx64,
                                  global_cfg.cur_byte, target_addr);
    } else {
        editor_set_status_message("Rebased: base 0x%" PRIx64, target_addr);
    }
    return 1;
}

void addressing_reset_file_state(void) {
    global_cfg.has_rebase = 0;
    global_cfg.rebase_delta = 0;
    global_cfg.jump_stack_count = 0;
    global_cfg.rebase_prompt = 0;
}

void addressing_history_push(const char *text, size_t length) {
    if (!text)
        return;
    trim_span(&text, &length);
    if (!length)
        return;
    if (length >= GOTO_INPUT_MAX)
        length = GOTO_INPUT_MAX - 1;
    if (global_cfg.goto_history_count > 0) {
        const char *last = global_cfg.goto_history[global_cfg.goto_history_count - 1];
        if (strlen(last) == length && memcmp(last, text, length) == 0)
            return;
    }
    if (global_cfg.goto_history_count == GOTO_HISTORY_MAX) {
        memmove(global_cfg.goto_history[0], global_cfg.goto_history[1],
                (GOTO_HISTORY_MAX - 1) * sizeof(global_cfg.goto_history[0]));
        global_cfg.goto_history_count = GOTO_HISTORY_MAX - 1;
    }
    char *slot = global_cfg.goto_history[global_cfg.goto_history_count++];
    memcpy(slot, text, length);
    slot[length] = '\0';
}

const char *addressing_history_last(void) {
    if (!global_cfg.goto_history_count)
        return NULL;
    return global_cfg.goto_history[global_cfg.goto_history_count - 1];
}

void addressing_jump_push(size_t offset) {
    if (global_cfg.jump_stack_count == JUMP_STACK_MAX) {
        memmove(&global_cfg.jump_stack[0], &global_cfg.jump_stack[1],
                (JUMP_STACK_MAX - 1) * sizeof(global_cfg.jump_stack[0]));
        global_cfg.jump_stack_count = JUMP_STACK_MAX - 1;
    }
    global_cfg.jump_stack[global_cfg.jump_stack_count++] = offset;
}

int addressing_jump_pop(void) {
    if (!global_cfg.jump_stack_count) {
        editor_set_status_message("Jump history is empty");
        return 0;
    }
    size_t target = global_cfg.jump_stack[--global_cfg.jump_stack_count];
    if (target > global_cfg.num_bytes)
        target = global_cfg.num_bytes;
    global_cfg.cur_byte = target;
    switch_mode();
    return 1;
}

int addressing_remap(const offsetSpan *spans, size_t count, size_t *offset) {
    for (size_t i = 0; i < count; ++i) {
        if (*offset >= spans[i].from && *offset - spans[i].from < spans[i].length) {
            *offset = spans[i].to + (*offset - spans[i].from);
            return 1;
        }
    }
    return 0;
}

void addressing_jump_remap(const offsetSpan *spans, size_t count) {
    size_t kept = 0;
    for (size_t i = 0; i < global_cfg.jump_stack_count; ++i) {
        size_t offset = global_cfg.jump_stack[i];
        if (addressing_remap(spans, count, &offset))
            global_cfg.jump_stack[kept++] = offset;
    }
    global_cfg.jump_stack_count = kept;
}
