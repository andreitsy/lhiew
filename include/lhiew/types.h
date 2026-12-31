#pragma once

#define _DEFAULT_SOURCE
#define _BSD_SOURCE
#define _GNU_SOURCE

#include <inttypes.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <termios.h>
#include <time.h>

#define DISASSEMBLED_BUFFER_SIZE 128
#define SCREENCOLS_MIN     24
#define SCREENROWS_MIN     5
/* Longest byte pattern a search accepts; the typed form needs twice the room. */
#define SEARCH_PATTERN_MAX  512
#define BOOKMARK_COUNT      8
#define BOOKMARK_MODE_COUNT 3
#define CALC_INPUT_MAX      256
#define ASM_INPUT_MAX       256
#define BLOCK_OPS_INPUT_MAX 256
#define STRINGS_FILTER_MAX  256
#define STRINGS_MIN_LENGTH_DEFAULT 4
#define NAMES_INPUT_MAX     256
#define NAMES_FILTER_MAX    256
#define MACRO_INPUT_MAX     256
#define EXECUTABLE_FILTER_MAX 256
#define GOTO_INPUT_MAX      64
#define GOTO_HISTORY_MAX    16
#define JUMP_STACK_MAX      64
#define SAV_PATH_MAX        512
#define TEXT_TAB_SIZE_DEFAULT 8
#define TEXT_TAB_SIZE_MAX     64
#define TEXT_HSCROLL_STEP     8

#define EDITOR_VERSION     "0.1.0"
#define TEXT_MODE_STR      "Text Mode"
#define HEX_MODE_STR       "Hex Mode"

/* Every digit and capital letter once. */
#define JUMP_TABLE_MAX     36

typedef enum editorMode {
    TEXT_MODE = 0,
    HEX_MODE,
    DISASSEMBLER_MODE,
} editorMode;

#define EDITOR_MODE_COUNT 3

/* The Wrap setting. Without it every row of Text mode holds the same number of bytes. */
typedef enum textRowMode {
    TEXT_ROWS_FIXED = 0,
    TEXT_ROWS_WRAPPED,           /* On: end rows at line endings and at the screen edge. */
    TEXT_ROWS_LINES,             /* Off: end rows at line endings only. */
    TEXT_ROWS_AUTO,              /* Off for a text file, fixed rows for any other. */
} textRowMode;

/* The LineFeed setting, in the order in which F6 goes through it. */
typedef enum textLineEnding {
    TEXT_ENDING_AUTO = 0,        /* LF and CR LF, or CR in a text file without LF. */
    TEXT_ENDING_CRLF,            /* The pair only. */
    TEXT_ENDING_LF,              /* A CR before it is an ordinary character. */
    TEXT_ENDING_CR,
    TEXT_ENDING_NONE,
} textLineEnding;

/* The Tab setting. Tabs expand only in rows that end at line endings. */
typedef enum textTabMode {
    TEXT_TABS_AUTO = 0,          /* On for a text file. */
    TEXT_TABS_ON,
    TEXT_TABS_OFF,
} textTabMode;

typedef enum searchEncoding {
    SEARCH_ENC_XLAT = 0,
    SEARCH_ENC_UTF8,
    SEARCH_ENC_UTF16LE,
    SEARCH_ENC_UTF16BE,
    SEARCH_ENC_COUNT,
} searchEncoding;

typedef enum disassemblerMode {
    REAL = 0,
    MODE_LONG_COMPAT_16,
    MODE_LONG_COMPAT_32,
    MODE_LONG_COMPAT_64,
} disassemblerMode;

typedef enum architectureId {
    ARCH_X86 = 0,
    ARCH_ARM,
    ARCH_THUMB,
    ARCH_AARCH64,
    ARCH_MIPS32,
    ARCH_MIPS64,
    ARCH_PPC32,
    ARCH_PPC64,
    ARCH_SPARC32,
    ARCH_SPARC64,
    ARCH_SYSTEMZ,
    ARCH_M68K,
    ARCH_RISCV32,
    ARCH_RISCV64,
    ARCH_EBPF,
    ARCH_SH,
    ARCH_TRICORE,
    ARCH_XCORE,
    ARCH_TMS320C64X,
    ARCH_M680X,
    ARCH_MOS65XX,
    ARCH_UNKNOWN,
} architectureId;

typedef struct architectureSpec {
    architectureId id;
    disassemblerMode x86_mode;
    int big_endian;
} architectureSpec;

typedef struct disassemblerRow {
    size_t   start_byte;
    size_t   end_byte;
    uint64_t address;            /* Runtime address where mapped, else the offset. */
    int      has_branch_target;
    int      has_branch_addr;    /* Nonzero for a direct branch, whose address is zero if the
                                    linker has yet to fill it in. */
    int      branch_is_indirect; /* Nonzero if target came from dereferencing a pointer slot. */
    int      branch_is_call;     /* Nonzero if branch is a call instruction. */
    size_t   branch_target;      /* File offset of direct or indirect branch target. */
    uint64_t branch_target_addr; /* Target runtime/local address of direct or indirect branch. */
    int      has_mem_target;     /* Nonzero for a RIP/EIP-relative or absolute memory operand,
                                    unless the linker has yet to fill it in. */
    int      mem_is_call;        /* Nonzero for a call through such an operand, final or not. */
    int      mem_is_jump;        /* Nonzero for a jump through such an operand, final or not. */
    int      has_data_addr;      /* Nonzero for such an operand of any other instruction. */
    uint64_t mem_target_addr;    /* Target runtime/local address of memory operand. */
    size_t   mem_target_offset;  /* Mapped file offset of memory target, or SIZE_MAX. */
    char     jump_key;           /* One-touch jump key ('1'..'9', 'A'..'Z' excl. 'N'), or '\0'. */
    char     diss_str[DISASSEMBLED_BUFFER_SIZE];
} disassemblerRow;

/* length bytes at from now start at to, after a resize of the file. */
typedef struct offsetSpan {
    size_t from;
    size_t to;
    size_t length;
} offsetSpan;

typedef struct editorBookmark {
    size_t cur_byte;
    size_t rowoff;
    int    valid;
} editorBookmark;

typedef struct modeBookmarks {
    editorBookmark slots[BOOKMARK_COUNT];
    size_t         active;       /* 1..BOOKMARK_COUNT, or 0 if none active. */
} modeBookmarks;

typedef struct editorConfig {
    size_t            cx;
    size_t            cy;
    size_t            rowoff;
    editorMode        rowoff_mode;      /* The view that rowoff was last centered for. */
    size_t            screenrows;
    size_t            screencols;
    size_t            terminal_rows;
    int               window_too_small;
    size_t            cur_screencols;
    size_t            numrows;
    size_t            num_bytes;
    size_t            cur_byte;
    editorMode        mode;
    disassemblerMode  disassembler_mode;
    architectureId    architecture;
    int               big_endian;
    int               architecture_manual;
    int               architecture_menu;
    size_t            architecture_choice;
    int               view_menu;
    size_t            view_choice;      /* An editorMode. */
    int               binary_detected;
    size_t            macho_slice;
    int               macho_slice_selected;
    int               prefer_mz_header;
    int               editing;
    int               insert_mode;
    int               edit_ascii;
    int               edit_nibble;
    int               edit_from_disasm;
    int               edit_exit_prompt;
    int               asm_prompt;
    int               asm_choose_variant;
    size_t            asm_input_length;
    char              asm_input[ASM_INPUT_MAX];
    size_t            asm_variant_choice;
    int               goto_prompt;
    int               rebase_prompt;
    size_t            goto_length;
    char              goto_input[GOTO_INPUT_MAX];
    char              goto_history[GOTO_HISTORY_MAX][GOTO_INPUT_MAX];
    size_t            goto_history_count;
    size_t            goto_history_index;
    size_t            jump_stack[JUMP_STACK_MAX];
    size_t            jump_stack_count;
    int               has_rebase;
    int64_t           rebase_delta;
    int               executable_browser;
    int               executable_prompt;
    int               executable_imports;
    size_t            executable_choice;
    size_t            executable_input_length;
    char              executable_input[256];
    size_t            executable_filter_length;
    char              executable_filter[EXECUTABLE_FILTER_MAX];
    int               search_prompt;
    int               search_ascii;
    int               search_disasm;
    int               search_backward;
    int               search_ignore_case;
    int               search_block_only;
    int               search_has_mask;
    searchEncoding    search_encoding;
    size_t            search_input_length;
    char              search_input[2 * SEARCH_PATTERN_MAX + 1];
    uint8_t           search_pattern[SEARCH_PATTERN_MAX];
    uint8_t           search_mask[SEARCH_PATTERN_MAX];
    size_t            search_pattern_length;
    int               block_state;
    size_t            block_start;
    size_t            block_end;
    int               color_picker;
    size_t            color_picker_choice;
    modeBookmarks     bookmarks[BOOKMARK_MODE_COUNT];
    int               calc_prompt;
    size_t            calc_input_length;
    char              calc_input[CALC_INPUT_MAX];
    int               block_ops_prompt;
    int               block_ops_mode;
    size_t            block_ops_input_length;
    char              block_ops_input[BLOCK_OPS_INPUT_MAX];
    int               strings_browser;
    int               strings_prompt;
    int               strings_utf16;
    size_t            strings_min_length;
    size_t            strings_choice;
    size_t            strings_filter_length;
    char              strings_filter[STRINGS_FILTER_MAX];
    int               names_browser;
    int               names_prompt;
    size_t            names_choice;
    size_t            names_input_length;
    char              names_input[NAMES_INPUT_MAX];
    size_t            names_filter_length;
    char              names_filter[NAMES_FILTER_MAX];
    int               macro_manager;
    int               macro_prompt;
    size_t            macro_choice;
    size_t            macro_input_length;
    char              macro_input[MACRO_INPUT_MAX];
    int               plugin_menu;
    size_t            plugin_choice;
    int               device_menu;
    size_t            device_choice;
    int               is_block_device;
    int               device_write_prompt;
    int               device_write_confirmed;
    int               refer_browser;
    size_t            refer_choice;
    int               help_viewer;
    size_t            help_section;
    size_t            help_line;
    size_t            help_scroll;
    size_t            help_link_index;
    int               mouse_enabled;
    int               last_mouse_button;
    int               last_mouse_release;
    size_t            last_mouse_col;
    size_t            last_mouse_row;
    int               clipboard_external;
    size_t            last_break_offset;
    int               has_last_break;
    int               intel_syntax;
    char              jump_table[JUMP_TABLE_MAX + 1];   /* Empty for the default. */
    int               pack_nops;
    int               pack_int3;
    int               save_edit_undo;
    char              sav_path[SAV_PATH_MAX];
    int               disasm_sync_active;
    size_t            disasm_sync_offset;
    int               text_utf8;
    textRowMode       text_rows;
    textRowMode       text_unwrapped_rows; /* What unwrapping goes back to. */
    textLineEnding    text_ending;
    textTabMode       text_tabs;
    int               text_plain;       /* The open file looks like text. */
    int               text_plain_cr;    /* Its lines end with CR alone. */
    size_t            text_tab_size;
    disassemblerMode  default_x86_mode; /* For files without a known header. */
    int               full_offsets;     /* Print 64-bit offsets in full at any width. */
    size_t            text_col_offset;
    size_t            xlat_table;
    time_t            statusmsg_time;
    FILE             *fp;
    char             *filename;
    char              statusmsg[256];
    disassemblerRow  *disassembler_buffer;
    struct termios    orig_termios;
} editorConfig;

extern editorConfig global_cfg;
