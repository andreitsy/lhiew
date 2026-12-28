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
/* The relocated fields in the code of an ELF object file, by file offset and with the
   name of the symbol if there is one. Zero if some could not be collected. */
int exe_collect_elf_relocations(byteSource *file, executableSymbols *relocations);
