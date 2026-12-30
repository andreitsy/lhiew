#pragma once

#include "lhiew/append_buffer.h"

#include <stddef.h>

/* Safe upper bound for OSC 52 clipboard payloads (64 KiB raw). */
#define CLIPBOARD_MAX_BYTES 65536

/* Format text[0..len) as an OSC 52 clipboard escape sequence
   ("\x1b]52;c;<base64>\x07") into out[0..out_size), NUL-terminated.
   Returns bytes written (excluding NUL), or 0 on error or insufficient space. */
size_t clipboard_format_osc52(const char *text, size_t len,
                              char *out, size_t out_size);

/* Copy text[0..len) via OSC 52 (using terminal_write) and optionally external
   clipboard utilities (wl-copy / xclip) when global_cfg.clipboard_external is set.
   Returns 1 on success, 0 on failure. */
int clipboard_copy(const char *text, size_t len);

/* Format the current cursor offset with no leading spaces: hex ("0x...") for
   raw/unmapped offsets, or local ".va" when rebased or inside a mapped region.
   Returns bytes written (excluding NUL), or 0 on error. */
size_t clipboard_format_current_offset(char *out, size_t out_size);

/* Copy the current cursor offset to the clipboard and report confirmation in
   the status bar ("Copied offset 0x... to clipboard"). Returns 1 on success. */
int clipboard_copy_current_offset(void);

/* Sanitize pasted hexadecimal/offset text: strips surrounding whitespace,
   optional 0x/0X prefix (or trailing h/H suffix when no 0x prefix), and visual
   separators (spaces, tabs, `'`, `_`, `` ` ``). Writes pure hex digits
   (NUL-terminated) into out and returns the digit count, or 0 on error. */
size_t clipboard_sanitize_hex_number(const char *text, size_t len,
                                     char *out, size_t out_size);

/* Information panel (Alt-I / ?). */
void        info_panel_open(void);
void        info_panel_close(void);
int         info_panel_is_open(void);
void        info_panel_keypress(int key);
void        info_panel_draw(append_buffer *ab);
const char *info_panel_message(void);

/* Text screenshot (Alt-P). */
int         screenshot_capture_plain(append_buffer *out);
int         screenshot_save_to_file(const char *path);
int         screenshot_copy_to_clipboard(void);
void        screenshot_prompt_open(void);
void        screenshot_prompt_close(void);
int         screenshot_prompt_is_open(void);
void        screenshot_prompt_keypress(int key);
void        screenshot_prompt_draw(append_buffer *ab);
void        screenshot_prompt_place_cursor(append_buffer *ab);
const char *screenshot_prompt_message(void);
const char *info_panel_or_screenshot_message(void);

/* Audible beep toggle (Alt-B). */
int  editor_beep_enabled(void);
void editor_set_beep(int enabled);
void editor_toggle_beep(void);
void editor_beep(void);
