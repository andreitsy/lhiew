#pragma once

#include "lhiew/types.h"
#include "lhiew/byte_source.h"

typedef enum executableStatus {
    EXE_OK = 0, EXE_UNSUPPORTED, EXE_MALFORMED, EXE_LIMIT
} executableStatus;

typedef enum executableRowKind {
    EXE_HEADER = 0,
    EXE_REGION,
    EXE_MODULE,
    EXE_IMPORT,
    EXE_EXPORT,
    EXE_RESOURCE,
    EXE_EXCEPTION
} executableRowKind;

#define EXE_KIND_COUNT (EXE_EXCEPTION + 1)

typedef struct executableProblem {
    executableStatus status;
    char message[96];
} executableProblem;

typedef struct executableRow {
    executableRowKind kind;
    char label[576];
    size_t offset;               /* Jump to the underlying record/data. */
    size_t length;
    size_t name_offset;          /* SIZE_MAX if not a name field. */
    size_t name_length;          /* Edits preserve this exact byte length. */
    size_t ordinal_offset;       /* SIZE_MAX if not an ordinal/numeric field. */
    unsigned ordinal_width;      /* Existing field width: 1, 2, 4 or 8. */
    uint32_t ordinal;
    uint32_t ordinal_max;
    uint64_t ordinal_flags;      /* Preserved encoding bits, e.g. PE high bit. */
    size_t mirror_offset;        /* Optional unbound PE IAT ordinal field. */
    uint32_t rva;                /* Export/resource/exception primary RVA. */
    uint32_t end_rva;            /* Exception EndAddress RVA. */
    uint32_t extra_rva;          /* Exception UnwindData RVA or resource codepage. */
    uint64_t field_value;        /* Current value of an editable hex header field. */
    uint64_t field_max;          /* Upper bound for an editable hex header field. */
    uint64_t address;            /* Runtime address (or ET_REL file offset) for operand names. */
    int has_address;             /* Nonzero when address identifies an import, export or symbol. */
    uint8_t name_rank;           /* Which of several symbols at one address names it: the highest. */
    int has_ordinal;             /* Nonzero when ordinal metadata is populated. */
    int is_hex_field;            /* Nonzero when ordinal_offset holds a hex header field. */
    int big_endian_field;        /* Nonzero when ordinal_offset is stored big-endian. */
    int is_slice;                /* Nonzero for a universal Mach-O slice row. */
    size_t slice_index;          /* 0-based slice index when is_slice is nonzero. */
    int editable;
} executableRow;

typedef struct executableInfo {
    char format[24];
    executableStatus status;
    char message[160];
    /* Tables that could not be read completely, by the kind of their rows. Unlike
       status, these leave the other tables usable and editable. */
    executableProblem problems[EXE_KIND_COUNT];
    executableRow *rows;
    size_t count;
    size_t capacity;
} executableInfo;

typedef struct executableFixupSpan {
    size_t start;
    size_t end;                  /* Half-open file byte range [start, end). */
} executableFixupSpan;

typedef struct executableFixups {
    executableFixupSpan *spans;
    size_t count;
    size_t capacity;
} executableFixups;

typedef struct executableSymbol {
    uint64_t address;
    char *name;
    uint8_t priority;
    size_t order;
} executableSymbol;

typedef struct executableSymbols {
    executableSymbol *items;
    size_t count;
    size_t capacity;
} executableSymbols;

/* Initialize with {0}; parse/free own the dynamically allocated row list. */
void executable_parse(byteSource *file, executableInfo *info);
void executable_parse_slice(byteSource *file, size_t slice_index, executableInfo *info);
void executable_free(executableInfo *info);

/* Format a 32-bit Unix timestamp (e.g. PE COFF TimeDateStamp) as UTC:
   "YYYY-MM-DD HH:MM:SS UTC". */
void executable_format_utc(uint32_t timestamp, char out[28]);

/* Safely undecorate common MSVC C++ ?Name@Scope@@... symbols into out.
   Returns 1 on success, 0 if decorated is not a recognized MSVC symbol. */
int executable_undecorate_msvc(const char *decorated, char *out, size_t out_size);

/* Stream [offset, offset + size) from file into out_path without loading the
   entire payload into memory. Returns 1 on success, 0 on failure. */
int executable_extract_resource_from(byteSource *file, size_t offset, size_t size,
                                     const char *out_path, char *errbuf, size_t errbuf_size);

/* Stream [offset, offset + size) from the currently open editor file to out_path,
   updating the editor status message. Returns 1 on success, 0 on failure. */
int executable_extract_resource(size_t offset, size_t size, const char *out_path);

/* Collect sorted, merged file-offset relocation/fixup spans for PE or MZ images.
   Initialize fixups with {0}; release with executable_fixups_free. */
int executable_collect_fixups(byteSource *file, executableFixups *fixups);
void executable_fixups_free(executableFixups *fixups);
int executable_fixups_contains(const executableFixups *fixups, size_t offset);
int executable_fixups_overlaps(const executableFixups *fixups, size_t start, size_t end);

/* Active-file fixup cache queried by Hex/Disasm renderers and tests. */
void executable_fixups_refresh(void);
void executable_fixups_clear(void);
int executable_is_fixup(size_t offset);
int executable_range_has_fixup(size_t start, size_t end);

/* Collect sorted address-to-name mappings (imports, exports, symbols) from info.
   Initialize symbols with {0}; release with executable_symbols_free. */
int executable_collect_symbols(const executableInfo *info, executableSymbols *symbols);
void executable_symbols_free(executableSymbols *symbols);
const char *executable_symbols_find(const executableSymbols *symbols, uint64_t address);

/* Names in the open file. The first lookup parses its tables, so opening a file does
   not pay for them. Clear after any change to the bytes, format or slice shown; the
   next lookup then parses them again. */
void executable_symbols_clear(void);
const char *executable_symbol_at(uint64_t address);
/* Nonzero if the loader writes the address of an imported function there. */
int executable_is_import_slot(uint64_t address);
/* Positive if a relocation covers part of a file span in an object file, so that the operand
   there is a placeholder. *name is the symbol it refers to, or NULL. Negative if none is
   known to, but some could not be read. */
int executable_relocation_name(size_t start, size_t end, const char **name);
