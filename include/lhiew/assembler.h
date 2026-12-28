#pragma once

#include "lhiew/types.h"
#include "lhiew/append_buffer.h"

#define ASSEMBLER_MAX_BYTES    15
#define ASSEMBLER_MAX_VARIANTS 16
#define ASSEMBLER_ERROR_MAX    64

typedef struct assemblerVariant {
    uint8_t bytes[ASSEMBLER_MAX_BYTES];
    size_t  length;
} assemblerVariant;

typedef struct assemblerResult {
    assemblerVariant variants[ASSEMBLER_MAX_VARIANTS];
    size_t           count;
} assemblerResult;

typedef struct assemblerContext {
    disassemblerMode mode;
    uint64_t         runtime_address;
    /* Optional custom resolvers for $1..$8 bookmarks and symbolic targets.
       When NULL, $1..$8 resolve via global_cfg.bookmarks[DISASSEMBLER_MODE]
       + addressing_offset_to_local, and symbols via names + addressing_offset_to_local. */
    int (*resolve_bookmark)(unsigned slot, uint64_t *address, void *user);
    int (*resolve_symbol)(const char *name, size_t length, uint64_t *address, void *user);
    void *user;
} assemblerContext;

/* Assemble one Intel-syntax x86-16/32/64 or AVX instruction into all valid
   encoding variants sorted shortest-first (out->variants[0] is the shortest).
   Returns 1 on success, 0 on error (writing a concise diagnostic to error). */
int assembler_encode_variants(const assemblerContext *ctx, const char *text,
                              assemblerResult *out, char *error, size_t error_size);

/* Assemble one Intel-syntax x86-16/32/64 or AVX instruction into its shortest
   valid encoding. Returns 1 on success, 0 on error. */
int assembler_encode(const assemblerContext *ctx, const char *text,
                     uint8_t *bytes, size_t capacity, size_t *length,
                     char *error, size_t error_size);

/* Interactive inline assembler prompt (Disassembler mode). */
void assembler_open_prompt(void);
void assembler_keypress(int key);
void assembler_draw_prompt(append_buffer *ab);
const char *assembler_prompt_message(void);
