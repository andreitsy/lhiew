#pragma once

#include "lhiew/append_buffer.h"

#include <stddef.h>
#include <stdint.h>

#define CRYPT_MAX_LINES 32

typedef enum cryptOpcode {
    CRYPT_OP_MOV = 0,
    CRYPT_OP_XOR,
    CRYPT_OP_ADD,
    CRYPT_OP_SUB,
    CRYPT_OP_AND,
    CRYPT_OP_OR,
    CRYPT_OP_ROL,
    CRYPT_OP_ROR,
    CRYPT_OP_XCHG,
    CRYPT_OP_NEG,
    CRYPT_OP_MUL,
    CRYPT_OP_DIV,
    CRYPT_OP_LOOP,
} cryptOpcode;

typedef enum cryptRegWidth {
    CRYPT_REG_8L = 0,
    CRYPT_REG_8H,
    CRYPT_REG_16,
    CRYPT_REG_32,
    CRYPT_REG_64,
} cryptRegWidth;

typedef struct cryptReg {
    uint8_t index;        /* 0..15: RAX, RCX, RDX, RBX, RSP, RBP, RSI, RDI, R8..R15 */
    cryptRegWidth width;
} cryptReg;

typedef struct cryptInstr {
    cryptOpcode op;
    int has_imm;          /* Nonzero if src (or sole operand for MUL/DIV) is immediate. */
    cryptReg dst;
    cryptReg src;
    uint64_t imm;         /* Immediate value, or 0-based target index for CRYPT_OP_LOOP. */
    unsigned line;        /* 1-based instruction number. */
    unsigned src_line;    /* 1-based source line number. */
} cryptInstr;

typedef struct cryptProgram {
    cryptInstr instrs[CRYPT_MAX_LINES];
    size_t count;
} cryptProgram;

/* Compile text in Hiew .cry format into program. Returns 1 on success, 0 on error. */
int crypt_compile(const char *source, size_t length, cryptProgram *program,
                  char *errbuf, size_t errbuf_size);

/* Load and compile a .cry file from path. Returns 1 on success, 0 on error. */
int crypt_load_file(const char *path, cryptProgram *program,
                    char *errbuf, size_t errbuf_size);

/* Execute a compiled program over buf[0..length) in little-endian units of width
   (1, 2, 4, or 8 bytes). Any trailing partial unit (< width bytes) is left unchanged.
   Returns 1 on success, 0 on error (e.g. invalid width or division by zero). */
int crypt_apply_buffer(const cryptProgram *program, uint8_t *buf, size_t length,
                       unsigned width, char *errbuf, size_t errbuf_size);

/* Apply a compiled program to [offset, offset + length) of the currently open file
   and stage the modified bytes through hex_edit_patch. Caller must have an active
   edit or preview session (hex_edit_begin / hex_edit_preview). Returns 1 on success. */
int crypt_apply_range(const cryptProgram *program, size_t offset, size_t length,
                      unsigned width, char *errbuf, size_t errbuf_size);

/* Apply a repeating byte key XOR over buf[0..length). Returns 1 on success, 0 on error. */
int crypt_xor_bytes(uint8_t *buf, size_t length, const uint8_t *key, size_t key_len);

/* Apply a repeating byte key XOR to [offset, offset + length) of the currently open
   file and stage the modified bytes through hex_edit_patch. Returns 1 on success. */
int crypt_xor_range(size_t offset, size_t length, const uint8_t *key, size_t key_len,
                    char *errbuf, size_t errbuf_size);

/* Interactive Crypt program editor and runner (Ctrl-F7 / Alt-F3 while editing). */
void crypt_viewer_reset(void);
int  crypt_viewer_is_open(void);
void crypt_viewer_open(void);
void crypt_viewer_close(void);
int  crypt_viewer_run_or_open(void);
void crypt_viewer_keypress(int key);
void crypt_viewer_draw(append_buffer *ab);
void crypt_viewer_place_cursor(append_buffer *ab);
const char *crypt_viewer_message(void);
