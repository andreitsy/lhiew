#pragma once

#include "lhiew/append_buffer.h"
#include "lhiew/types.h"

#include <stddef.h>
#include <stdint.h>
#include <time.h>

#define ANALYSIS_SEQ_MAX_PARTS 16
#define ANALYSIS_REFER_MAX     4096

/* Progress callback invoked periodically during scans.
   Return nonzero to continue scanning, or 0 to abort cleanly. */
typedef int (*analysisProgressFn)(size_t current_offset, size_t total, void *ctx);

/* State for interactive TTY progress updates and Escape-key abort polling. */
typedef struct analysisProgressState {
    const char     *label;
    struct timespec start_time;
    struct timespec last_draw;
    size_t          ticks;
    int             started;
    int             aborted;
    size_t          last_offset;
} analysisProgressState;

typedef enum xrefKind {
    XREF_CALL = 0,
    XREF_JMP,
    XREF_PTR,
} xrefKind;

typedef struct xrefEntry {
    size_t   offset;
    uint64_t address;
    xrefKind kind;
    char     context[DISASSEMBLED_BUFFER_SIZE];
} xrefEntry;

typedef struct xrefList {
    xrefEntry *items;
    size_t     count;
    size_t     capacity;
    int        truncated;
    int        aborted;
    size_t     break_offset;
} xrefList;

typedef enum offTblKind {
    OFFTBL_UNMAPPED = 0,
    OFFTBL_MAPPED,
    OFFTBL_NAME,
    OFFTBL_IMPORT,
    OFFTBL_HEADER,
    OFFTBL_STRING,
    OFFTBL_REGION,
} offTblKind;

typedef struct offTblEntry {
    size_t     slot_offset;
    uint64_t   value;
    size_t     pointer_size;
    int        mapped;
    size_t     target_offset;
    offTblKind kind;
    char       label[128];
} offTblEntry;

typedef struct offTblList {
    offTblEntry *items;
    size_t       count;
    size_t       capacity;
    size_t       pointer_size;
} offTblList;

typedef struct insnMatch {
    size_t   offset;
    size_t   end_offset;
    size_t   next_offset;    /* End of its first instruction; a repeat starts there. */
    uint64_t address;
    size_t   insn_count;
    char     text[256];
} insnMatch;

typedef struct insnMatchList {
    insnMatch *items;
    size_t     count;
    size_t     capacity;
    int        truncated;
    int        aborted;
    size_t     break_offset;
} insnMatchList;

/* Read a 32-bit or 64-bit pointer at cur_byte (container width when detected,
   32-bit LE fallback on raw files), map local/VA to file offset (falling back
   to raw file offset if within num_bytes), push cur_byte onto jump_stack, and
   jump via switch_mode(). Returns 1 on success, 0 on error. */
int analysis_go_cursor(void);

/* Scan mapped executable regions (or whole file if raw) for direct calls/jumps,
   RIP-relative references, and pointer-sized references targeting target_addr /
   target_offset. Returns 1 on success (including aborted/empty), 0 on error. */
int analysis_find_xrefs(uint64_t target_addr, size_t target_offset,
                        xrefList *out, size_t max_results,
                        analysisProgressFn progress, void *ctx);
void analysis_xref_list_free(xrefList *list);
const char *analysis_xref_kind_name(xrefKind kind);

/* Inspect consecutive 32/64-bit pointer slots starting at start and resolve
   each mapped target against user names, executable imports/headers, ASCII/UTF-16
   strings, or containing regions. Returns 1 on success, 0 on error. */
int analysis_inspect_offtbl(size_t start, size_t count, offTblList *out);
void analysis_offtbl_list_free(offTblList *list);
const char *analysis_offtbl_kind_name(offTblKind kind);

/* Strip trailing "; comment" and surrounding whitespace from formatted instruction
   text. Returns the resulting string length (excluding NUL). */
size_t analysis_strip_comment(const char *text, char *out, size_t out_size);

/* Match a single formatted instruction string (ignoring trailing "; comment")
   against a single Hiew wildcard pattern. Case and spacing make no difference, and in x86
   code neither does the spelling of a number: 28, 028, 28h, 0x28 and 40t are the same. */
int analysis_match_instruction_text(const char *pattern, const char *insn_text);

/* Split pattern on '/' into 1..ANALYSIS_SEQ_MAX_PARTS consecutive instruction
   patterns, decode forward from from across executable regions (or whole file
   when raw), and match each instruction with wildcard_match() (case-insensitive,
   ignoring trailing "; comment"). Returns 1 on success, 0 on invalid pattern or OOM. */
int analysis_search_instructions(size_t from, const char *pattern,
                                 size_t max_matches, insnMatchList *out,
                                 analysisProgressFn progress, void *ctx);
void analysis_insn_match_list_free(insnMatchList *list);

/* Data step (Alt-F9): toggle 1-byte vs 1-instruction stepping for
   instruction search and cross-reference scans. */
int  analysis_get_byte_step(void);
void analysis_set_byte_step(int enabled);
void analysis_toggle_byte_step(void);

/* Progress / last break address helpers. */
void analysis_record_break(size_t offset);
int  analysis_goto_last_break(void);
int  analysis_interactive_progress(size_t current_offset, size_t total, void *ctx);
void analysis_reset_file_state(void);

/* Interactive F6 / Ctrl-F6 Refer browser and F7-F7 instruction search hooks. */
void analysis_refer_open(void);
void analysis_refer_open_at(size_t target_offset);
void analysis_refer_close(void);
int  analysis_refer_next(void);
void analysis_refer_keypress(int key);
void analysis_refer_draw(append_buffer *ab);
const char *analysis_refer_message(void);
int  analysis_run_insn_search(size_t from, const char *pattern);
int  analysis_repeat_insn_search(void);
