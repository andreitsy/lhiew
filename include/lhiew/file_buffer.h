#pragma once

#include "lhiew/byte_source.h"

#include <stddef.h>
#include <stdint.h>

/* View filename; on failure keep the current view and return zero with errno set. */
int open_file(const char *filename);
/* Like open_file, but a failure ends the program. */
void open_file_to_view(const char *filename);
/* Take the size and contents that the open file has now; keep the old view on error
   and return zero with errno set. Discards architecture data without renewing it. */
/* Nonzero when path names the open file, also through another link. Exports must
   refuse it: they would overwrite the file without a backup. */
int file_is_open_file(const char *path);
int reload_file_in_editor(void);
/* Byte extent of an open regular file or Linux block device descriptor.
   Sets *size and (when non-NULL) *is_block. Other file types fail with EINVAL. */
int file_fd_size(int fd, size_t *size, int *is_block);

/* Copy bytes of the viewed file with pending edits applied. Only a fixed number of
   small windows stay in memory, whatever the file size. Zero, with zeros in place
   of the bytes from the first unreadable one, if the span cannot be read. */
int file_read(size_t offset, void *bytes, size_t length);
/* The same without pending edits: what the file holds. */
int file_read_saved(size_t offset, void *bytes, size_t length);
/* One byte with pending edits, or zero if it cannot be read. */
uint8_t file_byte(size_t offset);
/* The viewed file with pending edits, for parsers and searches. */
byteSource file_source(void);
/* The same for data that only adds to what is shown, such as names. Its read errors
   are left out of file_report_error, so the reader must not show failed bytes. */
byteSource file_source_optional(void);
/* Forget what was read, so that later reads see changes made to the file. */
void file_refresh(void);
/* Nonzero, after setting a status message, if a read failed since the refresh. */
int file_report_error(void);
