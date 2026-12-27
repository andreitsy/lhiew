#pragma once

#include "lhiew/types.h"
#include "lhiew/append_buffer.h"
#include "lhiew/byte_source.h"

#define STRINGS_MAX_MATCH_CHARS 1000
#define STRINGS_BROWSER_MAX     4096

typedef enum stringEncoding {
    STRING_ENC_ASCII = 0,
    STRING_ENC_UTF16LE,
} stringEncoding;

typedef struct stringEntry {
    size_t         offset;      /* File offset of the first byte of the string. */
    size_t         byte_length; /* Total byte length of the string in the source. */
    size_t         char_length; /* Total character length of the string in the source. */
    stringEncoding encoding;
    char          *text;        /* NUL-terminated text preview (at most 1000 chars). */
} stringEntry;

typedef struct stringList {
    stringEntry *items;
    size_t       count;
    size_t       capacity;
    int          truncated;     /* Nonzero if scanning stopped at max_results before end. */
    size_t       next_offset;   /* Byte offset where scanning stopped when truncated. */
} stringList;

/* Streamed bounded-memory extraction of printable ASCII (0x20..0x7E) or
   UTF-16LE strings from src over the half-open byte range [start, end).
   - min_len < 4 is clamped to 4 (per Hiew 7.10+ specification).
   - filter, when non-NULL and non-empty, is matched case-insensitively with
     wildcard_match_n() across the first STRINGS_MAX_MATCH_CHARS (1000) chars.
   - max_results caps the number of returned entries (0 = unlimited).
   Returns 1 on success, 0 on invalid arguments, read error, or OOM. */
int strings_scan(byteSource *src, size_t start, size_t end,
                 size_t min_len, int utf16, const char *filter,
                 size_t max_results, stringList *out);

void strings_list_free(stringList *list);

/* Interactive Alt-F6 strings browser. */
void strings_browser_open(void);
void strings_browser_close(void);
void strings_browser_keypress(int key);
void strings_browser_draw(append_buffer *ab);
const char *strings_browser_message(void);
