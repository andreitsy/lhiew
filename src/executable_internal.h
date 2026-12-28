#pragma once

#include "lhiew/executable.h"
#include "byte_reader.h"

#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 5, 6)))
#endif
executableRow *exe_add(executableInfo *info, executableRowKind kind,
                       size_t offset, size_t length, const char *format, ...);
int exe_error(executableInfo *info, executableStatus status, const char *message);
/* Copies a bounded name (max 255 bytes), returning its character span. */
int exe_name(byteSource *file, size_t offset, size_t end,
             int pascal, char out[256], size_t *chars, size_t *length);
int exe_parse_pe(byteSource *file, size_t header, executableInfo *info);
int exe_parse_ne(byteSource *file, size_t header, executableInfo *info);
int exe_parse_linear(byteSource *file, size_t header, executableInfo *info);
int exe_parse_nlm(byteSource *file, executableInfo *info);
int exe_parse_elf(byteSource *file, executableInfo *info);
int exe_parse_macho(byteSource *file, executableInfo *info);
int exe_parse_macho_at(byteSource *file, size_t base_offset, size_t slice_size,
                       executableInfo *info);
int exe_parse_macho_fat(byteSource *file, executableInfo *info);
int exe_parse_te(byteSource *file, executableInfo *info);
int exe_parse_mz(byteSource *file, executableInfo *info);
int exe_fixups_add(executableFixups *fixups, size_t start, size_t length);
int exe_collect_pe_fixups(byteSource *file, size_t header, executableFixups *fixups);
int exe_collect_mz_fixups(byteSource *file, executableFixups *fixups);
/* Takes a heap-allocated name, or NULL; frees it on failure. */
int exe_symbols_add(executableSymbols *symbols, executableSymbol symbol);
/* The relocated fields in the code of an object file, by file offset. Each has the name of
   its symbol if the operand of a branch refers to that symbol itself. Other files have none.
   Zero if some could not be collected. */
int exe_collect_elf_relocations(byteSource *file, executableSymbols *relocations);
int exe_collect_macho_relocations(byteSource *file, size_t base, size_t size,
                                  executableSymbols *relocations);
int exe_collect_coff_relocations(byteSource *file, executableSymbols *relocations);

/* Count another relocation of a file. Zero after too many: section headers can share a
   table, but a file has room for only so many, which take 8 bytes or more each. */
#define EXE_RELOCATION_LIMIT (1u << 20)
static inline int exe_count_relocation(const byteSource *file, size_t *count) {
    return ++*count <= EXE_RELOCATION_LIMIT && *count <= file->size / 8;
}
