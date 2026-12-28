#include "lhiew/types.h"
#include "lhiew/block.h"
#include "lhiew/editor.h"
#include "lhiew/render.h"

static size_t clamped_cursor(void) {
    return global_cfg.cur_byte < global_cfg.num_bytes
        ? global_cfg.cur_byte : global_cfg.num_bytes - 1;
}

static const char *byte_noun(size_t count) {
    return count == 1 ? "byte" : "bytes";
}

int block_bounds(size_t *start, size_t *end) {
    if (global_cfg.block_state == BLOCK_NONE || !global_cfg.num_bytes)
        return 0;
    size_t low = global_cfg.block_start;
    size_t high = global_cfg.block_end;
    if (low > high) {
        size_t tmp = low;
        low = high;
        high = tmp;
    }
    if (low >= global_cfg.num_bytes)
        return 0;
    if (high >= global_cfg.num_bytes)
        high = global_cfg.num_bytes - 1;
    if (start)
        *start = low;
    if (end)
        *end = high;
    return 1;
}

int block_has_selection(void) {
    return block_bounds(NULL, NULL);
}

int block_contains(size_t offset) {
    size_t start = 0, end = 0;
    return block_bounds(&start, &end) && offset >= start && offset <= end;
}

void block_clear(void) {
    global_cfg.block_state = BLOCK_NONE;
    global_cfg.block_start = 0;
    global_cfg.block_end = 0;
}

int block_toggle_mark(void) {
    if (!global_cfg.num_bytes) {
        editor_set_status_message("Empty file: nothing to mark");
        return 0;
    }
    size_t pos = clamped_cursor();
    if (global_cfg.block_state == BLOCK_NONE) {
        global_cfg.block_state = BLOCK_ANCHORED;
        global_cfg.block_start = pos;
        global_cfg.block_end = pos;
        editor_set_status_message("Block start set at %zx", pos);
        return 1;
    }
    if (global_cfg.block_state == BLOCK_ANCHORED) {
        size_t anchor = global_cfg.block_start < global_cfg.num_bytes
            ? global_cfg.block_start : global_cfg.num_bytes - 1;
        size_t start = pos < anchor ? pos : anchor;
        size_t end = pos > anchor ? pos : anchor;
        size_t size = end - start + 1;
        global_cfg.block_start = start;
        global_cfg.block_end = end;
        global_cfg.block_state = BLOCK_MARKED;
        editor_set_status_message("Block marked: %zx..%zx (%zu %s)",
                                  start, end, size, byte_noun(size));
        return 1;
    }
    block_clear();
    editor_set_status_message("Block cleared");
    return 1;
}

int block_select_all(void) {
    if (!global_cfg.num_bytes) {
        editor_set_status_message("Empty file: nothing to mark");
        return 0;
    }
    global_cfg.block_state = BLOCK_MARKED;
    global_cfg.block_start = 0;
    global_cfg.block_end = global_cfg.num_bytes - 1;
    editor_set_status_message("Block marked: 0..%zx (%zu %s)",
                              global_cfg.block_end, global_cfg.num_bytes,
                              byte_noun(global_cfg.num_bytes));
    return 1;
}

int block_resize_to_cursor(void) {
    size_t start = 0, end = 0;
    if (!block_bounds(&start, &end)) {
        editor_set_status_message("No block marked");
        return 0;
    }
    size_t pos = clamped_cursor();
    if (pos <= start) {
        start = pos;
    } else if (pos >= end) {
        end = pos;
    } else if (pos - start <= end - pos) {
        start = pos;
    } else {
        end = pos;
    }
    size_t size = end - start + 1;
    global_cfg.block_start = start;
    global_cfg.block_end = end;
    global_cfg.block_state = BLOCK_MARKED;
    editor_set_status_message("Block resized: %zx..%zx (%zu %s)",
                              start, end, size, byte_noun(size));
    return 1;
}

int block_goto_start(void) {
    size_t start = 0;
    if (!block_bounds(&start, NULL)) {
        editor_set_status_message("No block marked");
        return 0;
    }
    global_cfg.cur_byte = start;
    switch_mode();
    return 1;
}

int block_goto_end(void) {
    size_t end = 0;
    if (!block_bounds(NULL, &end)) {
        editor_set_status_message("No block marked");
        return 0;
    }
    global_cfg.cur_byte = end;
    switch_mode();
    return 1;
}

int block_shift(ptrdiff_t delta) {
    size_t start = 0, end = 0;
    if (!block_bounds(&start, &end)) {
        editor_set_status_message("No block marked");
        return 0;
    }
    if (delta < 0) {
        size_t step = (size_t)(-(delta + 1)) + 1;
        size_t shift = start < step ? start : step;
        start -= shift;
        end -= shift;
    } else if (delta > 0) {
        size_t step = (size_t)delta;
        size_t room = (global_cfg.num_bytes - 1) - end;
        size_t shift = room < step ? room : step;
        start += shift;
        end += shift;
    }
    size_t size = end - start + 1;
    global_cfg.block_start = start;
    global_cfg.block_end = end;
    editor_set_status_message("Block shifted: %zx..%zx (%zu %s)",
                              start, end, size, byte_noun(size));
    return 1;
}
