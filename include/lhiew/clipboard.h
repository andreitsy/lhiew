#pragma once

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
