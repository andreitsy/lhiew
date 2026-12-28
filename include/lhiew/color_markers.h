#pragma once

#include "lhiew/append_buffer.h"
#include "lhiew/types.h"

#include <stddef.h>
#include <stdint.h>

#define COLOR_MARKERS_MAX     1024
#define COLOR_MARKER_MAX_LEN  0xFFFFFFu
#define COLOR_PALETTE_COUNT   16

typedef struct colorMarker {
    uint64_t offset;
    uint64_t length;
    uint8_t  color;
} colorMarker;

/* Remove all color markers for the active file. */
void color_markers_clear(void);

/* Return the number of active color markers. */
size_t color_markers_count(void);

/* Return a pointer to the index-th sorted marker, or NULL if out of range. */
const colorMarker *color_markers_get(size_t index);

/* Add or overwrite a colored byte range [offset, offset + length) with a
   non-zero color attribute. Splits/trims overlapping markers and coalesces
   adjacent markers with the same color. Returns 1 on success, 0 on invalid
   arguments or capacity exhaustion. */
int color_markers_add(uint64_t offset, uint64_t length, uint8_t color);

/* Remove the color marker covering offset, if any. Returns 1 if a marker was
   removed, 0 otherwise. */
int color_markers_remove_at(uint64_t offset);

/* Return the color attribute covering offset, or 0 if unmarked. */
uint8_t color_markers_color_at(uint64_t offset);

/* Return the color attribute of the first marker overlapping [start, end),
   or 0 if none. */
uint8_t color_markers_color_range(uint64_t start, uint64_t end);

/* Format an ANSI SGR escape sequence for a non-zero Hiew/VGA color attribute
   into buf. Returns the written length (excluding NUL), or 0 for color == 0. */
size_t color_markers_ansi(uint8_t color, char *buf, size_t buf_size);

/* Jump cur_byte to the next / previous color marker offset via switch_mode().
   Returns 1 on success, 0 if no such marker exists. */
int color_markers_next(void);
int color_markers_prev(void);

/* Load / save Hiew 8.32 .cmarkers binary file. When path is NULL, uses
   "<global_cfg.filename>.cmarkers", and never overwrites one that did not load.
   Returns 1 on success, 0 on failure. */
int color_markers_load(const char *path);
int color_markers_save(const char *path);

/* Move markers with their bytes after a resize, dropping deleted ranges, and save the
   sidecar if anything changed. Zero if it cannot be saved. */
int color_markers_remap(const offsetSpan *spans, size_t count);

/* Interactive actions bound to Alt-M and Shift-Alt-M in Hex/Disassembler views. */
void color_markers_toggle_or_pick(void);
void color_markers_assign_random(void);

/* Interactive color picker prompt hooks. */
void color_picker_open(void);
void color_picker_keypress(int key);
void color_picker_draw(append_buffer *ab);
const char *color_picker_message(void);
