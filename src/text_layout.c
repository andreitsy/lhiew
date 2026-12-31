#include "lhiew/types.h"
#include "lhiew/text_layout.h"
#include "lhiew/file_buffer.h"
#include "lhiew/xlat.h"

#include <locale.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

#define TEXT_BLOCK      16384u
#define TEXT_SAMPLE     4096u
#define TEXT_CHUNK      4096u
#define UTF8_LENGTH_MAX 4u

typedef struct textReader {
    uint8_t bytes[256];
    size_t start;
    size_t count;
    size_t end;                  /* No need to read ahead beyond it. */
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
    /* The LF of a pair may follow a CR that ends the sample. */
    size_t searched = count < global_cfg.num_bytes ? count - 1 : count;
    int has_lf = memchr(sample, '\n', count) != NULL;
    int has_cr = memchr(sample, '\r', searched) != NULL;
    global_cfg.text_plain = !memchr(sample, '\0', count) && (has_lf || has_cr);
    global_cfg.text_plain_cr = global_cfg.text_plain && !has_lf;
}

/* The rule for the open file. Auto here means LF, with a CR before it or without. */
static textLineEnding line_ending(void) {
    if (global_cfg.text_ending == TEXT_ENDING_AUTO && global_cfg.text_plain_cr)
        return TEXT_ENDING_CR;
    return global_cfg.text_ending;
}

/* Fixed rows are those that end at the screen edge only. Choosing a line ending adds it
   to them, and choosing none takes it from wrapped rows. */
static textRowMode row_mode(void) {
    textRowMode rows = global_cfg.text_rows;
    if (rows == TEXT_ROWS_AUTO)
        rows = global_cfg.text_plain ? TEXT_ROWS_LINES : TEXT_ROWS_FIXED;
    if (global_cfg.text_ending == TEXT_ENDING_NONE)
        return rows == TEXT_ROWS_WRAPPED ? TEXT_ROWS_FIXED : rows;
    if (global_cfg.text_ending != TEXT_ENDING_AUTO && rows == TEXT_ROWS_FIXED)
        return TEXT_ROWS_WRAPPED;
    return rows;
}

int text_rows_vary(void) {
    return global_cfg.text_utf8 || row_mode() != TEXT_ROWS_FIXED;
}

int text_rows_scroll(void) {
    return row_mode() == TEXT_ROWS_LINES || !text_rows_vary();
}

static int breaks_at_line_endings(void) {
    return row_mode() != TEXT_ROWS_FIXED && global_cfg.text_ending != TEXT_ENDING_NONE;
}

static int breaks_at_width(void) {
    return row_mode() != TEXT_ROWS_LINES;
}

static int tabs_are_on(void) {
    return global_cfg.text_tabs == TEXT_TABS_AUTO ? global_cfg.text_plain
                                                  : global_cfg.text_tabs == TEXT_TABS_ON;
}

static int expands_tabs(void) {
    return breaks_at_line_endings() && tabs_are_on();
}

/* --- Keys --- */

static void forget_useless_scrolling(void) {
    if (!text_rows_scroll())
        global_cfg.text_col_offset = 0;
}

void text_toggle_wrap(void) {
    textRowMode rows = row_mode();
    if (rows == TEXT_ROWS_WRAPPED ||
        (rows == TEXT_ROWS_FIXED && global_cfg.text_ending == TEXT_ENDING_NONE)) {
        /* Lines have no use in a file that is not text, unless they were chosen. */
        int has_lines = global_cfg.text_plain || global_cfg.text_ending != TEXT_ENDING_AUTO;
        global_cfg.text_rows = has_lines ? TEXT_ROWS_LINES : global_cfg.text_unwrapped_rows;
    } else {
        global_cfg.text_unwrapped_rows = rows;
        global_cfg.text_rows = TEXT_ROWS_WRAPPED;
    }
    forget_useless_scrolling();
}

void text_next_ending(void) {
    global_cfg.text_ending = global_cfg.text_ending == TEXT_ENDING_NONE
        ? TEXT_ENDING_AUTO : global_cfg.text_ending + 1;
    forget_useless_scrolling();
}

void text_toggle_tabs(void) {
    global_cfg.text_tabs = tabs_are_on() ? TEXT_TABS_OFF : TEXT_TABS_ON;
}

void text_describe_wrap(char *out, size_t size) {
    snprintf(out, size, "Wrap: %s", row_mode() == TEXT_ROWS_LINES
             ? "off; Ctrl-Left and Ctrl-Right scroll"
             : breaks_at_line_endings() ? "on" : "at the screen edge only");
}

void text_describe_ending(char *out, size_t size) {
    static const char *const names[] = {
        [TEXT_ENDING_AUTO] = "auto", [TEXT_ENDING_CRLF] = "CR LF", [TEXT_ENDING_LF] = "LF",
        [TEXT_ENDING_CR] = "CR", [TEXT_ENDING_NONE] = "none",
    };
    const char *note = "";
    if (global_cfg.text_ending == TEXT_ENDING_AUTO)
        note = !breaks_at_line_endings() ? "; F2 starts rows at line endings"
            : line_ending() == TEXT_ENDING_CR ? " (CR)" : " (LF or CR LF)";
    snprintf(out, size, "Line ending: %s%s", names[global_cfg.text_ending], note);
}

void text_describe_tabs(char *out, size_t size) {
    snprintf(out, size, "Tabs: %s%s", tabs_are_on() ? "expanded" : "one column",
             breaks_at_line_endings() || !tabs_are_on()
             ? "" : " once rows start at line endings (F2)");
}

/* --- Characters --- */

/* Point *bytes at offset. Returns how many follow: at least wanted, unless the file ends
   first. */
static size_t peek(textReader *reader, size_t offset, size_t wanted, const uint8_t **bytes) {
    size_t left = global_cfg.num_bytes - offset;
    size_t needed = left < wanted ? left : wanted;
    if (offset < reader->start || offset - reader->start > reader->count ||
        reader->count - (offset - reader->start) < needed) {
        size_t ahead = reader->end > offset ? reader->end - offset : 0;
        if (ahead > left)
            ahead = left;
        if (ahead > sizeof(reader->bytes))
            ahead = sizeof(reader->bytes);
        reader->start = offset;
        reader->count = ahead > needed ? ahead : needed;
        file_read(offset, reader->bytes, reader->count);
    }
    *bytes = reader->bytes + (offset - reader->start);
    return reader->count - (offset - reader->start);
}

/* Columns a terminal uses for character, or zero if it must not be drawn: controls,
   marks that join the character before them, and marks that change the direction. */
size_t text_character_columns(uint32_t character) {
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

/* Whether a line ends with byte. This depends on the bytes in the file only, never on
   where a row or a read starts, so that both ways of finding a row agree. */
static int ends_line(textLineEnding ending, uint8_t byte, int previous) {
    switch (ending) {
        case TEXT_ENDING_NONE:
            return 0;
        case TEXT_ENDING_CR:
            return byte == '\r';
        case TEXT_ENDING_CRLF:
            return byte == '\n' && previous == '\r';
        case TEXT_ENDING_AUTO:
        case TEXT_ENDING_LF:
            break;
    }
    return byte == '\n';
}

/* The byte before offset, or -1 at the start of the file. */
static int byte_before(const textReader *reader, size_t offset) {
    if (!offset)
        return -1;
    if (offset > reader->start && offset - reader->start <= reader->count)
        return reader->bytes[offset - reader->start - 1];
    return file_byte(offset - 1);
}

static void read_cell(textReader *reader, size_t offset, size_t column, textCell *cell) {
    const uint8_t *bytes;
    size_t available = peek(reader, offset, 1, &bytes);
    *cell = (textCell){.length = 1, .columns = 1, .glyph_length = 1};
    if (breaks_at_line_endings()) {
        textLineEnding ending = line_ending();
        int previous = ending == TEXT_ENDING_CRLF && bytes[0] == '\n'
            ? byte_before(reader, offset) : -1;
        cell->ends_line = ends_line(ending, bytes[0], previous);
        /* The CR of a pair is not drawn either, unless only LF or CR ends lines. */
        int in_pair = 0;
        if (bytes[0] == '\r' && (ending == TEXT_ENDING_AUTO || ending == TEXT_ENDING_CRLF)) {
            available = peek(reader, offset, 2, &bytes);
            in_pair = available > 1 && bytes[1] == '\n';
        }
        if (cell->ends_line || in_pair) {
            cell->columns = 0;
            return;
        }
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
    available = peek(reader, offset, UTF8_LENGTH_MAX, &bytes);
    uint32_t character = 0;
    size_t columns = xlat_decode_utf8(bytes, available, &character, &cell->length)
        ? text_character_columns(character) : 0;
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

/* Find the last line ending whose last byte is in [from, to), and set *start to the byte
   after it. */
static int find_line_start(size_t from, size_t to, size_t *start) {
    textLineEnding ending = line_ending();
    uint8_t bytes[1 + TEXT_CHUNK];                   /* The first byte precedes the chunk. */
    while (to > from) {
        size_t count = to - from < TEXT_CHUNK ? to - from : TEXT_CHUNK;
        size_t first = to - count;
        bytes[0] = 0;
        file_read(first ? first - 1 : 0, first ? bytes : bytes + 1, count + (first != 0));
        for (size_t i = count; i; --i) {
            if (ends_line(ending, bytes[i], bytes[i - 1])) {
                *start = first + i;
                return 1;
            }
        }
        to = first;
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
    textReader reader = {.end = global_cfg.num_bytes};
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
static int scan_line(size_t start, size_t end, size_t *next) {
    size_t offset = start, boundary = start - start % TEXT_BLOCK + TEXT_BLOCK;
    textLineEnding ending = line_ending();
    int breaks = breaks_at_line_endings();
    for (;;) {
        if (offset >= boundary) {
            if (block_starts_row(boundary)) {
                *next = block_row_start(boundary);
                return 1;
            }
            boundary += TEXT_BLOCK;
        }
        if (offset >= end) {
            *next = end;
            return 0;
        }
        uint8_t bytes[TEXT_CHUNK];
        size_t limit = boundary < end ? boundary : end;
        size_t count = limit - offset < sizeof(bytes) ? limit - offset : sizeof(bytes);
        file_read(offset, bytes, count);
        for (const uint8_t *last = bytes; breaks && last < bytes + count; ++last) {
            last = memchr(last, ending == TEXT_ENDING_CR ? '\r' : '\n',
                          count - (size_t)(last - bytes));
            if (!last)
                break;
            size_t at = offset + (size_t)(last - bytes);
            int previous = last > bytes ? last[-1]
                : ending == TEXT_ENDING_CRLF && at ? file_byte(at - 1) : -1;
            if (ends_line(ending, *last, previous)) {
                *next = at + 1;
                return 1;
            }
        }
        offset += count;
    }
}

/* Scan up to the end that the reader was given, which cuts a longer row. */
static int scan_row(textReader *reader, size_t start, size_t *next) {
    if (!breaks_at_width())
        return scan_line(start, reader->end, next);
    size_t width = global_cfg.screencols, column = 0, offset = start;
    size_t boundary = start - start % TEXT_BLOCK + TEXT_BLOCK;
    for (;;) {
        if (offset >= boundary) {
            if (block_starts_row(boundary))
                break;
            boundary += TEXT_BLOCK;
        }
        if (offset >= reader->end) {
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
    textReader reader = {.end = global_cfg.num_bytes};
    return scan_row(&reader, start, next);
}

size_t text_row_end(size_t start, size_t limit) {
    textReader reader = {.end = limit < global_cfg.num_bytes ? limit : global_cfg.num_bytes};
    size_t next;
    scan_row(&reader, start, &next);
    return next < reader.end ? next : reader.end;
}

size_t text_row_start(size_t offset) {
    if (offset > global_cfg.num_bytes)
        offset = global_cfg.num_bytes;
    if (!text_rows_vary())
        return offset - offset % (global_cfg.cur_screencols ? global_cfg.cur_screencols : 1);
    textReader reader = {.end = global_cfg.num_bytes};
    size_t start = known_row_start(offset), next;
    while (scan_row(&reader, start, &next) && next <= offset)
        start = next;
    return start;
}

size_t text_row_above(size_t start, size_t count) {
    while (count-- && start)
        start = text_row_start(start - 1);
    return start;
}

size_t text_ending_at(size_t offset) {
    if (!breaks_at_line_endings())
        return 0;
    textReader reader = {.end = offset};
    for (size_t at = offset; at < global_cfg.num_bytes;) {
        textCell cell;
        read_cell(&reader, at, 0, &cell);
        if (cell.columns)
            return 0;
        at += cell.length;
        if (cell.ends_line)
            return text_row_start(offset) < offset ? at - offset : 0;
    }
    return 0;
}

size_t text_column(size_t start, size_t offset) {
    if (!text_rows_vary())
        return offset - start;
    textReader reader = {.end = global_cfg.num_bytes};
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
    textReader reader = {.end = global_cfg.num_bytes};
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
    textReader reader = {.end = start + length};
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
