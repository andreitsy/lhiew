#pragma once

#include "lhiew/append_buffer.h"

#include <stddef.h>
#include <stdint.h>

/* Rows of Text mode.

   By default each row holds cur_screencols bytes, as in Hex mode. The Wrap, LineFeed and
   Utf8 settings make rows vary in length. cur_screencols is then 1, so that cy and rowoff
   count bytes, and rowoff is the offset at which the first row on screen starts.

   Where a varying row starts depends only on the file and the screen width, not on how
   the cursor got there. To bound the work in a file without line endings, a row also
   starts at each multiple of 16 KiB that no line ending precedes within 16 KiB. */

/* Look at the start of a newly opened file, for settings that are Auto. */
void text_layout_detect_file(void);

/* The F2, F6 and Ctrl-F6 keys of Text mode. Call switch_mode() afterwards. */
void text_toggle_wrap(void);
void text_next_ending(void);
void text_toggle_tabs(void);

/* Say what the last of these keys did, such as "Wrap: on". */
void text_describe_wrap(char *out, size_t size);
void text_describe_ending(char *out, size_t size);
void text_describe_tabs(char *out, size_t size);

int text_rows_vary(void);

/* Nonzero if a row can be wider than the screen, so that scrolling sideways helps. */
int text_rows_scroll(void);

/* The start of the row that holds offset, which may be the end of the file. */
size_t text_row_start(size_t offset);

/* The start of the row that is count rows above the one from start, or the first row. */
size_t text_row_above(size_t start, size_t count);

/* Set *next to the end of the row that starts at start. Returns nonzero if another
   row, maybe an empty one, starts there. */
int text_next_row(size_t start, size_t *next);

/* Where the row from start ends, or limit if that comes first. Reads nothing after limit,
   except to see whether it cuts a CR LF or a character. */
size_t text_row_end(size_t start, size_t limit);

/* How many bytes at offset are the ending of a line that starts before it, so that nothing
   but the ending is left of the line. */
size_t text_ending_at(size_t offset);

/* The first byte of the character that offset is in. */
size_t text_character_start(size_t offset);

/* Columns a terminal uses for a Unicode code point, or zero if it must not be drawn. */
size_t text_character_columns(uint32_t character);

/* The column at which the row from start draws offset, before scrolling sideways. */
size_t text_column(size_t start, size_t offset);

/* The offset that a varying row draws at column, or its last one if it is shorter. */
size_t text_offset_at(size_t start, size_t column);

/* Draw length bytes as one row, cut to the screen and scrolled sideways. */
void text_draw(append_buffer *ab, size_t start, size_t length);
