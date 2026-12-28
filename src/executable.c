#include "lhiew/types.h"
#include "lhiew/executable.h"
#include "lhiew/archive.h"
#include "lhiew/binary.h"
#include "lhiew/file_buffer.h"
#include "lhiew/render.h"
#include "executable_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <string.h>
#include <unistd.h>

#define EXE_FIXUP_LIMIT 262144u

static executableFixups active_fixups;
static int fixups_atexit_registered;
static executableSymbols active_symbols;
static executableSymbols active_relocations;
static int active_relocations_complete;
static FILE *active_symbols_file;    /* NULL until the first lookup. */
static size_t active_symbols_size;
static int symbols_atexit_registered;

int exe_error(executableInfo *info, executableStatus status, const char *message) {
    info->status = status;
    snprintf(info->message, sizeof(info->message), "%s", message);
    return 0;
}

executableRow *exe_add(executableInfo *info, executableRowKind kind,
                       size_t offset, size_t length, const char *format, ...) {
    if (info->count == 100000) {
        exe_error(info, EXE_LIMIT, "Executable browser row limit reached (100000)");
        return NULL;
    }
    if (info->count == info->capacity) {
        size_t capacity = info->capacity ? info->capacity * 2 : 32;
        executableRow *rows = realloc(info->rows, capacity * sizeof(*rows));
        if (!rows) {
            exe_error(info, EXE_LIMIT, "Not enough memory for executable tables");
            return NULL;
        }
        info->rows = rows;
        info->capacity = capacity;
    }
    executableRow *row = &info->rows[info->count++];
    memset(row, 0, sizeof(*row));
    row->kind = kind;
    row->offset = offset;
    row->length = length;
    row->name_offset = row->ordinal_offset = row->mirror_offset = SIZE_MAX;
    va_list args;
    va_start(args, format);
    vsnprintf(row->label, sizeof(row->label), format, args);
    va_end(args);
    return row;
}

int exe_name(byteSource *file, size_t offset, size_t end,
             int pascal, char out[256], size_t *chars, size_t *length) {
    if (end > file->size || offset >= end)
        return 0;
    size_t start = offset, len;
    if (pascal) {
        len = source_byte(file, offset);
        start++;
        if (!byte_span(end, start, len) || !source_read(file, start, out, len)) return 0;
        if (memchr(out, 0, len)) return 0;
    } else {
        size_t most = end - start < 256 ? end - start : 256;
        if (!source_read(file, start, out, most)) return 0;
        const char *terminator = memchr(out, 0, most);
        if (!terminator) return 0;
        len = (size_t)(terminator - out);
    }
    out[len] = '\0';
    *chars = start;
    *length = len;
    return 1;
}

void executable_free(executableInfo *info) {
    free(info->rows);
    memset(info, 0, sizeof(*info));
}

void executable_format_utc(uint32_t timestamp, char out[28]) {
    uint64_t secs = timestamp;
    uint64_t days = secs / 86400u;
    uint64_t rem = secs % 86400u;
    unsigned hour = (unsigned)(rem / 3600u);
    unsigned min = (unsigned)((rem % 3600u) / 60u);
    unsigned sec = (unsigned)(rem % 60u);
    /* Howard Hinnant civil-from-days algorithm: exact for all uint32_t Unix times. */
    int64_t z = (int64_t)days + 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    uint64_t doe = (uint64_t)(z - era * 146097);
    uint64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t y = (int64_t)yoe + era * 400;
    uint64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    uint64_t mp = (5 * doy + 2) / 153;
    unsigned day = (unsigned)(doy - (153 * mp + 2) / 5 + 1);
    unsigned month = (unsigned)(mp < 10 ? mp + 3 : mp - 9);
    y += (month <= 2);
    unsigned year = (unsigned)(y >= 0 && y <= 9999 ? y : 9999);
    snprintf(out, 28, "%04u-%02u-%02u %02u:%02u:%02u UTC",
             year, month % 100u, day % 100u, hour % 100u, min % 100u, sec % 100u);
}

/* --- Bounded MSVC C++ export undecoration (?Name@Scope@@...) --- */

typedef struct msvcOut {
    char *buf;
    size_t cap;
    size_t len;
} msvcOut;

static void msvc_append_n(msvcOut *o, const char *s, size_t n) {
    if (!o->cap) return;
    size_t room = o->cap - 1 - o->len;
    if (n > room) n = room;
    if (n) {
        memcpy(o->buf + o->len, s, n);
        o->len += n;
    }
    o->buf[o->len] = '\0';
}

static void msvc_append(msvcOut *o, const char *s) {
    msvc_append_n(o, s, strlen(s));
}

typedef struct msvcRefs {
    const char *ptr[10];
    size_t len[10];
    size_t count;
} msvcRefs;

static void msvc_ref_add(msvcRefs *refs, const char *ptr, size_t len) {
    if (refs->count < 10 && len) {
        refs->ptr[refs->count] = ptr;
        refs->len[refs->count] = len;
        refs->count++;
    }
}

static int msvc_ident_char(unsigned char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') || c == '_' || c == '$' || c == '`';
}

/* Read one identifier component up to '@'. Handles backrefs ('0'..'9') and
   template prefixes ('?$Base@...'). No heap allocation, strictly bounded. */
static int msvc_read_part(const char **pp, msvcRefs *refs,
                          const char **out_ptr, size_t *out_len) {
    const char *p = *pp;
    if (!*p || *p == '@') return 0;
    if (*p >= '0' && *p <= '9') {
        size_t idx = (size_t)(*p - '0');
        if (idx >= refs->count) return 0;
        *out_ptr = refs->ptr[idx];
        *out_len = refs->len[idx];
        *pp = p + 1;
        return 1;
    }
    if (p[0] == '?' && p[1] == '$') {
        p += 2;
        const char *start = p;
        size_t len = 0;
        while (*p && *p != '@' && len < 128) {
            if (!msvc_ident_char((unsigned char)*p)) return 0;
            p++;
            len++;
        }
        if (!len || *p != '@') return 0;
        p++; /* skip '@' after template base name */
        /* Skip template argument list up to its closing '@' (bounded). */
        size_t steps = 0;
        while (*p && *p != '@' && steps < 128) {
            p++;
            steps++;
        }
        if (*p != '@') return 0;
        p++;
        msvc_ref_add(refs, start, len);
        *out_ptr = start;
        *out_len = len;
        *pp = p;
        return 1;
    }
    const char *start = p;
    size_t len = 0;
    while (*p && *p != '@' && len < 128) {
        if (!msvc_ident_char((unsigned char)*p)) return 0;
        p++;
        len++;
    }
    if (!len || *p != '@') return 0;
    p++;
    msvc_ref_add(refs, start, len);
    *out_ptr = start;
    *out_len = len;
    *pp = p;
    return 1;
}

static const char *msvc_special_op(const char **pp, int *ctor_dtor) {
    const char *p = *pp;
    *ctor_dtor = 0;
    if (*p != '?') return NULL;
    p++;
    if (!*p) return NULL;
    if (*p == '_') {
        p++;
        const char *op = NULL;
        switch (*p) {
            case '7': op = "`vftable'"; break;
            case '8': op = "`vbtable'"; break;
            case 'U': op = "operator new[]"; break;
            case 'V': op = "operator delete[]"; break;
            default: return NULL;
        }
        *pp = p + 1;
        return op;
    }
    const char *op = NULL;
    switch (*p) {
        case '0': *ctor_dtor = 1; op = ""; break;
        case '1': *ctor_dtor = 2; op = ""; break;
        case '2': op = "operator new"; break;
        case '3': op = "operator delete"; break;
        case '4': op = "operator="; break;
        case '5': op = "operator>>"; break;
        case '6': op = "operator<<"; break;
        case '7': op = "operator!"; break;
        case '8': op = "operator=="; break;
        case '9': op = "operator!="; break;
        case 'A': op = "operator[]"; break;
        case 'B': op = "operator cast"; break;
        case 'C': op = "operator->"; break;
        case 'D': op = "operator*"; break;
        case 'E': op = "operator++"; break;
        case 'F': op = "operator--"; break;
        case 'G': op = "operator-"; break;
        case 'H': op = "operator+"; break;
        case 'I': op = "operator&"; break;
        case 'K': op = "operator/"; break;
        case 'L': op = "operator%"; break;
        case 'M': op = "operator<"; break;
        case 'N': op = "operator<="; break;
        case 'O': op = "operator>"; break;
        case 'P': op = "operator>="; break;
        case 'R': op = "operator()"; break;
        case 'S': op = "operator~"; break;
        case 'T': op = "operator^"; break;
        case 'U': op = "operator|"; break;
        case 'V': op = "operator&&"; break;
        case 'W': op = "operator||"; break;
        case 'X': op = "operator*="; break;
        case 'Y': op = "operator+="; break;
        case 'Z': op = "operator-="; break;
        default: return NULL;
    }
    *pp = p + 1;
    return op;
}

static int msvc_decode_qual_name(const char **pp, msvcRefs *refs,
                                 char *out, size_t out_size) {
    const char *parts[16];
    size_t lens[16];
    size_t count = 0;
    while (**pp && **pp != '@' && count < 16) {
        if (!msvc_read_part(pp, refs, &parts[count], &lens[count]))
            return 0;
        count++;
    }
    if (!count || **pp != '@') return 0;
    (*pp)++; /* consume terminating '@' */
    msvcOut o = {out, out_size, 0};
    out[0] = '\0';
    for (size_t i = count; i > 0; --i) {
        if (i < count) msvc_append(&o, "::");
        msvc_append_n(&o, parts[i - 1], lens[i - 1]);
    }
    return 1;
}

static int msvc_decode_type(const char **pp, msvcRefs *refs,
                            char *out, size_t out_size, unsigned depth) {
    if (depth >= 8 || !**pp) return 0;
    const char *p = *pp;
    msvcOut o = {out, out_size, 0};
    out[0] = '\0';

    /* Unwrap bounded pointer/reference chain iteratively. */
    char suffix[24];
    size_t suffix_len = 0;
    int is_const = 0;
    for (unsigned ptrs = 0; ptrs < 8; ++ptrs) {
        if (*p == 'P' || *p == 'Q' || *p == 'R' || *p == 'S' || *p == 'A' || *p == 'B') {
            int is_ref = (*p == 'A' || *p == 'B');
            int ptr_const = (*p == 'Q' || *p == 'S');
            p++;
            if (*p == 'E') p++; /* 64-bit __ptr64 modifier */
            if (*p == 'B' || *p == 'D') {
                is_const = 1;
                p++;
            } else if (*p == 'A' || *p == 'C') {
                p++;
            } else {
                return 0;
            }
            if (suffix_len + (ptr_const ? 7 : 1) < sizeof(suffix)) {
                suffix[suffix_len++] = is_ref ? '&' : '*';
                if (ptr_const) {
                    memcpy(suffix + suffix_len, " const", 6);
                    suffix_len += 6;
                }
            }
        } else {
            break;
        }
    }
    suffix[suffix_len] = '\0';

    const char *base = NULL;
    char named[160];
    switch (*p) {
        case 'X': base = "void"; p++; break;
        case 'C': base = "signed char"; p++; break;
        case 'D': base = "char"; p++; break;
        case 'E': base = "unsigned char"; p++; break;
        case 'F': base = "short"; p++; break;
        case 'G': base = "unsigned short"; p++; break;
        case 'H': base = "int"; p++; break;
        case 'I': base = "unsigned int"; p++; break;
        case 'J': base = "long"; p++; break;
        case 'K': base = "unsigned long"; p++; break;
        case 'M': base = "float"; p++; break;
        case 'N': base = "double"; p++; break;
        case 'O': base = "long double"; p++; break;
        case '_':
            p++;
            switch (*p) {
                case 'N': base = "bool"; p++; break;
                case 'J': base = "__int64"; p++; break;
                case 'K': base = "unsigned __int64"; p++; break;
                case 'W': base = "wchar_t"; p++; break;
                default: return 0;
            }
            break;
        case 'V': /* class */
        case 'U': /* struct */
        case 'T': /* union */
            p++;
            if (!msvc_decode_qual_name(&p, refs, named, sizeof(named)))
                return 0;
            base = named;
            break;
        case 'W': /* enum: W4<name>@@ */
            if (p[1] < '0' || p[1] > '7') return 0;
            p += 2;
            if (!msvc_decode_qual_name(&p, refs, named, sizeof(named)))
                return 0;
            base = named;
            break;
        default:
            return 0;
    }

    if (is_const) msvc_append(&o, "const ");
    msvc_append(&o, base);
    if (suffix_len) {
        msvc_append(&o, " ");
        /* Emit pointer/ref suffixes innermost-first. */
        msvc_append_n(&o, suffix, suffix_len);
    }
    *pp = p;
    return 1;
}

int executable_undecorate_msvc(const char *decorated, char *out, size_t out_size) {
    if (!decorated || !out || out_size < 2 || decorated[0] != '?' || !decorated[1])
        return 0;
    out[0] = '\0';

    const char *p = decorated + 1;
    msvcRefs refs = {0};
    int ctor_dtor = 0;
    const char *special = NULL;
    const char *primary = NULL;
    size_t primary_len = 0;

    if (p[0] == '?' && p[1] != '$') {
        special = msvc_special_op(&p, &ctor_dtor);
        if (!special) return 0;
    } else {
        if (!msvc_read_part(&p, &refs, &primary, &primary_len))
            return 0;
    }

    /* Enclosing scopes up to terminating '@' (completing '@@'). */
    const char *scopes[16];
    size_t scope_lens[16];
    size_t scope_count = 0;
    while (*p && *p != '@' && scope_count < 16) {
        if (!msvc_read_part(&p, &refs, &scopes[scope_count], &scope_lens[scope_count]))
            return 0;
        scope_count++;
    }
    if (*p != '@') return 0;
    p++; /* consume terminating '@' */

    if (ctor_dtor && !scope_count) return 0;

    char qual[256];
    msvcOut q = {qual, sizeof(qual), 0};
    qual[0] = '\0';
    for (size_t i = scope_count; i > 0; --i) {
        if (i < scope_count) msvc_append(&q, "::");
        msvc_append_n(&q, scopes[i - 1], scope_lens[i - 1]);
    }
    if (scope_count) msvc_append(&q, "::");
    if (ctor_dtor == 1) {
        msvc_append_n(&q, scopes[0], scope_lens[0]);
    } else if (ctor_dtor == 2) {
        msvc_append(&q, "~");
        msvc_append_n(&q, scopes[0], scope_lens[0]);
    } else if (special) {
        msvc_append(&q, special);
    } else {
        msvc_append_n(&q, primary, primary_len);
    }
    if (!qual[0]) return 0;

    /* Parse optional data or function signature suffix. */
    msvcOut result = {out, out_size, 0};
    if (*p == '0' || *p == '1' || *p == '2' || *p == '3') {
        const char *tp = p + 1;
        char dtype[128];
        if (msvc_decode_type(&tp, &refs, dtype, sizeof(dtype), 0)) {
            msvc_append(&result, dtype);
            msvc_append(&result, " ");
            msvc_append(&result, qual);
            return result.len > 0 && strcmp(out, decorated) != 0;
        }
    }

    const char *fp = p;
    int is_func = 0;
    if (*fp == 'Y') {
        /* Free/global function: Y <cc> */
        if (fp[1]) {
            fp += 2;
            is_func = 1;
        }
    } else if (*fp == 'C' || *fp == 'D' || *fp == 'K' || *fp == 'L' || *fp == 'S' || *fp == 'T') {
        /* Static class member function: <access> <cc> */
        if (fp[1]) {
            fp += 2;
            is_func = 1;
        }
    } else if (*fp == 'A' || *fp == 'B' || *fp == 'E' || *fp == 'F' ||
               *fp == 'I' || *fp == 'J' || *fp == 'M' || *fp == 'N' ||
               *fp == 'Q' || *fp == 'R' || *fp == 'U' || *fp == 'V') {
        /* Non-static class member function: <access> [E] <this-cv> <cc> */
        fp++;
        if (*fp == 'E') fp++; /* __ptr64 */
        if (*fp == 'A' || *fp == 'B' || *fp == 'C' || *fp == 'D') {
            fp++;
            if (*fp) {
                fp++;
                is_func = 1;
            }
        }
    }

    if (is_func) {
        char ret[128] = "";
        int have_ret = 0;
        int ok = 1;
        if (ctor_dtor) {
            if (*fp == '@') fp++;
            else ok = 0;
        } else {
            have_ret = msvc_decode_type(&fp, &refs, ret, sizeof(ret), 0);
            ok = have_ret;
        }

        char params[256] = "";
        msvcOut po = {params, sizeof(params), 0};
        if (ok) {
            if (*fp == 'X') {
                msvc_append(&po, "void");
                fp++;
            } else {
                char saved_types[10][128];
                size_t saved_count = 0;
                size_t param_count = 0;
                while (*fp && *fp != '@' && *fp != 'Z' && param_count < 16) {
                    if (param_count) msvc_append(&po, ", ");
                    if (*fp >= '0' && *fp <= '9') {
                        size_t idx = (size_t)(*fp - '0');
                        if (idx >= saved_count) { ok = 0; break; }
                        msvc_append(&po, saved_types[idx]);
                        fp++;
                    } else {
                        const char *before = fp;
                        char ptype[128];
                        if (!msvc_decode_type(&fp, &refs, ptype, sizeof(ptype), 0)) {
                            ok = 0;
                            break;
                        }
                        msvc_append(&po, ptype);
                        if (saved_count < 10 && (size_t)(fp - before) > 1) {
                            snprintf(saved_types[saved_count], sizeof(saved_types[0]),
                                     "%s", ptype);
                            saved_count++;
                        }
                    }
                    param_count++;
                }
                if (*fp == '@') fp++;
                else if (*fp == 'Z' && param_count > 0) {
                    msvc_append(&po, ", ...");
                }
            }
        }
        if (ok) {
            if (have_ret) {
                msvc_append(&result, ret);
                msvc_append(&result, " ");
            }
            msvc_append(&result, qual);
            msvc_append(&result, "(");
            msvc_append(&result, params);
            msvc_append(&result, ")");
            return result.len > 0 && strcmp(out, decorated) != 0;
        }
    }

    /* Fallback: emit clean qualified name even for exotic suffixes. */
    msvc_append(&result, qual);
    return result.len > 0 && strcmp(out, decorated) != 0;
}

/* --- Bounded raw resource extraction --- */

int executable_extract_resource_from(byteSource *file, size_t offset, size_t size,
                                     const char *out_path, char *errbuf, size_t errbuf_size) {
    if (!file || !out_path || !out_path[0]) {
        if (errbuf && errbuf_size)
            snprintf(errbuf, errbuf_size, "Invalid resource extraction arguments");
        return 0;
    }
    if (!byte_span(file->size, offset, size)) {
        if (errbuf && errbuf_size)
            snprintf(errbuf, errbuf_size, "Resource span 0x%zx+%zu exceeds file size 0x%zx",
                     offset, size, file->size);
        return 0;
    }
    if (file_is_open_file(out_path)) {
        if (errbuf && errbuf_size)
            snprintf(errbuf, errbuf_size, "'%s' is the open file", out_path);
        return 0;
    }
    int fd = open(out_path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) {
        if (errbuf && errbuf_size)
            snprintf(errbuf, errbuf_size, "Cannot open '%s': %s", out_path, strerror(errno));
        return 0;
    }
    uint8_t chunk[8192];
    size_t remaining = size;
    size_t pos = offset;
    int ok = 1;
    while (remaining) {
        size_t take = remaining < sizeof(chunk) ? remaining : sizeof(chunk);
        if (!source_read(file, pos, chunk, take)) {
            if (errbuf && errbuf_size)
                snprintf(errbuf, errbuf_size, "Cannot read resource bytes at 0x%zx", pos);
            ok = 0;
            break;
        }
        size_t written = 0;
        while (written < take) {
            ssize_t n = write(fd, chunk + written, take - written);
            if (n < 0) {
                if (errno == EINTR) continue;
                if (errbuf && errbuf_size)
                    snprintf(errbuf, errbuf_size, "Cannot write '%s': %s", out_path, strerror(errno));
                ok = 0;
                break;
            }
            if (!n) {
                if (errbuf && errbuf_size)
                    snprintf(errbuf, errbuf_size, "Short write to '%s'", out_path);
                ok = 0;
                break;
            }
            written += (size_t)n;
        }
        if (!ok) break;
        pos += take;
        remaining -= take;
    }
    if (close(fd) != 0 && ok) {
        if (errbuf && errbuf_size)
            snprintf(errbuf, errbuf_size, "Cannot close '%s': %s", out_path, strerror(errno));
        ok = 0;
    }
    return ok;
}

int executable_extract_resource(size_t offset, size_t size, const char *out_path) {
    byteSource file = file_source();
    char errbuf[160] = {0};
    if (!executable_extract_resource_from(&file, offset, size, out_path, errbuf, sizeof(errbuf))) {
        editor_set_status_message("%s", errbuf[0] ? errbuf : "Resource extraction failed");
        return 0;
    }
    editor_set_status_message("Extracted %zu byte%s to %s", size, size == 1 ? "" : "s", out_path);
    return 1;
}

/* --- PE & MZ fixup / relocation span collection --- */

int exe_fixups_add(executableFixups *fixups, size_t start, size_t length) {
    if (!length || start > SIZE_MAX - length)
        return 1;
    if (fixups->count >= EXE_FIXUP_LIMIT)
        return 0;
    if (fixups->count == fixups->capacity) {
        size_t next = fixups->capacity ? fixups->capacity * 2 : 64;
        if (next > EXE_FIXUP_LIMIT) next = EXE_FIXUP_LIMIT;
        executableFixupSpan *grown = realloc(fixups->spans, next * sizeof(*grown));
        if (!grown)
            return 0;
        fixups->spans = grown;
        fixups->capacity = next;
    }
    fixups->spans[fixups->count++] = (executableFixupSpan){start, start + length};
    return 1;
}

static int compare_fixups(const void *a, const void *b) {
    const executableFixupSpan *l = a, *r = b;
    if (l->start != r->start) return l->start < r->start ? -1 : 1;
    if (l->end != r->end) return l->end < r->end ? -1 : 1;
    return 0;
}

static void merge_fixups(executableFixups *fixups) {
    if (fixups->count <= 1) return;
    qsort(fixups->spans, fixups->count, sizeof(*fixups->spans), compare_fixups);
    size_t out = 0;
    for (size_t i = 1; i < fixups->count; ++i) {
        if (fixups->spans[i].start <= fixups->spans[out].end) {
            if (fixups->spans[i].end > fixups->spans[out].end)
                fixups->spans[out].end = fixups->spans[i].end;
        } else {
            fixups->spans[++out] = fixups->spans[i];
        }
    }
    fixups->count = out + 1;
}

int exe_collect_mz_fixups(byteSource *file, executableFixups *fixups) {
    size_t size = file->size;
    uint8_t hdr[64] = {0};
    size_t head = size < sizeof(hdr) ? size : sizeof(hdr);
    if (size < 28 || !source_read(file, 0, hdr, head) || memcmp(hdr, "MZ", 2) != 0)
        return 1;
    uint16_t last_page = read_le16(hdr + 2);
    uint16_t pages = read_le16(hdr + 4);
    uint16_t relocs = read_le16(hdr + 6);
    uint16_t header_paras = read_le16(hdr + 8);
    uint16_t reloc_off = read_le16(hdr + 24);
    size_t header_bytes = (size_t)header_paras * 16;
    if (!pages || last_page >= 512 || header_bytes < 28)
        return 1;
    size_t mz_limit = size;
    if (size >= 64) {
        size_t e_lfanew = read_le32(hdr + 60);
        if (e_lfanew >= 64 && byte_span(size, e_lfanew, 2)) {
            uint8_t sig[4] = {0};
            size_t left = size - e_lfanew;
            source_read(file, e_lfanew, sig, left < sizeof(sig) ? left : sizeof(sig));
            if ((left >= 4 && !memcmp(sig, "PE\0\0", 4)) ||
                !memcmp(sig, "NE", 2) || !memcmp(sig, "LE", 2) || !memcmp(sig, "LX", 2))
                mz_limit = e_lfanew;
        }
    }
    size_t image_size = (size_t)(pages - 1) * 512 + (last_page ? last_page : 512);
    if (mz_limit < size && image_size > mz_limit)
        image_size = mz_limit;
    if (image_size > mz_limit || header_bytes > image_size)
        return 1;
    if (!relocs || reloc_off > header_bytes || relocs > (header_bytes - reloc_off) / 4)
        return 1;
    for (size_t i = 0; i < relocs; ++i) {
        uint8_t entry[4];
        if (!source_read(file, reloc_off + i * 4, entry, sizeof(entry)))
            break;
        uint64_t off = read_le16(entry);
        uint64_t seg = read_le16(entry + 2);
        uint64_t file_off = (uint64_t)header_bytes + seg * 16 + off;
        if (byte_span(image_size, file_off, 2)) {
            if (!exe_fixups_add(fixups, (size_t)file_off, 2))
                break;
        }
    }
    return 1;
}

void executable_fixups_free(executableFixups *fixups) {
    if (!fixups) return;
    free(fixups->spans);
    memset(fixups, 0, sizeof(*fixups));
}

int executable_collect_fixups(byteSource *file, executableFixups *fixups) {
    if (!fixups) return 0;
    executable_fixups_free(fixups);
    if (!file || file->size < 4) return 1;
    uint8_t data[64] = {0};
    size_t head = file->size < sizeof(data) ? file->size : sizeof(data);
    if (!source_read(file, 0, data, head))
        return 0;

    if (file->size >= 2 && !memcmp(data, "MZ", 2)) {
        if (!global_cfg.prefer_mz_header && file->size >= 64) {
            size_t header = read_le32(data + 60);
            if (header >= 64 && byte_span(file->size, header, 2)) {
                uint8_t sig[4] = {0};
                size_t left = file->size - header;
                source_read(file, header, sig, left < sizeof(sig) ? left : sizeof(sig));
                if (left >= 4 && !memcmp(sig, "PE\0\0", 4)) {
                    exe_collect_pe_fixups(file, header, fixups);
                    merge_fixups(fixups);
                    return !file->failed;
                }
                if (!memcmp(sig, "NE", 2) || !memcmp(sig, "LE", 2) || !memcmp(sig, "LX", 2))
                    return 1;
            }
        }
        exe_collect_mz_fixups(file, fixups);
        merge_fixups(fixups);
        return !file->failed;
    }
    if (!memcmp(data, "PE\0\0", 4)) {
        exe_collect_pe_fixups(file, 0, fixups);
        merge_fixups(fixups);
        return !file->failed;
    }
    return 1;
}

int executable_fixups_contains(const executableFixups *fixups, size_t offset) {
    if (!fixups || !fixups->count) return 0;
    size_t low = 0, high = fixups->count;
    while (low < high) {
        size_t mid = low + (high - low) / 2;
        if (fixups->spans[mid].start <= offset) low = mid + 1;
        else high = mid;
    }
    return low > 0 && offset < fixups->spans[low - 1].end;
}

int executable_fixups_overlaps(const executableFixups *fixups, size_t start, size_t end) {
    if (!fixups || !fixups->count || start >= end) return 0;
    size_t low = 0, high = fixups->count;
    while (low < high) {
        size_t mid = low + (high - low) / 2;
        if (fixups->spans[mid].end <= start) low = mid + 1;
        else high = mid;
    }
    return low < fixups->count && fixups->spans[low].start < end;
}

void executable_fixups_clear(void) {
    executable_fixups_free(&active_fixups);
}

void executable_fixups_refresh(void) {
    executable_fixups_clear();
    if (!fixups_atexit_registered) {
        atexit(executable_fixups_clear);
        fixups_atexit_registered = 1;
    }
    if (!global_cfg.fp || global_cfg.num_bytes < 28)
        return;
    byteSource file = file_source();
    executable_collect_fixups(&file, &active_fixups);
}

int executable_is_fixup(size_t offset) {
    return executable_fixups_contains(&active_fixups, offset);
}

int executable_range_has_fixup(size_t start, size_t end) {
    return executable_fixups_overlaps(&active_fixups, start, end);
}

/* --- Sorted executable symbol table (imports, exports, symbols) --- */

/* The priority of a symbol is that of its table times SYMBOL_RANKS, plus its rank there. */
#define SYMBOL_RANKS 16
#define SYMBOL_TABLE_IMPORT 4

static int extract_symbol_name(const executableRow *row, char *out, size_t out_size,
                               uint8_t *priority) {
    if (!row || !row->has_address ||
        (row->kind != EXE_IMPORT && row->kind != EXE_EXPORT))
        return 0;
    const char *s = row->label;
    uint8_t prio = row->kind == EXE_EXPORT ? 3 : SYMBOL_TABLE_IMPORT;
    if (strncmp(s, "[symtab] ", 9) == 0) {
        s += 9;
        prio = 2;
    } else if (strncmp(s, "[dynsym] ", 9) == 0) {
        s += 9;
        prio = 1;
    }
    const char *end = s;
    while (*end) {
        if (end[0] == ' ' &&
            (end[1] == '[' || end[1] == '(' || (end[1] == '-' && end[2] == '>')))
            break;
        ++end;
    }
    while (end > s && end[-1] == ' ')
        --end;
    size_t len = (size_t)(end - s);
    if (!len)
        return 0;
    if (len >= out_size)
        len = out_size - 1;
    memcpy(out, s, len);
    out[len] = '\0';
    *priority = prio;
    return 1;
}

static int compare_executable_symbols(const void *a, const void *b) {
    const executableSymbol *sa = a;
    const executableSymbol *sb = b;
    if (sa->address < sb->address) return -1;
    if (sa->address > sb->address) return 1;
    if (sa->priority > sb->priority) return -1;
    if (sa->priority < sb->priority) return 1;
    if (sa->order < sb->order) return -1;
    if (sa->order > sb->order) return 1;
    return 0;
}

void executable_symbols_free(executableSymbols *symbols) {
    if (!symbols) return;
    for (size_t i = 0; i < symbols->count; ++i)
        free(symbols->items[i].name);
    free(symbols->items);
    *symbols = (executableSymbols){0};
}

int exe_symbols_add(executableSymbols *symbols, executableSymbol symbol) {
    if (symbols->count == symbols->capacity) {
        size_t capacity = symbols->capacity ? symbols->capacity * 2 : 64;
        executableSymbol *items = realloc(symbols->items, capacity * sizeof(*items));
        if (!items) {
            free(symbol.name);
            return 0;
        }
        symbols->items = items;
        symbols->capacity = capacity;
    }
    symbols->items[symbols->count++] = symbol;
    return 1;
}

/* Sort by address and keep the best symbol at each. */
static void sort_symbols(executableSymbols *symbols) {
    if (symbols->count < 2)
        return;
    qsort(symbols->items, symbols->count, sizeof(symbols->items[0]),
          compare_executable_symbols);
    size_t write = 1;
    for (size_t i = 1; i < symbols->count; ++i) {
        if (symbols->items[i].address == symbols->items[write - 1].address)
            free(symbols->items[i].name);
        else
            symbols->items[write++] = symbols->items[i];
    }
    symbols->count = write;
}

int executable_collect_symbols(const executableInfo *info, executableSymbols *symbols) {
    if (!symbols) return 0;
    executable_symbols_free(symbols);
    if (!info || !info->count) return 1;

    for (size_t i = 0; i < info->count; ++i) {
        const executableRow *row = &info->rows[i];
        char name[256];
        uint8_t table = 0;
        if (!extract_symbol_name(row, name, sizeof(name), &table))
            continue;
        executableSymbol symbol = {
            .address = row->address,
            .name = strdup(name),
            .priority = (uint8_t)(table * SYMBOL_RANKS + row->name_rank),
            .order = i,
        };
        if (!symbol.name || !exe_symbols_add(symbols, symbol)) {
            executable_symbols_free(symbols);
            return 0;
        }
    }
    sort_symbols(symbols);
    return 1;
}

/* The first symbol at or after an address, or the count. */
static size_t symbols_lower_bound(const executableSymbols *symbols, uint64_t address) {
    size_t low = 0, high = symbols->count;
    while (low < high) {
        size_t mid = low + (high - low) / 2;
        if (symbols->items[mid].address < address)
            low = mid + 1;
        else
            high = mid;
    }
    return low;
}

const char *executable_symbols_find(const executableSymbols *symbols, uint64_t address) {
    if (!symbols) return NULL;
    size_t found = symbols_lower_bound(symbols, address);
    return found < symbols->count && symbols->items[found].address == address
        ? symbols->items[found].name : NULL;
}

void executable_symbols_clear(void) {
    executable_symbols_free(&active_symbols);
    executable_symbols_free(&active_relocations);
    active_symbols_file = NULL;
}

/* Zero if some relocations of the open file could not be collected. */
static int collect_relocations(byteSource *file, executableSymbols *relocations) {
    binaryFatSlice slices[BINARY_FAT_MAX_SLICES] = {{.size = file->size}};
    size_t count = 1, shown = 0;
    if (global_cfg.macho_slice_selected) {
        shown = global_cfg.macho_slice;
        if (!binary_macho_fat_slices(file, slices, BINARY_FAT_MAX_SLICES, &count) ||
            shown >= count)
            return 0;
    }
    return exe_collect_elf_relocations(file, relocations) &&
           exe_collect_coff_relocations(file, relocations) &&
           exe_collect_macho_relocations(file, slices[shown].offset, slices[shown].size,
                                         relocations);
}

/* Parse the tables of the open file unless that is done; zero without a file. */
static int load_active_symbols(void) {
    if (!global_cfg.fp || !global_cfg.num_bytes)
        return 0;
    if (active_symbols_file == global_cfg.fp && active_symbols_size == global_cfg.num_bytes)
        return 1;
    executable_symbols_clear();
    if (!symbols_atexit_registered) {
        atexit(executable_symbols_clear);
        symbols_atexit_registered = 1;
    }
    byteSource file = file_source_optional();
    executableInfo info = {0};
    if (global_cfg.macho_slice_selected)
        executable_parse_slice(&file, global_cfg.macho_slice, &info);
    else
        executable_parse(&file, &info);
    executable_collect_symbols(&info, &active_symbols);
    executable_free(&info);
    active_relocations_complete = collect_relocations(&file, &active_relocations);
    sort_symbols(&active_relocations);
    active_symbols_file = global_cfg.fp;
    active_symbols_size = global_cfg.num_bytes;
    return 1;
}

const char *executable_symbol_at(uint64_t address) {
    return load_active_symbols() ? executable_symbols_find(&active_symbols, address) : NULL;
}

int executable_is_import_slot(uint64_t address) {
    if (!load_active_symbols())
        return 0;
    size_t found = symbols_lower_bound(&active_symbols, address);
    return found < active_symbols.count && active_symbols.items[found].address == address &&
           active_symbols.items[found].priority / SYMBOL_RANKS == SYMBOL_TABLE_IMPORT;
}

int executable_relocation_name(size_t start, size_t end, const char **name) {
    *name = NULL;
    if (!load_active_symbols())
        return 0;
    size_t found = symbols_lower_bound(&active_relocations, start);
    if (found < active_relocations.count && active_relocations.items[found].address < end) {
        *name = active_relocations.items[found].name;
        return 1;
    }
    return active_relocations_complete ? 0 : -1;
}

/* --- Format dispatcher --- */

void executable_parse(byteSource *file, executableInfo *info) {
    executable_free(info);
    snprintf(info->format, sizeof(info->format), "Unknown");
    size_t size = file->size;
    uint8_t data[64] = {0}, signature[4] = {0};
    if (!size) {
        exe_error(info, EXE_UNSUPPORTED, "No executable metadata in this file");
        return;
    }
    const char *archive = archive_name(file);
    if (archive) {
        info->status = EXE_UNSUPPORTED;
        snprintf(info->message, sizeof(info->message), ARCHIVE_NOTICE, archive);
        return;
    }
    source_read(file, 0, data, size < sizeof(data) ? size : sizeof(data));
    if (size >= 4 && !memcmp(data, "\x7f" "ELF", 4)) {
        exe_parse_elf(file, info);
        goto finished;
    }
    if (size >= 8 && !memcmp(data, "NetWare ", 8)) {
        exe_parse_nlm(file, info);
        goto finished;
    }
    if (size >= 2 && !memcmp(data, "VZ", 2)) {
        exe_parse_te(file, info);
        goto finished;
    }
    if (size >= 4) {
        uint32_t magic = read_le32(data);
        if (magic == 0xfeedfaceu || magic == 0xfeedfacfu ||
            magic == 0xcefaedfeu || magic == 0xcffaedfeu) {
            exe_parse_macho(file, info);
            goto finished;
        }
        if (magic == 0xcafebabeu || magic == 0xcafebabfu ||
            magic == 0xbebafecau || magic == 0xbfbafecau) {
            exe_parse_macho_fat(file, info);
            goto finished;
        }
    }
    if (size >= 2 && !memcmp(data, "MZ", 2)) {
        if (!global_cfg.prefer_mz_header && size >= 64) {
            size_t header = read_le32(data + 60);
            if (header >= 64 && byte_span(size, header, 2)) {
                size_t left = size - header;
                source_read(file, header, signature, left < sizeof(signature) ? left : sizeof(signature));
                if (left >= 4 && !memcmp(signature, "PE\0\0", 4)) {
                    exe_parse_pe(file, header, info);
                    goto finished;
                } else if (!memcmp(signature, "NE", 2)) {
                    exe_parse_ne(file, header, info);
                    goto finished;
                } else if (!memcmp(signature, "LE", 2) || !memcmp(signature, "LX", 2)) {
                    exe_parse_linear(file, header, info);
                    goto finished;
                }
            }
        }
        exe_parse_mz(file, info);
        goto finished;
    }
    if (size >= 4 && !memcmp(data, "PE\0\0", 4)) {
        exe_parse_pe(file, 0, info);
    } else if (size >= 2 && !memcmp(data, "NE", 2)) {
        exe_parse_ne(file, 0, info);
    } else if (size >= 2 && (!memcmp(data, "LE", 2) || !memcmp(data, "LX", 2))) {
        exe_parse_linear(file, 0, info);
    } else {
        exe_error(info, EXE_UNSUPPORTED,
                  "Browser supports ELF, PE, TE, Mach-O, NE, LE, LX, MZ and i386 NLM");
    }
finished:
    if (file->failed)
        exe_error(info, EXE_MALFORMED, "Cannot read all executable tables");
    if (info->status != EXE_OK) {
        for (size_t i = 0; i < info->count; ++i)
            info->rows[i].editable = 0;
    }
}

void executable_parse_slice(byteSource *file, size_t slice_index, executableInfo *info) {
    executable_free(info);
    snprintf(info->format, sizeof(info->format), "Unknown");
    if (!file || !file->size) {
        exe_error(info, EXE_UNSUPPORTED, "No executable metadata in this file");
        return;
    }
    binaryFatSlice slices[BINARY_FAT_MAX_SLICES];
    size_t count = 0;
    if (!binary_macho_fat_slices(file, slices, BINARY_FAT_MAX_SLICES, &count)) {
        exe_error(info, EXE_UNSUPPORTED, "Not a universal Mach-O binary");
        return;
    }
    if (slice_index >= count) {
        char msg[128];
        snprintf(msg, sizeof(msg), "Slice %zu out of range (0..%zu)",
                 slice_index, count - 1);
        exe_error(info, EXE_UNSUPPORTED, msg);
        return;
    }
    exe_parse_macho_at(file, slices[slice_index].offset, slices[slice_index].size, info);
    if (file->failed)
        exe_error(info, EXE_MALFORMED, "Cannot read all executable tables");
    if (info->status != EXE_OK) {
        for (size_t i = 0; i < info->count; ++i)
            info->rows[i].editable = 0;
    }
}
