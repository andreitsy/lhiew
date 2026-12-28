#include "lhiew/types.h"
#include "lhiew/macros.h"
#include "lhiew/editor.h"
#include "lhiew/input.h"
#include "lhiew/render.h"
#include "lhiew/terminal.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

enum macroPromptKind {
    MACRO_PROMPT_NONE = 0,
    MACRO_PROMPT_RENAME = 1,
    MACRO_PROMPT_DELAY = 2,
    MACRO_PROMPT_SAVE = 3,
    MACRO_PROMPT_LOAD = 4,
};

typedef struct macroFrame {
    size_t slot;
    size_t index;
} macroFrame;

typedef struct keyNameEntry {
    int key;
    const char *name;
} keyNameEntry;

static editorMacro macro_slots[MACRO_COUNT];
static int macro_recording;
static macroFrame play_stack[MACRO_MAX_DEPTH];
static size_t play_depth;
static size_t play_steps;
static int playback_key_pending;

static const unsigned int delay_presets[] = {0, 10, 50, 100, 250, 500, 1000};

static const keyNameEntry special_key_table[] = {
    {ARROW_LEFT,   "Left"},
    {ARROW_RIGHT,  "Right"},
    {ARROW_UP,     "Up"},
    {ARROW_DOWN,   "Down"},
    {PAGE_UP,      "PgUp"},
    {PAGE_DOWN,    "PgDn"},
    {INS_KEY,      "Ins"},
    {DEL_KEY,      "Del"},
    {F1_KEY,       "F1"},
    {SHIFT_F1,     "Shift-F1"},
    {ALT_F1,       "Alt-F1"},
    {F2_KEY,       "F2"},
    {SHIFT_F2,     "Shift-F2"},
    {CTRL_F2,      "Ctrl-F2"},
    {ALT_F2,       "Alt-F2"},
    {F3_KEY,       "F3"},
    {SHIFT_F3,     "Shift-F3"},
    {ALT_F3,       "Alt-F3"},
    {F4_KEY,       "F4"},
    {SHIFT_F4,     "Shift-F4"},
    {F5_KEY,       "F5"},
    {SHIFT_F5,     "Shift-F5"},
    {CTRL_F5,      "Ctrl-F5"},
    {F6_KEY,       "F6"},
    {SHIFT_F6,     "Shift-F6"},
    {F7_KEY,       "F7"},
    {SHIFT_F7,     "Shift-F7"},
    {CTRL_F7,      "Ctrl-F7"},
    {F8_KEY,       "F8"},
    {F9_KEY,       "F9"},
    {F10_KEY,      "F10"},
    {CTRL_F10,     "Ctrl-F10"},
    {F11_KEY,      "F11"},
    {F12_KEY,      "F12"},
    {SHIFT_F12,    "Shift-F12"},
    {HOME_KEY,     "Home"},
    {END_KEY,      "End"},
    {CTRL_HOME,    "Ctrl-Home"},
    {CTRL_END,     "Ctrl-End"},
    {SHIFT_UP,     "Shift-Up"},
    {SHIFT_DOWN,   "Shift-Down"},
    {CTRL_STAR,    "Ctrl-*"},
    {ALT_STAR,     "Alt-*"},
    {ALT_0,        "Alt-0"},
    {ALT_1,        "Alt-1"},
    {ALT_2,        "Alt-2"},
    {ALT_3,        "Alt-3"},
    {ALT_4,        "Alt-4"},
    {ALT_5,        "Alt-5"},
    {ALT_6,        "Alt-6"},
    {ALT_7,        "Alt-7"},
    {ALT_8,        "Alt-8"},
    {ALT_MINUS,    "Alt--"},
    {ALT_EQUALS,   "Alt-="},
    {ALT_M,        "Alt-M"},
    {SHIFT_ALT_M,  "Shift-Alt-M"},
    {ALT_N,        "Alt-N"},
    {SHIFT_ALT_N,  "Shift-Alt-N"},
    {ALT_F6,       "Alt-F6"},
    {ALT_F8,       "Alt-F8"},
    {CTRL_LEFT,    "Ctrl-Left"},
    {CTRL_RIGHT,   "Ctrl-Right"},
    {ALT_I,        "Alt-I"},
    {ALT_QUESTION, "Alt-?"},
    {ALT_S,        "Alt-S"},
    {SHIFT_ALT_S,  "Shift-Alt-S"},
    {CTRL_DOT,     "Ctrl-."},
    {CTRL_MINUS,   "Ctrl--"},
    {CTRL_0,       "Ctrl-0"},
    {CTRL_1,       "Ctrl-1"},
    {CTRL_2,       "Ctrl-2"},
    {CTRL_3,       "Ctrl-3"},
    {CTRL_4,       "Ctrl-4"},
    {CTRL_5,       "Ctrl-5"},
    {CTRL_6,       "Ctrl-6"},
    {CTRL_7,       "Ctrl-7"},
    {CTRL_8,       "Ctrl-8"},
    {SHIFT_TAB,    "Shift-Tab"},
};

void macros_reset(void) {
    memset(macro_slots, 0, sizeof(macro_slots));
    macro_recording = 0;
    play_depth = 0;
    play_steps = 0;
    playback_key_pending = 0;
    global_cfg.macro_manager = 0;
    global_cfg.macro_prompt = MACRO_PROMPT_NONE;
    global_cfg.macro_choice = 0;
    global_cfg.macro_input_length = 0;
    global_cfg.macro_input[0] = '\0';
}

const editorMacro *macros_get(size_t slot) {
    if (slot >= MACRO_COUNT)
        return NULL;
    return &macro_slots[slot];
}

int macros_is_recording(void) {
    return macro_recording;
}

void macros_record_start(void) {
    if (play_depth > 0) {
        editor_set_status_message("Cannot record while playing a macro");
        return;
    }
    macro_slots[0].count = 0;
    macro_recording = 1;
    editor_set_status_message("Recording Macro0 (Ctrl-. to stop)");
}

void macros_record_stop(void) {
    if (!macro_recording)
        return;
    macro_recording = 0;
    size_t count = macro_slots[0].count;
    editor_set_status_message("Recorded Macro0 (%zu key%s)", count, count == 1 ? "" : "s");
}

void macros_record_toggle(void) {
    if (macro_recording)
        macros_record_stop();
    else
        macros_record_start();
}

int macros_record_key(int key) {
    if (!macro_recording || key <= 0)
        return 0;
    if (macro_slots[0].count >= MACRO_MAX_KEYS) {
        macro_recording = 0;
        editor_set_status_message("Macro0 full (%d keys); recording stopped", MACRO_MAX_KEYS);
        return 0;
    }
    macro_slots[0].keys[macro_slots[0].count++] = key;
    if (macro_slots[0].count == MACRO_MAX_KEYS) {
        macro_recording = 0;
        editor_set_status_message("Macro0 full (%d keys); recording stopped", MACRO_MAX_KEYS);
    }
    return 1;
}

int macros_is_playing(void) {
    return play_depth > 0;
}

size_t macros_active_slot(void) {
    if (!play_depth)
        return 0;
    return play_stack[play_depth - 1].slot;
}

unsigned int macros_active_delay_ms(void) {
    if (!play_depth)
        return 0;
    return macro_slots[play_stack[play_depth - 1].slot].delay_ms;
}

size_t macros_play_steps(void) {
    return play_steps;
}

void macros_stop(void) {
    play_depth = 0;
    play_steps = 0;
    playback_key_pending = 0;
}

int macros_play(size_t slot) {
    if (slot >= MACRO_COUNT)
        return 0;
    if (!macro_slots[slot].count) {
        editor_set_status_message("Macro%zu is empty", slot);
        return 0;
    }
    if (play_depth >= MACRO_MAX_DEPTH) {
        macros_stop();
        editor_set_status_message("Macro recursion limit reached");
        return 0;
    }
    if (!play_depth)
        play_steps = 0;
    play_stack[play_depth++] = (macroFrame){
        .slot = slot,
        .index = 0,
    };
    return 1;
}

int macros_next_key(int *out_key) {
    if (!out_key)
        return 0;
    while (play_depth > 0) {
        macroFrame *frame = &play_stack[play_depth - 1];
        const editorMacro *m = &macro_slots[frame->slot];
        if (!m->count) {
            play_depth--;
            continue;
        }
        if (frame->index >= m->count) {
            if (m->loop_enabled) {
                frame->index = 0;
            } else {
                play_depth--;
                continue;
            }
        }
        if (play_steps >= MACRO_MAX_STEPS) {
            macros_stop();
            editor_set_status_message("Macro stopped (step limit reached)");
            return 0;
        }
        *out_key = m->keys[frame->index++];
        play_steps++;
        return 1;
    }
    return 0;
}

void macros_finish_step(void) {
    while (play_depth > 0) {
        macroFrame *frame = &play_stack[play_depth - 1];
        const editorMacro *m = &macro_slots[frame->slot];
        if (!m->count) {
            play_depth--;
            continue;
        }
        if (frame->index >= m->count) {
            if (m->loop_enabled) {
                frame->index = 0;
                break;
            }
            play_depth--;
            continue;
        }
        break;
    }
    if (!play_depth)
        play_steps = 0;
}

int macros_step(void) {
    int key = 0;
    if (!macros_next_key(&key))
        return 0;
    editor_dispatch_macro_key(key);
    return 1;
}

size_t macros_run_all(void) {
    size_t executed = 0;
    while (macros_is_playing()) {
        if (!macros_step())
            break;
        executed++;
    }
    return executed;
}

void macros_mark_playback_key(void) {
    playback_key_pending = 1;
}

int macros_consume_playback_flag(void) {
    int flag = playback_key_pending;
    playback_key_pending = 0;
    return flag;
}

void macros_notify_search_failed(void) {
    if (!play_depth)
        return;
    size_t stop_level = play_depth;
    for (size_t i = play_depth; i-- > 0;) {
        if (macro_slots[play_stack[i].slot].stop_on_fail_search)
            stop_level = i;
    }
    if (stop_level < play_depth) {
        size_t slot = play_stack[stop_level].slot;
        play_depth = stop_level;
        if (!play_depth)
            play_steps = 0;
        editor_set_status_message("Macro%zu stopped (search failed)", slot);
    }
}

char macros_status_indicator(void) {
    if (macro_recording)
        return 'R';
    if (play_depth > 0) {
        size_t slot = play_stack[play_depth - 1].slot;
        if (slot < MACRO_COUNT)
            return (char)('0' + slot);
    }
    return '\0';
}

int macros_set_keys(size_t slot, const int *keys, size_t count) {
    if (slot >= MACRO_COUNT || count > MACRO_MAX_KEYS || (count && !keys))
        return 0;
    for (size_t i = 0; i < count; ++i) {
        if (keys[i] <= 0)
            return 0;
    }
    if (count)
        memcpy(macro_slots[slot].keys, keys, count * sizeof(*keys));
    macro_slots[slot].count = count;
    return 1;
}

int macros_copy_from_zero(size_t dest_slot) {
    if (dest_slot >= MACRO_COUNT)
        return 0;
    if (dest_slot == 0) {
        editor_set_status_message("Select Macro1..Macro8 to copy Macro0 into");
        return 0;
    }
    if (!macro_slots[0].count) {
        editor_set_status_message("Macro0 is empty");
        return 0;
    }
    macro_slots[dest_slot] = macro_slots[0];
    editor_set_status_message("Copied Macro0 to Macro%zu (%zu key%s)",
                              dest_slot, macro_slots[dest_slot].count,
                              macro_slots[dest_slot].count == 1 ? "" : "s");
    return 1;
}

static int valid_macro_name(const char *name, size_t *out_len) {
    if (!name)
        return 0;
    size_t len = strlen(name);
    if (len >= MACRO_NAME_MAX)
        return 0;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)name[i];
        if (c < 32 || c >= 127)
            return 0;
    }
    if (out_len)
        *out_len = len;
    return 1;
}

int macros_rename(size_t slot, const char *name) {
    size_t len = 0;
    if (slot >= MACRO_COUNT || !valid_macro_name(name, &len)) {
        editor_set_status_message("Invalid macro name");
        return 0;
    }
    memcpy(macro_slots[slot].name, name, len + 1);
    if (len)
        editor_set_status_message("Renamed Macro%zu to %s", slot, macro_slots[slot].name);
    else
        editor_set_status_message("Cleared Macro%zu name", slot);
    return 1;
}

int macros_set_delay(size_t slot, unsigned int delay_ms) {
    if (slot >= MACRO_COUNT || delay_ms > MACRO_MAX_DELAY_MS) {
        editor_set_status_message("Delay must be 0..%d ms", MACRO_MAX_DELAY_MS);
        return 0;
    }
    macro_slots[slot].delay_ms = delay_ms;
    editor_set_status_message("Macro%zu delay: %u ms", slot, delay_ms);
    return 1;
}

unsigned int macros_cycle_delay(size_t slot) {
    if (slot >= MACRO_COUNT)
        return 0;
    unsigned int current = macro_slots[slot].delay_ms;
    unsigned int next = delay_presets[0];
    size_t preset_count = sizeof(delay_presets) / sizeof(delay_presets[0]);
    for (size_t i = 0; i < preset_count; ++i) {
        if (delay_presets[i] > current) {
            next = delay_presets[i];
            break;
        }
    }
    macro_slots[slot].delay_ms = next;
    editor_set_status_message("Macro%zu delay: %u ms", slot, next);
    return next;
}

int macros_unload(size_t slot) {
    if (slot >= MACRO_COUNT)
        return 0;
    if (slot == 0 && macro_recording)
        macro_recording = 0;
    memset(&macro_slots[slot], 0, sizeof(macro_slots[slot]));
    editor_set_status_message("Macro%zu unloaded", slot);
    return 1;
}

size_t macros_move(size_t slot, int direction) {
    if (slot >= MACRO_COUNT || !direction)
        return slot;
    size_t target = slot;
    if (direction < 0) {
        if (slot == 0)
            return 0;
        target = slot - 1;
    } else {
        if (slot + 1 >= MACRO_COUNT)
            return slot;
        target = slot + 1;
    }
    editorMacro *a = &macro_slots[slot];
    editorMacro *b = &macro_slots[target];
    size_t max_count = a->count > b->count ? a->count : b->count;
    for (size_t i = 0; i < max_count; ++i) {
        int tmp_key = a->keys[i];
        a->keys[i] = b->keys[i];
        b->keys[i] = tmp_key;
    }
    size_t tmp_count = a->count;
    a->count = b->count;
    b->count = tmp_count;

    char tmp_name[MACRO_NAME_MAX];
    memcpy(tmp_name, a->name, sizeof(tmp_name));
    memcpy(a->name, b->name, sizeof(a->name));
    memcpy(b->name, tmp_name, sizeof(b->name));

    unsigned int tmp_delay = a->delay_ms;
    a->delay_ms = b->delay_ms;
    b->delay_ms = tmp_delay;

    int tmp_loop = a->loop_enabled;
    a->loop_enabled = b->loop_enabled;
    b->loop_enabled = tmp_loop;

    int tmp_fail = a->stop_on_fail_search;
    a->stop_on_fail_search = b->stop_on_fail_search;
    b->stop_on_fail_search = tmp_fail;

    editor_set_status_message("Moved Macro%zu to Macro%zu", slot, target);
    return target;
}

int macros_toggle_loop(size_t slot) {
    if (slot >= MACRO_COUNT)
        return 0;
    macro_slots[slot].loop_enabled = !macro_slots[slot].loop_enabled;
    editor_set_status_message("Macro%zu Loop: %s", slot,
                              macro_slots[slot].loop_enabled ? "On" : "Off");
    return macro_slots[slot].loop_enabled;
}

int macros_toggle_fail_search(size_t slot) {
    if (slot >= MACRO_COUNT)
        return 0;
    macro_slots[slot].stop_on_fail_search = !macro_slots[slot].stop_on_fail_search;
    editor_set_status_message("Macro%zu FailSr: %s", slot,
                              macro_slots[slot].stop_on_fail_search ? "On" : "Off");
    return macro_slots[slot].stop_on_fail_search;
}

/* --- Key serialization --- */

int macros_format_key(int key, char *buf, size_t buf_size) {
    if (!buf || buf_size < 2 || key <= 0)
        return 0;
    for (size_t i = 0; i < sizeof(special_key_table) / sizeof(special_key_table[0]); ++i) {
        if (special_key_table[i].key == key) {
            int n = snprintf(buf, buf_size, "%s", special_key_table[i].name);
            return n > 0 && (size_t)n < buf_size;
        }
    }
    const char *named = NULL;
    switch (key) {
        case '\r': named = "Enter"; break;
        case '\n': named = "LF"; break;
        case '\t': named = "Tab"; break;
        case '\x1b': named = "Esc"; break;
        case 127: named = "Backspace"; break;
        case ' ': named = "Space"; break;
        case '#': named = "Hash"; break;
        default: break;
    }
    if (named) {
        int n = snprintf(buf, buf_size, "%s", named);
        return n > 0 && (size_t)n < buf_size;
    }
    if (key >= 1 && key <= 26) {
        int n = snprintf(buf, buf_size, "Ctrl-%c", 'A' + (key - 1));
        return n > 0 && (size_t)n < buf_size;
    }
    if (key >= 33 && key < 127) {
        buf[0] = (char)key;
        buf[1] = '\0';
        return 1;
    }
    if (key > 0 && key < 128) {
        int n = snprintf(buf, buf_size, "0x%02x", key);
        return n > 0 && (size_t)n < buf_size;
    }
    return 0;
}

int macros_parse_key(const char *token, int *out_key) {
    if (!token || !token[0] || !out_key)
        return 0;
    size_t len = strlen(token);
    if (len == 1) {
        unsigned char c = (unsigned char)token[0];
        if (c >= 33 && c < 127) {
            *out_key = (int)c;
            return 1;
        }
        return 0;
    }
    if (!strcasecmp(token, "Enter") || !strcasecmp(token, "Return")) {
        *out_key = '\r';
        return 1;
    }
    if (!strcasecmp(token, "LF")) {
        *out_key = '\n';
        return 1;
    }
    if (!strcasecmp(token, "Tab")) {
        *out_key = '\t';
        return 1;
    }
    if (!strcasecmp(token, "Esc") || !strcasecmp(token, "Escape")) {
        *out_key = '\x1b';
        return 1;
    }
    if (!strcasecmp(token, "Backspace") || !strcasecmp(token, "BkSp")) {
        *out_key = 127;
        return 1;
    }
    if (!strcasecmp(token, "Space")) {
        *out_key = ' ';
        return 1;
    }
    if (!strcasecmp(token, "Hash")) {
        *out_key = '#';
        return 1;
    }
    for (size_t i = 0; i < sizeof(special_key_table) / sizeof(special_key_table[0]); ++i) {
        if (!strcasecmp(token, special_key_table[i].name)) {
            *out_key = special_key_table[i].key;
            return 1;
        }
    }
    if (len == 6 && !strncasecmp(token, "Ctrl-", 5)) {
        unsigned char ch = (unsigned char)token[5];
        if (ch >= 'a' && ch <= 'z') {
            *out_key = CTRL_KEY(ch);
            return 1;
        }
        if (ch >= 'A' && ch <= 'Z') {
            *out_key = CTRL_KEY(ch);
            return 1;
        }
    }
    if (len == 4 && token[0] == '0' && (token[1] == 'x' || token[1] == 'X')) {
        int hi = editor_hex_digit((unsigned char)token[2]);
        int lo = editor_hex_digit((unsigned char)token[3]);
        if (hi >= 0 && lo >= 0) {
            int val = (hi << 4) | lo;
            if (val > 0 && val < 128) {
                *out_key = val;
                return 1;
            }
        }
    }
    return 0;
}

/* --- [HiewMacro 1.0] file persistence --- */

static char *trim_line(char *s) {
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n')
        s++;
    size_t len = strlen(s);
    while (len > 0 && (s[len - 1] == ' ' || s[len - 1] == '\t' ||
                       s[len - 1] == '\r' || s[len - 1] == '\n')) {
        s[--len] = '\0';
    }
    return s;
}

static int parse_bool_value(const char *val, int *out) {
    if (!strcmp(val, "1") || !strcasecmp(val, "on") ||
        !strcasecmp(val, "true") || !strcasecmp(val, "yes")) {
        *out = 1;
        return 1;
    }
    if (!strcmp(val, "0") || !strcasecmp(val, "off") ||
        !strcasecmp(val, "false") || !strcasecmp(val, "no")) {
        *out = 0;
        return 1;
    }
    return 0;
}

static int parse_delay_value(const char *val, unsigned int *out) {
    if (!val || !val[0])
        return 0;
    unsigned long parsed = 0;
    for (const char *p = val; *p; ++p) {
        if (!isdigit((unsigned char)*p))
            return 0;
        parsed = parsed * 10ul + (unsigned long)(*p - '0');
        if (parsed > MACRO_MAX_DELAY_MS)
            return 0;
    }
    *out = (unsigned int)parsed;
    return 1;
}

/* Read one text line, rejecting embedded NUL bytes and lines >= cap - 1 bytes.
   Returns 1 on a valid line, 0 on clean EOF, -1 on I/O or format error. */
static int read_text_line(FILE *fp, char *buf, size_t cap) {
    size_t len = 0;
    int ch = 0;
    while ((ch = fgetc(fp)) != EOF) {
        if (ch == '\0')
            return -1;
        if (ch == '\n') {
            buf[len] = '\0';
            return 1;
        }
        if (len + 1 >= cap)
            return -1;
        buf[len++] = (char)ch;
    }
    if (ferror(fp))
        return -1;
    if (!len)
        return 0;
    buf[len] = '\0';
    return 1;
}

int macros_save_file(size_t slot, const char *path) {
    if (slot >= MACRO_COUNT || !path || !path[0]) {
        editor_set_status_message("Invalid macro save path");
        return 0;
    }
    const editorMacro *m = &macro_slots[slot];
    if (!m->count) {
        editor_set_status_message("Macro%zu is empty", slot);
        return 0;
    }
    FILE *fp = fopen(path, "w");
    if (!fp) {
        editor_set_status_message("Cannot save macro '%s': %s", path, strerror(errno));
        return 0;
    }

    int ok = fprintf(fp, "[HiewMacro 1.0]\n") >= 0;
    if (ok && m->name[0])
        ok = fprintf(fp, "Name = %s\n", m->name) >= 0;
    if (ok)
        ok = fprintf(fp, "Delay = %u\n", m->delay_ms) >= 0;
    if (ok)
        ok = fprintf(fp, "Loop = %d\n", m->loop_enabled ? 1 : 0) >= 0;
    if (ok)
        ok = fprintf(fp, "FailSr = %d\n", m->stop_on_fail_search ? 1 : 0) >= 0;
    if (ok)
        ok = fprintf(fp, "Keys:\n") >= 0;

    char key_buf[32];
    for (size_t i = 0; ok && i < m->count; ++i) {
        if (!macros_format_key(m->keys[i], key_buf, sizeof(key_buf)) ||
            fprintf(fp, "%s\n", key_buf) < 0) {
            ok = 0;
        }
    }

    int err = ferror(fp);
    if (fclose(fp) != 0 || err || !ok) {
        editor_set_status_message("Cannot write macro '%s': %s", path,
                                  errno ? strerror(errno) : "format error");
        return 0;
    }
    editor_set_status_message("Saved Macro%zu to %s (%zu key%s)",
                              slot, path, m->count, m->count == 1 ? "" : "s");
    return 1;
}

int macros_load_file(size_t slot, const char *path) {
    if (slot >= MACRO_COUNT || !path || !path[0]) {
        editor_set_status_message("Invalid macro path");
        return 0;
    }
    FILE *fp = fopen(path, "r");
    if (!fp) {
        editor_set_status_message("Cannot open macro '%s': %s", path, strerror(errno));
        return 0;
    }

    editorMacro *loaded = calloc(1, sizeof(*loaded));
    if (!loaded) {
        fclose(fp);
        editor_set_status_message("Out of memory loading macro");
        return 0;
    }

    int seen_header = 0;
    int in_keys = 0;
    int valid = 1;
    const char *reason = "Malformed macro file";
    char line[512];
    int status = 0;

    while ((status = read_text_line(fp, line, sizeof(line))) > 0) {
        char *s = trim_line(line);
        if (!s[0])
            continue;
        if (!seen_header) {
            if (s[0] == '#' || s[0] == ';')
                continue;
            if (strcmp(s, "[HiewMacro 1.0]") != 0) {
                valid = 0;
                reason = "Missing [HiewMacro 1.0] header";
                break;
            }
            seen_header = 1;
            continue;
        }
        if (!in_keys) {
            if (s[0] == '#' || s[0] == ';')
                continue;
            if (!strcasecmp(s, "Keys:")) {
                in_keys = 1;
                continue;
            }
            char *eq = strchr(s, '=');
            if (!eq) {
                valid = 0;
                reason = "Malformed macro metadata line";
                break;
            }
            *eq = '\0';
            char *key = trim_line(s);
            char *val = trim_line(eq + 1);
            if (!strcasecmp(key, "Name")) {
                size_t name_len = 0;
                if (!valid_macro_name(val, &name_len)) {
                    valid = 0;
                    reason = "Invalid macro Name";
                    break;
                }
                memcpy(loaded->name, val, name_len + 1);
            } else if (!strcasecmp(key, "Delay")) {
                if (!parse_delay_value(val, &loaded->delay_ms)) {
                    valid = 0;
                    reason = "Invalid macro Delay";
                    break;
                }
            } else if (!strcasecmp(key, "Loop")) {
                if (!parse_bool_value(val, &loaded->loop_enabled)) {
                    valid = 0;
                    reason = "Invalid macro Loop flag";
                    break;
                }
            } else if (!strcasecmp(key, "FailSr")) {
                if (!parse_bool_value(val, &loaded->stop_on_fail_search)) {
                    valid = 0;
                    reason = "Invalid macro FailSr flag";
                    break;
                }
            } else {
                valid = 0;
                reason = "Unknown macro header field";
                break;
            }
            continue;
        }

        if (s[0] == '#')
            continue;
        int parsed_key = 0;
        if (!macros_parse_key(s, &parsed_key)) {
            valid = 0;
            reason = "Unknown key in macro file";
            break;
        }
        if (loaded->count >= MACRO_MAX_KEYS) {
            valid = 0;
            reason = "Macro exceeds maximum key limit";
            break;
        }
        loaded->keys[loaded->count++] = parsed_key;
    }

    fclose(fp);
    if (status < 0) {
        valid = 0;
        reason = "Unreadable or binary macro file";
    } else if (valid && !seen_header) {
        valid = 0;
        reason = "Missing [HiewMacro 1.0] header";
    } else if (valid && !in_keys) {
        valid = 0;
        reason = "Missing Keys: section";
    } else if (valid && !loaded->count) {
        valid = 0;
        reason = "Macro file contains no keys";
    }

    if (!valid) {
        free(loaded);
        editor_set_status_message("%s", reason);
        return 0;
    }

    macro_slots[slot] = *loaded;
    free(loaded);
    editor_set_status_message("Loaded Macro%zu from %s (%zu key%s)",
                              slot, path, macro_slots[slot].count,
                              macro_slots[slot].count == 1 ? "" : "s");
    return 1;
}

/* --- Interactive Macro Manager UI --- */

static void load_macro_input(const char *value) {
    if (!value) {
        global_cfg.macro_input[0] = '\0';
        global_cfg.macro_input_length = 0;
        return;
    }
    size_t len = strlen(value);
    if (len >= sizeof(global_cfg.macro_input))
        len = sizeof(global_cfg.macro_input) - 1;
    memcpy(global_cfg.macro_input, value, len);
    global_cfg.macro_input[len] = '\0';
    global_cfg.macro_input_length = len;
}

void macros_manager_open(void) {
    global_cfg.macro_manager = 1;
    global_cfg.macro_prompt = MACRO_PROMPT_NONE;
    if (global_cfg.macro_choice >= MACRO_COUNT)
        global_cfg.macro_choice = 0;
    global_cfg.statusmsg[0] = '\0';
}

void macros_manager_close(void) {
    global_cfg.macro_manager = 0;
    global_cfg.macro_prompt = MACRO_PROMPT_NONE;
}

static void handle_rename_prompt(int key) {
    if (key == '\x1b') {
        global_cfg.macro_prompt = MACRO_PROMPT_NONE;
        global_cfg.statusmsg[0] = '\0';
        return;
    }
    if (key == '\r' || key == '\n') {
        if (macros_rename(global_cfg.macro_choice, global_cfg.macro_input))
            global_cfg.macro_prompt = MACRO_PROMPT_NONE;
        return;
    }
    if (editor_prompt_key(global_cfg.macro_input, &global_cfg.macro_input_length,
                          MACRO_NAME_MAX, key) < 0)
        editor_set_status_message("Name too long; Backspace to correct");
    else
        global_cfg.statusmsg[0] = '\0';
}

static void handle_delay_prompt(int key) {
    if (key == '\x1b') {
        global_cfg.macro_prompt = MACRO_PROMPT_NONE;
        global_cfg.statusmsg[0] = '\0';
        return;
    }
    if (key == F4_KEY || key == '\t') {
        unsigned int next = macros_cycle_delay(global_cfg.macro_choice);
        char buf[16];
        snprintf(buf, sizeof(buf), "%u", next);
        load_macro_input(buf);
        return;
    }
    if (key == '\r' || key == '\n') {
        unsigned int delay_ms = 0;
        if (!parse_delay_value(global_cfg.macro_input, &delay_ms)) {
            editor_set_status_message("Enter decimal delay 0..%d ms", MACRO_MAX_DELAY_MS);
            return;
        }
        if (macros_set_delay(global_cfg.macro_choice, delay_ms))
            global_cfg.macro_prompt = MACRO_PROMPT_NONE;
        return;
    }
    if (editor_prompt_key(global_cfg.macro_input, &global_cfg.macro_input_length,
                          16, key) < 0)
        editor_set_status_message("Delay too long; Backspace to correct");
    else
        global_cfg.statusmsg[0] = '\0';
}

static void handle_path_prompt(int key, int is_save) {
    if (key == '\x1b') {
        global_cfg.macro_prompt = MACRO_PROMPT_NONE;
        global_cfg.statusmsg[0] = '\0';
        return;
    }
    if (key == '\r' || key == '\n') {
        if (!global_cfg.macro_input_length) {
            editor_set_status_message("Enter a macro file path");
            return;
        }
        int ok = is_save
            ? macros_save_file(global_cfg.macro_choice, global_cfg.macro_input)
            : macros_load_file(global_cfg.macro_choice, global_cfg.macro_input);
        if (ok)
            global_cfg.macro_prompt = MACRO_PROMPT_NONE;
        return;
    }
    if (editor_prompt_key(global_cfg.macro_input, &global_cfg.macro_input_length,
                          sizeof(global_cfg.macro_input), key) < 0)
        editor_set_status_message("Path too long; Backspace to correct");
    else
        global_cfg.statusmsg[0] = '\0';
}

void macros_keypress(int key) {
    if (global_cfg.macro_choice >= MACRO_COUNT)
        global_cfg.macro_choice = 0;
    switch (global_cfg.macro_prompt) {
        case MACRO_PROMPT_RENAME:
            handle_rename_prompt(key);
            return;
        case MACRO_PROMPT_DELAY:
            handle_delay_prompt(key);
            return;
        case MACRO_PROMPT_SAVE:
            handle_path_prompt(key, 1);
            return;
        case MACRO_PROMPT_LOAD:
            handle_path_prompt(key, 0);
            return;
        default:
            break;
    }

    size_t choice = global_cfg.macro_choice;
    switch (key) {
        case '\x1b':
        case CTRL_MINUS:
            macros_manager_close();
            return;
        case '\r':
        case '\n':
            if (!macro_slots[choice].count) {
                editor_set_status_message("Macro%zu is empty", choice);
                return;
            }
            macros_manager_close();
            macros_play(choice);
            return;
        case F2_KEY:
            macros_copy_from_zero(choice);
            return;
        case F4_KEY: {
            char buf[16];
            snprintf(buf, sizeof(buf), "%u", macro_slots[choice].delay_ms);
            load_macro_input(buf);
            global_cfg.macro_prompt = MACRO_PROMPT_DELAY;
            global_cfg.statusmsg[0] = '\0';
            return;
        }
        case F5_KEY:
            load_macro_input(macro_slots[choice].name);
            global_cfg.macro_prompt = MACRO_PROMPT_RENAME;
            global_cfg.statusmsg[0] = '\0';
            return;
        case F8_KEY:
            macros_unload(choice);
            return;
        case F9_KEY: {
            if (!macro_slots[choice].count) {
                editor_set_status_message("Macro%zu is empty", choice);
                return;
            }
            char def_path[32];
            snprintf(def_path, sizeof(def_path), "macro%zu.mac", choice);
            load_macro_input(def_path);
            global_cfg.macro_prompt = MACRO_PROMPT_SAVE;
            global_cfg.statusmsg[0] = '\0';
            return;
        }
        case F10_KEY: {
            char def_path[32];
            snprintf(def_path, sizeof(def_path), "macro%zu.mac", choice);
            load_macro_input(def_path);
            global_cfg.macro_prompt = MACRO_PROMPT_LOAD;
            global_cfg.statusmsg[0] = '\0';
            return;
        }
        case F11_KEY:
        case SHIFT_F1:
        case 'K':
        case SHIFT_UP:
            global_cfg.macro_choice = macros_move(choice, -1);
            return;
        case F12_KEY:
        case 'J':
        case SHIFT_DOWN:
            global_cfg.macro_choice = macros_move(choice, 1);
            return;
        case ALT_F1:
        case 'l':
        case 'L':
            macros_toggle_loop(choice);
            return;
        case ALT_F2:
        case 'f':
        case 'F':
            macros_toggle_fail_search(choice);
            return;
        default:
            global_cfg.macro_choice = editor_menu_choice(choice, MACRO_COUNT, key);
            return;
    }
}

static void append_line(append_buffer *ab, const char *text, size_t width) {
    size_t length = strlen(text);
    for (size_t i = 0; i < length && i < width; ++i) {
        unsigned char byte = (unsigned char)text[i];
        char cell = byte >= 32 && byte < 127 ? (char)byte : '?';
        if (i + 1 == width && length > width)
            cell = '~';
        append_to_buffer(ab, &cell, 1);
    }
}

void macros_draw(append_buffer *ab) {
    size_t choice = global_cfg.macro_choice < MACRO_COUNT ? global_cfg.macro_choice : 0;
    if (global_cfg.macro_prompt == MACRO_PROMPT_RENAME) {
        char title[64];
        snprintf(title, sizeof(title), "Rename Macro%zu", choice);
        editor_draw_prompt(ab, title, global_cfg.macro_input,
                           global_cfg.macro_input_length,
                           "Empty clears name | Enter apply | Esc cancel");
        return;
    }
    if (global_cfg.macro_prompt == MACRO_PROMPT_DELAY) {
        char title[64];
        snprintf(title, sizeof(title), "Macro%zu inter-key delay (ms)", choice);
        editor_draw_prompt(ab, title, global_cfg.macro_input,
                           global_cfg.macro_input_length,
                           "0..10000 ms | F4/Tab cycle presets | Enter apply | Esc cancel");
        return;
    }
    if (global_cfg.macro_prompt == MACRO_PROMPT_SAVE) {
        char title[64];
        snprintf(title, sizeof(title), "Save Macro%zu to file", choice);
        editor_draw_prompt(ab, title, global_cfg.macro_input,
                           global_cfg.macro_input_length,
                           "[HiewMacro 1.0] plain text | Enter save | Esc cancel");
        return;
    }
    if (global_cfg.macro_prompt == MACRO_PROMPT_LOAD) {
        char title[64];
        snprintf(title, sizeof(title), "Load Macro%zu from file", choice);
        editor_draw_prompt(ab, title, global_cfg.macro_input,
                           global_cfg.macro_input_length,
                           "[HiewMacro 1.0] plain text | Enter load | Esc cancel");
        return;
    }

    size_t visible_rows = global_cfg.screenrows > 1 ? global_cfg.screenrows - 1 : 1;
    size_t first = choice / visible_rows * visible_rows;

    for (size_t y = 0; y < global_cfg.screenrows; ++y) {
        append_to_buffer(ab, "\x1b[K", 3);
        if (!y) {
            char title[96];
            snprintf(title, sizeof(title), "Macro Manager %zu/%d | Flags Keys Delay Name",
                     choice + 1, MACRO_COUNT);
            append_line(ab, title, global_cfg.screencols);
        } else if (first + y - 1 < MACRO_COUNT) {
            size_t slot = first + y - 1;
            const editorMacro *m = &macro_slots[slot];
            int highlight = slot == choice;
            char row[160];
            const char *display_name = m->name[0] ? m->name
                : (m->count ? "(unnamed)" : "(empty)");
            snprintf(row, sizeof(row), "%sMacro%zu [%c%c] %4zu %5ums %s",
                     highlight ? "> " : "  ",
                     slot,
                     m->loop_enabled ? 'L' : '-',
                     m->stop_on_fail_search ? 'F' : '-',
                     m->count,
                     m->delay_ms,
                     display_name);
            if (highlight)
                append_to_buffer(ab, "\x1b[7m", 4);
            append_line(ab, row, global_cfg.screencols);
            if (highlight)
                append_to_buffer(ab, "\x1b[m", 3);
        }
        append_to_buffer(ab, "\r\n", 2);
    }
}

const char *macros_message(void) {
    if (global_cfg.macro_prompt == MACRO_PROMPT_DELAY)
        return global_cfg.screencols < 48 ? "Enter apply | F4 cycle | Esc"
            : "Enter apply | F4/Tab cycle presets | Ctrl-U clear | Esc cancel";
    if (global_cfg.macro_prompt != MACRO_PROMPT_NONE)
        return global_cfg.screencols < 48 ? "Enter apply | Esc cancel"
            : "Enter apply | Ctrl-U clear | Esc cancel";
    if (global_cfg.screencols < 48)
        return "Enter run F2 cp F5 ren Esc";
    if (global_cfg.screencols < 78)
        return "Enter run | F2 cp0 F4 dly F5 ren F8 clr | Alt-F1/F2 | Esc";
    return "Enter run | F2 cp0 F4 dly F5 ren F8 clr F9/10 io F11/12 mv | Alt-F1 L F2 F | Esc";
}
