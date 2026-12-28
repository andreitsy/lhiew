#include "lhiew/types.h"
#include "lhiew/text_layout.h"
#include "lhiew/file_buffer.h"
#include "lhiew/xlat.h"

#include <locale.h>
#include <stdint.h>
#include <string.h>
#include <wchar.h>

#define TEXT_BLOCK      16384u
#define TEXT_SAMPLE     4096u
#define UTF8_LENGTH_MAX 4u

typedef struct textReader {
    uint8_t bytes[256];
    size_t start;
    size_t count;
} textReader;

typedef struct textCell {
    size_t length;               /* Bytes in the file. */
    size_t columns;              /* Zero for a line ending, which is not drawn. */
    size_t glyph_length;         /* Zero for a cell of spaces. */
    char glyph[UTF8_LENGTH_MAX];
    int ends_line;
} textCell;

/* --- Settings --- */

void text_layout_detect_file(void) {
    uint8_t sample[TEXT_SAMPLE];
    size_t count = global_cfg.num_bytes < sizeof(sample) ? global_cfg.num_bytes : sizeof(sample);
    file_read(0, sample, count);
    global_cfg.text_plain = count && !memchr(sample, '\0', count) && memchr(sample, '\n', count);
}

static textRowMode row_mode(void) {
    if (global_cfg.text_rows == TEXT_ROWS_AUTO)
        return global_cfg.text_plain ? TEXT_ROWS_LINES : TEXT_ROWS_FIXED;
    return global_cfg.text_rows;
}

int text_rows_vary(void) {
    return global_cfg.text_utf8 || row_mode() != TEXT_ROWS_FIXED;
}

int text_rows_scroll(void) {
    return row_mode() == TEXT_ROWS_LINES || !text_rows_vary();
}

static int breaks_at_line_endings(void) {
    return row_mode() != TEXT_ROWS_FIXED;
}

static int breaks_at_width(void) {
    return row_mode() != TEXT_ROWS_LINES;
}

static int expands_tabs(void) {
    return breaks_at_line_endings() &&
           (global_cfg.text_tabs == TEXT_TABS_AUTO ? global_cfg.text_plain
                                                   : global_cfg.text_tabs == TEXT_TABS_ON);
}

/* --- Characters --- */

/* Point *bytes at offset. Returns how many follow: four, unless the file ends first. */
static size_t peek(textReader *reader, size_t offset, const uint8_t **bytes) {
    size_t left = global_cfg.num_bytes - offset;
    size_t needed = left < UTF8_LENGTH_MAX ? left : UTF8_LENGTH_MAX;
    if (offset < reader->start || offset - reader->start > reader->count ||
        reader->count - (offset - reader->start) < needed) {
        reader->start = offset;
        reader->count = left < sizeof(reader->bytes) ? left : sizeof(reader->bytes);
        file_read(offset, reader->bytes, reader->count);
    }
    *bytes = reader->bytes + (offset - reader->start);
    return reader->count - (offset - reader->start);
}

/* Columns a terminal uses for character, or zero if it must not be drawn: controls,
   marks that join the character before them, and marks that change the direction. */
static size_t character_columns(uint32_t character) {
    static locale_t utf8_locale;
    if (character < 0x80)
        return 1;
    if (character < 0xA0 || character == 0xAD)
        return 0;
    if (!utf8_locale)
        utf8_locale = newlocale(LC_CTYPE_MASK, "C.UTF-8", (locale_t)0);
    if (!utf8_locale)
        return character < 0x300;
    locale_t previous = uselocale(utf8_locale);
    int columns = wcwidth((wchar_t)character);
    uselocale(previous);
    return columns > 0 ? (size_t)columns : 0;
}

static void read_cell(textReader *reader, size_t offset, size_t column, textCell *cell) {
    const uint8_t *bytes;
    size_t available = peek(reader, offset, &bytes);
    *cell = (textCell){.length = 1, .columns = 1, .glyph_length = 1};
    if (breaks_at_line_endings() &&
        (bytes[0] == '\n' || (bytes[0] == '\r' && available > 1 && bytes[1] == '\n'))) {
        cell->columns = 0;
        cell->ends_line = bytes[0] == '\n';
        return;
    }
    if (bytes[0] == '\t' && expands_tabs()) {
        size_t size = global_cfg.text_tab_size ? global_cfg.text_tab_size : TEXT_TAB_SIZE_DEFAULT;
        cell->columns = size - column % size;
        cell->glyph_length = 0;
        if (breaks_at_width() && column < global_cfg.screencols &&
            cell->columns > global_cfg.screencols - column)
            cell->columns = global_cfg.screencols - column;
        return;
    }
    if (!global_cfg.text_utf8) {
        cell->glyph_length = xlat_format_cell(bytes[0], cell->glyph);
        return;
    }
    if (bytes[0] < 0x80) {
        cell->glyph[0] = xlat_printable_byte(bytes[0]);
        return;
    }
    uint32_t character = 0;
    size_t columns = xlat_decode_utf8(bytes, available, &character, &cell->length)
        ? character_columns(character) : 0;
    if (!columns) {
        cell->glyph[0] = '?';
        return;
    }
    cell->columns = columns;
    cell->glyph_length = cell->length;
    memcpy(cell->glyph, bytes, cell->length);
}

size_t text_character_start(size_t offset) {
    if (!global_cfg.text_utf8 || offset >= global_cfg.num_bytes)
        return offset;
    for (size_t back = 1; back < UTF8_LENGTH_MAX && back <= offset; ++back) {
        uint8_t bytes[UTF8_LENGTH_MAX];
        size_t left = global_cfg.num_bytes - (offset - back);
        size_t available = left < sizeof(bytes) ? left : sizeof(bytes);
        file_read(offset - back, bytes, available);
        uint32_t character;
        size_t length;
        if (xlat_decode_utf8(bytes, available, &character, &length) && length > back)
            return offset - back;
    }
    return offset;
}

/* --- Rows --- */

/* Find the last line ending in [from, to) and set *start to the byte after it. */
static int find_line_start(size_t from, size_t to, size_t *start) {
    uint8_t bytes[4096];
    while (to > from) {
        size_t count = to - from < sizeof(bytes) ? to - from : sizeof(bytes);
        file_read(to - count, bytes, count);
        for (size_t i = count; i--;) {
            if (bytes[i] == '\n') {
                *start = to - count + i + 1;
                return 1;
            }
        }
        to -= count;
    }
    return 0;
}

/* Nonzero if a row starts at boundary, a multiple of TEXT_BLOCK, or right after the
   character that crosses it. */
static int block_starts_row(size_t boundary) {
    size_t line;
    return !breaks_at_line_endings() ||
           !find_line_start(boundary - TEXT_BLOCK, boundary, &line);
}

/* Where the row starts that block_starts_row() reports: after a character that crosses
   the boundary, if there is one. */
static size_t block_row_start(size_t boundary) {
    size_t start = text_character_start(boundary);
    if (start == boundary)
        return boundary;
    textReader reader = {.count = 0};
    textCell cell;
    read_cell(&reader, start, 0, &cell);
    return start + cell.length;
}

/* A row start at or before offset, at most two blocks away. */
static size_t known_row_start(size_t offset) {
    size_t limit = offset;
    for (;;) {
        size_t boundary = limit - limit % TEXT_BLOCK;
        size_t start;
        if (breaks_at_line_endings() && find_line_start(boundary, limit, &start))
            return start;
        if (!boundary)
            return 0;
        if (breaks_at_line_endings() &&
            find_line_start(boundary - TEXT_BLOCK, boundary, &start))
            return start;
        start = block_row_start(boundary);
        if (start <= offset)
            return start;
        /* offset is in the character that crosses the boundary: look before it. */
        limit = boundary - 1;
    }
}

/* scan_row() for rows that only line endings end, without decoding characters. */
static int scan_line(size_t start, size_t *next) {
    size_t offset = start, boundary = start - start % TEXT_BLOCK + TEXT_BLOCK;
    for (;;) {
        if (offset >= boundary) {
            if (block_starts_row(boundary)) {
                *next = block_row_start(boundary);
                return 1;
            }
            boundary += TEXT_BLOCK;
        }
        if (offset >= global_cfg.num_bytes) {
            *next = global_cfg.num_bytes;
            return 0;
        }
        uint8_t bytes[4096];
        size_t limit = boundary < global_cfg.num_bytes ? boundary : global_cfg.num_bytes;
        size_t count = limit - offset < sizeof(bytes) ? limit - offset : sizeof(bytes);
        file_read(offset, bytes, count);
        const uint8_t *ending = memchr(bytes, '\n', count);
        if (ending) {
            *next = offset + (size_t)(ending - bytes) + 1;
            return 1;
        }
        offset += count;
    }
}

static int scan_row(textReader *reader, size_t start, size_t *next) {
    if (!breaks_at_width())
        return scan_line(start, next);
    size_t width = global_cfg.screencols, column = 0, offset = start;
    size_t boundary = start - start % TEXT_BLOCK + TEXT_BLOCK;
    for (;;) {
        if (offset >= boundary) {
            if (block_starts_row(boundary))
                break;
            boundary += TEXT_BLOCK;
        }
        if (offset >= global_cfg.num_bytes) {
            *next = offset;
            return offset > start && column >= width;
        }
        textCell cell;
        read_cell(reader, offset, column, &cell);
        if (cell.columns && offset > start &&
            (column >= width || cell.columns > width - column))
            break;
        column += cell.columns;
        offset += cell.length;
        if (cell.ends_line)
            break;
    }
    *next = offset;
    return 1;
}

int text_next_row(size_t start, size_t *next) {
    textReader reader = {.count = 0};
    return scan_row(&reader, start, next);
}

size_t text_row_start(size_t offset) {
    if (offset > global_cfg.num_bytes)
        offset = global_cfg.num_bytes;
    if (!text_rows_vary())
        return offset - offset % (global_cfg.cur_screencols ? global_cfg.cur_screencols : 1);
    textReader reader = {.count = 0};
    size_t start = known_row_start(offset), next;
    while (scan_row(&reader, start, &next) && next <= offset)
        start = next;
    return start;
}

size_t text_column(size_t start, size_t offset) {
    if (!text_rows_vary())
        return offset - start;
    textReader reader = {.count = 0};
    size_t column = 0;
    while (start < offset) {
        textCell cell;
        read_cell(&reader, start, column, &cell);
        if (cell.length > offset - start)
            break;
        column += cell.columns;
        start += cell.length;
    }
    return column;
}

size_t text_offset_at(size_t start, size_t column) {
    textReader reader = {.count = 0};
    size_t end, position = 0, last = start;
    scan_row(&reader, start, &end);
    while (start < end) {
        textCell cell;
        read_cell(&reader, start, position, &cell);
        if (!cell.columns || column - position < cell.columns)
            return start;
        last = start;
        position += cell.columns;
        start += cell.length;
    }
    return last;
}

static void append_blanks(append_buffer *ab, size_t count) {
    while (count--)
        append_to_buffer(ab, " ", 1);
}

void text_draw(append_buffer *ab, size_t start, size_t length) {
    textReader reader = {.count = 0};
    size_t first = global_cfg.text_col_offset, column = 0, end = start + length;
    while (start < end) {
        textCell cell;
        read_cell(&reader, start, column, &cell);
        size_t from = column > first ? column : first;
        column += cell.columns;
        start += cell.length;
        if (from >= column)
            continue;
        if (from - first >= global_cfg.screencols)
            return;
        size_t room = global_cfg.screencols - (from - first);
        size_t visible = column - from;
        /* A wide character that the edge of the screen cuts leaves a blank. */
        if (cell.glyph_length && visible == cell.columns && visible <= room)
            append_to_buffer(ab, cell.glyph, cell.glyph_length);
        else
            append_blanks(ab, visible < room ? visible : room);
    }
}
