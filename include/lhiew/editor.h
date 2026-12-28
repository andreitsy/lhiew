#pragma once

#include <stddef.h>

/* Set every default for a view of rows by cols cells. No terminal is needed. */
void   init_editor(size_t rows, size_t cols);
void   switch_mode(void);
size_t editor_offset_width(void);
size_t editor_format_offset(char *buf, size_t buf_size, size_t offset, int full);
/* Physical terminal dimensions, including the two status/help rows. */
void   editor_resize(size_t rows, size_t cols);
/* Return nonzero after applying a changed terminal size. */
int    editor_update_window_size(void);
