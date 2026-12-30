#include "lhiew/types.h"
#include "lhiew/search.h"
#include "lhiew/analysis.h"
#include "lhiew/block.h"
#include "lhiew/editor.h"
#include "lhiew/file_buffer.h"
#include "lhiew/hex_edit.h"
#include "lhiew/input.h"
#include "lhiew/macros.h"
#include "lhiew/render.h"
#include "lhiew/terminal.h"
#include "lhiew/xlat.h"

#include <locale.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>

/* How many offsets a search tries at a time, at first and at most. Starting small
   keeps the step to a match nearby cheap. */
#define SEARCH_FIRST_BLOCK 4096
#define SEARCH_BLOCK (256 * 1024)

int search_compile_masked(const char *text, size_t text_length, int ascii,
                          uint8_t *pattern, uint8_t *mask, size_t *length) {
    if (!length)
        return 0;
    *length = 0;
    if (!text || !pattern)
        return 0;
    if (ascii) {
        if (text_length > SEARCH_PATTERN_MAX)
            return 0;
        if (text_length) {
            memcpy(pattern, text, text_length);
            if (mask)
                memset(mask, 1, text_length);
        }
        *length = text_length;
        return 1;
    }
    int high = -1; /* -1 = start of pair, -2 = first '?', 0..15 = first hex nibble */
    size_t parsed = 0;
    for (size_t i = 0; i < text_length; ++i) {
        unsigned char c = (unsigned char)text[i];
        if (c == ' ' || c == '\t') {
            if (high != -1)
                return 0;
            continue;
        }
        if (c == '?') {
            if (!mask)
                return 0;
            if (high == -1) {
                high = -2;
                continue;
            }
            if (high == -2) {
                if (parsed == SEARCH_PATTERN_MAX)
                    return 0;
                pattern[parsed] = 0;
                mask[parsed] = 0;
                parsed++;
                high = -1;
                continue;
            }
            return 0;
        }
        int digit = editor_hex_digit(c);
        if (digit < 0 || high == -2)
            return 0;
        if (high == -1) {
            high = digit;
            continue;
        }
        if (parsed == SEARCH_PATTERN_MAX)
            return 0;
        pattern[parsed] = (uint8_t)((high << 4) | digit);
        if (mask)
            mask[parsed] = 1;
        parsed++;
        high = -1;
    }
    if (high != -1)
        return 0;
    *length = parsed;
    return 1;
}

int search_compile(const char *text, size_t text_length, int ascii,
                   uint8_t *pattern, size_t *length) {
    return search_compile_masked(text, text_length, ascii, pattern, NULL, length);
}

static void write_u16_enc(uint8_t *dst, uint16_t value, int big_endian) {
    if (big_endian) {
        dst[0] = (uint8_t)(value >> 8);
        dst[1] = (uint8_t)(value & 0xFFu);
    } else {
        dst[0] = (uint8_t)(value & 0xFFu);
        dst[1] = (uint8_t)(value >> 8);
    }
}

static uint16_t read_u16_enc(const uint8_t *src, int big_endian) {
    return big_endian ? (uint16_t)(((uint16_t)src[0] << 8) | src[1])
                      : (uint16_t)(((uint16_t)src[1] << 8) | src[0]);
}

static size_t utf8_codepoint_len(uint32_t cp) {
    if (cp < 0x80u)
        return 1;
    if (cp < 0x800u)
        return 2;
    if (cp < 0x10000u)
        return 3;
    return 4;
}

static uint32_t fold_unicode(uint32_t cp) {
    static locale_t utf8_locale;
    static int locale_tried;
    if (cp < 0x80u)
        return (cp >= 'a' && cp <= 'z') ? cp - ('a' - 'A') : cp;
    if (!locale_tried) {
        utf8_locale = newlocale(LC_CTYPE_MASK, "C.UTF-8", (locale_t)0);
        locale_tried = 1;
    }
    if (!utf8_locale)
        return cp;
    wint_t up = towupper_l((wint_t)cp, utf8_locale);
    return up != WEOF ? (uint32_t)up : cp;
}

static int decode_utf16(const uint8_t *bytes, size_t avail, int big_endian,
                        uint32_t *cp, size_t *seq_len) {
    if (avail < 2)
        return 0;
    uint16_t w1 = read_u16_enc(bytes, big_endian);
    if (w1 >= 0xD800u && w1 <= 0xDBFFu) {
        if (avail >= 4) {
            uint16_t w2 = read_u16_enc(bytes + 2, big_endian);
            if (w2 >= 0xDC00u && w2 <= 0xDFFFu) {
                *cp = 0x10000u + (((uint32_t)(w1 - 0xD800u) << 10) |
                                  (uint32_t)(w2 - 0xDC00u));
                *seq_len = 4;
                return 1;
            }
        }
        return 0;
    }
    if (w1 >= 0xDC00u && w1 <= 0xDFFFu)
        return 0;
    *cp = w1;
    *seq_len = 2;
    return 1;
}

const char *search_encoding_name(searchEncoding enc) {
    switch (enc) {
        case SEARCH_ENC_UTF8:    return "UTF-8";
        case SEARCH_ENC_UTF16LE: return "UTF-16LE";
        case SEARCH_ENC_UTF16BE: return "UTF-16BE";
        case SEARCH_ENC_XLAT:
        default:
            return xlat_current_name();
    }
}

int search_encode_text(const char *text, size_t text_length, searchEncoding enc,
                       uint8_t *out, size_t *out_len,
                       char *err, size_t err_size) {
    if (out_len)
        *out_len = 0;
    if (err && err_size)
        err[0] = '\0';
    if (!out || !out_len || (!text && text_length)) {
        if (err && err_size)
            snprintf(err, err_size, "Invalid text input");
        return 0;
    }

    switch (enc) {
        case SEARCH_ENC_XLAT:
            if (global_cfg.xlat_table == 0) {
                if (text_length > SEARCH_PATTERN_MAX) {
                    if (err && err_size)
                        snprintf(err, err_size, "Text is longer than %d bytes",
                                 SEARCH_PATTERN_MAX);
                    return 0;
                }
                if (text_length)
                    memcpy(out, text, text_length);
                *out_len = text_length;
                return 1;
            } else {
                size_t i = 0;
                size_t written = 0;
                while (i < text_length) {
                    uint32_t cp = 0;
                    size_t seq = 0;
                    if (!xlat_decode_utf8((const uint8_t *)text + i, text_length - i,
                                          &cp, &seq)) {
                        if (err && err_size)
                            snprintf(err, err_size, "Invalid UTF-8 text");
                        return 0;
                    }
                    uint8_t mapped = 0;
                    if (!xlat_from_unicode(cp, &mapped)) {
                        if (err && err_size)
                            snprintf(err, err_size, "Character is not in the %s table",
                                     xlat_current_name());
                        return 0;
                    }
                    if (written == SEARCH_PATTERN_MAX) {
                        if (err && err_size)
                            snprintf(err, err_size, "Text is longer than %d bytes",
                                     SEARCH_PATTERN_MAX);
                        return 0;
                    }
                    out[written++] = mapped;
                    i += seq;
                }
                *out_len = written;
                return 1;
            }
        case SEARCH_ENC_UTF8: {
            size_t i = 0;
            while (i < text_length) {
                uint32_t cp = 0;
                size_t seq = 0;
                if (!xlat_decode_utf8((const uint8_t *)text + i, text_length - i,
                                      &cp, &seq)) {
                    if (err && err_size)
                        snprintf(err, err_size, "Invalid UTF-8 text");
                    return 0;
                }
                i += seq;
            }
            if (text_length > SEARCH_PATTERN_MAX) {
                if (err && err_size)
                    snprintf(err, err_size, "Text is longer than %d bytes",
                             SEARCH_PATTERN_MAX);
                return 0;
            }
            if (text_length)
                memcpy(out, text, text_length);
            *out_len = text_length;
            return 1;
        }
        case SEARCH_ENC_UTF16LE:
        case SEARCH_ENC_UTF16BE: {
            int big_endian = (enc == SEARCH_ENC_UTF16BE);
            size_t i = 0;
            size_t written = 0;
            while (i < text_length) {
                uint32_t cp = 0;
                size_t seq = 0;
                if (!xlat_decode_utf8((const uint8_t *)text + i, text_length - i,
                                      &cp, &seq)) {
                    if (err && err_size)
                        snprintf(err, err_size, "Invalid UTF-8 text");
                    return 0;
                }
                if (cp <= 0xFFFFu) {
                    if (written + 2 > SEARCH_PATTERN_MAX) {
                        if (err && err_size)
                            snprintf(err, err_size, "Text is longer than %d bytes",
                                     SEARCH_PATTERN_MAX);
                        return 0;
                    }
                    write_u16_enc(out + written, (uint16_t)cp, big_endian);
                    written += 2;
                } else {
                    if (written + 4 > SEARCH_PATTERN_MAX) {
                        if (err && err_size)
                            snprintf(err, err_size, "Text is longer than %d bytes",
                                     SEARCH_PATTERN_MAX);
                        return 0;
                    }
                    uint32_t v = cp - 0x10000u;
                    uint16_t hi = (uint16_t)(0xD800u + (v >> 10));
                    uint16_t lo = (uint16_t)(0xDC00u + (v & 0x3FFu));
                    write_u16_enc(out + written, hi, big_endian);
                    write_u16_enc(out + written + 2, lo, big_endian);
                    written += 4;
                }
                i += seq;
            }
            *out_len = written;
            return 1;
        }
        default:
            if (err && err_size)
                snprintf(err, err_size, "Unknown text encoding");
            return 0;
    }
}

static int match_utf8_nocase(const uint8_t *data, const uint8_t *pattern, size_t length) {
    size_t i = 0;
    while (i < length) {
        uint32_t pcp = 0;
        size_t plen = 0;
        if (!xlat_decode_utf8(pattern + i, length - i, &pcp, &plen)) {
            if (data[i] != pattern[i])
                return 0;
            i++;
            continue;
        }
        uint32_t dcp = 0;
        size_t dlen = 0;
        if (!xlat_decode_utf8(data + i, length - i, &dcp, &dlen) || dlen != plen)
            return 0;
        if (dcp != pcp) {
            uint32_t dup = fold_unicode(dcp);
            uint32_t pup = fold_unicode(pcp);
            if (dup != pup || utf8_codepoint_len(dup) != plen)
                return 0;
        }
        i += plen;
    }
    return 1;
}

static int match_utf16_nocase(const uint8_t *data, const uint8_t *pattern,
                              size_t length, int big_endian) {
    if (length % 2 != 0)
        return memcmp(data, pattern, length) == 0;
    size_t i = 0;
    while (i < length) {
        uint32_t pcp = 0;
        size_t plen = 0;
        if (!decode_utf16(pattern + i, length - i, big_endian, &pcp, &plen)) {
            if (data[i] != pattern[i] || data[i + 1] != pattern[i + 1])
                return 0;
            i += 2;
            continue;
        }
        uint32_t dcp = 0;
        size_t dlen = 0;
        if (!decode_utf16(data + i, length - i, big_endian, &dcp, &dlen) || dlen != plen)
            return 0;
        if (dcp != pcp && fold_unicode(dcp) != fold_unicode(pcp))
            return 0;
        i += plen;
    }
    return 1;
}

static int match_at_encoded(const uint8_t *data, const uint8_t *pattern, const uint8_t *mask,
                            size_t length, int ignore_case, searchEncoding enc) {
    if (!mask && !ignore_case)
        return memcmp(data, pattern, length) == 0;
    if (ignore_case && !mask) {
        if (enc == SEARCH_ENC_UTF8)
            return match_utf8_nocase(data, pattern, length);
        if (enc == SEARCH_ENC_UTF16LE || enc == SEARCH_ENC_UTF16BE)
            return match_utf16_nocase(data, pattern, length, enc == SEARCH_ENC_UTF16BE);
    }
    for (size_t i = 0; i < length; ++i) {
        if (mask && !mask[i])
            continue;
        uint8_t a = data[i];
        uint8_t b = pattern[i];
        if (ignore_case) {
            a = xlat_upper(a);
            b = xlat_upper(b);
        }
        if (a != b)
            return 0;
    }
    return 1;
}

/* Find a match that starts from from on, or at or before it, in size bytes. The
   pattern must fit after from. */
static int find_in_block_encoded(const uint8_t *data, size_t size, const uint8_t *pattern,
                                 const uint8_t *mask, size_t length, size_t from,
                                 int backward, int ignore_case, searchEncoding enc,
                                 size_t *found) {
    size_t anchor = 0;
    if (mask) {
        while (anchor < length && !mask[anchor])
            anchor++;
        if (anchor == length) {
            /* All bytes are wildcards: the first candidate offset matches. */
            *found = from;
            return 1;
        }
    }

    int multibyte_nocase = ignore_case && !mask &&
        (enc == SEARCH_ENC_UTF8 || enc == SEARCH_ENC_UTF16LE || enc == SEARCH_ENC_UTF16BE);

    if (backward) {
        if (multibyte_nocase) {
            for (size_t start = from + 1; start--;) {
                if (match_at_encoded(data + start, pattern, NULL, length, 1, enc)) {
                    *found = start;
                    return 1;
                }
            }
            return 0;
        }
        uint8_t anchor_byte = ignore_case ? xlat_upper(pattern[anchor]) : pattern[anchor];
        for (size_t start = from + 1; start--;) {
            uint8_t candidate = ignore_case ? xlat_upper(data[start + anchor])
                                            : data[start + anchor];
            if (candidate == anchor_byte &&
                match_at_encoded(data + start, pattern, mask, length, ignore_case, enc)) {
                *found = start;
                return 1;
            }
        }
        return 0;
    }

    size_t last = size - length;
    if (!ignore_case) {
        for (size_t start = from; start <= last;) {
            const uint8_t *hit = memchr(data + start + anchor, pattern[anchor],
                                        last - start + 1);
            if (!hit)
                return 0;
            start = (size_t)(hit - data) - anchor;
            if (match_at_encoded(data + start, pattern, mask, length, 0, enc)) {
                *found = start;
                return 1;
            }
            start++;
        }
        return 0;
    }

    if (multibyte_nocase) {
        for (size_t start = from; start <= last; ++start) {
            if (match_at_encoded(data + start, pattern, NULL, length, 1, enc)) {
                *found = start;
                return 1;
            }
        }
        return 0;
    }

    uint8_t anchor_folded = xlat_upper(pattern[anchor]);
    for (size_t start = from; start <= last; ++start) {
        if (xlat_upper(data[start + anchor]) == anchor_folded &&
            match_at_encoded(data + start, pattern, mask, length, 1, enc)) {
            *found = start;
            return 1;
        }
    }
    return 0;
}

static int search_find_encoded_ex(byteSource *file, const uint8_t *pattern, const uint8_t *mask,
                                  size_t length, size_t from, size_t range_start, size_t range_end,
                                  int backward, int ignore_case, searchEncoding enc, size_t *found,
                                  analysisProgressFn progress, void *progress_ctx,
                                  int *aborted, size_t *break_offset) {
    static uint8_t block[SEARCH_BLOCK + SEARCH_PATTERN_MAX];
    if (aborted)
        *aborted = 0;
    if (break_offset)
        *break_offset = 0;
    if (!file || !pattern || !found || !length || length > SEARCH_PATTERN_MAX)
        return 0;
    if (mask) {
        int has_wildcard = 0;
        for (size_t i = 0; i < length; ++i) {
            if (!mask[i]) {
                has_wildcard = 1;
                break;
            }
        }
        if (!has_wildcard)
            mask = NULL;
    }
    if (range_end > file->size)
        range_end = file->size;
    if (range_start >= range_end || range_end - range_start < length)
        return 0;
    size_t last = range_end - length;
    if (!backward) {
        if (from < range_start)
            from = range_start;
        if (from > last)
            return 0;
    } else {
        if (from < range_start)
            return 0;
        if (from > last)
            from = last;
    }
    /* Blocks overlap by one byte less than the pattern, so that each offset from
       which it could match is tried once, with all its bytes at hand. */
    size_t starts = SEARCH_FIRST_BLOCK;
    for (;;) {
        if (progress && !progress(from, file->size, progress_ctx)) {
            if (aborted)
                *aborted = 1;
            if (break_offset)
                *break_offset = from;
            analysis_record_break(from);
            return 0;
        }
        size_t begin;
        size_t end;
        if (!backward) {
            begin = from;
            end = last - begin < starts ? last : begin + starts - 1;
        } else {
            begin = from - range_start < starts ? range_start : from - starts + 1;
            end = from;
        }
        size_t size = end - begin + length, at;
        if (!source_read(file, begin, block, size)) {
            /* A match before the unreadable bytes counts, so approach them. */
            if (starts == 1)
                return 0;
            starts /= 2;
            continue;
        }
        if (find_in_block_encoded(block, size, pattern, mask, length,
                                  backward ? from - begin : 0, backward,
                                  ignore_case, enc, &at)) {
            *found = begin + at;
            return 1;
        }
        if (backward ? begin == range_start : end == last)
            return 0;
        from = backward ? begin - 1 : end + 1;
        if (!file->failed && starts < SEARCH_BLOCK)
            starts *= 2;
    }
}

int search_find_encoded(byteSource *file, const uint8_t *pattern, const uint8_t *mask,
                        size_t length, size_t from, size_t range_start, size_t range_end,
                        int backward, int ignore_case, searchEncoding enc, size_t *found) {
    return search_find_encoded_ex(file, pattern, mask, length, from, range_start, range_end,
                                  backward, ignore_case, enc, found, NULL, NULL, NULL, NULL);
}

int search_find_masked(byteSource *file, const uint8_t *pattern, const uint8_t *mask,
                       size_t length, size_t from, size_t range_start, size_t range_end,
                       int backward, int ignore_case, size_t *found) {
    return search_find_encoded(file, pattern, mask, length, from, range_start, range_end,
                               backward, ignore_case, SEARCH_ENC_XLAT, found);
}

int search_find(byteSource *file, const uint8_t *pattern, size_t length,
                size_t from, int backward, size_t *found) {
    if (!file)
        return 0;
    return search_find_masked(file, pattern, NULL, length, from, 0, file->size,
                              backward, 0, found);
}

/* The search that n repeats, as it was before the prompt opened. */
static struct {
    int disasm;
    int ascii;
    searchEncoding encoding;
    size_t xlat_table;
    size_t length;
    char input[sizeof(((editorConfig *)0)->search_input)];
} previous_search;

void search_open_prompt(void) {
    previous_search.disasm = global_cfg.search_disasm;
    previous_search.ascii = global_cfg.search_ascii;
    previous_search.encoding = global_cfg.search_encoding;
    previous_search.xlat_table = global_cfg.xlat_table;
    previous_search.length = global_cfg.search_input_length;
    memcpy(previous_search.input, global_cfg.search_input, sizeof(previous_search.input));
    global_cfg.search_prompt = 1;
    global_cfg.edit_nibble = 0;
    global_cfg.statusmsg[0] = '\0';
    /* Keep the previous text so a near-miss pattern can be corrected. */
    global_cfg.search_input[global_cfg.search_input_length] = '\0';
}

int search_set_pattern(const char *text, size_t length, int ascii) {
    uint8_t pattern[SEARCH_PATTERN_MAX];
    uint8_t mask[SEARCH_PATTERN_MAX];
    size_t pattern_length = 0;
    if (ascii) {
        char err[160] = {0};
        if (!search_encode_text(text, length, global_cfg.search_encoding,
                                pattern, &pattern_length, err, sizeof(err))) {
            editor_set_status_message("%s", err[0] ? err : "Invalid search text");
            return 0;
        }
        if (!pattern_length) {
            editor_set_status_message("Enter bytes to search for");
            return 0;
        }
        memset(mask, 1, pattern_length);
    } else {
        if (!search_compile_masked(text, length, 0, pattern, mask, &pattern_length)) {
            editor_set_status_message("Enter complete hex byte pairs or ?? (max %d)",
                                      SEARCH_PATTERN_MAX);
            return 0;
        }
        if (!pattern_length) {
            editor_set_status_message("Enter bytes to search for");
            return 0;
        }
    }
    memcpy(global_cfg.search_pattern, pattern, pattern_length);
    memcpy(global_cfg.search_mask, mask, pattern_length);
    global_cfg.search_has_mask = ascii ? 0 : 1;
    global_cfg.search_ascii = ascii != 0;
    global_cfg.search_pattern_length = pattern_length;
    return 1;
}

int search_yank_cursor(size_t max_bytes) {
    static const char hex_digits[] = "0123456789abcdef";
    if (!max_bytes)
        return 0;
    if (max_bytes > SEARCH_PATTERN_MAX)
        max_bytes = SEARCH_PATTERN_MAX;
    if (global_cfg.editing && !hex_edit_check_file())
        return 0;
    if (!global_cfg.num_bytes || global_cfg.cur_byte >= global_cfg.num_bytes) {
        editor_set_status_message("No byte at cursor");
        return 0;
    }
    size_t avail = global_cfg.num_bytes - global_cfg.cur_byte;
    size_t count = avail < max_bytes ? avail : max_bytes;
    byteSource file = file_source();
    uint8_t buf[SEARCH_PATTERN_MAX];
    if (!source_read(&file, global_cfg.cur_byte, buf, count)) {
        file_report_error();
        return 0;
    }
    memcpy(global_cfg.search_pattern, buf, count);
    memset(global_cfg.search_mask, 1, count);
    global_cfg.search_has_mask = 1;
    global_cfg.search_pattern_length = count;
    global_cfg.search_ascii = 0;
    global_cfg.search_disasm = 0;
    for (size_t i = 0; i < count; ++i) {
        global_cfg.search_input[2 * i] = hex_digits[buf[i] >> 4];
        global_cfg.search_input[2 * i + 1] = hex_digits[buf[i] & 0x0f];
    }
    global_cfg.search_input_length = 2 * count;
    global_cfg.search_input[global_cfg.search_input_length] = '\0';
    editor_set_status_message("Yanked %zu byte%s to search", count, count == 1 ? "" : "s");
    return 1;
}

int search_replace_range_encoded(size_t range_start, size_t range_end,
                                 const uint8_t *pat, const uint8_t *mask, size_t pat_len,
                                 const uint8_t *repl, size_t repl_len, int ignore_case,
                                 searchEncoding enc, size_t max_replacements,
                                 size_t *replaced_count) {
    if (replaced_count)
        *replaced_count = 0;
    if (!pat || !repl || !pat_len || pat_len > SEARCH_PATTERN_MAX) {
        editor_set_status_message("Invalid search pattern");
        return 0;
    }
    if (repl_len != pat_len) {
        editor_set_status_message("Replacement length (%zu) must match pattern length (%zu)",
                                  repl_len, pat_len);
        return 0;
    }
    if (!global_cfg.fp) {
        editor_set_status_message("No file open");
        return 0;
    }
    if (global_cfg.editing && !hex_edit_check_file())
        return 0;

    byteSource file = file_source();
    if (range_end > file.size)
        range_end = file.size;
    if (range_start >= range_end || range_end - range_start < pat_len) {
        editor_set_status_message("Pattern not found");
        return 1;
    }

    hexPatch *patches = NULL;
    size_t count = 0;
    size_t capacity = 0;
    size_t pos = range_start;
    size_t found = 0;

    while (pos < range_end && range_end - pos >= pat_len &&
           (!max_replacements || count < max_replacements) &&
           search_find_encoded(&file, pat, mask, pat_len, pos, range_start, range_end,
                               0, ignore_case, enc, &found)) {
        if (count == capacity) {
            size_t next_cap = capacity ? capacity * 2 : 16;
            if (next_cap < capacity || next_cap > SIZE_MAX / sizeof(*patches)) {
                free(patches);
                editor_set_status_message("Too many replacements");
                return 0;
            }
            hexPatch *grown = realloc(patches, next_cap * sizeof(*patches));
            if (!grown) {
                free(patches);
                editor_set_status_message("Out of memory");
                return 0;
            }
            patches = grown;
            capacity = next_cap;
        }
        patches[count++] = (hexPatch){
            .offset = found,
            .bytes = repl,
            .length = repl_len,
        };
        pos = found + pat_len;
    }

    if (file.failed) {
        free(patches);
        file_report_error();
        return 0;
    }
    if (!count) {
        free(patches);
        editor_set_status_message("Pattern not found");
        return 1;
    }
    if (!hex_edit_begin()) {
        free(patches);
        return 0;
    }
    if (!hex_edit_patch(patches, count)) {
        free(patches);
        return 0;
    }
    free(patches);
    if (replaced_count)
        *replaced_count = count;
    editor_set_status_message("Replaced %zu occurrence%s", count, count == 1 ? "" : "s");
    return 1;
}

int search_replace_range(size_t range_start, size_t range_end,
                         const uint8_t *pat, const uint8_t *mask, size_t pat_len,
                         const uint8_t *repl, size_t repl_len, int ignore_case,
                         size_t max_replacements, size_t *replaced_count) {
    return search_replace_range_encoded(range_start, range_end, pat, mask, pat_len,
                                        repl, repl_len, ignore_case, SEARCH_ENC_XLAT,
                                        max_replacements, replaced_count);
}

int search_run(size_t from, int backward) {
    if (!global_cfg.search_pattern_length) {
        editor_set_status_message("Enter bytes to search for");
        macros_notify_search_failed();
        return 0;
    }
    if (global_cfg.editing && !hex_edit_check_file()) {
        macros_notify_search_failed();
        return 0;
    }
    byteSource file = file_source();
    size_t range_start = 0;
    size_t range_end = file.size;
    if (global_cfg.search_block_only) {
        size_t bstart = 0, bend = 0;
        if (!block_bounds(&bstart, &bend)) {
            editor_set_status_message("No block marked for block-scoped search");
            macros_notify_search_failed();
            return 0;
        }
        range_start = bstart;
        range_end = bend + 1;
    }
    const uint8_t *mask = global_cfg.search_has_mask ? global_cfg.search_mask : NULL;
    searchEncoding enc = global_cfg.search_ascii ? global_cfg.search_encoding : SEARCH_ENC_XLAT;
    size_t found = 0;
    int aborted = 0;
    size_t break_offset = 0;
    analysisProgressState prog = {.label = "Searching"};
    if (!search_find_encoded_ex(&file, global_cfg.search_pattern, mask,
                                global_cfg.search_pattern_length, from,
                                range_start, range_end, backward,
                                global_cfg.search_ignore_case, enc, &found,
                                analysis_interactive_progress, &prog,
                                &aborted, &break_offset)) {
        if (aborted) {
            editor_set_status_message("Search aborted at %zx (F7-F10 returns)", break_offset);
            macros_notify_search_failed();
            return 0;
        }
        if (file.failed && file_report_error()) {
            macros_notify_search_failed();
            return 0;
        }
        editor_set_status_message("Pattern not found %s offset %zx",
                                  backward ? "before" : "after", global_cfg.cur_byte);
        macros_notify_search_failed();
        return 0;
    }
    if (file.failed)
        file_refresh();          /* What lies beyond the match is no error. */
    global_cfg.cur_byte = found;
    global_cfg.search_backward = backward;
    switch_mode();
    editor_set_status_message("Found %zu byte%s at %zx", global_cfg.search_pattern_length,
                              global_cfg.search_pattern_length == 1 ? "" : "s", found);
    return 1;
}

int search_repeat_start(int backward, size_t *from) {
    size_t cursor = global_cfg.cur_byte;
    if (backward ? !cursor : cursor >= global_cfg.num_bytes)
        return 0;
    *from = backward ? cursor - 1 : cursor + 1;
    return 1;
}

int search_repeat(int backward) {
    if (global_cfg.search_disasm) {
        if (backward) {
            editor_set_status_message("Instruction sequence search is forward-only");
            return 0;
        }
        return analysis_repeat_insn_search();
    }
    global_cfg.search_backward = backward != 0;
    if (!global_cfg.search_pattern_length) {
        editor_set_status_message("No previous search; F7 enters a pattern");
        macros_notify_search_failed();
        return 0;
    }
    size_t from;
    if (!search_repeat_start(backward, &from)) {
        editor_set_status_message("Pattern not found %s offset %zx",
                                  backward ? "before" : "after", global_cfg.cur_byte);
        macros_notify_search_failed();
        return 0;
    }
    return search_run(from, backward);
}

static int find_other_in_source(byteSource *file, uint8_t target, size_t from,
                                int backward, size_t *found, uint8_t *found_byte) {
    static uint8_t block[SEARCH_BLOCK];
    if (!file || !found || !file->size || from >= file->size)
        return 0;
    size_t starts = SEARCH_FIRST_BLOCK;
    for (;;) {
        size_t begin = !backward ? from : from < starts ? 0 : from - starts + 1;
        size_t end = backward ? from : (file->size - 1) - begin < starts ? file->size - 1
                                                                          : begin + starts - 1;
        size_t size = end - begin + 1;
        if (!source_read(file, begin, block, size)) {
            if (starts == 1)
                return 0;
            starts /= 2;
            continue;
        }
        if (backward) {
            for (size_t i = size; i--;) {
                if (block[i] != target) {
                    *found = begin + i;
                    *found_byte = block[i];
                    return 1;
                }
            }
            if (!begin)
                return 0;
            from = begin - 1;
        } else {
            for (size_t i = 0; i < size; ++i) {
                if (block[i] != target) {
                    *found = begin + i;
                    *found_byte = block[i];
                    return 1;
                }
            }
            if (end == file->size - 1)
                return 0;
            from = end + 1;
        }
        if (!file->failed && starts < SEARCH_BLOCK)
            starts *= 2;
    }
}

int search_find_other_byte(int backward) {
    global_cfg.search_backward = backward != 0;
    if (global_cfg.editing && !hex_edit_check_file()) {
        macros_notify_search_failed();
        return 0;
    }
    if (!global_cfg.num_bytes || global_cfg.cur_byte >= global_cfg.num_bytes) {
        editor_set_status_message("No byte at cursor");
        macros_notify_search_failed();
        return 0;
    }
    byteSource file = file_source();
    uint8_t current = 0;
    if (!source_read(&file, global_cfg.cur_byte, &current, 1)) {
        file_report_error();
        macros_notify_search_failed();
        return 0;
    }
    size_t from = 0;
    if (!search_repeat_start(backward, &from) || from >= global_cfg.num_bytes) {
        editor_set_status_message("No byte != %02x %s offset %zx", current,
                                  backward ? "before" : "after", global_cfg.cur_byte);
        macros_notify_search_failed();
        return 0;
    }
    size_t found = 0;
    uint8_t other = 0;
    if (!find_other_in_source(&file, current, from, backward, &found, &other)) {
        if (file.failed && file_report_error()) {
            macros_notify_search_failed();
            return 0;
        }
        editor_set_status_message("No byte != %02x %s offset %zx", current,
                                  backward ? "before" : "after", global_cfg.cur_byte);
        macros_notify_search_failed();
        return 0;
    }
    if (file.failed)
        file_refresh();
    global_cfg.cur_byte = found;
    switch_mode();
    editor_set_status_message("Found byte %02x (!= %02x) at %zx", other, current, found);
    return 1;
}

static void cancel_prompt(void) {
    global_cfg.search_prompt = 0;
    global_cfg.search_disasm = previous_search.disasm;
    global_cfg.search_ascii = previous_search.ascii;
    global_cfg.search_encoding = previous_search.encoding;
    xlat_select(previous_search.xlat_table);
    global_cfg.search_input_length = previous_search.length;
    memcpy(global_cfg.search_input, previous_search.input, sizeof(previous_search.input));
}

static void search_cycle_encoding(void) {
    size_t tables = xlat_count();
    if (!global_cfg.search_ascii)
        global_cfg.search_ascii = 1;
    if (global_cfg.search_encoding == SEARCH_ENC_XLAT) {
        if (global_cfg.xlat_table + 1 < tables) {
            xlat_select(global_cfg.xlat_table + 1);
        } else {
            global_cfg.search_encoding = SEARCH_ENC_UTF8;
        }
    } else if (global_cfg.search_encoding == SEARCH_ENC_UTF8) {
        global_cfg.search_encoding = SEARCH_ENC_UTF16LE;
    } else if (global_cfg.search_encoding == SEARCH_ENC_UTF16LE) {
        global_cfg.search_encoding = SEARCH_ENC_UTF16BE;
    } else {
        global_cfg.search_encoding = SEARCH_ENC_XLAT;
        xlat_select(0);
    }
}

void search_keypress(int key) {
    if (key == '\x1b') {
        cancel_prompt();
        global_cfg.statusmsg[0] = '\0';
        return;
    }
    if (key == F7_KEY) {
        global_cfg.search_disasm = !global_cfg.search_disasm;
        global_cfg.statusmsg[0] = '\0';
        return;
    }
    if (key == F10_KEY) {
        cancel_prompt();
        analysis_goto_last_break();
        return;
    }
    if (key == '\t') {
        if (global_cfg.search_disasm)
            global_cfg.search_disasm = 0;
        else
            global_cfg.search_ascii = !global_cfg.search_ascii;
        global_cfg.statusmsg[0] = '\0';
        return;
    }
    if ((key == ALT_F8 || key == F8_KEY) && !global_cfg.search_disasm) {
        search_cycle_encoding();
        global_cfg.statusmsg[0] = '\0';
        return;
    }
    if (key == F4_KEY && !global_cfg.search_disasm) {
        global_cfg.search_block_only = !global_cfg.search_block_only;
        if (global_cfg.search_block_only && !block_has_selection())
            editor_set_status_message("Block scope selected (no block marked)");
        else
            global_cfg.statusmsg[0] = '\0';
        return;
    }
    if ((key == F6_KEY || key == ALT_I) && !global_cfg.search_disasm) {
        global_cfg.search_ignore_case = !global_cfg.search_ignore_case;
        global_cfg.statusmsg[0] = '\0';
        return;
    }
    if (key == ALT_QUESTION) {
        if (global_cfg.search_ascii || global_cfg.search_disasm) {
            editor_set_status_message("Wildcard ?? is available in hex mode");
            return;
        }
        size_t room = sizeof(global_cfg.search_input) - 1;
        if (global_cfg.search_input_length + 2 > room) {
            editor_set_status_message("Pattern is limited to %d bytes", SEARCH_PATTERN_MAX);
            return;
        }
        global_cfg.search_input[global_cfg.search_input_length++] = '?';
        global_cfg.search_input[global_cfg.search_input_length++] = '?';
        global_cfg.search_input[global_cfg.search_input_length] = '\0';
        global_cfg.statusmsg[0] = '\0';
        return;
    }
    if (key == '\r' || key == '\n') {
        if (global_cfg.search_disasm) {
            if (!global_cfg.search_input_length) {
                editor_set_status_message("Enter instruction pattern (e.g. push * / call *)");
                return;
            }
            global_cfg.search_prompt = 0;
            analysis_run_insn_search(global_cfg.cur_byte, global_cfg.search_input);
            return;
        }
        if (!search_set_pattern(global_cfg.search_input, global_cfg.search_input_length,
                                global_cfg.search_ascii))
            return;
        global_cfg.search_prompt = 0;
        /* Search from the cursor so a pattern under it is reported in place. */
        search_run(global_cfg.cur_byte, global_cfg.search_backward);
        return;
    }
    int edited;
    if (global_cfg.search_ascii && !global_cfg.search_disasm) {
        size_t room = (global_cfg.search_encoding == SEARCH_ENC_XLAT && global_cfg.xlat_table == 0)
            ? SEARCH_PATTERN_MAX
            : sizeof(global_cfg.search_input) - 1;
        edited = editor_prompt_key_utf8(global_cfg.search_input, &global_cfg.search_input_length,
                                        room + 1, key);
    } else {
        size_t room = global_cfg.search_disasm ? SEARCH_PATTERN_MAX
            : sizeof(global_cfg.search_input) - 1;
        edited = editor_prompt_key(global_cfg.search_input, &global_cfg.search_input_length,
                                   room + 1, key);
    }
    if (edited < 0)
        editor_set_status_message("Pattern is limited to %d bytes", SEARCH_PATTERN_MAX);
    else if (edited)
        global_cfg.statusmsg[0] = '\0';
}

void search_draw_prompt(append_buffer *ab) {
    if (global_cfg.search_disasm) {
        editor_draw_prompt(ab, "Search instructions (/ sequence, * ? wildcards)",
                           global_cfg.search_input, global_cfg.search_input_length,
                           "Enter find | F7 hex/text | F10 last break | Ctrl-U clear | Esc cancel");
        return;
    }
    char title[128];
    if (global_cfg.search_ascii) {
        snprintf(title, sizeof(title), "Search text [%s] (%s%s%s)",
                 search_encoding_name(global_cfg.search_encoding),
                 global_cfg.search_backward ? "backward" : "forward",
                 global_cfg.search_ignore_case ? ", nocase" : "",
                 global_cfg.search_block_only ? ", block" : "");
    } else {
        snprintf(title, sizeof(title), "Search hex bytes (%s%s%s)",
                 global_cfg.search_backward ? "backward" : "forward",
                 global_cfg.search_ignore_case ? ", nocase" : "",
                 global_cfg.search_block_only ? ", block" : "");
    }
    editor_draw_prompt(ab, title, global_cfg.search_input, global_cfg.search_input_length,
                       "Tab hex/text | F8/Alt-F8 enc | F4 scope | F6 case | F7 insn | Alt-? ??");
}

const char *search_prompt_message(void) {
    if (global_cfg.search_disasm) {
        return global_cfg.screencols < 48 ? "Enter find | F7 bytes | Esc cancel"
            : "Enter find | F7 byte search | F10 last break | Esc cancel";
    }
    return global_cfg.screencols < 48 ? "Enter find | Tab | F8 enc | Esc"
        : "Enter find | Tab hex/text | F8/Alt-F8 enc | F4 scope | F6 case | F7 insn | Esc";
}
