#pragma once

#include "lhiew/append_buffer.h"
#include "lhiew/types.h"

#include <stddef.h>

#define MACRO_COUNT        9
#define MACRO_MAX_KEYS     4096
#define MACRO_NAME_MAX     64
#define MACRO_MAX_DEPTH    8
#define MACRO_MAX_STEPS    65536
#define MACRO_MAX_DELAY_MS 10000

typedef struct editorMacro {
    int          keys[MACRO_MAX_KEYS];
    size_t       count;
    char         name[MACRO_NAME_MAX];
    unsigned int delay_ms;
    int          loop_enabled;
    int          stop_on_fail_search;
} editorMacro;

/* Reset all macro slots, recording state, and playback state. */
void macros_reset(void);

/* Read-only access to a macro slot (0..MACRO_COUNT-1), or NULL if out of range. */
const editorMacro *macros_get(size_t slot);

/* Recording controls (always records into Macro0). */
int  macros_is_recording(void);
void macros_record_start(void);
void macros_record_stop(void);
void macros_record_toggle(void);
int  macros_record_key(int key);

/* Playback controls and state. */
int          macros_is_playing(void);
size_t       macros_active_slot(void);
unsigned int macros_active_delay_ms(void);
size_t       macros_play_steps(void);
int          macros_play(size_t slot);
void         macros_stop(void);
int          macros_next_key(int *out_key);
void         macros_finish_step(void);
int          macros_step(void);
size_t       macros_run_all(void);

/* Track whether the key returned by editor_read_key() originated from playback. */
void macros_mark_playback_key(void);
int  macros_consume_playback_flag(void);

/* Called by search_run / search_repeat when a search fails (returns 0).
   Halts active playback/looping if an active macro frame has FailSr enabled. */
void macros_notify_search_failed(void);

/* Status bar indicator: 'R' while recording, '0'..'8' while replaying, or '\0'. */
char macros_status_indicator(void);

/* Macro slot operations. */
int          macros_set_keys(size_t slot, const int *keys, size_t count);
int          macros_copy_from_zero(size_t dest_slot);
int          macros_rename(size_t slot, const char *name);
int          macros_set_delay(size_t slot, unsigned int delay_ms);
unsigned int macros_cycle_delay(size_t slot);
int          macros_unload(size_t slot);
size_t       macros_move(size_t slot, int direction);
int          macros_toggle_loop(size_t slot);
int          macros_toggle_fail_search(size_t slot);

/* Key serialization helpers for [HiewMacro 1.0] files. */
int macros_format_key(int key, char *buf, size_t buf_size);
int macros_parse_key(const char *token, int *out_key);

/* Plain-text [HiewMacro 1.0] save/load. */
int macros_save_file(size_t slot, const char *path);
int macros_load_file(size_t slot, const char *path);

/* Interactive Macro Manager UI (Ctrl-Minus). */
void        macros_manager_open(void);
void        macros_manager_close(void);
void        macros_keypress(int key);
void        macros_draw(append_buffer *ab);
const char *macros_message(void);
