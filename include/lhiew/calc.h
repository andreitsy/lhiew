#pragma once

#include "lhiew/append_buffer.h"
#include "lhiew/byte_source.h"
#include "lhiew/types.h"

#define CALC_ERROR_MAX 128

typedef struct calcContext {
    byteSource *source;          /* Optional; NULL when evaluating without a file. */
    size_t      offset;          /* Global file offset (@O) and variable read base. */
    uint64_t    local_addr;      /* Local / mapped runtime address (@o). */
} calcContext;

/* Evaluate a 64-bit integer expression with C precedence, hex/dec/oct/bin/char
   literals, and live file-context variables (@b/@w/@d/@q, #b/#w/#d/#q, @o, @O).
   The first character of a string is its highest byte. Division and comparison are
   signed if a side is negated or a signed variable.
   Returns nonzero and stores *result on success; returns zero and writes a
   diagnostic into error (when non-NULL and error_size > 0) on failure. */
int calc_eval(const calcContext *ctx, const char *expr, uint64_t *result,
              char *error, size_t error_size);

/* Mapped runtime address at global_cfg.cur_byte, or cur_byte when unmapped. */
uint64_t calc_current_local_addr(void);

/* Format value as "0b..." (minimal significant bits, "0b0" for zero). */
void calc_format_binary(uint64_t value, char *buf, size_t size);

/* Interactive calculator prompt hooks. */
void calc_open_prompt(void);
void calc_keypress(int key);
void calc_draw_prompt(append_buffer *ab);
const char *calc_prompt_message(void);
