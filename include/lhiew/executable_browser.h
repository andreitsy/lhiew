#pragma once

#include "lhiew/append_buffer.h"
#include "lhiew/executable.h"
#include "lhiew/hex_edit.h"

/* The spans that change one import record. */
typedef struct executableEdit {
    hexPatch patches[2];
    size_t count;
    uint8_t ordinal[8];
} executableEdit;

/* Modules and imported symbols; the other rows are headers and regions. */
int executable_row_is_import(const executableRow *row);
/* Case-insensitive Hiew wildcard match against a browser row's label or symbol. */
int executable_row_matches_filter(const executableRow *row, const char *filter, size_t filter_len);
/* Append the row's file offset and printable label, clipped to width cells. */
void executable_draw_row(append_buffer *ab, const executableRow *row, size_t width);
/* Encode a replacement name of equal length, or a decimal ordinal, whichever the
   row holds. The patches point into input and edit. Zero, with a status message,
   if the row is read-only or the value does not fit. */
int executable_encode_edit(const executableRow *row, const char *input, size_t length,
                           executableEdit *edit);
void executable_browser_open(void);
void executable_browser_keypress(int key);
void executable_browser_draw(append_buffer *ab);
void executable_browser_close(void);
const char *executable_browser_message(void);
