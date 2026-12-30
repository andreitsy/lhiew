#pragma once

#include <stddef.h>

enum editorKey {
    ARROW_LEFT = 1001,
    ARROW_RIGHT,
    ARROW_UP,
    ARROW_DOWN,
    PAGE_UP,
    PAGE_DOWN,
    INS_KEY,
    DEL_KEY,
    F1_KEY,
    SHIFT_F1,
    ALT_F1,
    F2_KEY,
    SHIFT_F2,
    CTRL_F2,
    ALT_F2,
    F3_KEY,
    SHIFT_F3,
    ALT_F3,
    F4_KEY,
    SHIFT_F4,
    ALT_F4,
    F5_KEY,
    SHIFT_F5,
    CTRL_F5,
    F6_KEY,
    SHIFT_F6,
    CTRL_F6,
    F7_KEY,
    SHIFT_F7,
    CTRL_F7,
    F8_KEY,
    F9_KEY,
    ALT_F9,
    F10_KEY,
    CTRL_F10,
    F11_KEY,
    F12_KEY,
    SHIFT_F12,
    HOME_KEY,
    END_KEY,
    CTRL_HOME,
    CTRL_END,
    SHIFT_UP,
    SHIFT_DOWN,
    CTRL_STAR,
    ALT_STAR,
    ALT_0,
    ALT_1,
    ALT_2,
    ALT_3,
    ALT_4,
    ALT_5,
    ALT_6,
    ALT_7,
    ALT_8,
    ALT_MINUS,
    ALT_EQUALS,
    ALT_M,
    SHIFT_ALT_M,
    ALT_N,
    SHIFT_ALT_N,
    ALT_F6,
    ALT_F8,
    CTRL_LEFT,
    CTRL_RIGHT,
    ALT_I,
    ALT_P,
    ALT_B,
    ALT_QUESTION,
    ALT_S,
    SHIFT_ALT_S,
    CTRL_DOT,
    CTRL_MINUS,
    CTRL_0,
    CTRL_1,
    CTRL_2,
    CTRL_3,
    CTRL_4,
    CTRL_5,
    CTRL_6,
    CTRL_7,
    CTRL_8,
    SHIFT_TAB,
    MOUSE_EVENT,
};

_Noreturn void die_safely(const char *s);
/* Write all bytes to stdout, retrying short/interrupted writes. Return one on
   success, zero with errno set on failure. An empty span may be NULL. */
int terminal_write(const char *data, size_t length);
void enable_raw_mode(void);
void disable_raw_mode(void);
/* Restore the saved terminal settings and stop the process under job control,
   then re-enter raw mode once the shell resumes it. The open file is retained. */
void terminal_suspend(void);
/* Enable or disable SGR terminal mouse tracking (\x1b[?1000h\x1b[?1006h). */
void terminal_set_mouse(int enabled);
/* Parse the payload of an SGR mouse sequence ("<button;col;rowM" or "...m").
   Returns 1 on valid input, 0 otherwise. */
int  terminal_parse_sgr_mouse(const char *seq, int *button, size_t *col,
                              size_t *row, int *release);
int  editor_read_key(void);
/* Nonzero while the viewer controls the terminal, as opposed to a command. */
int terminal_is_raw(void);
/* Wait up to timeout_ms for a key that stops a long operation: Escape, Ctrl-C or
   Ctrl-Q. Returns it, 0 for none, or -1 at the end of input. Reads and drops any
   other key whole. */
int terminal_poll_interrupt(int timeout_ms);
int  get_cursor_position(size_t *rows, size_t *cols);
int  get_window_size(size_t *rows, size_t *cols);
