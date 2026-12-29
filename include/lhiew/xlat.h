#pragma once

#include "lhiew/byte_source.h"

#include <stddef.h>
#include <stdint.h>

#define XLAT_HEADER_SIZE       16
#define XLAT_TABLE_RECORD_SIZE 784
#define XLAT_TITLE_SIZE        16
#define XLAT_MAX_TABLES        15
#define XLAT_VERSION_MAJOR     0x05
#define XLAT_VERSION_MINOR     0x40

typedef enum xlatBuiltin {
    XLAT_AS_IS = 0,
    XLAT_LATIN1,
    XLAT_CP437,
    XLAT_CP866,
    XLAT_CP1251,
    XLAT_KOI8R,
    XLAT_EBCDIC,
    XLAT_BUILTIN_COUNT,
} xlatBuiltin;

/* Reset translation tables to the built-in codepages (table 0 = As Is). */
void xlat_reset(void);

/* Load up to XLAT_MAX_TABLES Hiew 5.40 translation tables from a byteSource
   or file path. Table 0 remains "As Is"; loaded tables occupy 1..count. Hiew's tables
   give the character to display in code page 866.
   Returns 1 on success, 0 on invalid/truncated/unreadable input (leaving the
   current tables untouched). */
int xlat_load_bytes(const uint8_t *data, size_t size);
int xlat_load_source(byteSource *source);
int xlat_load_file(const char *path);

/* Number of available tables (always >= 1; index 0 is "As Is"). */
size_t xlat_count(void);

/* Select the active translation table in global_cfg.xlat_table.
   Returns 1 if index < xlat_count(), 0 otherwise. */
int xlat_select(size_t index);

/* Cycle global_cfg.xlat_table to the next table and report it in statusmsg. */
void xlat_cycle(void);

/* Name of the active table (or table at index; "As Is" if out of range). */
const char *xlat_current_name(void);
const char *xlat_name(size_t index);

/* Single-byte translation helpers using the active table. */
uint8_t  xlat_map_out(uint8_t byte);
uint8_t  xlat_map_in(uint8_t byte);
uint8_t  xlat_upper(uint8_t byte);
uint32_t xlat_to_unicode(uint8_t byte);
int      xlat_from_unicode(uint32_t codepoint, uint8_t *out);

/* Look up a built-in or loaded table by title or common CLI alias
   (case-insensitively). Returns 1 and writes *index on match, 0 otherwise. */
int      xlat_find_by_name(const char *name, size_t *index);

/* The ASCII character that stands for byte without a table: itself or '.', '@', '?'. */
char     xlat_printable_byte(uint8_t byte);

/* Write the one-column character for byte in the active table as UTF-8. Returns its
   length. */
size_t   xlat_format_cell(uint8_t byte, char out[4]);

/* Decode one UTF-8 sequence (1..4 bytes). Returns 1 on valid scalar value,
   0 on empty, truncated, overlong, surrogate, or > U+10FFFF input (setting
   *codepoint = 0xFFFD and *seq_len = 1 when avail > 0). */
int xlat_decode_utf8(const uint8_t *bytes, size_t avail,
                     uint32_t *codepoint, size_t *seq_len);

/* Encode a valid Unicode scalar value to 1..4 UTF-8 bytes. Returns byte count
   or 0 if codepoint is a surrogate or > U+10FFFF. */
size_t xlat_encode_utf8(uint32_t codepoint, char out[4]);
