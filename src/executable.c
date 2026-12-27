#include "lhiew/types.h"
#include "lhiew/executable.h"
#include "lhiew/archive.h"
#include "executable_internal.h"

#include <stdarg.h>
#include <string.h>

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
    }
    if (size >= 2 && !memcmp(data, "MZ", 2)) {
        if (size >= 64) {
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
