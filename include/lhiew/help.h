#pragma once

#include "lhiew/append_buffer.h"
#include "lhiew/types.h"

#include <stddef.h>

#define HELP_SECTION_NAME_MAX 64

typedef struct helpLink {
    size_t line;
    size_t col;
    size_t length;
    char   target[HELP_SECTION_NAME_MAX];
} helpLink;

typedef struct helpSection {
    char       name[HELP_SECTION_NAME_MAX];
    char     **lines;
    size_t     line_count;
    helpLink  *links;
    size_t     link_count;
} helpSection;

/* Parse [HiewHelp 7.00] text from an external file. On success replaces the
   active help topics and returns 1; on error retains prior topics and returns 0. */
int help_load_file(const char *path);

/* Parse [HiewHelp 7.00] text directly from memory. Returns 1 on success, 0 on error. */
int help_load_buffer(const char *text, size_t length);

/* Restore the compiled-in help topics. */
void help_reset_builtin(void);

/* Release dynamically allocated help topic storage. */
void help_free(void);

/* Inspect loaded sections. */
size_t help_section_count(void);
const helpSection *help_section(size_t index);
int help_find_section(const char *name, size_t *index);

/* Choose the context-sensitive section name for the current editor state. */
const char *help_context_section_name(void);

/* Interactive F1 help viewer lifecycle, input, rendering, and message bar. */
void help_open(void);
void help_open_section(const char *section_name);
void help_close(void);
void help_keypress(int key);
void help_draw(append_buffer *ab);
const char *help_message(void);
