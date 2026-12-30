#pragma once

#include "lhiew/append_buffer.h"
#include "lhiew/executable.h"
#include "lhiew/hex_edit.h"

/* Browser view tabs (kept in global_cfg.executable_imports). */
typedef enum executableTab {
    EXE_TAB_HEADERS = 0,
    EXE_TAB_IMPORTS = 1,
    EXE_TAB_EXPORTS = 2,
    EXE_TAB_RESOURCES = 3,
    EXE_TAB_EXCEPTIONS = 4,
} executableTab;

/* The spans that change one import or structured header record. */
typedef struct executableEdit {
    hexPatch patches[2];
    size_t count;
    uint8_t ordinal[8];
} executableEdit;

/* Row classifiers matching each browser tab / CLI subcommand. */
int executable_row_is_header(const executableRow *row);
int executable_row_is_import(const executableRow *row);
int executable_row_is_export(const executableRow *row);
int executable_row_is_resource(const executableRow *row);
int executable_row_is_exception(const executableRow *row);
/* Why the table behind tab could not be read completely, or NULL. */
const executableProblem *executable_tab_problem(const executableInfo *info, executableTab tab);
int executable_row_in_tab(const executableRow *row, executableTab tab);
/* Case-insensitive Hiew wildcard match against a browser row's label or symbol. */
int executable_row_matches_filter(const executableRow *row, const char *filter, size_t filter_len);
/* Append the row's file offset and printable label, clipped to width cells. */
void executable_draw_row(append_buffer *ab, const executableRow *row, size_t width);
/* Encode a replacement name of equal length, a decimal ordinal, or a hex header
   field, whichever the row holds. The patches point into input and edit. Zero,
   with a status message, if the row is read-only or the value does not fit. */
int executable_encode_edit(const executableRow *row, const char *input, size_t length,
                           executableEdit *edit);
/* Nonzero if applying edit to base leaves the executable (or selected slice)
   valid and introduces no new table problem; zero, with a status message, otherwise. */
int executable_validate_edit_source(byteSource *base, int slice_selected,
                                    size_t slice_index, const executableEdit *edit);
void executable_browser_open(void);
void executable_browser_keypress(int key);
void executable_browser_draw(append_buffer *ab);
void executable_browser_close(void);
const char *executable_browser_message(void);
